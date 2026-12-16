// Minimal streaming ZIP reader (also used for docx, xlsx, pptx and odt files)
const fs = require('fs');
const zlib = require('zlib');
const { Readable } = require('stream');

const CRC_TABLE = Int32Array.from({ length: 256 }, (_, n) => {
  for (let k = 0; k < 8; k++) n = n & 1 ? 0xEDB88320 ^ (n >>> 1) : n >>> 1;
  return n;
});

function crc32(chunk, crc = 0) {
  let c = ~crc;
  for (let i = 0; i < chunk.length; i++) c = CRC_TABLE[(c ^ chunk[i]) & 255] ^ (c >>> 8);
  return ~c >>> 0;
}

function readAt(fd, position, length) {
  const buffer = Buffer.alloc(length);
  const read = fs.readSync(fd, buffer, 0, length, position);
  return buffer.subarray(0, read);
}

// Entries from the central directory, including ZIP64 archives
function listZip(path) {
  const fd = fs.openSync(path, 'r');
  try {
    const size = fs.fstatSync(fd).size;
    const tail = readAt(fd, Math.max(0, size - 65557), Math.min(size, 65557));
    const end = tail.lastIndexOf(Buffer.from('PK\x05\x06', 'latin1'));
    if (end < 0) throw new Error('Not a valid ZIP file (end record missing)');

    let count = tail.readUInt16LE(end + 10);
    let length = tail.readUInt32LE(end + 12);
    let offset = tail.readUInt32LE(end + 16);

    if (count === 0xFFFF || length === 0xFFFFFFFF || offset === 0xFFFFFFFF) {
      const locator = tail.lastIndexOf(Buffer.from('PK\x06\x07', 'latin1'), end);
      if (locator < 0) throw new Error('Damaged ZIP64 file');
      const record = readAt(fd, Number(tail.readBigUInt64LE(locator + 8)), 56);
      count = Number(record.readBigUInt64LE(32));
      length = Number(record.readBigUInt64LE(40));
      offset = Number(record.readBigUInt64LE(48));
    }
    if (offset + length > size) throw new Error('Damaged ZIP file (directory out of range)');

    const directory = readAt(fd, offset, length);
    const entries = [];
    let p = 0;
    for (let i = 0; i < count; i++) {
      if (p + 46 > directory.length || directory.readUInt32LE(p) !== 0x02014B50) {
        throw new Error('Damaged ZIP directory');
      }
      const flags = directory.readUInt16LE(p + 8);
      const nameLength = directory.readUInt16LE(p + 28);
      const extraLength = directory.readUInt16LE(p + 30);
      const entry = {
        name: directory.toString(flags & 0x800 ? 'utf8' : 'latin1', p + 46, p + 46 + nameLength),
        encrypted: Boolean(flags & 1),
        method: directory.readUInt16LE(p + 10),
        crc: directory.readUInt32LE(p + 16),
        compressed: directory.readUInt32LE(p + 20),
        size: directory.readUInt32LE(p + 24),
        offset: directory.readUInt32LE(p + 42)
      };

      // ZIP64 extra field holds the values that did not fit in 32 bits
      let e = p + 46 + nameLength;
      const extraEnd = e + extraLength;
      while (e + 4 <= extraEnd) {
        const id = directory.readUInt16LE(e);
        const fieldLength = directory.readUInt16LE(e + 2);
        if (id === 1) {
          let q = e + 4;
          for (const key of ['size', 'compressed', 'offset']) {
            if (entry[key] === 0xFFFFFFFF) { entry[key] = Number(directory.readBigUInt64LE(q)); q += 8; }
          }
        }
        e += 4 + fieldLength;
      }

      entry.isFolder = entry.name.endsWith('/');
      entries.push(entry);
      p += 46 + nameLength + extraLength + directory.readUInt16LE(p + 32);
    }
    return entries;
  } finally {
    fs.closeSync(fd);
  }
}

// Calls onChunk with the unpacked data of one entry and verifies size and CRC
async function readZipEntry(path, entry, onChunk, signal) {
  if (entry.encrypted) throw new Error('Password protected');
  if (entry.method !== 0 && entry.method !== 8) throw new Error(`Unsupported compression method ${entry.method}`);

  const fd = fs.openSync(path, 'r');
  let start;
  try {
    const header = readAt(fd, entry.offset, 30);
    if (header.length < 30 || header.readUInt32LE(0) !== 0x04034B50) throw new Error('Damaged entry header');
    start = entry.offset + 30 + header.readUInt16LE(26) + header.readUInt16LE(28);
  } finally {
    fs.closeSync(fd);
  }

  let stream = entry.compressed
    ? fs.createReadStream(path, { start, end: start + entry.compressed - 1 })
    : Readable.from([]);
  if (entry.method === 8) {
    const source = stream;
    const inflate = zlib.createInflateRaw();
    source.on('error', err => inflate.destroy(err));
    stream = source.pipe(inflate);
  }

  let crc = 0;
  let size = 0;
  for await (const chunk of stream) {
    signal?.throwIfAborted();
    crc = crc32(chunk, crc);
    size += chunk.length;
    onChunk(chunk);
  }
  if (size !== entry.size) throw new Error('Size does not match');
  if (crc !== entry.crc) throw new Error('CRC check failed');
}

// Whole entry as text, for the XML parts of office documents
async function zipText(path, entries, name) {
  const entry = entries.find(e => e.name === name);
  if (!entry) return '';
  if (entry.size > 100 * 1024 * 1024) throw new Error('Document is too large to read');
  const chunks = [];
  await readZipEntry(path, entry, chunk => chunks.push(chunk));
  return Buffer.concat(chunks).toString('utf8');
}

module.exports = { listZip, readZipEntry, zipText };
