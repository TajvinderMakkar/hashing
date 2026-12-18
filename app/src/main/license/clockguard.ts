// Anti-clock-rollback guard for time-limited licenses.
// Stores the high-water timestamp in multiple locations (and HKCU in normal runs).
// When HV_DATA_DIR is set (automated tests), state stays strictly inside dataDir.
import { execFileSync } from 'node:child_process';
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { homedir, tmpdir } from 'node:os';
import { dirname, join } from 'node:path';

const TOLERANCE_MS = 15 * 60 * 1000; // 15 min tolerance (UTC ms, unaffected by timezone/DST)

export interface ClockCheckResult {
  ok: boolean;
  reason?: string;
}

function clockFiles(dataDir: string): string[] {
  if (process.env.HV_DATA_DIR) {
    return [join(dataDir, '.hv_clock')];
  }
  return [
    join(dataDir, '.hv_clock'),
    join(homedir(), '.hashvault', '.clock'),
    join(tmpdir(), '.hv_ts_guard'),
  ];
}

function readRegistryLastSeen(): number {
  if (process.platform !== 'win32' || process.env.HV_DATA_DIR) return 0;
  try {
    const out = execFileSync(
      'reg.exe',
      ['query', 'HKCU\\Software\\HashVault\\Parameters', '/v', 'LastSeen'],
      { windowsHide: true, timeout: 2500, encoding: 'utf8', stdio: ['ignore', 'pipe', 'ignore'] },
    );
    const m = /LastSeen\s+REG_SZ\s+(\d+)/i.exec(out);
    return m ? Number(m[1]) || 0 : 0;
  } catch {
    return 0;
  }
}

function writeRegistryLastSeen(nowMs: number): void {
  if (process.platform !== 'win32' || process.env.HV_DATA_DIR) return;
  try {
    execFileSync(
      'reg.exe',
      ['add', 'HKCU\\Software\\HashVault\\Parameters', '/v', 'LastSeen', '/t', 'REG_SZ', '/d', String(nowMs), '/f'],
      { windowsHide: true, timeout: 2500, stdio: 'ignore' },
    );
  } catch {
    /* non-fatal */
  }
}

export function checkClock(dataDir: string, issuedAtIso?: string, nowMs = Date.now()): ClockCheckResult {
  const files = clockFiles(dataDir);
  let maxSeen = 0;
  for (const f of files) {
    try {
      const n = Number(readFileSync(f, 'utf8').trim());
      if (Number.isFinite(n) && n > maxSeen) maxSeen = n;
    } catch {
      /* missing on first run */
    }
  }
  const regSeen = readRegistryLastSeen();
  if (Number.isFinite(regSeen) && regSeen > maxSeen) maxSeen = regSeen;

  if (nowMs + TOLERANCE_MS < maxSeen) {
    return { ok: false, reason: 'System clock appears to have been set backwards.' };
  }

  if (issuedAtIso) {
    const issuedMs = Date.parse(issuedAtIso);
    if (Number.isFinite(issuedMs) && nowMs + TOLERANCE_MS < issuedMs) {
      return { ok: false, reason: 'System clock is behind the license issue date.' };
    }
  }

  if (nowMs > maxSeen) {
    for (const f of files) {
      try {
        mkdirSync(dirname(f), { recursive: true });
        writeFileSync(f, String(nowMs), 'utf8');
      } catch {
        /* ignore unwritable fallback */
      }
    }
    writeRegistryLastSeen(nowMs);
  }

  return { ok: true };
}
