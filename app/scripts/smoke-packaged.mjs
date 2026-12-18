// Smoke test for a packaged or installed HashVault.exe (not the dev build):
// starts it with a throw-away data folder, connects over the Chromium debugging
// protocol, and drives the real engine through the app's own preload API.
// It catches what only packaging can break: missing engine DLLs (OpenSSL,
// FFmpeg, libheif and its dav1d plugin, the VC++ runtime), the asar-integrity
// and other fuses, and resource paths.
//
//   node scripts/smoke-packaged.mjs "<path>\HashVault.exe"
import { spawn, execFileSync } from 'node:child_process';
import { mkdtempSync, copyFileSync, readFileSync, rmSync, existsSync, mkdirSync, writeFileSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { tmpdir } from 'node:os';
import { join, resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { chromium } from '@playwright/test';

const exe = resolve(process.argv[2] ?? 'release/win-unpacked/HashVault.exe');
if (!existsSync(exe)) throw new Error(`not found: ${exe}`);
const here = dirname(fileURLToPath(import.meta.url));
const fixtures = resolve(here, '..', '..', 'engine', 'tests', 'data');
const port = 9400 + Math.floor(Math.random() * 400);
const work = mkdtempSync(join(tmpdir(), 'hv-smoke-'));
const data = join(work, 'data');
const media = join(work, 'media');
mkdirSync(media);

const files = {
  'base.avif': 'images/base.avif', // libheif + heif-dav1d plugin
  'base.heic': 'images/base.heic', // libheif + libde265
  'base_q95.jpg': 'images/base_q95.jpg',
  'base.png': 'images/base.png',
  'clip.mp4': 'video/clip.mp4', // FFmpeg H.264
  'av1.mkv': 'video/av1.mkv', // FFmpeg + dav1d
};
for (const [name, rel] of Object.entries(files)) copyFileSync(join(fixtures, rel), join(media, name));

const checks = [];
function check(name, ok, detail = '') {
  checks.push({ name, ok });
  console.log(`${ok ? 'PASS' : 'FAIL'}  ${name}${detail ? `  (${detail})` : ''}`);
}

// 1. Fuses as built (read from the binary itself).
const fuses = execFileSync(process.execPath, [join(here, '..', 'node_modules', '@electron', 'fuses', 'dist', 'bin.js'), 'read', '--app', exe], { encoding: 'utf8' });
for (const [fuse, want] of [['RunAsNode', 'Disabled'], ['EnableNodeOptionsEnvironmentVariable', 'Disabled'], ['EnableNodeCliInspectArguments', 'Disabled'],
  ['OnlyLoadAppFromAsar', 'Enabled'], ['EnableEmbeddedAsarIntegrityValidation', 'Enabled']]) {
  check(`fuse ${fuse} is ${want}`, new RegExp(`${fuse} is ${want}`).test(fuses));
}

const app = spawn(exe, [`--remote-debugging-port=${port}`], {
  env: { ...process.env, HV_DATA_DIR: data, ELECTRON_ENABLE_LOGGING: '' },
  stdio: 'ignore',
});
let browser;
try {
  // 2. The window comes up (the asar integrity check passed and main.cjs ran).
  let url = '';
  for (let i = 0; i < 100 && !url; i++) {
    await new Promise((r) => setTimeout(r, 300));
    try { url = (await (await fetch(`http://127.0.0.1:${port}/json/version`)).json()).webSocketDebuggerUrl; } catch { /* not up yet */ }
    if (app.exitCode !== null) throw new Error(`HashVault.exe exited with code ${app.exitCode}`);
  }
  if (!url) throw new Error('HashVault.exe did not open its window within 30 s');
  browser = await chromium.connectOverCDP(`http://127.0.0.1:${port}`);
  let page;
  for (let i = 0; i < 50 && !page; i++) {
    page = browser.contexts().flatMap((c) => c.pages()).find((p) => p.url().startsWith('hv://app/'));
    if (!page) await new Promise((r) => setTimeout(r, 200));
  }
  check('window loads hv://app/index.html', !!page);
  await page.waitForFunction(() => !!window.hashvault, null, { timeout: 15000 });
  const engine = (m, p = {}) => page.evaluate(([m, p]) => window.hashvault.engine(m, p), [m, p]);
  const nativeOp = (op, p = {}) => page.evaluate(([op, p]) => window.hashvault.native(op, p), [op, p]);

  // 2b. Verify unlicensed gate blocks jobs, then activate using vendor-private.pem.
  const preStatus = await nativeOp('license.status');
  check('starts unlicensed (NO_LICENSE)', preStatus.ok && !preStatus.value.ok && preStatus.value.code === 'NO_LICENSE', preStatus.value?.code);
  const blocked = await engine('hash.text', { text: 'abc', algorithms: ['sha256'] });
  check('unlicensed hash.text is blocked', !blocked.ok);

  const req = await nativeOp('license.request');
  const reqFile = join(work, 'smoke.hvreq');
  const licFile = join(work, 'smoke.lic');
  writeFileSync(reqFile, req.value.requestBlob, 'utf8');
  execFileSync(process.execPath, [
    resolve(here, '..', '..', 'tools', 'license', 'issue.js'),
    '--req', reqFile,
    '--id', 'HV-SMOKE-1',
    '--customer', 'Smoke Test Lab',
    '--days', '7',
    '--out', licFile,
  ], { cwd: resolve(here, '..', '..'), encoding: 'utf8' });
  const activated = await nativeOp('license.importText', { text: readFileSync(licFile, 'utf8') });
  check('activates hardware-bound license in packaged exe', activated.ok && activated.value.ok, activated.value?.code);

  // 3. Engine starts from resources\engine with all its DLLs.
  const info = await engine('engine.info');
  check('engine.info answers', info.ok, info.ok ? `engine ${info.value.version}` : info.error?.message);

  const abc = await engine('hash.text', { text: 'abc', algorithms: ['sha256', 'md5', 'blake3', 'sha3-256'] });
  check('SHA-256("abc") is correct', abc.ok && abc.value.digests?.sha256 === 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad');

  const run = async (kind, params) => {
    const s = await engine('job.start', { kind, params });
    if (!s.ok) throw new Error(`${kind}: ${s.error?.message}`);
    for (let i = 0; i < 600; i++) {
      const g = await engine('job.get', { jobId: s.value.id });
      if (g.ok && ['completed', 'failed', 'cancelled'].includes(g.value.state)) return g.value;
      await new Promise((r) => setTimeout(r, 100));
    }
    throw new Error(`${kind} did not finish`);
  };

  // 4. A file job: digests must equal Node's.
  const fh = await run('file_hash', { inputs: [media], algorithms: ['sha256'] });
  const res = await engine('job.results', { jobId: fh.id, limit: 50 });
  const items = res.ok ? res.value.items : [];
  const wrong = items.filter((it) => it.digests.sha256 !== createHash('sha256').update(readFileSync(it.path)).digest('hex'));
  check('file_hash: 6 files, digests match Node crypto', fh.state === 'completed' && items.length === 6 && wrong.length === 0,
    `${items.length} items, ${wrong.length} wrong`);

  // 5. Image decoding (JPEG, PNG, HEIC through libde265, AVIF through the dav1d plugin).
  const im = await run('image_scan', { inputs: [media] });
  const imgs = im.summary?.images ?? {};
  check('image_scan: 4 images analysed, no errors', im.state === 'completed' && imgs.analysed === 4 && !imgs.errors, JSON.stringify(imgs));

  // 6. Video decoding through FFmpeg (H.264, AV1).
  const vd = await run('video_scan', { inputs: [media] });
  const vids = vd.summary?.videos ?? {};
  check('video_scan: 2 videos analysed, no errors', vd.state === 'completed' && vids.analysed === 2 && !vids.errors, JSON.stringify(vids));

  // 7. Compute status works (GPU or a plain-language reason for CPU).
  const cs = await engine('compute.status');
  check('compute.status answers', cs.ok, cs.ok ? (cs.value.active ? `GPU: ${cs.value.device?.name}` : `CPU: ${cs.value.reason}`) : cs.error?.message);
} catch (e) {
  check('smoke test ran to the end', false, e.message);
} finally {
  await browser?.close().catch(() => {});
  try { execFileSync('taskkill', ['/PID', String(app.pid), '/T', '/F'], { stdio: 'ignore' }); } catch { /* already gone */ }
  await new Promise((r) => setTimeout(r, 1500));
  rmSync(work, { recursive: true, force: true, maxRetries: 5, retryDelay: 500 });
}

const failed = checks.filter((c) => !c.ok);
console.log(`\n${checks.length - failed.length}/${checks.length} checks passed`);
process.exit(failed.length ? 1 : 0);
