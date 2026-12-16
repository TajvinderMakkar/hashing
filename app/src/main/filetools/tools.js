// Per-file tools. Each returns { lines: [[label, value]], text?, all?, error? }
const fs = require('fs');
const fsp = require('fs/promises');
const path = require('path');
const os = require('os');
const zlib = require('zlib');
const { execFile, spawn } = require('child_process');
const { createHasher } = require('./hashers');
const { listZip, readZipEntry } = require('./zip');
const { formatFileSize } = require('./system_info');
const { readPages, readMetadata } = require('./docs');
const { imageMetadata, videoMetadata, allFrameHashes } = require('./media_meta');

const PREVIEW = 100000; // characters of text shown on screen

// ---------- File signature ----------
const SIGNATURES = [
  ['89504e470d0a1a0a', 0, 'PNG image', ['png']],
  ['ffd8ff', 0, 'JPEG image', ['jpg', 'jpeg']],
  ['47494638', 0, 'GIF image', ['gif']],
  ['424d', 0, 'BMP image', ['bmp']],
  ['00000100', 0, 'Icon', ['ico']],
  ['57454250', 8, 'WebP image', ['webp']],
  ['57415645', 8, 'WAV audio', ['wav']],
  ['41564920', 8, 'AVI video', ['avi']],
  ['66747970', 4, 'MP4 / MOV family', ['mp4', 'm4v', 'mov', 'm4a', 'heic', 'avif', '3gp']],
  ['1a45dfa3', 0, 'Matroska / WebM', ['mkv', 'webm']],
  ['464c56', 0, 'Flash video', ['flv']],
  ['3026b2758e66cf11', 0, 'Windows Media', ['wmv', 'wma']],
  ['494433', 0, 'MP3 audio', ['mp3']],
  ['664c6143', 0, 'FLAC audio', ['flac']],
  ['4f676753', 0, 'Ogg media', ['ogg', 'ogv', 'opus']],
  ['25504446', 0, 'PDF document', ['pdf']],
  ['7b5c727466', 0, 'RTF document', ['rtf']],
  ['d0cf11e0a1b11ae1', 0, 'Old Office document', ['doc', 'xls', 'ppt', 'msi']],
  ['504b0304', 0, 'ZIP based file', ['zip', 'docx', 'xlsx', 'pptx', 'odt', 'ods', 'odp', 'jar', 'apk', 'epub']],
  ['526172211a07', 0, 'RAR archive', ['rar']],
  ['377abcaf271c', 0, '7-Zip archive', ['7z']],
  ['1f8b', 0, 'GZip archive', ['gz', 'tgz']],
  ['425a68', 0, 'BZip2 archive', ['bz2']],
  ['fd377a585a00', 0, 'XZ archive', ['xz']],
  ['7573746172', 257, 'TAR archive', ['tar']],
  ['4d5a', 0, 'Windows program', ['exe', 'dll', 'sys', 'scr']],
  ['7f454c46', 0, 'Linux program', ['so', 'elf', 'bin', '']]
];

async function signature(file) {
  const handle = await fsp.open(file, 'r');
  let head;
  try {
    const buffer = Buffer.alloc(8192);
    const { bytesRead } = await handle.read(buffer, 0, 8192, 0);
    head = buffer.subarray(0, bytesRead);
  } finally {
    await handle.close();
  }

  const hex = head.toString('hex');
  const ext = path.extname(file).slice(1).toLowerCase();
  const found = SIGNATURES.find(([magic, offset]) => hex.startsWith(magic, offset * 2));
  let format = found?.[2];
  let verdict;

  if (found) {
    verdict = found[3].includes(ext) ? '✅ Extension matches the content' : `⚠ Mismatch: content is ${format}, name says .${ext}`;
  } else if (head.length && !head.includes(0)) {
    format = 'Plain text (no signature)';
    const binary = SIGNATURES.some(s => s[3].includes(ext) && ext);
    verdict = binary ? `⚠ Mismatch: .${ext} files are binary, this is text` : '✅ Looks like a normal text file';
  } else {
    format = head.length ? 'Unknown binary data' : 'Empty file';
    verdict = 'Cannot verify';
  }

  return {
    lines: [
      ['Detected', format],
      ['Extension', ext ? `.${ext}` : '(none)'],
      ['Magic bytes', head.subarray(0, 12).toString('hex').match(/../g)?.join(' ') || '-'],
      ['Verdict', verdict]
    ]
  };
}

// ---------- Entropy ----------
async function entropy(file, options, signal) {
  const counts = new Array(256).fill(0);
  let total = 0;
  for await (const chunk of fs.createReadStream(file, { highWaterMark: 1 << 20, signal })) {
    for (let i = 0; i < chunk.length; i++) counts[chunk[i]]++;
    total += chunk.length;
  }
  const bits = counts.reduce((sum, c) => c ? sum - (c / total) * Math.log2(c / total) : sum, 0);
  const meaning = total === 0 ? 'Empty file'
    : bits > 7.5 ? 'Very random: compressed or encrypted data'
    : bits > 6 ? 'Mixed binary data'
    : bits > 3 ? 'Structured data or normal text'
    : 'Very repetitive data';
  return { lines: [['Entropy', `${bits.toFixed(4)} bits/byte (max 8)`], ['Meaning', meaning], ['Data read', formatFileSize(total)]] };
}

// ---------- Compare two files byte by byte ----------
async function compare(file, { other }, signal) {
  const [a, b] = await Promise.all([fsp.open(file, 'r'), fsp.open(other, 'r')]);
  try {
    const [sizeA, sizeB] = [(await a.stat()).size, (await b.stat()).size];
    const bufferA = Buffer.alloc(1 << 20);
    const bufferB = Buffer.alloc(1 << 20);
    const common = Math.min(sizeA, sizeB);
    let offset = 0;
    let first = -1;
    let different = 0;

    while (offset < common) {
      signal.throwIfAborted();
      const length = Math.min(bufferA.length, common - offset);
      await a.read(bufferA, 0, length, offset);
      await b.read(bufferB, 0, length, offset);
      if (!bufferA.subarray(0, length).equals(bufferB.subarray(0, length))) {
        for (let i = 0; i < length; i++) {
          if (bufferA[i] !== bufferB[i]) {
            if (first < 0) first = offset + i;
            different++;
          }
        }
      }
      offset += length;
    }

    if (first < 0 && sizeA === sizeB) return { lines: [['Result', '✅ Identical (byte for byte)'], ['Size', formatFileSize(sizeA)]] };
    return {
      lines: [
        ['Result', '❌ Different'],
        ['Sizes', `${formatFileSize(sizeA)} vs ${formatFileSize(sizeB)}`],
        ['First change', `byte ${first < 0 ? common : first}`],
        ['Bytes changed', `${different} in the shared part` + (sizeA !== sizeB ? `, plus ${formatFileSize(Math.abs(sizeA - sizeB))} extra` : '')]
      ]
    };
  } finally {
    await a.close();
    await b.close();
  }
}

// ---------- Archives ----------
// ZIP is read directly; other formats use the tar.exe that ships with Windows
const SYSTEM_TAR = process.platform === 'win32'
  ? path.join(process.env.SystemRoot || 'C:\\Windows', 'System32', 'tar.exe') : 'tar';

const runTar = (args, signal) => new Promise((resolve, reject) => {
  execFile(SYSTEM_TAR, args, { windowsHide: true, maxBuffer: 64 * 1024 * 1024, signal },
    (err, stdout, stderr) => err ? reject(new Error(stderr.trim().split('\n')[0] || err.message)) : resolve(stdout));
});

async function isZip(file) {
  const handle = await fsp.open(file, 'r');
  try {
    const head = Buffer.alloc(4);
    await handle.read(head, 0, 4, 0);
    return head.toString('latin1', 0, 2) === 'PK';
  } finally {
    await handle.close();
  }
}

const isPlainGzip = file => /\.gz$/i.test(file) && !/\.tar\.gz$/i.test(file);

async function gunzip(file, onChunk, signal) {
  const source = fs.createReadStream(file, { signal });
  const unzip = zlib.createGunzip();
  source.on('error', err => unzip.destroy(err));
  for await (const chunk of source.pipe(unzip)) onChunk(chunk);
}

const listResult = (names, summary) => ({
  lines: [['Contents', summary]],
  text: names.join('\n') || '(empty archive)'
});

async function archiveList(file, options, signal) {
  if (await isZip(file)) {
    const entries = listZip(file).filter(e => !e.isFolder);
    const total = entries.reduce((sum, e) => sum + e.size, 0);
    return listResult(entries.map(e => `${e.name}  (${formatFileSize(e.size)})${e.encrypted ? ' 🔒' : ''}`),
      `${entries.length} file(s), ${formatFileSize(total)} unpacked`);
  }
  if (isPlainGzip(file)) return listResult([path.basename(file, '.gz')], '1 file');
  const names = (await runTar(['-tf', file], signal)).split(/\r?\n/).filter(n => n && !n.endsWith('/'));
  return listResult(names, `${names.length} file(s)`);
}

async function walk(folder, base = folder, found = []) {
  for (const entry of await fsp.readdir(folder, { withFileTypes: true })) {
    const full = path.join(folder, entry.name);
    // links are skipped: they could point outside the archive
    if (entry.isDirectory()) await walk(full, base, found);
    else if (entry.isFile()) found.push([path.relative(base, full).replace(/\\/g, '/'), full]);
  }
  return found;
}

async function hashStream(stream, signal) {
  const hasher = createHasher('sha256');
  for await (const chunk of stream) {
    signal.throwIfAborted();
    hasher.update(chunk);
  }
  return hasher.digest();
}

async function archiveHash(file, options, signal) {
  const lines = [];

  if (await isZip(file)) {
    for (const entry of listZip(file).filter(e => !e.isFolder)) {
      const hasher = createHasher('sha256');
      try {
        await readZipEntry(file, entry, chunk => hasher.update(chunk), signal);
        lines.push([entry.name, hasher.digest()]);
      } catch (err) {
        signal.throwIfAborted();
        lines.push([entry.name, `ERROR: ${err.message}`]);
      }
    }
  } else if (isPlainGzip(file)) {
    const hasher = createHasher('sha256');
    await gunzip(file, chunk => hasher.update(chunk), signal);
    lines.push([path.basename(file, '.gz'), hasher.digest()]);
  } else {
    const temp = await fsp.mkdtemp(path.join(os.tmpdir(), 'hashvault-'));
    try {
      await runTar(['-xf', file, '-C', temp], signal);
      for (const [name, full] of await walk(temp)) {
        lines.push([name, await hashStream(fs.createReadStream(full), signal)]);
      }
    } finally {
      await fsp.rm(temp, { recursive: true, force: true });
    }
  }

  if (lines.length === 0) return { lines: [['Contents', 'Archive has no files']] };
  return { lines: lines.slice(0, 100), all: lines };
}

async function archiveVerify(file, options, signal) {
  try {
    if (await isZip(file)) {
      const entries = listZip(file).filter(e => !e.isFolder);
      const bad = [];
      for (const entry of entries) {
        try {
          await readZipEntry(file, entry, () => {}, signal);
        } catch (err) {
          signal.throwIfAborted();
          bad.push(`${entry.name}: ${err.message}`);
        }
      }
      return bad.length
        ? { lines: [['Result', `❌ ${bad.length} of ${entries.length} file(s) failed`]], text: bad.join('\n') }
        : { lines: [['Result', `✅ OK: all ${entries.length} file(s) passed the CRC check`]] };
    }
    if (isPlainGzip(file)) await gunzip(file, () => {}, signal);
    // -O unpacks every file to stdout, which makes tar read and check the whole archive
    else await new Promise((resolve, reject) => {
      const child = spawn(SYSTEM_TAR, ['-xOf', file], { windowsHide: true, signal });
      let errors = '';
      child.stdout.resume(); // the unpacked data itself is not needed
      child.stderr.on('data', d => errors = (errors + d).slice(-2000));
      child.on('error', reject);
      child.on('close', code => code === 0 ? resolve() : reject(new Error(errors.trim().split('\n')[0] || 'Unpack failed')));
    });
    return { lines: [['Result', '✅ OK: the whole archive unpacks without errors']] };
  } catch (err) {
    signal.throwIfAborted();
    return { lines: [['Result', `❌ Damaged: ${err.message}`]] };
  }
}

// ---------- Documents and media ----------
async function docText(file, options, signal) {
  const text = (await readPages(file, signal)).join('\n\n').trim();
  return {
    lines: [['Characters', String(text.length)]],
    text: text.slice(0, PREVIEW) || '(no text found: it may be a scanned image)',
    fullText: text
  };
}

async function docPages(file, options, signal) {
  const pages = await readPages(file, signal);
  const lines = pages.map((page, i) => [`Page ${i + 1}`, createHasher('sha256').update(page).digest()]);
  return { lines: lines.slice(0, 100), all: lines };
}

const TOOLS = {
  signature,
  entropy,
  compare,
  'archive-list': archiveList,
  'archive-hash': archiveHash,
  'archive-verify': archiveVerify,
  'doc-text': docText,
  'doc-pages': docPages,
  'doc-meta': async file => ({ lines: await readMetadata(file) }),
  'image-meta': async file => ({ lines: await imageMetadata(file) }),
  'video-meta': async (file, options, signal) => ({ lines: await videoMetadata(file, signal) }),
  'video-frames': async (file, options, signal) => {
    const { frames, combined } = await allFrameHashes(file, signal);
    const summary = [['Frames', String(frames.length)], ['Combined', combined]];
    const all = frames.map((hash, i) => [`Frame ${i + 1}`, hash]);
    return { lines: summary.concat(all.slice(0, 5)), all: summary.concat(all) };
  }
};

async function runTool(tool, file, options, signal) {
  try {
    if (!TOOLS[tool]) throw new Error(`Unknown tool ${tool}`);
    return await TOOLS[tool](file, options || {}, signal);
  } catch (err) {
    return { lines: [], error: signal.aborted ? 'Cancelled' : err.message };
  }
}

module.exports = { runTool };
