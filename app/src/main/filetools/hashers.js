// createHasher(algorithm) -> { update(data), digest() } for md5, sha1, sha256, sha3.
// Electron's crypto (BoringSSL) has no SHA3, so SHA3-256 is implemented here.
const crypto = require('crypto');
const { Blake3, Crc32, XXH32 } = require('./extra_hashers');

const RATE = 136; // SHA3-256 block size in bytes
// Round constants as [low, high] 32-bit halves
const RC = new Int32Array([
  '0000000000000001', '0000000000008082', '800000000000808a', '8000000080008000', '000000000000808b', '0000000080000001',
  '8000000080008081', '8000000000008009', '000000000000008a', '0000000000000088', '0000000080008009', '000000008000000a',
  '000000008000808b', '800000000000008b', '8000000000008089', '8000000000008003', '8000000000008002', '8000000000000080',
  '000000000000800a', '800000008000000a', '8000000080008081', '8000000000008080', '0000000080000001', '8000000080008008'
].flatMap(hex => [parseInt(hex.slice(8), 16), parseInt(hex.slice(0, 8), 16)]));

class Sha3 {
  constructor() {
    this.state = new Int32Array(50); // 25 lanes, low and high half each
    this.block = Buffer.alloc(RATE);
    this.filled = 0;
  }

  update(data) {
    const bytes = typeof data === 'string' ? Buffer.from(data) : data;
    let offset = 0;
    while (offset < bytes.length) {
      if (this.filled === 0 && bytes.length - offset >= RATE) {
        this.absorb(bytes, offset);
        offset += RATE;
        continue;
      }
      const take = Math.min(RATE - this.filled, bytes.length - offset);
      this.block.set(bytes.subarray(offset, offset + take), this.filled);
      this.filled += take;
      offset += take;
      if (this.filled === RATE) {
        this.absorb(this.block, 0);
        this.filled = 0;
      }
    }
    return this;
  }

  digest() {
    this.block.fill(0, this.filled);
    this.block[this.filled] = 0x06;
    this.block[RATE - 1] |= 0x80;
    this.absorb(this.block, 0);
    const out = Buffer.alloc(32);
    for (let i = 0; i < 8; i++) out.writeInt32LE(this.state[i], i * 4);
    return out.toString('hex');
  }

  // 24 Keccak rounds with every lane in a local variable (generated, unrolled for speed)
  absorb(p, o) {
    const s = this.state;
    for (let i = 0; i < RATE / 4; i++, o += 4) {
      s[i] ^= p[o] | (p[o + 1] << 8) | (p[o + 2] << 16) | (p[o + 3] << 24);
    }
    let a0 = s[0], a1 = s[1], a2 = s[2], a3 = s[3], a4 = s[4];
    let a5 = s[5], a6 = s[6], a7 = s[7], a8 = s[8], a9 = s[9];
    let a10 = s[10], a11 = s[11], a12 = s[12], a13 = s[13], a14 = s[14];
    let a15 = s[15], a16 = s[16], a17 = s[17], a18 = s[18], a19 = s[19];
    let a20 = s[20], a21 = s[21], a22 = s[22], a23 = s[23], a24 = s[24];
    let a25 = s[25], a26 = s[26], a27 = s[27], a28 = s[28], a29 = s[29];
    let a30 = s[30], a31 = s[31], a32 = s[32], a33 = s[33], a34 = s[34];
    let a35 = s[35], a36 = s[36], a37 = s[37], a38 = s[38], a39 = s[39];
    let a40 = s[40], a41 = s[41], a42 = s[42], a43 = s[43], a44 = s[44];
    let a45 = s[45], a46 = s[46], a47 = s[47], a48 = s[48], a49 = s[49];

    for (let round = 0; round < 48; round += 2) {
      // theta
      const c0 = a0 ^ a10 ^ a20 ^ a30 ^ a40;
      const c1 = a1 ^ a11 ^ a21 ^ a31 ^ a41;
      const c2 = a2 ^ a12 ^ a22 ^ a32 ^ a42;
      const c3 = a3 ^ a13 ^ a23 ^ a33 ^ a43;
      const c4 = a4 ^ a14 ^ a24 ^ a34 ^ a44;
      const c5 = a5 ^ a15 ^ a25 ^ a35 ^ a45;
      const c6 = a6 ^ a16 ^ a26 ^ a36 ^ a46;
      const c7 = a7 ^ a17 ^ a27 ^ a37 ^ a47;
      const c8 = a8 ^ a18 ^ a28 ^ a38 ^ a48;
      const c9 = a9 ^ a19 ^ a29 ^ a39 ^ a49;
      const dl0 = c8 ^ ((c2 << 1) | (c3 >>> 31));
      const dh0 = c9 ^ ((c3 << 1) | (c2 >>> 31));
      const dl1 = c0 ^ ((c4 << 1) | (c5 >>> 31));
      const dh1 = c1 ^ ((c5 << 1) | (c4 >>> 31));
      const dl2 = c2 ^ ((c6 << 1) | (c7 >>> 31));
      const dh2 = c3 ^ ((c7 << 1) | (c6 >>> 31));
      const dl3 = c4 ^ ((c8 << 1) | (c9 >>> 31));
      const dh3 = c5 ^ ((c9 << 1) | (c8 >>> 31));
      const dl4 = c6 ^ ((c0 << 1) | (c1 >>> 31));
      const dh4 = c7 ^ ((c1 << 1) | (c0 >>> 31));
      // rho and pi
      const t0l = a0 ^ dl0, t0h = a1 ^ dh0;
      const b0 = t0l, b1 = t0h;
      const t1l = a2 ^ dl1, t1h = a3 ^ dh1;
      const b20 = (t1l << 1) | (t1h >>> 31), b21 = (t1h << 1) | (t1l >>> 31);
      const t2l = a4 ^ dl2, t2h = a5 ^ dh2;
      const b40 = (t2h << 30) | (t2l >>> 2), b41 = (t2l << 30) | (t2h >>> 2);
      const t3l = a6 ^ dl3, t3h = a7 ^ dh3;
      const b10 = (t3l << 28) | (t3h >>> 4), b11 = (t3h << 28) | (t3l >>> 4);
      const t4l = a8 ^ dl4, t4h = a9 ^ dh4;
      const b30 = (t4l << 27) | (t4h >>> 5), b31 = (t4h << 27) | (t4l >>> 5);
      const t5l = a10 ^ dl0, t5h = a11 ^ dh0;
      const b32 = (t5h << 4) | (t5l >>> 28), b33 = (t5l << 4) | (t5h >>> 28);
      const t6l = a12 ^ dl1, t6h = a13 ^ dh1;
      const b2 = (t6h << 12) | (t6l >>> 20), b3 = (t6l << 12) | (t6h >>> 20);
      const t7l = a14 ^ dl2, t7h = a15 ^ dh2;
      const b22 = (t7l << 6) | (t7h >>> 26), b23 = (t7h << 6) | (t7l >>> 26);
      const t8l = a16 ^ dl3, t8h = a17 ^ dh3;
      const b42 = (t8h << 23) | (t8l >>> 9), b43 = (t8l << 23) | (t8h >>> 9);
      const t9l = a18 ^ dl4, t9h = a19 ^ dh4;
      const b12 = (t9l << 20) | (t9h >>> 12), b13 = (t9h << 20) | (t9l >>> 12);
      const t10l = a20 ^ dl0, t10h = a21 ^ dh0;
      const b14 = (t10l << 3) | (t10h >>> 29), b15 = (t10h << 3) | (t10l >>> 29);
      const t11l = a22 ^ dl1, t11h = a23 ^ dh1;
      const b34 = (t11l << 10) | (t11h >>> 22), b35 = (t11h << 10) | (t11l >>> 22);
      const t12l = a24 ^ dl2, t12h = a25 ^ dh2;
      const b4 = (t12h << 11) | (t12l >>> 21), b5 = (t12l << 11) | (t12h >>> 21);
      const t13l = a26 ^ dl3, t13h = a27 ^ dh3;
      const b24 = (t13l << 25) | (t13h >>> 7), b25 = (t13h << 25) | (t13l >>> 7);
      const t14l = a28 ^ dl4, t14h = a29 ^ dh4;
      const b44 = (t14h << 7) | (t14l >>> 25), b45 = (t14l << 7) | (t14h >>> 25);
      const t15l = a30 ^ dl0, t15h = a31 ^ dh0;
      const b46 = (t15h << 9) | (t15l >>> 23), b47 = (t15l << 9) | (t15h >>> 23);
      const t16l = a32 ^ dl1, t16h = a33 ^ dh1;
      const b16 = (t16h << 13) | (t16l >>> 19), b17 = (t16l << 13) | (t16h >>> 19);
      const t17l = a34 ^ dl2, t17h = a35 ^ dh2;
      const b36 = (t17l << 15) | (t17h >>> 17), b37 = (t17h << 15) | (t17l >>> 17);
      const t18l = a36 ^ dl3, t18h = a37 ^ dh3;
      const b6 = (t18l << 21) | (t18h >>> 11), b7 = (t18h << 21) | (t18l >>> 11);
      const t19l = a38 ^ dl4, t19h = a39 ^ dh4;
      const b26 = (t19l << 8) | (t19h >>> 24), b27 = (t19h << 8) | (t19l >>> 24);
      const t20l = a40 ^ dl0, t20h = a41 ^ dh0;
      const b28 = (t20l << 18) | (t20h >>> 14), b29 = (t20h << 18) | (t20l >>> 14);
      const t21l = a42 ^ dl1, t21h = a43 ^ dh1;
      const b48 = (t21l << 2) | (t21h >>> 30), b49 = (t21h << 2) | (t21l >>> 30);
      const t22l = a44 ^ dl2, t22h = a45 ^ dh2;
      const b18 = (t22h << 29) | (t22l >>> 3), b19 = (t22l << 29) | (t22h >>> 3);
      const t23l = a46 ^ dl3, t23h = a47 ^ dh3;
      const b38 = (t23h << 24) | (t23l >>> 8), b39 = (t23l << 24) | (t23h >>> 8);
      const t24l = a48 ^ dl4, t24h = a49 ^ dh4;
      const b8 = (t24l << 14) | (t24h >>> 18), b9 = (t24h << 14) | (t24l >>> 18);
      // chi
      a0 = b0 ^ (~b2 & b4);
      a1 = b1 ^ (~b3 & b5);
      a2 = b2 ^ (~b4 & b6);
      a3 = b3 ^ (~b5 & b7);
      a4 = b4 ^ (~b6 & b8);
      a5 = b5 ^ (~b7 & b9);
      a6 = b6 ^ (~b8 & b0);
      a7 = b7 ^ (~b9 & b1);
      a8 = b8 ^ (~b0 & b2);
      a9 = b9 ^ (~b1 & b3);
      a10 = b10 ^ (~b12 & b14);
      a11 = b11 ^ (~b13 & b15);
      a12 = b12 ^ (~b14 & b16);
      a13 = b13 ^ (~b15 & b17);
      a14 = b14 ^ (~b16 & b18);
      a15 = b15 ^ (~b17 & b19);
      a16 = b16 ^ (~b18 & b10);
      a17 = b17 ^ (~b19 & b11);
      a18 = b18 ^ (~b10 & b12);
      a19 = b19 ^ (~b11 & b13);
      a20 = b20 ^ (~b22 & b24);
      a21 = b21 ^ (~b23 & b25);
      a22 = b22 ^ (~b24 & b26);
      a23 = b23 ^ (~b25 & b27);
      a24 = b24 ^ (~b26 & b28);
      a25 = b25 ^ (~b27 & b29);
      a26 = b26 ^ (~b28 & b20);
      a27 = b27 ^ (~b29 & b21);
      a28 = b28 ^ (~b20 & b22);
      a29 = b29 ^ (~b21 & b23);
      a30 = b30 ^ (~b32 & b34);
      a31 = b31 ^ (~b33 & b35);
      a32 = b32 ^ (~b34 & b36);
      a33 = b33 ^ (~b35 & b37);
      a34 = b34 ^ (~b36 & b38);
      a35 = b35 ^ (~b37 & b39);
      a36 = b36 ^ (~b38 & b30);
      a37 = b37 ^ (~b39 & b31);
      a38 = b38 ^ (~b30 & b32);
      a39 = b39 ^ (~b31 & b33);
      a40 = b40 ^ (~b42 & b44);
      a41 = b41 ^ (~b43 & b45);
      a42 = b42 ^ (~b44 & b46);
      a43 = b43 ^ (~b45 & b47);
      a44 = b44 ^ (~b46 & b48);
      a45 = b45 ^ (~b47 & b49);
      a46 = b46 ^ (~b48 & b40);
      a47 = b47 ^ (~b49 & b41);
      a48 = b48 ^ (~b40 & b42);
      a49 = b49 ^ (~b41 & b43);
      // iota
      a0 ^= RC[round];
      a1 ^= RC[round + 1];
    }

    s[0] = a0; s[1] = a1; s[2] = a2; s[3] = a3; s[4] = a4;
    s[5] = a5; s[6] = a6; s[7] = a7; s[8] = a8; s[9] = a9;
    s[10] = a10; s[11] = a11; s[12] = a12; s[13] = a13; s[14] = a14;
    s[15] = a15; s[16] = a16; s[17] = a17; s[18] = a18; s[19] = a19;
    s[20] = a20; s[21] = a21; s[22] = a22; s[23] = a23; s[24] = a24;
    s[25] = a25; s[26] = a26; s[27] = a27; s[28] = a28; s[29] = a29;
    s[30] = a30; s[31] = a31; s[32] = a32; s[33] = a33; s[34] = a34;
    s[35] = a35; s[36] = a36; s[37] = a37; s[38] = a38; s[39] = a39;
    s[40] = a40; s[41] = a41; s[42] = a42; s[43] = a43; s[44] = a44;
    s[45] = a45; s[46] = a46; s[47] = a47; s[48] = a48; s[49] = a49;
  }
}

// Names the rest of the app uses for every supported algorithm
const OPENSSL = { md5: 'md5', sha1: 'sha1', sha256: 'sha256', sha384: 'sha384', sha512: 'sha512' };
const BUILT_IN = { sha3: Sha3, blake3: Blake3, crc32: Crc32, xxh32: XXH32 };
const ALGORITHMS = [...Object.keys(OPENSSL), ...Object.keys(BUILT_IN)];

function createHasher(algorithm) {
  if (BUILT_IN[algorithm]) return new BUILT_IN[algorithm]();
  if (!OPENSSL[algorithm]) throw new Error(`Unknown algorithm: ${algorithm}`);
  const hash = crypto.createHash(OPENSSL[algorithm]);
  return {
    update(data) { hash.update(data); return this; },
    digest: () => hash.digest('hex')
  };
}

// HMAC (keyed hash). SHA3 is built by hand, with its 136 byte block size.
function createHmacHasher(algorithm, key) {
  if (algorithm !== 'sha3') {
    if (!OPENSSL[algorithm]) throw new Error(`HMAC is not available for ${algorithm}`);
    const hmac = crypto.createHmac(OPENSSL[algorithm], key);
    return {
      update(data) { hmac.update(data); return this; },
      digest: () => hmac.digest('hex')
    };
  }
  let secret = Buffer.from(key);
  if (secret.length > RATE) secret = Buffer.from(new Sha3().update(secret).digest(), 'hex');
  const pad = value => Uint8Array.from({ length: RATE }, (_, i) => (secret[i] || 0) ^ value);
  const inner = new Sha3().update(pad(0x36));
  return {
    update(data) { inner.update(data); return this; },
    digest: () => new Sha3().update(pad(0x5c)).update(Buffer.from(inner.digest(), 'hex')).digest()
  };
}

module.exports = { createHasher, createHmacHasher, ALGORITHMS };
