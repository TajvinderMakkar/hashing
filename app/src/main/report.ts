// Integrity report (PDF). Built from engine data as static HTML (no scripts), rendered in a
// hidden sandboxed window with JavaScript disabled, then printed to PDF.
import { BrowserWindow, app } from 'electron';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import type { EngineHost } from './engine-host';

interface Job {
  id: number;
  displayId: string;
  kind: string;
  state: string;
  caseId: number | null;
  createdUtc: number;
  startedUtc: number | null;
  finishedUtc: number | null;
  filesTotal: number;
  filesDone: number;
  filesFailed: number;
  bytesDone: number;
  mismatches: number;
  device: string;
  params: Record<string, unknown>;
  summary: Record<string, unknown>;
  error: string;
}
interface Item {
  path: string;
  rel: string;
  size: number | null;
  status: string;
  error: string;
  digests: Record<string, string>;
  acknowledgedBy: string;
  acknowledgedUtc: number | null;
  detail: { known?: unknown } | null;
}

const MAX_ROWS = 5000;

const esc = (s: unknown) =>
  String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]!);
const utc = (ms: number | null | undefined) => (ms ? new Date(ms).toISOString().replace('T', ' ').replace(/\.\d+Z$/, ' UTC') : '—');
const group8 = (h: string) => h.replace(/(.{8})(?=.)/g, '$1 ');
function bytes(n: number | null | undefined): string {
  if (n == null) return '—';
  const u = ['bytes', 'KB', 'MB', 'GB', 'TB'];
  let v = n,
    i = 0;
  while (v >= 1024 && i < u.length - 1) {
    v /= 1024;
    i++;
  }
  return i === 0 ? `${n} bytes` : `${v.toFixed(2)} ${u[i]} (${n.toLocaleString('en-US')} bytes)`;
}
const KIND: Record<string, string> = {
  file_hash: 'File hashing',
  verify_expected: 'Verification against an expected hash',
  verify_manifest: 'Verification against a checksum file',
  compare: 'Comparison',
  library_import: 'Hash library import',
};

export async function buildReportHtml(engine: EngineHost, jobId: number): Promise<string> {
  const job = await engine.call<Job>('job.get', { jobId });
  const info = await engine.call<{ version: string; libraries: { name: string; version: string }[]; device: string; cpu: { brand: string } }>('engine.info');
  const settings = await engine.call<Record<string, unknown>>('settings.get');
  const audit = await engine.call<{ valid: boolean; entries: number; head?: string }>('audit.verify');
  let caseLabel = 'No case';
  if (job.caseId != null) {
    const cases = await engine.call<{ id: number; code: string; title: string }[]>('cases.list', { includeArchived: true });
    const c = cases.find((x) => x.id === job.caseId);
    if (c) caseLabel = `${c.code} — ${c.title}`;
  }
  const items: Item[] = [];
  let total = 0;
  for (let offset = 0; items.length < MAX_ROWS; ) {
    const page = await engine.call<{ items: Item[]; total: number }>('job.results', { jobId, offset, limit: 1000 });
    total = page.total;
    items.push(...page.items);
    offset += page.items.length;
    if (page.items.length === 0 || offset >= total) break;
  }
  const examiner = typeof settings.examinerName === 'string' && settings.examinerName ? settings.examinerName : '';
  const role = typeof settings.examinerRole === 'string' ? settings.examinerRole : '';
  const counts = (job.summary?.counts ?? {}) as Record<string, number>;

  const rows = items
    .map((it) => {
      const d = Object.entries(it.digests ?? {})
        .map(([k, v]) => `<div><b>${esc(k.toUpperCase())}</b> <code>${esc(group8(v))}</code></div>`)
        .join('');
      const ack = it.acknowledgedBy ? `<div class="ack">Acknowledged by ${esc(it.acknowledgedBy)}, ${esc(utc(it.acknowledgedUtc))}</div>` : '';
      const knownList = (Array.isArray(it.detail?.known) ? it.detail.known : []) as { libraryName: string; classification: string }[];
      const known = knownList
        .map((k) => `<div class="${k.classification === 'known_bad' ? 'err' : 'ack'}">${k.classification === 'known_bad' ? 'Known bad' : k.classification === 'known_good' ? 'Known good' : 'Listed'} in “${esc(k.libraryName)}”</div>`)
        .join('');
      return `<tr><td class="p">${esc(it.path)}${it.error ? `<div class="err">${esc(it.error)}</div>` : ''}${known}${ack}</td><td>${esc(bytes(it.size))}</td><td>${d || '—'}</td><td class="s ${esc(it.status)}">${esc(it.status.toUpperCase())}</td></tr>`;
    })
    .join('');

  return `<!DOCTYPE html><html lang="en"><head><meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'">
<title>${esc(job.displayId)} — Integrity Report</title>
<style>
 @page { size: A4; margin: 16mm 14mm; }
 body { font-family: "IBM Plex Sans", "Segoe UI", "Nirmala UI", Arial, sans-serif; color: #1C2430; font-size: 10pt; }
 h1 { font-size: 18pt; margin: 0 0 2mm; color: #1F3A5F; }
 h2 { font-size: 12pt; margin: 6mm 0 2mm; color: #1F3A5F; border-bottom: 1px solid #C5CBD4; padding-bottom: 1mm; }
 .sub { color: #5B6573; margin-bottom: 4mm; }
 table { width: 100%; border-collapse: collapse; }
 th, td { text-align: left; vertical-align: top; padding: 1.5mm 2mm; border-bottom: 1px solid #E3E6EB; }
 th { background: #F0F2F5; font-weight: 600; }
 .kv td:first-child { width: 45mm; color: #5B6573; }
 code { font-family: "JetBrains Mono", Consolas, monospace; font-size: 8.5pt; word-break: break-all; }
 .p { word-break: break-all; max-width: 70mm; }
 .s { font-weight: 700; white-space: nowrap; }
 .ok, .match { color: #2E7D4F; } .mismatch, .error, .missing { color: #B3261E; } .changed, .new, .moved { color: #B7791F; }
 .err { color: #B3261E; font-size: 8.5pt; } .ack { color: #5B6573; font-size: 8.5pt; }
 .note { color: #5B6573; font-size: 8.5pt; margin-top: 3mm; }
 .sig { margin-top: 12mm; display: flex; gap: 20mm; } .sig div { flex: 1; border-top: 1px solid #1C2430; padding-top: 1mm; color: #5B6573; }
</style></head><body>
<h1>HashVault Integrity Report</h1>
<div class="sub">${esc(job.displayId)} · ${esc(KIND[job.kind] ?? job.kind)} · generated ${esc(utc(Date.now()))}</div>
<h2>Job</h2>
<table class="kv">
<tr><td>Job</td><td>${esc(job.displayId)}</td></tr>
<tr><td>Case</td><td>${esc(caseLabel)}</td></tr>
<tr><td>State</td><td>${esc(job.state)}${job.error ? ` — ${esc(job.error)}` : ''}</td></tr>
<tr><td>Created</td><td>${esc(utc(job.createdUtc))}</td></tr>
<tr><td>Started</td><td>${esc(utc(job.startedUtc))}</td></tr>
<tr><td>Finished</td><td>${esc(utc(job.finishedUtc))}</td></tr>
<tr><td>Items</td><td>${job.filesDone} processed of ${job.filesTotal}; ${job.filesFailed} failed; ${job.mismatches} mismatches</td></tr>
<tr><td>Outcome counts</td><td>${esc(Object.entries(counts).map(([k, v]) => `${k}: ${v}`).join(', ') || '—')}</td></tr>
<tr><td>Data processed</td><td>${esc(bytes(job.bytesDone))}</td></tr>
<tr><td>Examiner</td><td>${esc(examiner || '—')}${role ? `, ${esc(role)}` : ''}</td></tr>
</table>
<h2>Environment</h2>
<table class="kv">
<tr><td>HashVault engine</td><td>${esc(info.version)} (app ${esc(app.getVersion())})</td></tr>
<tr><td>Compute device</td><td>${esc(job.device || info.device)}</td></tr>
<tr><td>Processor</td><td>${esc(info.cpu.brand)}</td></tr>
<tr><td>Libraries</td><td>${esc(info.libraries.map((l) => `${l.name} ${l.version}`).join(', '))}</td></tr>
<tr><td>Network use</td><td>None. Files were processed on this computer only.</td></tr>
<tr><td>Audit log</td><td>${audit.valid ? `Chain verified, ${audit.entries} entries, head <code>${esc(group8(audit.head ?? ''))}</code>` : '<b class="mismatch">Chain verification FAILED</b>'}</td></tr>
</table>
<h2>Results</h2>
<table><thead><tr><th>File</th><th>Size</th><th>Digests</th><th>Status</th></tr></thead><tbody>${rows}</tbody></table>
${total > items.length ? `<div class="note">This report lists the first ${items.length.toLocaleString('en-US')} of ${total.toLocaleString('en-US')} results. Export CSV or JSON for the complete list.</div>` : ''}
<div class="note">Digests are lowercase hexadecimal, grouped in blocks of 8 characters for reading. Times are UTC.</div>
<div class="sig"><div>Examiner signature</div><div>Date</div></div>
</body></html>`;
}

export async function renderPdf(html: string): Promise<Buffer> {
  const dir = mkdtempSync(join(app.getPath('temp'), 'hv-report-'));
  const file = join(dir, 'report.html');
  writeFileSync(file, html, 'utf8');
  const win = new BrowserWindow({
    show: false,
    webPreferences: { sandbox: true, contextIsolation: true, nodeIntegration: false, javascript: false, offscreen: false },
  });
  try {
    await win.loadFile(file);
    return await win.webContents.printToPDF({ pageSize: 'A4', printBackground: true, displayHeaderFooter: true,
      headerTemplate: '<span></span>',
      footerTemplate: '<div style="font-size:8px;width:100%;text-align:center;color:#5B6573">Page <span class="pageNumber"></span> of <span class="totalPages"></span></div>',
      margins: { top: 0.4, bottom: 0.6, left: 0.4, right: 0.4 } });
  } finally {
    win.destroy();
    rmSync(dir, { recursive: true, force: true });
  }
}
