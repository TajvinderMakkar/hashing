#!/usr/bin/env node
// Revokes (or unrevokes) a key or licenseId on the VPS License Server.
const { revokeKeyOrId } = require('./store');

const args = process.argv.slice(2);
const unrevoke = args.includes('--unrevoke');
const target = args.find((a) => !a.startsWith('--'));
if (!target) {
  console.error('Usage: node revoke-key.js <HVK-... or HV-YYYY-NNNN> [--unrevoke]');
  process.exit(1);
}

const rec = revokeKeyOrId(target, { unrevoke });
console.log(`${rec.licenseId} (${rec.key}) is now ${rec.status.toUpperCase()}.`);
