#!/usr/bin/env node
// Snapshot backup utility for HashVault VPS License Server data (keeps last 14 snapshots).
const fs = require('node:fs');
const path = require('node:path');
const { DATA_DIR, SERVER_DIR } = require('./store');

const BACKUPS_DIR = process.env.HV_VPS_BACKUPS_DIR || path.join(SERVER_DIR, 'backups');
const KEEP_COUNT = Number(process.env.HV_BACKUP_KEEP || 14);
const DATA_FILES = ['keys.json', 'users.json', 'admin.json', 'events.jsonl', 'portal.env', 'tunnel.env', 'tunnel_url.txt'];

function runBackup({ dataDir = DATA_DIR, backupsDir = BACKUPS_DIR, keep = KEEP_COUNT } = {}) {
  const stamp = new Date().toISOString().replace(/[:.]/g, '-');
  const destDir = path.join(backupsDir, stamp);
  fs.mkdirSync(destDir, { recursive: true, mode: 0o700 });

  const copied = [];
  for (const name of DATA_FILES) {
    const src = path.join(dataDir, name);
    if (!fs.existsSync(src)) continue;
    if (name.endsWith('.json')) {
      JSON.parse(fs.readFileSync(src, 'utf8')); // fail fast if corrupt
    }
    const dst = path.join(destDir, name);
    fs.copyFileSync(src, dst);
    try { fs.chmodSync(dst, 0o600); } catch { /* Windows */ }
    copied.push(name);
  }

  // Prune old snapshots beyond `keep`
  if (fs.existsSync(backupsDir)) {
    const entries = fs.readdirSync(backupsDir, { withFileTypes: true })
      .filter((d) => d.isDirectory())
      .map((d) => d.name)
      .sort()
      .reverse();
    for (const old of entries.slice(keep)) {
      fs.rmSync(path.join(backupsDir, old), { recursive: true, force: true });
    }
  }
  return { destDir, copied };
}

if (require.main === module) {
  const res = runBackup();
  console.log(`Backup created: ${res.destDir} (${res.copied.join(', ') || 'empty'})`);
}

module.exports = { runBackup, BACKUPS_DIR };
