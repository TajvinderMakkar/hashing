#!/usr/bin/env node
// Issues a hardware-bound, time-limited (or perpetual) Ed25519-signed HashVault .lic file.
const fs = require('node:fs');
const path = require('node:path');
const {
  REVOCATIONS_PATH, parseArgs, parseRequestInput, readPrivateKey, sealPortableLicense, signPayload,
} = require('./lib');

const PLAN_FEATURES = {
  trial: ['hash', 'verify', 'tools'],
  standard: ['hash', 'verify', 'compare', 'tools', 'export'],
  pro: ['hash', 'verify', 'compare', 'tools', 'export', 'pdf', 'image', 'video', 'merkle'],
  enterprise: ['hash', 'verify', 'compare', 'tools', 'export', 'pdf', 'image', 'video', 'merkle', 'enterprise'],
};

function usage() {
  console.log(`Usage:
  node tools/license/issue.js --req <file_or_HVREQ1_blob> --id <license_id> --customer <name> [options]

Options:
  --start <ISO>      Start date (e.g. 2026-12-20; defaults to now)
  --days <N>         Validity period in days from start date (default: 365)
  --expires <ISO>    Explicit expiry date/time (e.g. 2027-12-31 or 2027-12-31T23:59:59Z)
  --perpetual        No expiry date (lifetime on the licensed PC)
  --email <email>    Optional buyer email
  --org <name>       Optional buyer organization
  --plan <name>      Plan: trial | standard | pro | enterprise (default: pro)
  --plain            Write unencrypted JSON (default: AES-256-GCM encrypted)
  --features <list>  Override comma-separated feature list (defaults to plan tier)
  --max-major <N>    Highest major version covered (default: 1, or 2 for enterprise)
  --out <path>       Output .lic file path (default: ./license-<id>.lic)
  --key <path>       Custom vendor-private.pem path
  --token            Also print compact HVLIC1:... token for copy/paste`);
}

const { flags, pos } = parseArgs(process.argv.slice(2));
if (flags.help || flags.h) {
  usage();
  process.exit(0);
}

const reqInput = flags.req || pos[0];
const licenseId = flags.id || pos[1];
const customer = flags.customer || pos[2] || 'Licensed Customer';

if (!reqInput || !licenseId) {
  usage();
  process.exit(1);
}

const req = parseRequestInput(reqInput);
const priv = readPrivateKey(flags.key);
const nowMs = Date.now();
const issuedAt = new Date(nowMs).toISOString();
let startMs = nowMs;
let notBefore = issuedAt;
if (flags.start) {
  const s = String(flags.start).trim();
  startMs = /^\d{4}-\d{2}-\d{2}$/.test(s) ? Date.parse(`${s}T00:00:00.000Z`) : Date.parse(s);
  if (!Number.isFinite(startMs)) throw new Error(`Invalid --start date: ${s}`);
  notBefore = new Date(startMs).toISOString();
}

let expiresAt = null;
let validityDays = null;
if (flags.perpetual) {
  expiresAt = null;
  validityDays = null;
} else if (flags.expires) {
  const rawExp = String(flags.expires);
  const parsed = /^\d{4}-\d{2}-\d{2}$/.test(rawExp)
    ? Date.parse(`${rawExp}T23:59:59.999Z`)
    : Date.parse(rawExp);
  if (!Number.isFinite(parsed) || parsed <= startMs) {
    throw new Error(`Invalid or past --expires value: ${rawExp}`);
  }
  expiresAt = new Date(parsed).toISOString();
  validityDays = Math.max(1, Math.ceil((parsed - startMs) / 86_400_000));
} else {
  const days = Number(flags.days ?? 365);
  if (!Number.isFinite(days) || days <= 0) {
    throw new Error(`Invalid --days value: ${flags.days}`);
  }
  validityDays = days;
  expiresAt = new Date(startMs + days * 86_400_000).toISOString();
}

let epoch = 1;
try {
  const rev = JSON.parse(fs.readFileSync(REVOCATIONS_PATH, 'utf8'));
  if (typeof rev.epoch === 'number') epoch = rev.epoch;
} catch {
  /* default epoch 1 */
}

const plan = String(flags.plan || 'pro').trim().toLowerCase();
if (!flags.features && !PLAN_FEATURES[plan]) {
  throw new Error(`Unknown --plan "${flags.plan}". Choose one of: ${Object.keys(PLAN_FEATURES).join(', ')}`);
}
const features = flags.features
  ? String(flags.features).split(',').map((s) => s.trim()).filter(Boolean)
  : [...PLAN_FEATURES[plan]];

const payload = {
  v: 1,
  product: 'HashVault',
  licenseId: String(licenseId).trim(),
  customer: String(customer).trim(),
  ...(flags.email ? { email: String(flags.email).trim() } : {}),
  ...(flags.org ? { organization: String(flags.org).trim() } : {}),
  plan,
  issuedAt,
  notBefore,
  expiresAt,
  validityDays,
  maxMajor: Number(flags['max-major'] ?? (plan === 'enterprise' ? 2 : 1)),
  features,
  hwid: req.hwid,
  ssdH: req.ssdH,
  macH: req.macH.slice(0, 3),
  epoch,
};

const sig = signPayload(payload, priv);
const signed = { payload, sig };
const outObj = flags.plain ? signed : sealPortableLicense(signed);
const safeId = payload.licenseId.replace(/[^A-Za-z0-9._-]/g, '_');
const outPath = path.resolve(flags.out ? String(flags.out) : `license-${safeId}.lic`);
fs.mkdirSync(path.dirname(outPath), { recursive: true });
fs.writeFileSync(outPath, JSON.stringify(outObj, null, 2) + '\n', 'utf8');

console.log(`Issued HashVault license: ${outPath}`);
console.log(`  License ID: ${payload.licenseId}`);
console.log(`  Customer:   ${payload.customer} (${payload.plan})`);
console.log(`  Machine ID: ${req.displayId || '(from request)'}`);
console.log(`  Start Date: ${payload.notBefore}`);
console.log(`  Expires at: ${payload.expiresAt ? `${payload.expiresAt} (${payload.validityDays} days)` : 'Perpetual (no expiry)'}`);
console.log(`  Format:     ${flags.plain ? 'Plaintext Ed25519' : 'AES-256-GCM Encrypted + Ed25519'}`);
if (flags.token) {
  const prefix = flags.plain ? 'HVLIC1:' : 'HVLIC2:';
  console.log('\n' + prefix + Buffer.from(JSON.stringify(outObj), 'utf8').toString('base64'));
}
