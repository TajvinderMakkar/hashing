// Hashes that Electron's crypto does not have: BLAKE3, CRC32 and xxHash32.
// Each one has update(data) and digest() (hex), like the others in hashers.js.
const zlib = require('zlib');

// ---------------- BLAKE3 (default 32 byte hash) ----------------
const IV = new Uint32Array([0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19]);
const PERMUTE = [2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8];
const CHUNK_START = 1, CHUNK_END = 2, PARENT = 4, ROOT = 8;
const CHUNK_LEN = 1024;

const rotr = (x, n) => (x >>> n) | (x << (32 - n));

// 7 rounds over the state v with message words m; returns the 16 word result
function compress(cv, m, counter, blockLen, flags) {
  const v = new Uint32Array(16);
  v.set(cv, 0);
  v.set(IV.subarray(0, 4), 8);
  v[12] = counter >>> 0;
  v[13] = Math.floor(counter / 4294967296) >>> 0;
  v[14] = blockLen;
  v[15] = flags;
  let w = Uint32Array.from(m);

  const g = (a, b, c, d, x, y) => {
    v[a] = v[a] + v[b] + x;
    v[d] = rotr(v[d] ^ v[a], 16);
    v[c] = v[c] + v[d];
    v[b] = rotr(v[b] ^ v[c], 12);
    v[a] = v[a] + v[b] + y;
    v[d] = rotr(v[d] ^ v[a], 8);
    v[c] = v[c] + v[d];
    v[b] = rotr(v[b] ^ v[c], 7);
  };

  for (let round = 0; round < 7; round++) {
    g(0, 4, 8, 12, w[0], w[1]);
    g(1, 5, 9, 13, w[2], w[3]);
    g(2, 6, 10, 14, w[4], w[5]);
    g(3, 7, 11, 15, w[6], w[7]);
    g(0, 5, 10, 15, w[8], w[9]);
    g(1, 6, 11, 12, w[10], w[11]);
    g(2, 7, 8, 13, w[12], w[13]);
    g(3, 4, 9, 14, w[14], w[15]);
    if (round < 6) {
      const next = new Uint32Array(16);
      for (let i = 0; i < 16; i++) next[i] = w[PERMUTE[i]];
      w = next;
    }
  }
  for (let i = 0; i < 8; i++) {
    v[i] ^= v[i + 8];
    v[i + 8] ^= cv[i];
  }
  return v;
}

const words = (buffer, length) => {
  const out = new Uint32Array(16);
  const padded = Buffer.alloc(64);
  buffer.copy(padded, 0, 0, length);
  for (let i = 0; i < 16; i++) out[i] = padded.readUInt32LE(i * 4);
  return out;
};

class Blake3 {
  constructor() {
    this.stack = [];                 // chaining values of finished subtrees
    this.chunks = 0;                 // chunks finished so far
    this.cv = Uint32Array.from(IV);  // state of the chunk being filled
    this.block = Buffer.alloc(64);
    this.blockLen = 0;
    this.blocksDone = 0;
  }

  startFlag() { return this.blocksDone === 0 ? CHUNK_START : 0; }

  chunkFull() { return this.blocksDone === 15 && this.blockLen === 64; }

  update(data) {
    const bytes = typeof data === 'string' ? Buffer.from(data) : Buffer.from(data.buffer, data.byteOffset, data.length);
    let offset = 0;
    while (offset < bytes.length) {
      // a full chunk is only closed when more input follows, so the last chunk can be the root
      if (this.chunkFull()) {
        const cv = compress(this.cv, words(this.block, 64), this.chunks, 64, this.startFlag() | CHUNK_END).slice(0, 8);
        this.addChunk(cv);
      } else if (this.blockLen === 64) {
        this.cv = compress(this.cv, words(this.block, 64), this.chunks, 64, this.startFlag()).slice(0, 8);
        this.blocksDone++;
        this.blockLen = 0;
      }
      const take = Math.min(64 - this.blockLen, bytes.length - offset);
      bytes.copy(this.block, this.blockLen, offset, offset + take);
      this.blockLen += take;
      offset += take;
    }
    return this;
  }

  addChunk(cv) {
    this.chunks++;
    let total = this.chunks;
    while ((total & 1) === 0) {
      cv = parentCv(this.stack.pop(), cv);
      total >>= 1;
    }
    this.stack.push(cv);
    this.cv = Uint32Array.from(IV);
    this.block.fill(0);
    this.blockLen = 0;
    this.blocksDone = 0;
  }

  digest() {
    // the unfinished chunk's last block, then fold the stack from the top
    let input = { cv: this.cv, block: words(this.block, this.blockLen), counter: this.chunks, len: this.blockLen, flags: this.startFlag() | CHUNK_END };
    for (let i = this.stack.length - 1; i >= 0; i--) {
      const cv = compress(input.cv, input.block, input.counter, input.len, input.flags).slice(0, 8);
      const block = new Uint32Array(16);
      block.set(this.stack[i], 0);
      block.set(cv, 8);
      input = { cv: IV, block, counter: 0, len: 64, flags: PARENT };
    }
    const out = compress(input.cv, input.block, 0, input.len, input.flags | ROOT);
    const bytes = Buffer.alloc(32);
    for (let i = 0; i < 8; i++) bytes.writeUInt32LE(out[i], i * 4);
    return bytes.toString('hex');
  }
}

function parentCv(left, right) {
  const block = new Uint32Array(16);
  block.set(left, 0);
  block.set(right, 8);
  return compress(IV, block, 0, 64, PARENT).slice(0, 8);
}

// ---------------- CRC32 ----------------
class Crc32 {
  constructor() { this.value = 0; }
  update(data) {
    const bytes = typeof data === 'string' ? Buffer.from(data) : data;
    this.value = zlib.crc32(bytes, this.value);
    return this;
  }
  digest() { return (this.value >>> 0).toString(16).padStart(8, '0'); }
}

// ---------------- xxHash32 ----------------
const P1 = 2654435761, P2 = 2246822519, P3 = 3266489917, P4 = 668265263, P5 = 374761393;
const rotl = (x, n) => (x << n) | (x >>> (32 - n));

class XXH32 {
  constructor() {
    this.v = [(P1 + P2) | 0, P2 | 0, 0, (-P1) | 0];
    this.total = 0;
    this.buffer = Buffer.alloc(16);
    this.filled = 0;
  }

  stripe(bytes, offset) {
    const v = this.v;
    for (let i = 0; i < 4; i++) {
      v[i] = Math.imul(rotl((v[i] + Math.imul(bytes.readInt32LE(offset + i * 4), P2)) | 0, 13), P1);
    }
  }

  update(data) {
    const bytes = typeof data === 'string' ? Buffer.from(data) : Buffer.from(data.buffer, data.byteOffset, data.length);
    this.total += bytes.length;
    let offset = 0;
    if (this.filled) {
      const take = Math.min(16 - this.filled, bytes.length);
      bytes.copy(this.buffer, this.filled, 0, take);
      this.filled += take;
      offset = take;
      if (this.filled < 16) return this;
      this.stripe(this.buffer, 0);
      this.filled = 0;
    }
    for (; offset + 16 <= bytes.length; offset += 16) this.stripe(bytes, offset);
    if (offset < bytes.length) {
      bytes.copy(this.buffer, 0, offset);
      this.filled = bytes.length - offset;
    }
    return this;
  }

  digest() {
    const v = this.v;
    let h = this.total >= 16
      ? (rotl(v[0], 1) + rotl(v[1], 7) + rotl(v[2], 12) + rotl(v[3], 18)) | 0
      : P5;
    h = (h + this.total) | 0;
    let i = 0;
    for (; i + 4 <= this.filled; i += 4) {
      h = Math.imul(rotl((h + Math.imul(this.buffer.readInt32LE(i), P3)) | 0, 17), P4);
    }
    for (; i < this.filled; i++) {
      h = Math.imul(rotl((h + Math.imul(this.buffer[i], P5)) | 0, 11), P1);
    }
    h ^= h >>> 15; h = Math.imul(h, P2);
    h ^= h >>> 13; h = Math.imul(h, P3);
    h ^= h >>> 16;
    return (h >>> 0).toString(16).padStart(8, '0');
  }
}

module.exports = { Blake3, Crc32, XXH32 };
