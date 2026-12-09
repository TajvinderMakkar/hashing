// Formatting rules from the design system: hashes lowercase hex in 8-character blocks,
// sizes in binary units, timestamps in UTC with local time alongside.

export function group8(hex: string): string {
  return hex.replace(/(.{8})(?=.)/g, '$1 ');
}

export function shortHash(hex: string, blocks = 2): string {
  const g = group8(hex).split(' ');
  return g.length > blocks ? g.slice(0, blocks).join(' ') + ' …' : g.join(' ');
}

export function formatBytes(n: number | null | undefined, locale = 'en-US'): string {
  if (n == null || !Number.isFinite(n)) return '—';
  const units = ['B', 'KB', 'MB', 'GB', 'TB', 'PB'];
  let v = n;
  let i = 0;
  while (v >= 1024 && i < units.length - 1) {
    v /= 1024;
    i++;
  }
  const digits = i === 0 ? 0 : v >= 100 ? 1 : 2;
  return `${v.toLocaleString(locale, { maximumFractionDigits: digits, minimumFractionDigits: i === 0 ? 0 : Math.min(1, digits) })} ${units[i]}`;
}

export function formatRate(bytesPerSec: number | null | undefined): string {
  if (!bytesPerSec || bytesPerSec <= 0) return '—';
  return `${formatBytes(bytesPerSec)}/s`;
}

export function formatDuration(seconds: number | null | undefined): string {
  if (seconds == null || !Number.isFinite(seconds) || seconds < 0) return '—';
  const s = Math.round(seconds);
  if (s < 60) return `${s}s`;
  const m = Math.floor(s / 60);
  if (m < 60) return `${m}m ${String(s % 60).padStart(2, '0')}s`;
  const h = Math.floor(m / 60);
  return `${h}h ${String(m % 60).padStart(2, '0')}m`;
}

const pad = (n: number) => String(n).padStart(2, '0');

export function utcString(ms: number | null | undefined, withSeconds = true): string {
  if (!ms) return '—';
  const d = new Date(ms);
  const t = withSeconds ? `${pad(d.getUTCHours())}:${pad(d.getUTCMinutes())}:${pad(d.getUTCSeconds())}` : `${pad(d.getUTCHours())}:${pad(d.getUTCMinutes())}`;
  return `${d.getUTCFullYear()}-${pad(d.getUTCMonth() + 1)}-${pad(d.getUTCDate())} ${t} UTC`;
}

export function utcTime(ms: number | null | undefined): string {
  if (!ms) return '—';
  const d = new Date(ms);
  return `${pad(d.getUTCHours())}:${pad(d.getUTCMinutes())} UTC`;
}

// Local time with the OS time-zone abbreviation, e.g. "00:38:14 IST".
export function localTime(ms: number | null | undefined): string {
  if (!ms) return '—';
  const d = new Date(ms);
  const tz = new Intl.DateTimeFormat('en-US', { timeZoneName: 'short' }).formatToParts(d).find((p) => p.type === 'timeZoneName')?.value ?? '';
  return `${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())} ${tz}`.trim();
}

export function utcAndLocal(ms: number | null | undefined): string {
  if (!ms) return '—';
  return `${utcString(ms)} (${localTime(ms)})`;
}

export function localMidnightUtcMs(): number {
  const d = new Date();
  d.setHours(0, 0, 0, 0);
  return d.getTime();
}

export function baseName(p: string): string {
  const parts = p.split(/[\\/]/);
  return parts[parts.length - 1] || p;
}

export function normalizeHexInput(s: string): string {
  return s.replace(/[\s:-]/g, '').toLowerCase();
}

export function formatNumber(n: number | null | undefined, locale = 'en-US'): string {
  if (n == null) return '—';
  return n.toLocaleString(locale);
}
