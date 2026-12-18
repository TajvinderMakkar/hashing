#!/usr/bin/env node
// Adds or removes a license ID in app/data/revocations.json and re-signs it.
const fs = require('node:fs');
const { REVOCATIONS_PATH, parseArgs, readPrivateKey, signRevocations } = require('./lib');

const { flags, pos } = parseArgs(process.argv.slice(2));
const licenseId = pos[0];
if (!licenseId) {
  console.error('Usage: node tools/license/revoke.js <licenseId> [--unrevoke]');
  process.exit(1);
}

const priv = readPrivateKey(flags.key);
let doc = { epoch: 1, ids: [] };
if (fs.existsSync(REVOCATIONS_PATH)) {
  doc = JSON.parse(fs.readFileSync(REVOCATIONS_PATH, 'utf8'));
}
const set = new Set(Array.isArray(doc.ids) ? doc.ids : []);
if (flags.unrevoke) set.delete(licenseId);
else set.add(licenseId);

const next = {
  epoch: (Number(doc.epoch) || 0) + 1,
  ids: [...set].sort(),
  updatedAt: new Date().toISOString(),
};
next.sig = signRevocations(next, priv);
fs.writeFileSync(REVOCATIONS_PATH, JSON.stringify(next, null, 2) + '\n', 'utf8');

console.log(`${flags.unrevoke ? 'Unrevoked' : 'Revoked'} ${licenseId}. Epoch=${next.epoch}, total revoked=${next.ids.length}.`);
console.log('Rebuild and ship the updated app so the signed revocation list takes effect.');
