#!/usr/bin/env node
// Rich dashboard table of all HashVault license keys on the VPS.
const { loadDb } = require('./store');

function fmtDate(iso) {
  if (!iso) return '-';
  const d = new Date(iso);
  if (Number.isNaN(d.getTime())) return String(iso);
  return d.toISOString().replace('T', ' ').slice(0, 16) + ' UTC';
}

function effectiveStatus(r, nowMs) {
  if (r.status === 'revoked') return 'REVOKED';
  if (r.expiresAt && nowMs > Date.parse(r.expiresAt)) return 'EXPIRED';
  if (r.status === 'active' || r.bound) return 'ACTIVE';
  return 'UNUSED';
}

function periodText(r) {
  if (r.perpetual) return 'Perpetual';
  if (r.validityDays) return `${r.validityDays} days`;
  return 'Custom date';
}

function validUntilText(r, nowMs) {
  if (r.perpetual) return 'No expiry';
  if (r.expiresAt) {
    const msLeft = Date.parse(r.expiresAt) - nowMs;
    const daysLeft = Math.ceil(msLeft / 86_400_000);
    const dateStr = fmtDate(r.expiresAt).slice(0, 10);
    return daysLeft > 0 ? `${dateStr} (${daysLeft}d left)` : `${dateStr} (expired)`;
  }
  return `Starts on activation (${r.validityDays}d)`;
}

function printTable(headers, rows) {
  const widths = headers.map((h, i) => Math.max(h.length, ...rows.map((r) => String(r[i] ?? '').length)));
  const line = (cols) => cols.map((c, i) => String(c ?? '').padEnd(widths[i])).join(' | ');
  const sep = widths.map((w) => '-'.repeat(w)).join('-+-');
  console.log(line(headers));
  console.log(sep);
  for (const r of rows) console.log(line(r));
}

const db = loadDb();
const all = Object.values(db.keys);
const nowMs = Date.now();

const counts = { total: all.length, active: 0, unused: 0, expired: 0, revoked: 0 };
for (const r of all) {
  const st = effectiveStatus(r, nowMs);
  if (st === 'ACTIVE') counts.active++;
  else if (st === 'UNUSED') counts.unused++;
  else if (st === 'EXPIRED') counts.expired++;
  else if (st === 'REVOKED') counts.revoked++;
}

console.log(`Summary: Total=${counts.total} | Active=${counts.active} | Unused=${counts.unused} | Expired=${counts.expired} | Revoked=${counts.revoked}\n`);

if (!all.length) {
  console.log('No license keys created yet. Run: node ~/hashvault-license-server/create-key.js');
  process.exit(0);
}

const sorted = [...all].sort((a, b) => Date.parse(b.createdAt || 0) - Date.parse(a.createdAt || 0));
const rows = sorted.map((r) => [
  r.key,
  r.licenseId,
  r.customer,
  r.plan,
  effectiveStatus(r, nowMs),
  fmtDate(r.createdAt),
  periodText(r),
  validUntilText(r, nowMs),
  r.bound ? (r.bound.displayId || r.bound.hwid.slice(0, 14)) : 'Not bound yet',
]);

printTable(
  ['License Key', 'License ID', 'Customer', 'Plan', 'Status', 'Created On', 'Duration', 'Valid Until', 'Bound PC'],
  rows,
);
