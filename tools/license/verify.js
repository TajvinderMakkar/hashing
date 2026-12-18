#!/usr/bin/env node
// Inspects, decrypts (if AES-256-GCM), and verifies a HashVault .lic file.
const crypto = require('node:crypto');
const fs = require('node:fs');
const { LICENSE_SIGN_PREFIX, canonicalJson, openPortableLicense, readPublicKeyFromTs } = require('./lib');

const file = process.argv[2];
if (!file) {
  console.error('Usage: node tools/license/verify.js <path-to-license.lic>');
  process.exit(1);
}

const raw = fs.readFileSync(file, 'utf8').trim();
const parsed = (raw.startsWith('HVLIC1:') || raw.startsWith('HVLIC2:'))
  ? JSON.parse(Buffer.from(raw.slice(7).replace(/\s+/g, ''), 'base64').toString('utf8'))
  : JSON.parse(raw);

const encrypted = Boolean(parsed && parsed.v === 2 && parsed.alg === 'aes-256-gcm+ed25519');
const lic = openPortableLicense(parsed);
if (!lic) {
  console.error('Invalid or unreadable license envelope.');
  process.exit(1);
}

const pub = readPublicKeyFromTs();
const valid = crypto.verify(
  null,
  Buffer.from(LICENSE_SIGN_PREFIX + canonicalJson(lic.payload), 'utf8'),
  pub,
  Buffer.from(lic.sig, 'base64'),
);

console.log('Encrypted:', encrypted ? 'YES (AES-256-GCM)' : 'NO (Plaintext)');
console.log('Signature:', valid ? 'VALID (Ed25519)' : 'INVALID');
console.log('Payload:  ', JSON.stringify(lic.payload, null, 2));
if (!valid) process.exit(1);
