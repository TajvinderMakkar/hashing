// Integrity report (PDF). Built from engine data as static HTML (no scripts), rendered in a
// hidden sandboxed window with JavaScript disabled, then printed to PDF.
import { BrowserWindow, app } from 'electron';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import type { EngineHost } from './engine-host';
import { describeFiles, formatDate } from './filetools/metadata';
import { displayMAC, formatFileSize } from './filetools/system_info';
import type { Stamp } from './job-report';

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
  detail: { known?: unknown; image?: ImageInfo | ImageCmp; fuzzy?: Fuzzy } | null;
}
// detail.image of an analysed image (engine/core/src/image_analysis.cpp), or of a two-image comparison.
interface ImageInfo {
  format?: string;
  width?: number;
  height?: number;
  frames?: number;
  pixelSha256?: string;
  metadataSha256?: string | null;
  perceptual?: { ahash: string; dhash: string; phash: string; whash: string; pdq: string; pdqQuality: number };
  error?: string;
}
interface ImageCmp {
  a: ImageInfo;
  b: ImageInfo;
  pixelEqual: boolean | null;
  metadataEqual: boolean | null;
  distances?: Record<string, number>;
  bits?: Record<string, number>;
  error?: string;
}
// detail.fuzzy of a two-file comparison (engine/core/src/jobs.cpp).
interface Fuzzy {
  a: string | null;
  b: string | null;
  distance?: number;
  verdict?: string;
  falsePositivePercent?: number;
  note?: string;
}

const MAX_ROWS = 5000;

const esc = (s: unknown) =>
  String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]!);
const utc = (ms: number | null | undefined) => (ms ? new Date(ms).toISOString().replace('T', ' ').replace(/\.\d+Z$/, ' UTC') : '—');
const group8 = (h: string) => h.replace(/(.{8})(?=.)/g, '$1 ');
const bytes = (n: number | null | undefined) => (n == null ? '—' : formatFileSize(n));
// Reading details takes time per file, so a very large job lists them for the first files only.
const MAX_METADATA_FILES = 1000;
const KIND: Record<string, string> = {
  file_hash: 'File hashing',
  verify_expected: 'Verification against an expected hash',
  verify_manifest: 'Verification against a checksum file',
  compare: 'Comparison',
  image_scan: 'Image analysis',
  video_scan: 'Video analysis',
  library_import: 'Hash library import',
};

const PERCEPTUAL: [string, string][] = [['ahash', 'aHash'], ['dhash', 'dHash'], ['phash', 'pHash'], ['whash', 'wHash'], ['pdq', 'PDQ']];
const VERDICT: Record<string, string> = { very_similar: 'Very similar', similar: 'Similar', weakly_similar: 'Weakly similar', not_similar: 'Not similar' };
const yesNo = (v: boolean | null | undefined) => (v == null ? 'not determined' : v ? 'yes' : 'no');

// One image's analysis, printed under its file in the results table.
export function imageHtml(im: ImageInfo): string {
  if (im.error) return `<div class="err">Image analysis failed: ${esc(im.error)}</div>`;
  const lines = [`<div class="im-h">Image: ${esc(im.format ?? '?')}, ${esc(im.width)} × ${esc(im.height)} px${im.frames && im.frames > 1 ? `, ${esc(im.frames)} frames` : ''}</div>`];
  if (im.pixelSha256) lines.push(`<div><b>Pixel SHA-256</b> <code>${esc(group8(im.pixelSha256))}</code></div>`);
  if (im.metadataSha256 !== undefined)
    lines.push(`<div><b>Metadata SHA-256</b> ${im.metadataSha256 ? `<code>${esc(group8(im.metadataSha256))}</code>` : 'none (no embedded metadata)'}</div>`);
  if (im.perceptual) {
    const p = im.perceptual as unknown as Record<string, string>;
    for (const [k, label] of PERCEPTUAL)
      if (p[k]) lines.push(`<div><b>${label}</b> <code>${esc(group8(p[k]))}</code>${k === 'pdq' ? ` <span class="ack">quality ${esc(im.perceptual.pdqQuality)}/100</span>` : ''}</div>`);
  }
  return `<div class="im">${lines.join('')}</div>`;
}

export function imageCompareHtml(c: ImageCmp): string {
  if (c.error) return `<div class="err">Image comparison failed: ${esc(c.error)}</div>`;
  const dist = c.distances
    ? PERCEPTUAL.filter(([k]) => c.distances![k] != null).map(([k, label]) => `${label} ${c.distances![k]}/${c.bits?.[k] ?? '?'}`).join(', ')
    : '';
  return `<div class="im"><div class="im-h">Image comparison</div><div>Identical pixels: ${yesNo(c.pixelEqual)}; identical metadata: ${yesNo(c.metadataEqual)}</div>${
    dist ? `<div>Perceptual distances (bits differing): ${esc(dist)}</div>` : ''}${c.a ? `<div class="ack">A</div>${imageHtml(c.a)}` : ''}${c.b ? `<div class="ack">B</div>${imageHtml(c.b)}` : ''}</div>`;
}

export function fuzzyHtml(f: Fuzzy): string {
  if (f.distance == null)
    return `<div class="im"><div class="im-h">Content similarity (TLSH)</div><div>${esc(f.note ?? 'Not available.')}</div></div>`;
  const fp = f.falsePositivePercent != null ? ` In the TLSH authors’ tests, unrelated files scored this low about ${esc(f.falsePositivePercent)}% of the time.` : '';
  return `<div class="im"><div class="im-h">Content similarity (TLSH)</div><div>Distance ${esc(f.distance)}: ${esc(VERDICT[f.verdict ?? ''] ?? f.verdict)}.${fp}</div>${
    f.a ? `<div><b>A</b> <code>${esc(group8(f.a))}</code></div>` : ''}${f.b ? `<div><b>B</b> <code>${esc(group8(f.b))}</code></div>` : ''}</div>`;
}

export interface ReportLicenseInfo {
  licenseId: string;
  customer: string;
  expiresAt: string | null;
}

export async function buildReportHtml(engine: EngineHost, jobId: number, stamp: Stamp, includeMetadata: boolean, license?: ReportLicenseInfo): Promise<string> {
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
  const role = typeof settings.examinerRole === 'string' ? settings.examinerRole : '';
  // Only the algorithms chosen for this job are printed, whatever else a result may carry.
  const asked = Array.isArray(job.params?.algorithms) ? (job.params.algorithms as string[]) : [];
  const shown = (key: string) => asked.length === 0 || asked.includes(key);
  const onDisk = includeMetadata ? items.filter((it) => it.path && it.status !== 'missing').map((it) => it.path).slice(0, MAX_METADATA_FILES) : [];
  const details = await describeFiles([...new Set(onDisk)]);
  const counts = (job.summary?.counts ?? {}) as Record<string, number>;
  const hasImages = items.some((it) => it.detail?.image);
  const hasTlsh = items.some((it) => (it.detail?.fuzzy && shown('tlsh')) || (it.digests?.tlsh && shown('tlsh')));

  const rows = items
    .map((it) => {
      const d = Object.entries(it.digests ?? {})
        .filter(([k]) => shown(k))
        .map(([k, v]) => `<div><b>${esc(k.toUpperCase())}</b> <code>${esc(group8(v))}</code></div>`)
        .join('');
      const ack = it.acknowledgedBy ? `<div class="ack">Acknowledged, ${esc(utc(it.acknowledgedUtc))}</div>` : '';
      const knownList = (Array.isArray(it.detail?.known) ? it.detail.known : []) as { libraryName: string; classification: string }[];
      const known = knownList
        .map((k) => `<div class="${k.classification === 'known_bad' ? 'err' : 'ack'}">${k.classification === 'known_bad' ? 'Known bad' : k.classification === 'known_good' ? 'Known good' : 'Listed'} in “${esc(k.libraryName)}”</div>`)
        .join('');
      const im = it.detail?.image;
      const extra = (im ? ('pixelEqual' in im ? imageCompareHtml(im) : imageHtml(im)) : '') + (it.detail?.fuzzy && shown('tlsh') ? fuzzyHtml(it.detail.fuzzy) : '');
      const found = details.get(it.path);
      const meta = found?.rows
        ? `<tr class="meta"><td colspan="4"><b>Metadata</b>${it.size != null && found.size !== it.size ? '<div class="err">This file has changed on disk since it was hashed. The details below are of the file as it is now.</div>' : ''}<table>${found.rows.map(([k, v]) => `<tr><td>${esc(k)}</td><td>${esc(v)}</td></tr>`).join('')}</table></td></tr>`
        : '';
      return `<tr><td class="p">${esc(it.path)}${it.error ? `<div class="err">${esc(it.error)}</div>` : ''}${known}${ack}</td><td>${esc(bytes(it.size))}</td><td>${d || (extra ? '' : '—')}${extra}</td><td class="s ${esc(it.status)}">${esc(it.status.toUpperCase())}</td></tr>${meta}`;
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
 .im { margin-top: 1.5mm; padding-top: 1mm; border-top: 1px dashed #E3E6EB; } .im-h { font-weight: 600; color: #1F3A5F; }
 .meta td { background: #F8F9FB; font-size: 8.5pt; } .meta table td { border: 0; padding: 0.4mm 2mm; overflow-wrap: anywhere; } .meta table td:first-child { width: 55mm; color: #5B6573; }
 .watermark { position: fixed; top: 42%; left: 0; right: 0; text-align: center; font-size: 84pt; font-weight: 700; color: #1F3A5F; opacity: 0.07; transform: rotate(-35deg); z-index: 1000; pointer-events: none; }
 .sig { margin-top: 12mm; display: flex; gap: 20mm; } .sig div { flex: 1; border-top: 1px solid #1C2430; padding-top: 1mm; color: #5B6573; }
</style></head><body>
<div class="watermark">HashVault${license ? ` · ${esc(license.licenseId)}` : ''}</div>
<h1>HashVault Integrity Report</h1>
<div class="sub">${esc(job.displayId)} · ${esc(KIND[job.kind] ?? job.kind)} · generated ${esc(utc(Date.now()))}</div>
<h2>Job</h2>
<table class="kv">
<tr><td>Report ID</td><td><code>${esc(stamp.id)}</code></td></tr>
<tr><td>Generated on</td><td>${esc(formatDate(new Date(stamp.createdAt)))}</td></tr>
<tr><td>Generated by (MAC address)</td><td><code>${esc(displayMAC(stamp.mac))}</code></td></tr>
${license ? `<tr><td>Licensed to</td><td>${esc(license.customer)} (<code>${esc(license.licenseId)}</code>${license.expiresAt ? `, valid until ${esc(utc(Date.parse(license.expiresAt)))}` : ', perpetual'})</td></tr>` : ''}
<tr><td>Hashing algorithm</td><td>${esc(asked.map((k) => k.toUpperCase()).join(', ') || 'As listed with each file')}</td></tr>
<tr><td>Job</td><td>${esc(job.displayId)}</td></tr>
<tr><td>Case</td><td>${esc(caseLabel)}</td></tr>
<tr><td>State</td><td>${esc(job.state)}${job.error ? ` — ${esc(job.error)}` : ''}</td></tr>
<tr><td>Created</td><td>${esc(utc(job.createdUtc))}</td></tr>
<tr><td>Started</td><td>${esc(utc(job.startedUtc))}</td></tr>
<tr><td>Finished</td><td>${esc(utc(job.finishedUtc))}</td></tr>
<tr><td>Items</td><td>${job.filesDone} processed of ${job.filesTotal}; ${job.filesFailed} failed; ${job.mismatches} mismatches</td></tr>
<tr><td>Outcome counts</td><td>${esc(Object.entries(counts).map(([k, v]) => `${k}: ${v}`).join(', ') || '—')}</td></tr>
<tr><td>Data processed</td><td>${esc(bytes(job.bytesDone))}</td></tr>
${role ? `<tr><td>Examiner role</td><td>${esc(role)}</td></tr>` : ''}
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
<div class="note">Digests are lowercase hexadecimal, grouped in blocks of 8 characters for reading${hasTlsh ? '; TLSH values are in their standard form, “T1” followed by uppercase hexadecimal' : ''}. Times are UTC.</div>
${hasImages ? '<div class="note">Pixel SHA-256 is computed over the decoded picture, so it is equal for files that show exactly the same pixels in different formats; metadata SHA-256 covers the embedded EXIF, XMP, ICC and text blocks. aHash, dHash, pHash, wHash and PDQ are perceptual hashes: close values mean the pictures look alike, which is evidence of similarity, not of identity.</div>' : ''}
${hasTlsh ? '<div class="note">TLSH is a similarity hash: a distance of 0 means near identical, under 30 very similar, 100 or more unrelated. It shows that files are alike, not that they are the same; only cryptographic digests establish identity. Verdict tiers and false-positive rates are from Oliver, Cheng &amp; Chen, “TLSH – A Locality Sensitive Hash” (2013).</div>' : ''}
<div class="note">The SHA-256 of this saved report is written next to it in a .sha256 file. File Tools → Trace report tells whether this file is unchanged, and which computer made it and when. The MAC address is of the computer that made this report. Metadata is copied from each file and from this computer’s file system when the report was made.</div>
<div class="sig"><div>Examiner signature</div><div>Date</div></div>
</body></html>`;
}

export async function renderPdf(html: string, id = '', licenseId = ''): Promise<Buffer> {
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
      footerTemplate: `<div style="font-size:8px;width:100%;text-align:center;color:#5B6573">${esc(id)}${licenseId ? ` · Licensed: ${esc(licenseId)}` : ''} &nbsp; Page <span class="pageNumber"></span> of <span class="totalPages"></span></div>`,
      margins: { top: 0.4, bottom: 0.6, left: 0.4, right: 0.4 } });
  } finally {
    win.destroy();
    rmSync(dir, { recursive: true, force: true });
  }
}
