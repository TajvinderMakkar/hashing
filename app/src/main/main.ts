import { app, BrowserWindow, clipboard, dialog, ipcMain, Menu, net, protocol, session, shell } from 'electron';
import { existsSync, readFileSync } from 'node:fs';
import { readFile, writeFile } from 'node:fs/promises';
import { dirname, extname, join, normalize, resolve, sep } from 'node:path';
import { pathToFileURL } from 'node:url';
import {
  CHANNEL_ENGINE, CHANNEL_EVENT, CHANNEL_LICENSE, CHANNEL_NATIVE, CHANNEL_STATUS,
  engineMethods, nativeOps, type EngineMethod, type IpcResult, type LicenseStatusInfo, type NativeOp,
} from '../shared/ipc';
import { EngineError, EngineHost } from './engine-host';
import { activateFromText, createActivationRequest, guardLicense, removeInstalledLicense } from './license/license';
import { activateWithKey, checkOnlineRevocation } from './license/vps';
import { initLog, log, logFile } from './log';
import { buildReportHtml, renderPdf } from './report';
import * as fileTools from './filetools/service';
import { newReport, registerReport } from './job-report';

const CSP = [
  "default-src 'none'",
  "script-src 'self'",
  "style-src 'self'",
  // hv: is served only by our own protocol handler (app files and hv://thumb/<hex>).
  "img-src 'self' data: hv:",
  "font-src 'self'",
  "connect-src 'none'",
  "object-src 'none'",
  "base-uri 'none'",
  "form-action 'none'",
  "frame-ancestors 'none'",
].join('; ');

const isDev = !app.isPackaged;
const rendererRoot = resolve(__dirname, '..', 'renderer');

function enginePath(): string {
  if (!app.isPackaged && process.env.HV_ENGINE_PATH) return process.env.HV_ENGINE_PATH;
  if (app.isPackaged) return join(process.resourcesPath, 'engine', 'hashvault_engine.exe');
  // Development: the full build (with the optional CUDA backend) when present, else CPU-only.
  for (const preset of ['cuda', 'cpu']) {
    const p = resolve(__dirname, '..', '..', '..', 'engine', 'build', preset, 'Release', 'hashvault_engine.exe');
    if (existsSync(p)) return p;
  }
  return resolve(__dirname, '..', '..', '..', 'engine', 'build', 'cpu', 'Release', 'hashvault_engine.exe');
}

// Installed: resources\ (licences, release-info.json). Development: build\stage, written by build.ps1.
function resourcesDir(): string {
  return app.isPackaged ? process.resourcesPath : resolve(__dirname, '..', '..', '..', 'build', 'stage');
}

interface ReleaseInfo { development: boolean; distributor: { name: string; contact: string } | null; sourcePackage: string | null }
function releaseInfo(): ReleaseInfo {
  try {
    const j = JSON.parse(readFileSync(join(resourcesDir(), 'release-info.json'), 'utf8'));
    return { development: j.development !== false, distributor: j.distributor ?? null, sourcePackage: j.sourcePackage ?? null };
  } catch {
    // Not staged (running from a source checkout without build.ps1).
    return { development: true, distributor: null, sourcePackage: null };
  }
}

const LICENSE_FILES = { eula: 'EULA.txt', thirdParty: 'THIRD_PARTY_LICENSES.md', sourceOffer: 'SOURCE_OFFER.txt' } as const;

// Same folder the engine uses by default (%LOCALAPPDATA%\HashVault); HV_DATA_DIR isolates test runs.
const dataDir = process.env.HV_DATA_DIR || join(process.env.LOCALAPPDATA || join(app.getPath('home'), 'AppData', 'Local'), 'HashVault');
// Keep Chromium's own profile (cache, local storage) next to our data, not in Roaming.
app.setPath('userData', join(dataDir, 'electron'));
initLog(join(dataDir, 'logs'));

protocol.registerSchemesAsPrivileged([
  { scheme: 'hv', privileges: { standard: true, secure: true, supportFetchAPI: true, corsEnabled: false } },
]);

if (!app.requestSingleInstanceLock()) {
  app.quit();
}

const engine = new EngineHost({ exePath: enginePath(), dataDir: process.env.HV_DATA_DIR ? dataDir : undefined });
let win: BrowserWindow | null = null;

function ok<T>(value: T): IpcResult<T> {
  return { ok: true, value };
}
function fail(e: unknown): IpcResult<never> {
  if (e instanceof EngineError) return { ok: false, error: { message: e.message, kind: e.kind, code: e.code } };
  const msg = e instanceof Error ? e.message : String(e);
  return { ok: false, error: { message: msg, kind: 'Error' } };
}

// Thumbnails the engine wrote for analysed images: hv://thumb/<pixel sha-256 hex>.
// Only a strict 64-hex name is accepted, so the path cannot leave the thumbs folder.
const thumbsRoot = resolve(dataDir, 'thumbs');
async function serveThumb(pathname: string): Promise<Response> {
  const m = /^\/([0-9a-f]{64})(?:\.webp)?$/.exec(pathname);
  if (!m) return new Response('Not found', { status: 404 });
  const hex = m[1]!;
  const file = join(thumbsRoot, hex.slice(0, 2), hex + '.webp');
  if (!file.startsWith(thumbsRoot + sep) || !existsSync(file)) return new Response('Not found', { status: 404 });
  try {
    const body = await readFile(file);
    return new Response(body, {
      status: 200,
      headers: { 'Content-Type': 'image/webp', 'X-Content-Type-Options': 'nosniff', 'Cache-Control': 'private, max-age=86400, immutable' },
    });
  } catch {
    return new Response('Not found', { status: 404 });
  }
}

function serveApp(): void {
  protocol.handle('hv', async (req) => {
    const url = new URL(req.url);
    if (url.host === 'thumb') return serveThumb(url.pathname);
    if (url.host !== 'app') return new Response('Not found', { status: 404 });
    let rel = decodeURIComponent(url.pathname);
    if (rel === '/' || rel === '') rel = '/index.html';
    const file = normalize(join(rendererRoot, rel));
    if (!file.startsWith(rendererRoot + sep) || !existsSync(file)) return new Response('Not found', { status: 404 });
    const res = await net.fetch(pathToFileURL(file).toString());
    const headers = new Headers(res.headers);
    headers.set('Content-Security-Policy', CSP);
    headers.set('X-Content-Type-Options', 'nosniff');
    const types: Record<string, string> = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.css': 'text/css', '.woff2': 'font/woff2', '.svg': 'image/svg+xml', '.png': 'image/png' };
    const t = types[extname(file).toLowerCase()];
    if (t) headers.set('Content-Type', t);
    return new Response(res.body, { status: res.status, headers });
  });
}

function lockDown(): void {
  const ses = session.defaultSession;
  ses.setPermissionRequestHandler((_wc, _perm, cb) => cb(false));
  ses.setPermissionCheckHandler(() => false);
  ses.webRequest.onBeforeRequest((details, cb) => {
    // The app never talks to the network.
    const u = details.url;
    cb({ cancel: !(u.startsWith('hv://') || u.startsWith('devtools://') || u.startsWith('data:') || u.startsWith('file://')) });
  });
  app.on('web-contents-created', (_e, wc) => {
    wc.setWindowOpenHandler(() => ({ action: 'deny' }));
    wc.on('will-navigate', (e, url) => {
      if (!url.startsWith('hv://app/')) e.preventDefault();
    });
    wc.on('will-attach-webview', (e) => e.preventDefault());
  });
}

function createWindow(): void {
  win = new BrowserWindow({
    width: 1440,
    height: 920,
    minWidth: 1024,
    minHeight: 700,
    show: false,
    title: 'HashVault',
    backgroundColor: '#F7F8FA',
    autoHideMenuBar: true,
    webPreferences: {
      preload: join(__dirname, '..', 'preload', 'preload.cjs'),
      contextIsolation: true,
      sandbox: true,
      nodeIntegration: false,
      webSecurity: true,
      spellcheck: false,
      devTools: isDev,
    },
  });
  if (!isDev) {
    win.webContents.on('devtools-opened', () => win?.webContents.closeDevTools());
    win.webContents.on('before-input-event', (e, input) => {
      const k = input.key.toLowerCase();
      if (k === 'f12' || ((input.control || input.meta) && input.shift && (k === 'i' || k === 'j' || k === 'c'))) {
        e.preventDefault();
      }
    });
  }
  win.once('ready-to-show', () => win?.show());
  win.on('focus', () => {
    void checkAndNotifyLicense();
    triggerOnlineRevocationCheck();
  });
  win.on('closed', () => (win = null));
  void win.loadURL('hv://app/index.html');
}

function send(channel: string, payload: unknown): void {
  if (win && !win.isDestroyed()) win.webContents.send(channel, payload);
}

let lastLicenseSig = '';
let lastOnlineCheckMs = 0;

function triggerOnlineRevocationCheck(force = false): void {
  const now = Date.now();
  if (!force && now - lastOnlineCheckMs < 60_000) return;
  lastOnlineCheckMs = now;
  void checkOnlineRevocation(dataDir, app.getVersion()).then((revoked) => {
    if (revoked) checkAndNotifyLicense();
  });
}

function checkAndNotifyLicense(): LicenseStatusInfo {
  const s = guardLicense({ dataDir, appVersion: app.getVersion() });
  const sig = `${s.ok}:${s.code}:${s.license?.licenseId ?? ''}:${s.license?.remainingDays ?? ''}`;
  if (sig !== lastLicenseSig) {
    lastLicenseSig = sig;
    if (!s.ok) fileTools.cancel();
    send(CHANNEL_LICENSE, s);
  }
  return s;
}

function requireLicensed(requiredFeature?: string): LicenseStatusInfo {
  const s = guardLicense({ dataDir, appVersion: app.getVersion(), requiredFeature });
  if (!s.ok) {
    if (s.code !== 'FEATURE_LOCKED') checkAndNotifyLicense();
    throw new EngineError(`${s.message} [${s.code}]`, 'LicenseRequired');
  }
  return s;
}

const UNLICENSED_ENGINE_METHODS = new Set<EngineMethod>(['engine.info', 'engine.health', 'algorithms.list', 'settings.get']);
const UNLICENSED_NATIVE_OPS = new Set<NativeOp>([
  'license.status', 'license.request', 'license.exportRequest',
  'license.activateKey', 'license.importFile', 'license.importText', 'license.clear',
  'app.info', 'clipboard.write', 'shell.openLogs', 'shell.openLicense',
]);

function featureForEngine(method: EngineMethod, params: any): string | undefined {
  if (method === 'hash.text') return 'hash';
  if (method === 'job.start') {
    switch (params?.kind) {
      case 'file_hash':
      case 'library_import':
        return 'hash';
      case 'verify_expected':
      case 'verify_manifest':
        return 'verify';
      case 'compare':
        return 'compare';
      case 'image_scan':
        return 'image';
      case 'video_scan':
        return 'video';
    }
  }
  if (method.startsWith('similarity.')) return 'image';
  if (method.startsWith('video.')) return 'video';
  return undefined;
}

function featureForNative(op: NativeOp, params: any): string | undefined {
  if (op === 'tools.run') {
    if (params?.action === 'merkle') return 'merkle';
    if (params?.action === 'compare') return 'compare';
    return 'tools';
  }
  if (op === 'tools.save') return params?.kind === 'pdf' ? 'pdf' : 'export';
  if (op.startsWith('tools.')) return 'tools';
  if (op === 'export.save') return 'export';
  if (op === 'report.pdf') return 'pdf';
  return undefined;
}

function trustedSender(e: Electron.IpcMainInvokeEvent): boolean {
  const url = e.senderFrame?.url ?? '';
  return url.startsWith('hv://app/') && e.sender === win?.webContents;
}

// Reports made by File Tools on this computer, for "Trace report".
const reportRegistry = join(dataDir, 'report-registry.json');

// Settings -> Hashing & reports. A Merkle root is only computed after the user allows it there.
async function hashingSettings(): Promise<{ allowMerkle: boolean; reportMetadata: boolean }> {
  const s = await engine.call<{ hashing?: { allowMerkle?: unknown; reportMetadata?: unknown } }>('settings.get');
  return { allowMerkle: s.hashing?.allowMerkle === true, reportMetadata: s.hashing?.reportMetadata !== false };
}
const MERKLE_OFF = 'Merkle root is turned off. Allow it first in Settings → Hashing & reports.';

async function runFileTool(params: any): Promise<unknown> {
  const prefs = await hashingSettings();
  if (params.action === 'merkle' && !prefs.allowMerkle) throw new Error(MERKLE_OFF);
  params.options = { ...params.options, masterHash: prefs.allowMerkle, metadata: prefs.reportMetadata };
  if (params.action !== 'chain-verify') return fileTools.run(params.action, params.indexes, params.options);
  const r = await dialog.showOpenDialog(win!, { properties: ['openFile'], filters: [{ name: 'Audit chain', extensions: ['json'] }] });
  if (r.canceled || !r.filePaths[0]) return null;
  let data: unknown;
  try {
    data = JSON.parse(await readFile(r.filePaths[0], 'utf8'));
  } catch {
    throw new Error('This is not an audit chain file.');
  }
  return fileTools.run(params.action, params.indexes, params.options, data);
}

async function handleNative(op: NativeOp, params: any): Promise<unknown> {
  switch (op) {
    case 'tools.add':
      return fileTools.add(params.paths);
    case 'tools.list':
      return fileTools.list();
    case 'tools.clear':
      return fileTools.clear();
    case 'tools.run':
      return runFileTool(params);
    case 'tools.status':
      return fileTools.status();
    case 'tools.cancel':
      return fileTools.cancel();
    case 'tools.text':
      return fileTools.text(params);
    case 'tools.info':
      return fileTools.info();
    case 'tools.save': {
      const lic = requireLicensed(params?.kind === 'pdf' ? 'pdf' : 'export');
      return fileTools.save(params.kind, {
        registry: reportRegistry,
        printPdf: renderPdf,
        license: lic.license ? { licenseId: lic.license.licenseId, customer: lic.license.customer, expiresAt: lic.license.expiresAt } : null,
        ask: async (name, ext) => {
          const r = await dialog.showSaveDialog(win!, { defaultPath: name, filters: [{ name: ext.toUpperCase(), extensions: [ext] }] });
          return r.canceled || !r.filePath ? null : r.filePath;
        },
      });
    }
    case 'tools.trace': {
      const r = await dialog.showOpenDialog(win!, { properties: ['openFile'], filters: [{ name: 'HashVault report', extensions: ['pdf', 'csv', 'html'] }] });
      return r.canceled || !r.filePaths[0] ? null : fileTools.trace(r.filePaths[0], reportRegistry);
    }
    case 'dialog.open': {
      const props: Electron.OpenDialogOptions['properties'] = params.kind === 'folder' ? ['openDirectory'] : ['openFile'];
      if (params.multi) props.push('multiSelections');
      const filters =
        params.kind === 'manifest'
          ? [{ name: 'Checksum files', extensions: ['sha256', 'sha512', 'sha1', 'md5', 'sfv', 'b3', 'txt', 'csv', 'hashdeep', 'sum', 'sums'] }, { name: 'All files', extensions: ['*'] }]
          : params.kind === 'library'
            ? [{ name: 'Hash lists and NSRL RDS', extensions: ['db', 'sqlite', 'txt', 'csv', 'md5', 'sha1', 'sha256', 'hashdeep'] }, { name: 'All files', extensions: ['*'] }]
            : undefined;
      const r = await dialog.showOpenDialog(win!, { title: params.title, properties: props, filters });
      return r.canceled ? [] : r.filePaths;
    }
    case 'export.save': {
      const ext = { csv: 'csv', json: 'json', checksum: params.algorithm ?? 'sha256', dfxml: 'xml' }[params.format as string]!;
      const r = await dialog.showSaveDialog(win!, {
        defaultPath: params.suggestedName.replace(/[\\/:*?"<>|]/g, '_') + '.' + ext,
        filters: [{ name: params.format.toUpperCase(), extensions: [ext] }],
      });
      if (r.canceled || !r.filePath) return null;
      const written = await engine.call('export.write', { jobId: params.jobId, format: params.format, algorithm: params.algorithm, path: r.filePath }, 600_000);
      await registerReport(engine, params.jobId, await newReport(reportRegistry), r.filePath, reportRegistry);
      return written;
    }
    case 'report.pdf': {
      const lic = requireLicensed('pdf');
      const stamp = await newReport(reportRegistry);
      const r = await dialog.showSaveDialog(win!, {
        defaultPath: stamp.id + '.pdf',
        filters: [{ name: 'PDF', extensions: ['pdf'] }],
      });
      if (r.canceled || !r.filePath) return null;
      const repLic = lic.license ? { licenseId: lic.license.licenseId, customer: lic.license.customer, expiresAt: lic.license.expiresAt } : undefined;
      const pdf = await renderPdf(await buildReportHtml(engine, params.jobId, stamp, (await hashingSettings()).reportMetadata, repLic), stamp.id, repLic?.licenseId ?? '');
      await writeFile(r.filePath, pdf);
      await registerReport(engine, params.jobId, stamp, r.filePath, reportRegistry);
      log('info', 'report.pdf', { jobId: params.jobId, path: r.filePath, bytes: pdf.length });
      return { path: r.filePath, bytes: pdf.length };
    }
    case 'clipboard.write':
      clipboard.writeText(params.text);
      return true;
    case 'shell.showItem':
      if (!existsSync(params.path)) throw new Error('That file or folder no longer exists.');
      shell.showItemInFolder(params.path);
      return true;
    case 'shell.openLogs': {
      const err = await shell.openPath(dirname(logFile()));
      if (err) throw new Error(err);
      return true;
    }
    case 'shell.openLicense': {
      const file = join(resourcesDir(), 'licenses', LICENSE_FILES[params.doc as keyof typeof LICENSE_FILES]);
      if (!existsSync(file)) throw new Error('The licence files are installed with HashVault; this copy was not built with build.ps1.');
      const err = await shell.openPath(file);
      if (err) throw new Error(err);
      return true;
    }
    case 'app.info':
      return {
        version: app.getVersion(),
        release: releaseInfo(),
        electron: process.versions.electron,
        chrome: process.versions.chrome,
        node: process.versions.node,
        dataDir,
        appLog: logFile(),
        engineStatus: engine.getStatus(),
      };
    case 'engine.restart':
      engine.restart();
      return true;
    case 'license.status':
      return checkAndNotifyLicense();
    case 'license.request':
      return createActivationRequest(app.getVersion());
    case 'license.activateKey': {
      const { status } = await activateWithKey(params.key, dataDir, app.getVersion());
      lastLicenseSig = `${status.ok}:${status.code}:${status.license?.licenseId ?? ''}:${status.license?.remainingDays ?? ''}`;
      send(CHANNEL_LICENSE, status);
      log('info', 'license.activate_key', { ok: status.ok, code: status.code, licenseId: status.license?.licenseId });
      return status;
    }
    case 'license.exportRequest': {
      const req = createActivationRequest(app.getVersion());
      const r = await dialog.showSaveDialog(win!, {
        defaultPath: `HashVault-${req.displayId}.hvreq`,
        filters: [{ name: 'HashVault Activation Request', extensions: ['hvreq', 'txt'] }],
      });
      if (r.canceled || !r.filePath) return null;
      await writeFile(r.filePath, req.requestBlob + '\n', 'utf8');
      return { path: r.filePath, displayId: req.displayId };
    }
    case 'license.importFile': {
      const r = await dialog.showOpenDialog(win!, {
        title: 'Select HashVault License File',
        properties: ['openFile'],
        filters: [{ name: 'HashVault License', extensions: ['lic', 'json', 'txt'] }, { name: 'All files', extensions: ['*'] }],
      });
      if (r.canceled || !r.filePaths[0]) return null;
      const raw = await readFile(r.filePaths[0], 'utf8');
      const status = activateFromText(raw, { dataDir, appVersion: app.getVersion() });
      lastLicenseSig = `${status.ok}:${status.code}:${status.license?.licenseId ?? ''}:${status.license?.remainingDays ?? ''}`;
      send(CHANNEL_LICENSE, status);
      log('info', 'license.import_file', { ok: status.ok, code: status.code, licenseId: status.license?.licenseId });
      return status;
    }
    case 'license.importText': {
      const status = activateFromText(params.text, { dataDir, appVersion: app.getVersion() });
      lastLicenseSig = `${status.ok}:${status.code}:${status.license?.licenseId ?? ''}:${status.license?.remainingDays ?? ''}`;
      send(CHANNEL_LICENSE, status);
      log('info', 'license.import_text', { ok: status.ok, code: status.code, licenseId: status.license?.licenseId });
      return status;
    }
    case 'license.clear': {
      removeInstalledLicense(dataDir);
      const status = checkAndNotifyLicense();
      log('info', 'license.clear', { code: status.code });
      return status;
    }
  }
}

function registerIpc(): void {
  ipcMain.handle(CHANNEL_ENGINE, async (e, method: unknown, params: unknown) => {
    if (!trustedSender(e)) return fail(new Error('Rejected: untrusted sender'));
    if (typeof method !== 'string' || !Object.hasOwn(engineMethods, method)) {
      log('warn', 'ipc.rejected_method', { method: String(method).slice(0, 100) });
      return fail(new EngineError('Unknown operation.', 'InvalidArgument'));
    }
    const schema = engineMethods[method as EngineMethod];
    const parsed = schema.safeParse(params ?? {});
    if (!parsed.success) {
      log('warn', 'ipc.invalid_params', { method, issues: parsed.error.issues.slice(0, 5).map((i) => `${i.path.join('.')}: ${i.message}`) });
      return fail(new EngineError('The request was not valid: ' + parsed.error.issues[0]?.message, 'InvalidArgument'));
    }
    try {
      const allowWhenLocked = UNLICENSED_ENGINE_METHODS.has(method as EngineMethod)
        || (method === 'settings.set' && (parsed.data as { key?: string }).key === 'ui');
      if (!allowWhenLocked) {
        requireLicensed(featureForEngine(method as EngineMethod, parsed.data));
      }
      const job = parsed.data as { kind?: string; params?: { piecewiseBlockSize?: number } };
      if (method === 'job.start' && job.kind === 'file_hash' && job.params?.piecewiseBlockSize) {
        if (!allowWhenLocked) requireLicensed('merkle');
        if (!(await hashingSettings()).allowMerkle) return fail(new EngineError(MERKLE_OFF, 'InvalidArgument'));
      }
      const timeout = method === 'fs.probe' || method === 'compute.selftest' ? 600_000 : 120_000;
      return ok(await engine.call(method, parsed.data, timeout));
    } catch (err) {
      return fail(err);
    }
  });

  ipcMain.handle(CHANNEL_NATIVE, async (e, op: unknown, params: unknown) => {
    if (!trustedSender(e)) return fail(new Error('Rejected: untrusted sender'));
    if (typeof op !== 'string' || !Object.hasOwn(nativeOps, op)) {
      log('warn', 'ipc.rejected_op', { op: String(op).slice(0, 100) });
      return fail(new EngineError('Unknown operation.', 'InvalidArgument'));
    }
    const parsed = nativeOps[op as NativeOp].safeParse(params ?? {});
    if (!parsed.success) {
      log('warn', 'ipc.invalid_params', { op, issues: parsed.error.issues.slice(0, 5).map((i) => i.message) });
      return fail(new EngineError('The request was not valid: ' + parsed.error.issues[0]?.message, 'InvalidArgument'));
    }
    try {
      if (!UNLICENSED_NATIVE_OPS.has(op as NativeOp)) {
        requireLicensed(featureForNative(op as NativeOp, parsed.data));
      }
      return ok(await handleNative(op as NativeOp, parsed.data));
    } catch (err) {
      log('error', 'native.failed', { op, error: (err as Error).message });
      return fail(err);
    }
  });
}

app.on('second-instance', () => {
  if (win) {
    if (win.isMinimized()) win.restore();
    win.focus();
  }
});

app.whenReady().then(() => {
  log('info', 'app.start', { version: app.getVersion(), electron: process.versions.electron, dev: isDev });
  Menu.setApplicationMenu(null);
  lockDown();
  serveApp();
  registerIpc();
  engine.on('event', (ev) => send(CHANNEL_EVENT, ev));
  engine.on('status', (s) => send(CHANNEL_STATUS, s));
  engine.start();
  createWindow();
  setInterval(() => { checkAndNotifyLicense(); }, 60_000);
  triggerOnlineRevocationCheck(true);
  setInterval(() => triggerOnlineRevocationCheck(true), 15 * 60_000);
});

let quitting = false;
app.on('before-quit', (e) => {
  if (quitting) return;
  e.preventDefault();
  quitting = true;
  void engine.stop().finally(() => app.quit());
});

app.on('window-all-closed', () => app.quit());

process.on('uncaughtException', (err) => log('error', 'main.uncaught', { error: err.stack ?? String(err) }));
process.on('unhandledRejection', (err) => log('error', 'main.unhandled_rejection', { error: String(err) }));
