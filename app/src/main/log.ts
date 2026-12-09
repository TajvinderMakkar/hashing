// Main-process log: JSON lines in %LOCALAPPDATA%\HashVault\logs\app.log (rotated at 5 MB, 3 files kept).
import { appendFileSync, existsSync, mkdirSync, renameSync, statSync } from 'node:fs';
import { join } from 'node:path';

let file = '';
const MAX = 5 * 1024 * 1024;

export function initLog(dir: string): void {
  mkdirSync(dir, { recursive: true });
  file = join(dir, 'app.log');
}

export function logFile(): string {
  return file;
}

function rotate(): void {
  try {
    if (!existsSync(file) || statSync(file).size < MAX) return;
    for (let i = 2; i >= 1; i--) if (existsSync(`${file}.${i}`)) renameSync(`${file}.${i}`, `${file}.${i + 1}`);
    renameSync(file, `${file}.1`);
  } catch {
    /* logging must never throw */
  }
}

export function log(level: 'debug' | 'info' | 'warn' | 'error', event: string, fields: Record<string, unknown> = {}): void {
  const line = JSON.stringify({ ts: new Date().toISOString(), level, event, ...fields });
  if (!file) {
    console.log(line);
    return;
  }
  try {
    rotate();
    appendFileSync(file, line + '\n', 'utf8');
  } catch {
    /* ignore */
  }
}
