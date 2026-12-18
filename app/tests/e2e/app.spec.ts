// End-to-end: the packaged-layout app (out/) driving the real hashing engine.
// Each run uses a fresh data folder, so nothing here depends on earlier state.
import { _electron as electron, expect, test, type ElectronApplication, type Page } from '@playwright/test';
import { createHash } from 'node:crypto';
import { copyFileSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

// The tests share one app instance and build on each other's state: a failure stops the run
// (instead of Playwright relaunching a fresh app for the remaining tests).
test.describe.configure({ mode: 'serial' });

const root = join(__dirname, '..', '..');
const shots = join(root, 'test-results', 'screens');
const sha256 = (s: string | Buffer) => createHash('sha256').update(s).digest('hex');
const md5 = (s: string | Buffer) => createHash('md5').update(s).digest('hex');
const group8 = (h: string) => h.replace(/(.{8})(?=.)/g, '$1 ');

let app: ElectronApplication;
let page: Page;
let work: string;
let vpsServer: any;
let vpsKey: string;
let vpsLicenseId: string;

async function engine<T>(method: string, params: object = {}): Promise<{ ok: boolean; value?: T; error?: { message: string } }> {
  return page.evaluate(([m, p]) => (window as any).hashvault.engine(m, p), [method, params] as const);
}

async function waitForJob(id: number): Promise<any> {
  for (let i = 0; i < 600; i++) {
    const r = await engine<any>('job.get', { jobId: id });
    if (r.ok && ['completed', 'failed', 'cancelled'].includes(r.value.state)) return r.value;
    await page.waitForTimeout(100);
  }
  throw new Error(`job ${id} did not finish`);
}

async function shot(name: string) {
  await page.waitForTimeout(150);
  await page.screenshot({ path: join(shots, `${name}.png`), fullPage: false });
}

test.beforeAll(async () => {
  work = mkdtempSync(join(tmpdir(), 'hv-e2e-परीक्षण-'));
  mkdirSync(join(work, 'evidence', 'sub'), { recursive: true });
  writeFileSync(join(work, 'evidence', 'report.txt'), 'quarterly report\n');
  writeFileSync(join(work, 'evidence', 'sub', 'फ़ोटो.jpg'), Buffer.alloc(300_000, 7));
  writeFileSync(join(work, 'evidence', 'malware.bin'), 'definitely malicious');
  writeFileSync(join(work, 'badlist.txt'), `${sha256('definitely malicious')}  malware.bin\n`);
  writeFileSync(join(work, 'manifest.sha256'), `${sha256('quarterly report\n')}  evidence/report.txt\n${sha256('gone')}  evidence/deleted.txt\n`);

  const vpsDir = join(root, '..', 'tools', 'vps-license-server');
  const vpsStore = require(join(vpsDir, 'store.js'));
  const { createServer } = require(join(vpsDir, 'server.js'));
  const vpsDb = join(work, 'vps-keys.json');
  const rec = vpsStore.createKey({ customer: 'E2E Forensic Lab', plan: 'pro', days: 365, licenseId: 'HV-E2E-0001' }, vpsDb);
  vpsKey = rec.key;
  vpsLicenseId = rec.licenseId;
  const privKey = readFileSync(join(root, '..', 'tools', 'license', 'vendor-private.pem'), 'utf8');
  vpsServer = createServer({ dbFile: vpsDb, privKey, quiet: true });
  await new Promise<void>((resolve) => vpsServer.listen(0, '127.0.0.1', resolve));
  const vpsPort = vpsServer.address().port;

  app = await electron.launch({
    args: [root],
    cwd: root,
    env: {
      ...process.env,
      HV_DATA_DIR: join(work, 'data'),
      HV_LICENSE_SERVER: `http://127.0.0.1:${vpsPort}`,
      ELECTRON_ENABLE_LOGGING: '0',
    },
  });
  page = await app.firstWindow();
  await page.setViewportSize({ width: 1440, height: 900 });
  await expect(page.getByRole('heading', { name: 'License Activation Required' })).toBeVisible({ timeout: 60_000 });
});

test.afterAll(async () => {
  await app?.close();
  if (vpsServer) await new Promise<void>((resolve) => vpsServer.close(() => resolve()));
  rmSync(work, { recursive: true, force: true });
});

test('unlicensed app blocks operations and unlocks with a hardware-bound signed license', async () => {
  await expect(page.getByText('Status code: NO_LICENSE')).toBeVisible();
  await expect(page.getByText(/Machine ID: HV-/)).toBeVisible();
  await shot('00-activation-gate');

  // Main-process IPC must reject hashing and file tools while unlicensed.
  const blockedEngine = await engine('job.start', { kind: 'file_hash', params: { inputs: [join(work, 'evidence')], algorithms: ['sha256'] } });
  expect(blockedEngine.ok).toBe(false);
  const blockedTools: any = await page.evaluate(() => (window as any).hashvault.native('tools.list', {}));
  expect(blockedTools.ok).toBe(false);

  // Expand Offline Activation section and verify Machine ID, request blob, and bad signature rejection.
  await page.getByRole('button', { name: /For Offline \/ No-Internet PC/ }).click();
  await expect(page.getByTestId('machine-id')).toHaveText(/^HV-/);
  expect(await page.locator('#hv-req-blob').inputValue()).toMatch(/^HVREQ1:/);
  await page.locator('#hv-lic-paste').fill(JSON.stringify({ payload: { product: 'HashVault', licenseId: 'FAKE' }, sig: 'AAAA' }));
  await page.getByRole('button', { name: 'Activate License' }).click();
  await expect(page.getByText(/License signature verification failed/).first()).toBeVisible();

  // Expired signed license must trigger the renewal pop-up dialog with the exact support message.
  const reqBlob = await page.locator('#hv-req-blob').inputValue();
  const reqObj = JSON.parse(Buffer.from(reqBlob.slice(7), 'base64').toString('utf8'));
  const expPayload = {
    v: 1, product: 'HashVault', licenseId: 'HV-EXP-E2E', customer: 'Expired Buyer',
    plan: 'pro', issuedAt: '2020-01-01T00:00:00.000Z', notBefore: '2020-01-01T00:00:00.000Z',
    expiresAt: '2020-01-10T23:59:59.999Z', validityDays: 10, maxMajor: 1,
    features: ['hash'], hwid: reqObj.hwid, ssdH: reqObj.ssdH, macH: reqObj.macH, epoch: 1,
  };
  const { signPayload, sealPortableLicense } = require(join(root, '..', 'tools', 'license', 'lib.js'));
  const privKey = readFileSync(join(root, '..', 'tools', 'license', 'vendor-private.pem'), 'utf8');
  const expLic = sealPortableLicense({ payload: expPayload, sig: signPayload(expPayload, privKey) });
  await page.locator('#hv-lic-paste').fill(JSON.stringify(expLic));
  await page.getByRole('button', { name: 'Activate License' }).click();
  const expDialog = page.getByRole('dialog', { name: 'Software License Expired' });
  await expect(expDialog).toBeVisible();
  await expect(expDialog.getByText('Your software license has expired. Please contact our support team to renew your license.')).toBeVisible();
  await expDialog.getByRole('button', { name: 'Renew / Activate License' }).click();
  await expect(expDialog).toHaveCount(0);

  // Unknown license key must be rejected by the VPS license server.
  await page.locator('#hv-license-key').fill('HVK-0000-0000-0000-0000');
  await page.getByRole('button', { name: 'Activate with License Key' }).click();
  await expect(page.getByText(/License key not found/)).toBeVisible();

  // Activate online using the VPS-issued key (binds SSD + MAC + 365-day validity).
  await page.locator('#hv-license-key').fill(vpsKey);
  await page.getByRole('button', { name: 'Activate with License Key' }).click();
  await expect(page.getByText('Engine Ready', { exact: false })).toBeVisible({ timeout: 60_000 });
  await expect(page.getByText(/Licensed: E2E Forensic Lab/)).toBeVisible();
  expect(vpsLicenseId).toBe('HV-E2E-0001');
});

test('first run shows the tour, then the dashboard', async () => {
  await expect(page.getByRole('dialog', { name: '1. Local-Only Processing' })).toBeVisible();
  await shot('01-tour');
  await page.getByRole('button', { name: 'Dismiss' }).click();
  await expect(page.getByRole('heading', { name: 'Integrity Verification Dashboard' })).toBeVisible();
  await expect(page.getByText('Processed locally – files never leave this computer')).toBeVisible();
  await expect(page.getByText(/Crypto: OpenSSL \d/)).toBeVisible();
  await shot('02-dashboard-empty');
});

test('security: IPC validation, network and navigation are locked down', async () => {
  const unknown = await engine('fs.delete', { path: 'C:\\' });
  expect(unknown.ok).toBe(false);
  const extra = await engine('job.start', { kind: 'file_hash', params: { inputs: ['C:\\x'], algorithms: ['sha256'], evil: 1 } });
  expect(extra.ok).toBe(false);
  expect(await page.evaluate(() => typeof (window as any).require)).toBe('undefined');
  expect(await page.evaluate(() => typeof (window as any).process)).toBe('undefined');
  const fetched = await page.evaluate(() => fetch('https://example.com/').then(() => 'reached', (e) => String(e)));
  expect(fetched).not.toBe('reached');
});

test('hash text in the New Hash Job screen', async () => {
  await page.evaluate(() => (location.hash = '#/new'));
  await page.getByRole('tab', { name: 'Text' }).click();
  await page.getByLabel('Text to hash (encoded as UTF-8, exactly as typed)').fill('abc');
  await page.getByRole('button', { name: 'Hash Text' }).click();
  await expect(page.getByText(group8(sha256('abc')))).toBeVisible();
  await expect(page.getByText('3 bytes (UTF-8)')).toBeVisible();
  await page.getByRole('tab', { name: 'Files & Folders' }).click();
  await shot('03-new-job');
});

test('hash a folder and view the results', async () => {
  const r = await engine<any>('job.start', { kind: 'file_hash', params: { inputs: [join(work, 'evidence')], algorithms: ['sha256', 'md5'] } });
  expect(r.ok, r.error?.message).toBe(true);
  const job = await waitForJob(r.value.id);
  expect(job.state).toBe('completed');
  expect(job.filesDone).toBe(3);
  await page.evaluate((id) => (location.hash = `#/job/${id}`), job.id);
  await expect(page.getByRole('heading', { name: `Verification Results — ${job.displayId}` })).toBeVisible();
  await expect(page.getByText('report.txt').first()).toBeVisible();
  await expect(page.getByText('फ़ोटो.jpg').first()).toBeVisible();
  await expect(page.getByText(group8(sha256('quarterly report\n'))).first()).toBeVisible();
  await shot('04-results');
  await page.getByText('report.txt').first().click();
  await expect(page.getByText('Expanded Record: report.txt')).toBeVisible();
  await expect(page.getByText(group8(md5('quarterly report\n'))).first()).toBeVisible();
  await shot('05-record');
});

test('verify an expected hash: match and mismatch', async () => {
  const file = join(work, 'evidence', 'report.txt');
  await page.evaluate((p) => (location.hash = `#/verify?tab=expected&path=${encodeURIComponent(p)}`), file);
  const input = page.getByLabel(/Expected .*Hash/);
  await input.fill(sha256('quarterly report\n').toUpperCase().replace(/(.{8})/g, '$1 '));
  // 64 hex digits fit SHA-256, SHA3-256 and BLAKE3: the user may narrow it down or try all.
  await expect(page.locator('#algo-pick')).toBeVisible();
  await page.locator('#algo-pick').selectOption('sha256');
  await expect(page.getByText('Expected SHA-256 Hash')).toBeVisible();
  await page.getByRole('button', { name: 'Verify File' }).click();
  await expect(page.getByText('✓ MATCH — File is identical')).toBeVisible();
  await shot('06-verify-match');
  await input.fill(sha256('something else'));
  await page.getByRole('button', { name: 'Verify File' }).click();
  await expect(page.getByText('✕ MISMATCH — File differs from the expected hash')).toBeVisible();
  await shot('07-verify-mismatch');
  await input.fill('abc123');
  await expect(page.getByText(/does not match any supported algorithm/)).toBeVisible();
});

test('audit a folder against a manifest', async () => {
  const r = await engine<any>('job.start', { kind: 'verify_manifest', params: { manifest: join(work, 'manifest.sha256'), baseDir: work, detectNew: false } });
  expect(r.ok, r.error?.message).toBe(true);
  const job = await waitForJob(r.value.id);
  expect(job.summary.counts).toMatchObject({ match: 1, missing: 1 });
  await page.evaluate((id) => (location.hash = `#/job/${id}`), job.id);
  await expect(page.getByText('deleted.txt').first()).toBeVisible();
  await shot('08-manifest-results');
});

test('hash library import flags known-bad files', async () => {
  const imp = await engine<any>('job.start', { kind: 'library_import', params: { path: join(work, 'badlist.txt'), name: 'Malware set', classification: 'known_bad' } });
  expect(imp.ok, imp.error?.message).toBe(true);
  expect((await waitForJob(imp.value.id)).state).toBe('completed');
  await page.evaluate(() => (location.hash = '#/libraries'));
  await expect(page.getByRole('cell', { name: /Malware set/ })).toBeVisible();
  await page.getByRole('textbox', { name: 'Look up a hash' }).fill(sha256('definitely malicious'));
  await page.getByRole('button', { name: 'Search libraries' }).click();
  await expect(page.getByText('malware.bin')).toBeVisible();
  await shot('09-libraries');

  const r = await engine<any>('job.start', { kind: 'file_hash', params: { inputs: [join(work, 'evidence')], algorithms: ['sha256'], useCache: false } });
  const job = await waitForJob(r.value.id);
  expect(job.summary.known).toEqual({ good: 0, bad: 1 });
  await page.evaluate((id) => (location.hash = `#/job/${id}`), job.id);
  await expect(page.getByText('1 file matches a known-bad hash library')).toBeVisible();
  await shot('10-known-bad');
});

test('image scan: exact and similar groups with thumbnails', async () => {
  const fixtures = join(root, '..', 'engine', 'tests', 'data', 'images');
  const photos = join(work, 'photos');
  mkdirSync(photos, { recursive: true });
  // base.png / base.bmp / base_lossless.webp hold the same pixels; base_q95.jpg is a lossy copy.
  for (const f of ['base.png', 'base.bmp', 'base_lossless.webp', 'base_q95.jpg', 'pal.png', 'gray.png']) copyFileSync(join(fixtures, f), join(photos, f));
  writeFileSync(join(photos, 'notes.txt'), 'not an image');

  const r = await engine<any>('job.start', { kind: 'image_scan', params: { inputs: [photos], thumbnails: true } });
  expect(r.ok, r.error?.message).toBe(true);
  const job = await waitForJob(r.value.id);
  expect(job.state).toBe('completed');
  expect(job.summary.images).toMatchObject({ analysed: 6, exactGroups: 1, exactFiles: 3 });
  expect(job.summary.images.similarFiles).toBeGreaterThanOrEqual(4);

  await page.evaluate((id) => (location.hash = `#/job/${id}`), job.id);
  await expect(page.getByText(/6 images analysed: 1 exact duplicate groups/)).toBeVisible();
  await page.getByRole('button', { name: 'View groups' }).click();
  await expect(page.getByRole('heading', { name: 'Image Analysis' })).toBeVisible();
  await expect(page.getByText('Group 1')).toBeVisible();
  // Thumbnails are served by the hv://thumb route and actually decode.
  const thumb = page.locator('img[src^="hv://thumb/"]').first();
  await expect(thumb).toBeVisible();
  await expect.poll(() => thumb.evaluate((img: HTMLImageElement) => img.naturalWidth)).toBeGreaterThan(0);
  await shot('18-image-groups-phash');

  await page.locator('#img-algo').selectOption('pixel');
  await expect(page.getByText('3 images', { exact: true })).toBeVisible();
  await expect(page.getByText('base_lossless.webp')).toBeVisible();
  await shot('19-image-groups-pixel');

  // The thumbnail route serves only <64 hex>.webp files from the thumbs folder (probed from the
  // main process: the renderer's CSP forbids fetch altogether).
  const status = (u: string) => app.evaluate(({ net }, x) => net.fetch(x).then((res) => `${res.status} ${res.headers.get('content-type')}`, (e) => String(e)), u);
  const src = await thumb.getAttribute('src');
  expect(await status(src!)).toBe('200 image/webp');
  expect(await status('hv://thumb/..%5C..%5Chashvault.db')).toMatch(/^404/);
  expect(await status('hv://thumb/' + 'a'.repeat(64))).toMatch(/^404/);
  expect(await status('hv://thumb/' + 'A'.repeat(64))).toMatch(/^404/);
  expect(await page.evaluate(() => fetch('hv://thumb/x').then(() => 'reached', () => 'blocked'))).toBe('blocked');
});

test('compare two images: pixels, metadata and perceptual distances', async () => {
  const photos = join(work, 'photos');
  const r = await engine<any>('job.start', { kind: 'compare', params: { a: join(photos, 'base.png'), b: join(photos, 'base_q95.jpg'), algorithms: ['sha256'] } });
  expect(r.ok, r.error?.message).toBe(true);
  const job = await waitForJob(r.value.id);
  const items: any = await engine('job.results', { jobId: job.id });
  const img = items.value.items[0].detail.image;
  expect(img.pixelEqual).toBe(false);
  expect(img.distances.phash).toBeLessThanOrEqual(img.thresholds.phash);
  await page.evaluate((id) => (location.hash = `#/job/${id}`), job.id);
  await page.locator('tbody button[aria-expanded]').first().click();
  await expect(page.getByText('Image comparison')).toBeVisible();
  await expect(page.getByText('Pixels differ')).toBeVisible();
  await page.getByText('Image comparison').scrollIntoViewIfNeeded();
  await expect(page.getByRole('button', { name: 'pHash (DCT)' })).toBeVisible();
  await shot('20-image-compare');
});

test('video scan: groups, frames, locate and timeline compare', async () => {
  const fixtures = join(root, '..', 'engine', 'tests', 'data', 'video');
  const videos = join(work, 'videos');
  mkdirSync(join(videos, 'copies'), { recursive: true });
  // A source clip, its remux, a resized re-encode, a trimmed copy and an unrelated video.
  copyFileSync(join(fixtures, 'src_h264.mp4'), join(videos, 'source.mp4'));
  copyFileSync(join(fixtures, 'src_h264.mkv'), join(videos, 'copies', 'remux.mkv'));
  copyFileSync(join(fixtures, 'resized.mp4'), join(videos, 'copies', 'small.mp4'));
  copyFileSync(join(fixtures, 'trimmed.mp4'), join(videos, 'copies', 'trimmed.mp4'));
  copyFileSync(join(fixtures, 'unrelated.mp4'), join(videos, 'other.mp4'));

  const r = await engine<any>('job.start', { kind: 'video_scan', params: { inputs: [videos] } });
  expect(r.ok, r.error?.message).toBe(true);
  const job = await waitForJob(r.value.id);
  expect(job.state).toBe('completed');
  expect(job.summary.videos).toMatchObject({ analysed: 5, groups: 1, groupedFiles: 4, mode: 'scene' });

  await page.evaluate((id) => (location.hash = `#/job/${id}`), job.id);
  await expect(page.getByText(/5 videos analysed: 1 groups of videos with the same content/)).toBeVisible();
  // The detail of one video: streams, decoder and the paged frame table.
  await page.locator('tbody button[aria-expanded]', { hasText: 'source.mp4' }).click();
  await expect(page.getByText('Video analysis', { exact: true })).toBeVisible();
  await expect(page.getByText('Sampled frames (5)')).toBeVisible();
  await expect(page.getByRole('table', { name: 'Sampled frames' }).locator('tbody tr')).toHaveCount(5);
  await page.getByText('Sampled frames (5)').scrollIntoViewIfNeeded();
  await shot('21-video-detail');

  await page.getByRole('button', { name: 'View groups' }).click();
  await expect(page.getByRole('heading', { name: 'Video Analysis' })).toBeVisible();
  await expect(page.getByText('4 videos', { exact: true })).toBeVisible();
  await expect(page.getByText('other.mp4')).toHaveCount(0);
  const thumb = page.locator('img[src^="hv://thumb/"]').first();
  await expect(thumb).toBeVisible();
  await expect.poll(() => thumb.evaluate((img: HTMLImageElement) => img.naturalWidth)).toBeGreaterThan(0);
  await page.getByText('Group 1').scrollIntoViewIfNeeded();
  await shot('22-video-groups');

  // Second-by-second compare of the trimmed copy against the first member.
  await page.getByRole('button', { name: 'Compare trimmed.mp4 with the first video' }).click();
  await expect(page.getByText('Shares part of its content')).toBeVisible();
  await expect(page.getByRole('img', { name: /^Timeline:/ })).toBeVisible();
  await page.getByRole('img', { name: /^Timeline:/ }).scrollIntoViewIfNeeded();
  await shot('23-video-timeline');

  // Locate a still frame: only the OS file picker is replaced.
  const still = join(fixtures, 'still_125.png');
  await app.evaluate(({ dialog }, f) => {
    (dialog as any).__open = (dialog as any).__open ?? dialog.showOpenDialog;
    (dialog as any).showOpenDialog = async () => ({ canceled: false, filePaths: [f] });
  }, still);
  try {
    await page.getByRole('button', { name: 'Choose Picture or Clip…' }).click();
    await expect(page.getByText(/Picture found in \d of 5 videos/)).toBeVisible();
    await expect(page.getByText(/At 0:0[45]\.\d{3}/).first()).toBeVisible();
    await page.getByText(/Picture found in/).scrollIntoViewIfNeeded();
    await shot('24-video-locate');
  } finally {
    await app.evaluate(({ dialog }) => { (dialog as any).showOpenDialog = (dialog as any).__open; });
  }

  // A two-file compare of the remux: different bytes, every frame identical.
  const c = await engine<any>('job.start', { kind: 'compare', params: { a: join(videos, 'source.mp4'), b: join(videos, 'copies', 'remux.mkv'), algorithms: ['sha256'], byteDiff: false } });
  expect(c.ok, c.error?.message).toBe(true);
  const cj = await waitForJob(c.value.id);
  const items: any = await engine('job.results', { jobId: cj.id });
  expect(items.value.items[0].status).toBe('mismatch');
  expect(items.value.items[0].detail.video.frames.allIdentical).toBe(true);
  await page.evaluate((id) => (location.hash = `#/job/${id}`), cj.id);
  await page.locator('tbody button[aria-expanded]').first().click();
  await expect(page.getByText('Every frame identical (250)')).toBeVisible();
  await expect(page.getByText('Same content', { exact: true })).toBeVisible();
  await page.getByText('Video comparison').scrollIntoViewIfNeeded();
  await shot('25-video-compare');
});

test('cases, batch jobs, reports, audit log and settings', async () => {
  await page.evaluate(() => (location.hash = '#/cases'));
  await page.getByRole('button', { name: 'New case' }).first().click();
  await page.getByLabel('Case number').fill('2026-CR-0142');
  await page.getByLabel('Title').fill('Warehouse laptop');
  await page.getByRole('button', { name: 'Create case' }).click();
  await expect(page.getByRole('cell', { name: /2026-CR-0142/ })).toBeVisible();
  await expect(page.locator('#case-selector')).toHaveValue(/\d+/);
  await shot('11-cases');

  await page.evaluate(() => (location.hash = '#/batch'));
  await expect(page.getByRole('heading', { name: 'Batch Jobs' })).toBeVisible();
  await expect(page.getByRole('link', { name: /^JOB-/ }).first()).toBeVisible();
  await shot('12-batch');

  await page.evaluate(() => (location.hash = '#/reports'));
  await page.locator('#report-case').selectOption('');
  await expect(page.getByRole('button', { name: 'DFXML' }).first()).toBeVisible();
  await shot('13-reports');

  await page.evaluate(() => (location.hash = '#/audit'));
  await expect(page.getByText(/Chain intact — \d+ entries verified/)).toBeVisible();
  await expect(page.getByRole('cell', { name: 'case.created' })).toBeVisible();
  await shot('14-audit');

  await page.evaluate(() => (location.hash = '#/settings'));
  await expect(page.getByText('License & hardware binding')).toBeVisible();
  await expect(page.getByText('HV-E2E-0001')).toBeVisible();
  await expect(page.getByText('E2E Forensic Lab').first()).toBeVisible();
  await expect(page.getByText(/\d+ days remaining/)).toBeVisible();
  await page.getByLabel('Name', { exact: true }).fill('Insp. R. Verma');
  await page.getByRole('button', { name: 'Save' }).click();
  await expect(page.getByText('Insp. R. Verma').first()).toBeVisible();
  // About: release status from build\stage\release-info.json (a development build here,
  // with no release.json), and the licence documents.
  const info: any = await page.evaluate(() => (window as any).hashvault.native('app.info', {}));
  expect(info.ok).toBe(true);
  if (info.value.release.distributor) await expect(page.getByText(info.value.release.distributor.name)).toBeVisible();
  else await expect(page.getByText('Development build, not for distribution')).toBeVisible();
  for (const name of ['Licence terms', 'Third-party notices', 'LGPL source code']) await expect(page.getByRole('button', { name })).toBeVisible();
  const bad: any = await page.evaluate(() => (window as any).hashvault.native('shell.openLicense', { doc: '..\\..\\x' }));
  expect(bad.ok).toBe(false); // only the three named documents can be opened
  await shot('15-settings');
});

test('compute settings: GPU status, CPU-only switch and self-test', async () => {
  await page.evaluate(() => (location.hash = '#/settings'));
  const st = (await engine<any>('compute.status')).value;
  // This machine: the CUDA build loads hashvault_cuda.dll and finds no NVIDIA GPU; a CPU-only
  // build says so instead. Either way the reason is shown as given by the engine.
  if (!st.active) await expect(page.getByText(st.reason, { exact: true }).first()).toBeVisible();
  await expect(page.getByText('Video hardware decoding')).toBeVisible();
  if (st.loaded) {
    const mode = page.getByLabel('Use the GPU');
    await mode.selectOption('cpu');
    await expect.poll(async () => (await engine<any>('compute.status')).value.mode).toBe('cpu');
    await expect.poll(async () => (await engine<any>('settings.get')).value.computeMode).toBe('cpu');
    await mode.selectOption('auto');
    await expect.poll(async () => (await engine<any>('compute.status')).value.mode).toBe('auto');
  }
  await page.getByRole('button', { name: 'Run GPU self-test' }).click();
  const rep = page.getByTestId('selftest-report');
  await expect(rep).toBeVisible({ timeout: 120_000 });
  if (!st.active) await expect(rep.getByText('No GPU to test')).toBeVisible();
  await expect(rep.getByRole('button', { name: 'Show report file' })).toBeVisible();
  await page.getByRole('heading', { name: 'Compute' }).scrollIntoViewIfNeeded();
  await shot('26-compute-settings');
});

test('PDF report and DFXML export write real files', async () => {
  const jobs: any = await engine('job.list', { limit: 50, state: 'completed' });
  const job = jobs.value.jobs.find((j: any) => j.kind === 'file_hash');
  const pdf = join(work, 'report.pdf');
  const xml = join(work, 'export.xml');
  // Only the OS save dialog is replaced; rendering and writing are the real code paths.
  const stubSave = (file: string) => app.evaluate(({ dialog }, f) => {
    (dialog as any).showSaveDialog = async () => ({ canceled: false, filePath: f });
  }, file);
  await stubSave(pdf);
  const r1: any = await page.evaluate((id) => (window as any).hashvault.native('report.pdf', { jobId: id, suggestedName: 'r' }), job.id);
  expect(r1.ok, r1.error?.message).toBe(true);
  const pdfBytes = readFileSync(pdf);
  expect(pdfBytes.subarray(0, 5).toString()).toBe('%PDF-');
  expect(pdfBytes.length).toBeGreaterThan(10_000);
  await stubSave(xml);
  const r2: any = await page.evaluate((id) => (window as any).hashvault.native('export.save', { jobId: id, format: 'dfxml', suggestedName: 'x' }), job.id);
  expect(r2.ok, r2.error?.message).toBe(true);
  const text = readFileSync(xml, 'utf8');
  expect(text).toContain(`<hashdigest type="sha256">${sha256('quarterly report\n')}</hashdigest>`);
  expect(text).toContain('फ़ोटो.jpg</filename>');
});

test('TLSH similarity in a compare, image hashes in CSV and PDF reports', async () => {
  const lines = Array.from({ length: 200 }, (_, i) => `Line ${i}: exhibit ${(i * 7919) % 1000} logged by examiner ${i % 7}`);
  const a = join(work, 'notes-a.txt');
  const b = join(work, 'notes-b.txt');
  writeFileSync(a, lines.join('\n'));
  writeFileSync(b, lines.map((l, i) => (i === 100 ? 'Line 100: this entry was edited' : l)).join('\n'));
  const r = await engine<any>('job.start', { kind: 'compare', params: { a, b, algorithms: ['sha256'] } });
  expect(r.ok, r.error?.message).toBe(true);
  const job = await waitForJob(r.value.id);
  const items: any = await engine('job.results', { jobId: job.id });
  const fuzzy = items.value.items[0].detail.fuzzy;
  expect(fuzzy.a).toMatch(/^T1[0-9A-F]{70}$/);
  expect(fuzzy.distance).toBeLessThan(30);
  expect(fuzzy.verdict).toBe('very_similar');
  await page.evaluate((id) => (location.hash = `#/job/${id}`), job.id);
  await page.locator('tbody button[aria-expanded]').first().click();
  const panel = page.getByTestId('fuzzy-panel');
  await expect(panel.getByText('Content similarity (TLSH)')).toBeVisible();
  await expect(panel.getByText('Very similar', { exact: true })).toBeVisible();
  await panel.scrollIntoViewIfNeeded();
  await shot('26-tlsh-compare');

  // The image scan from an earlier test: CSV has the image columns, the PDF renders.
  const jobs: any = await engine('job.list', { limit: 50, state: 'completed' });
  const scan = jobs.value.jobs.find((j: any) => j.kind === 'image_scan');
  expect(scan).toBeTruthy();
  const stubSave = (file: string) => app.evaluate(({ dialog }, f) => {
    (dialog as any).showSaveDialog = async () => ({ canceled: false, filePath: f });
  }, file);
  const csv = join(work, 'images.csv');
  await stubSave(csv);
  const r1: any = await page.evaluate((id) => (window as any).hashvault.native('export.save', { jobId: id, format: 'csv', suggestedName: 'i' }), scan.id);
  expect(r1.ok, r1.error?.message).toBe(true);
  const rows = readFileSync(csv, 'utf8').replace(/^﻿/, '').split('\r\n');
  expect(rows[0]).toContain('image_format,image_width,image_height,pixel_sha256,metadata_sha256,ahash,dhash,phash,whash,pdq,pdq_quality,image_error');
  expect(rows.find((l) => l.includes('base.png'))).toMatch(/,PNG,\d+,\d+,[0-9a-f]{64},/);
  const pdf = join(work, 'images.pdf');
  await stubSave(pdf);
  const r2: any = await page.evaluate((id) => (window as any).hashvault.native('report.pdf', { jobId: id, suggestedName: 'i' }), scan.id);
  expect(r2.ok, r2.error?.message).toBe(true);
  expect(readFileSync(pdf).subarray(0, 5).toString()).toBe('%PDF-');
});

test('Hindi, dark theme and text scaling', async () => {
  await page.locator('#lang-select').selectOption('hi');
  await page.evaluate(() => (location.hash = '#/dashboard'));
  await expect(page.getByRole('heading', { name: 'अखंडता सत्यापन डैशबोर्ड' })).toBeVisible();
  await page.locator('#theme-select').selectOption('dark');
  await expect(page.locator('html')).toHaveClass(/dark/);
  await shot('16-dashboard-hindi-dark');
  await page.locator('#lang-select').selectOption('en');
  await page.locator('#theme-select').selectOption('hc');
  await page.locator('#scale-select').selectOption('1.5');
  const size = await page.evaluate(() => getComputedStyle(document.querySelector('h1')!).fontSize);
  expect(parseFloat(size)).toBeGreaterThan(40);
  await shot('17-dashboard-hc-150');
  await page.locator('#scale-select').selectOption('1');
  await page.locator('#theme-select').selectOption('light');
});

test('preferences survive a restart of the window', async () => {
  await page.locator('#theme-select').selectOption('dark');
  // The preference is saved to the engine asynchronously; wait until it has landed.
  await expect.poll(async () => ((await engine<any>('settings.get')).value?.ui?.theme)).toBe('dark');
  await page.reload();
  await expect(page.getByText('Engine Ready', { exact: false })).toBeVisible();
  await expect(page.locator('html')).toHaveClass(/dark/);
  await expect(page.getByRole('dialog')).toHaveCount(0);  // the tour is not shown again
  await page.locator('#theme-select').selectOption('light');
});

test('collapsing sidebar smoothly expands dashboard to fill full viewport width', async () => {
  await page.setViewportSize({ width: 1500, height: 900 });
  await page.evaluate(() => (location.hash = '#/dashboard'));
  await expect(page.getByRole('heading', { name: 'Integrity Verification Dashboard' })).toBeVisible();
  const toggle = page.getByRole('button', { name: 'Toggle navigation sidebar' });
  await toggle.click();
  await expect.poll(async () => page.evaluate(() => {
    const aside = document.querySelector('aside')!;
    const main = document.querySelector('#main-content')!;
    const mainInner = document.querySelector('#main-content > div')!;
    const kpiGrid = document.querySelector('section[aria-label]')!;
    const cw = Math.round(main.clientWidth);
    return {
      asideWidth: Math.round(aside.getBoundingClientRect().width),
      mainGap: Math.abs(cw - Math.round(mainInner.getBoundingClientRect().width)),
      kpiGap: Math.abs((cw - 48) - Math.round(kpiGrid.getBoundingClientRect().width)),
      fillsViewport: Math.round(main.getBoundingClientRect().width) === window.innerWidth,
    };
  })).toEqual({ asideWidth: 0, mainGap: 0, kpiGap: 0, fillsViewport: true });
  await toggle.click();
  await expect.poll(async () => page.evaluate(() => Math.round(document.querySelector('aside')!.getBoundingClientRect().width))).toBe(240);
});
