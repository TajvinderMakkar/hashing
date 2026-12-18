// Shared helpers for vendor-side HashVault license management scripts.
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..', '..');
const PRIVATE_KEY_PATH = path.join(__dirname, 'vendor-private.pem');
const PUBKEY_TS_PATH = path.join(ROOT, 'app', 'src', 'main', 'license', 'pubkey.ts');
const REVOCATIONS_PATH = path.join(ROOT, 'app', 'data', 'revocations.json');

const LICENSE_SIGN_PREFIX = 'HV-LIC-V1\n';
const REVOCATION_SIGN_PREFIX = 'HV-REV-V1\n';
const PORTABLE_KEY = crypto.createHash('sha256').update('hv-lic-env-v2-5a91f3c8d04e72b6a19c3f8e4d70b219').digest();
const PORTABLE_AAD = Buffer.from('HV-LIC-PORTABLE-V2', 'utf8');

function sealPortableLicense(signedLicense) {
  const iv = crypto.randomBytes(12);
  const cipher = crypto.createCipheriv('aes-256-gcm', PORTABLE_KEY, iv);
  cipher.setAAD(PORTABLE_AAD);
  const ct = Buffer.concat([cipher.update(JSON.stringify(signedLicense), 'utf8'), cipher.final()]);
  return {
    v: 2,
    alg: 'aes-256-gcm+ed25519',
    iv: iv.toString('base64'),
    tag: cipher.getAuthTag().toString('base64'),
    ct: ct.toString('base64'),
  };
}

function openPortableLicense(lic) {
  if (!lic || typeof lic !== 'object') return null;
  if (lic.v === 2 && lic.alg === 'aes-256-gcm+ed25519' && lic.iv && lic.tag && lic.ct) {
    const decipher = crypto.createDecipheriv('aes-256-gcm', PORTABLE_KEY, Buffer.from(lic.iv, 'base64'));
    decipher.setAAD(PORTABLE_AAD);
    decipher.setAuthTag(Buffer.from(lic.tag, 'base64'));
    const pt = Buffer.concat([decipher.update(Buffer.from(lic.ct, 'base64')), decipher.final()]).toString('utf8');
    return JSON.parse(pt);
  }
  return lic.payload && lic.sig ? lic : null;
}

function canonicalJson(value) {
  if (value === null || typeof value !== 'object') return JSON.stringify(value);
  if (Array.isArray(value)) return '[' + value.map(canonicalJson).join(',') + ']';
  const keys = Object.keys(value).filter((k) => value[k] !== undefined).sort();
  return '{' + keys.map((k) => JSON.stringify(k) + ':' + canonicalJson(value[k])).join(',') + '}';
}

function readPrivateKey(customPath) {
  const p = customPath || process.env.HV_VENDOR_PRIVATE_KEY || PRIVATE_KEY_PATH;
  if (!fs.existsSync(p)) {
    throw new Error(`Vendor private key not found at ${p}. Run: node tools/license/keygen.js`);
  }
  return fs.readFileSync(p, 'utf8');
}

function readPublicKeyFromTs() {
  const src = fs.readFileSync(PUBKEY_TS_PATH, 'utf8');
  const m = src.match(/-----BEGIN PUBLIC KEY-----[\s\S]+?-----END PUBLIC KEY-----/);
  if (!m) throw new Error(`Public key not found in ${PUBKEY_TS_PATH}`);
  return m[0];
}

function parseRequestInput(input) {
  let raw = input;
  if (fs.existsSync(input) && fs.statSync(input).isFile()) {
    raw = fs.readFileSync(input, 'utf8');
  }
  const trimmed = String(raw).trim();
  let obj;
  if (trimmed.startsWith('HVREQ1:')) {
    const b64 = trimmed.slice(7).replace(/\s+/g, '');
    obj = JSON.parse(Buffer.from(b64, 'base64').toString('utf8'));
  } else if (trimmed.startsWith('{')) {
    obj = JSON.parse(trimmed);
  } else {
    obj = JSON.parse(Buffer.from(trimmed.replace(/\s+/g, ''), 'base64').toString('utf8'));
  }
  if (!obj || obj.product !== 'HashVault' || !obj.ssdH || !Array.isArray(obj.macH) || !obj.macH.length || !obj.hwid) {
    throw new Error('Invalid HashVault activation request.');
  }
  return obj;
}

function signPayload(payload, privateKeyPem) {
  const body = LICENSE_SIGN_PREFIX + canonicalJson(payload);
  return crypto.sign(null, Buffer.from(body, 'utf8'), privateKeyPem).toString('base64');
}

function signRevocations(doc, privateKeyPem) {
  const body = REVOCATION_SIGN_PREFIX + canonicalJson({
    epoch: doc.epoch,
    ids: doc.ids,
    ...(doc.updatedAt !== undefined ? { updatedAt: doc.updatedAt } : {}),
  });
  return crypto.sign(null, Buffer.from(body, 'utf8'), privateKeyPem).toString('base64');
}

function parseArgs(argv) {
  const flags = {};
  const pos = [];
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a.startsWith('--')) {
      const key = a.slice(2);
      const next = argv[i + 1];
      if (next !== undefined && !next.startsWith('--')) {
        flags[key] = next;
        i++;
      } else {
        flags[key] = true;
      }
    } else {
      pos.push(a);
    }
  }
  return { flags, pos };
}

module.exports = {
  ROOT,
  PRIVATE_KEY_PATH,
  PUBKEY_TS_PATH,
  REVOCATIONS_PATH,
  LICENSE_SIGN_PREFIX,
  REVOCATION_SIGN_PREFIX,
  canonicalJson,
  readPrivateKey,
  readPublicKeyFromTs,
  parseRequestInput,
  signPayload,
  signRevocations,
  sealPortableLicense,
  openPortableLicense,
  parseArgs,
};
