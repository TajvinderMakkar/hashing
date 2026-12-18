import { test } from 'node:test';
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createRequire } from 'node:module';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import esbuild from 'esbuild';

const here = dirname(fileURLToPath(import.meta.url));
const appDir = resolve(here, '..', '..');
const repoDir = resolve(appDir, '..');
const require = createRequire(import.meta.url);

const scratch = mkdtempSync(join(tmpdir(), 'hv-lic-unit-'));
process.env.HV_DATA_DIR = scratch;
process.env.HV_HWID_ADDON = join(appDir, 'native', 'hv_hwid.node');
process.env.HV_REVOCATIONS_PATH = join(appDir, 'data', 'revocations.json');
const bundleEntry = join(scratch, 'entry.ts');
writeFileSync(bundleEntry, `export * from ${JSON.stringify(join(appDir, 'src', 'main', 'license', 'license.ts'))};\nexport * from ${JSON.stringify(join(appDir, 'src', 'main', 'license', 'vps.ts'))};\n`, 'utf8');
const bundleOut = join(scratch, 'license.cjs');
esbuild.buildSync({
  entryPoints: [bundleEntry],
  bundle: true,
  platform: 'node',
  target: 'node22',
  format: 'cjs',
  outfile: bundleOut,
});
const licMod = require(bundleOut);
const addon = require(join(appDir, 'native', 'hv_hwid.node'));
const { signPayload, signRevocations, readPrivateKey } = require(join(repoDir, 'tools', 'license', 'lib.js'));
const vpsStore = require(join(repoDir, 'tools', 'vps-license-server', 'store.js'));
const { createServer } = require(join(repoDir, 'tools', 'vps-license-server', 'server.js'));

const privKey = readPrivateKey();

function issueDirect(overrides = {}, days = 30) {
  const req = licMod.createActivationRequest('0.1.0');
  const reqFile = join(scratch, 'req.hvreq');
  const licFile = join(scratch, 'out.lic');
  writeFileSync(reqFile, req.requestBlob, 'utf8');
  execFileSync(process.execPath, [
    join(repoDir, 'tools', 'license', 'issue.js'),
    '--req', reqFile,
    '--id', overrides.licenseId || 'HV-TEST-0001',
    '--customer', overrides.customer || 'Test Forensics',
    ...(days === null ? ['--perpetual'] : ['--days', String(days)]),
    '--plain',
    '--out', licFile,
  ], { cwd: repoDir, encoding: 'utf8' });
  const parsed = JSON.parse(readFileSync(licFile, 'utf8'));
  if (Object.keys(overrides).length > 0) {
    Object.assign(parsed.payload, overrides);
    parsed.sig = signPayload(parsed.payload, privKey);
  }
  return parsed;
}

test.after(() => {
  rmSync(scratch, { recursive: true, force: true });
});

test('native hv_hwid.node detects OS SSD and physical MACs strictly', () => {
  const snap = addon.snapshot();
  assert.equal(snap.ssdPresent, true);
  assert.ok(snap.macCount >= 1);
  assert.equal(snap.ssdH.length, 64);
  assert.equal(addon.strictCheck(snap.ssdH, snap.macH, snap.hwid).code, 'OK');
  assert.equal(addon.strictCheck('0'.repeat(64), snap.macH, snap.hwid).code, 'SSD_CHANGED');
  assert.equal(addon.strictCheck(snap.ssdH, ['0'.repeat(64)], snap.hwid).code, 'MAC_CHANGED');
  // One matching MAC inside a multi-MAC set still passes.
  assert.equal(addon.strictCheck(snap.ssdH, ['0'.repeat(64), snap.macH[0]], snap.hwid).code, 'OK');
});

test('NO_LICENSE when no license file exists', () => {
  const dataDir = mkdtempSync(join(scratch, 'd-empty-'));
  const st = licMod.guardLicense({ dataDir, appVersion: '0.1.0' });
  assert.equal(st.ok, false);
  assert.equal(st.code, 'NO_LICENSE');
  assert.match(st.machineId, /^HV-/);
});

test('time-limited license activates, reports remainingDays, and expires after period', () => {
  const dataDir = mkdtempSync(join(scratch, 'd-exp-'));
  const lic = issueDirect({ licenseId: 'HV-EXP-1' }, 30);
  const act = licMod.activateFromText(JSON.stringify(lic), { dataDir, appVersion: '0.1.0' });
  assert.equal(act.ok, true);
  assert.equal(act.license.customer, 'Test Forensics');
  assert.ok(act.license.remainingDays >= 29 && act.license.remainingDays <= 30);

  const futureMs = Date.now() + 31 * 86_400_000;
  const expired = licMod.guardLicense({ dataDir, appVersion: '0.1.0', nowMs: futureMs });
  assert.equal(expired.ok, false);
  assert.equal(expired.code, 'EXPIRED');
});

test('perpetual license has null expiresAt and remainingDays', () => {
  const dataDir = mkdtempSync(join(scratch, 'd-perp-'));
  const lic = issueDirect({ licenseId: 'HV-PERP-1' }, null);
  const act = licMod.activateFromText(JSON.stringify(lic), { dataDir, appVersion: '0.1.0' });
  assert.equal(act.ok, true);
  assert.equal(act.license.expiresAt, null);
  assert.equal(act.license.remainingDays, null);
});

test('rejects tampered signature, wrong product, major upgrade, and locked features', () => {
  const dataDir = mkdtempSync(join(scratch, 'd-sec-'));
  const lic = issueDirect({ licenseId: 'HV-SEC-1', features: ['hash'] });

  const tampered = structuredClone(lic);
  tampered.payload.customer = 'Cracker';
  assert.equal(licMod.validateLicenseObject(tampered, { dataDir, appVersion: '0.1.0' }).code, 'BAD_SIGNATURE');

  const wrongProd = issueDirect({ product: 'OtherTool' });
  assert.equal(licMod.validateLicenseObject(wrongProd, { dataDir, appVersion: '0.1.0' }).code, 'WRONG_PRODUCT');

  assert.equal(licMod.validateLicenseObject(lic, { dataDir, appVersion: '2.0.0' }).code, 'UPGRADE');
  assert.equal(licMod.validateLicenseObject(lic, { dataDir, appVersion: '0.1.0', requiredFeature: 'pdf' }).code, 'FEATURE_LOCKED');
});

test('strictly rejects SSD_CHANGED and MAC_CHANGED', () => {
  const dataDir = mkdtempSync(join(scratch, 'd-hw-'));
  const badSsd = issueDirect({ ssdH: 'f'.repeat(64) });
  assert.equal(licMod.validateLicenseObject(badSsd, { dataDir, appVersion: '0.1.0' }).code, 'SSD_CHANGED');

  const badMac = issueDirect({ macH: ['e'.repeat(64)] });
  assert.equal(licMod.validateLicenseObject(badMac, { dataDir, appVersion: '0.1.0' }).code, 'MAC_CHANGED');
});

test('clock rollback triggers CLOCK_TAMPERED even for small rollbacks (1 hour)', () => {
  const dataDir = mkdtempSync(join(scratch, 'd-clk-'));
  const lic = issueDirect({ licenseId: 'HV-CLK-1' }, 365);
  const now = Date.now();
  assert.equal(licMod.activateFromText(JSON.stringify(lic), { dataDir, appVersion: '0.1.0', nowMs: now }).ok, true);
  // Jump backwards 1 hour -> blocked (cannot loop around expiry by turning off net + rolling clock back)
  const rolled1h = licMod.guardLicense({ dataDir, appVersion: '0.1.0', nowMs: now - 3600_000 });
  assert.equal(rolled1h.ok, false);
  assert.equal(rolled1h.code, 'CLOCK_TAMPERED');
});

test('revocation list blocks revoked IDs and fails closed if tampered', () => {
  const dataDir = mkdtempSync(join(scratch, 'd-rev-'));
  const lic = issueDirect({ licenseId: 'HV-REV-99' }, 365);
  const revFile = join(scratch, 'rev.json');
  const revDoc = { epoch: 2, ids: ['HV-REV-99'], updatedAt: new Date().toISOString() };
  revDoc.sig = signRevocations(revDoc, privKey);
  writeFileSync(revFile, JSON.stringify(revDoc), 'utf8');

  const r1 = licMod.validateLicenseObject(lic, { dataDir, appVersion: '0.1.0', revocationsPath: revFile });
  assert.equal(r1.ok, false);
  assert.equal(r1.code, 'REVOKED');

  revDoc.ids = []; // tamper without re-signing
  writeFileSync(revFile, JSON.stringify(revDoc), 'utf8');
  const r2 = licMod.validateLicenseObject(lic, { dataDir, appVersion: '0.1.0', revocationsPath: revFile });
  assert.equal(r2.ok, false);
  assert.equal(r2.code, 'REVOCATION_CORRUPT');
});

test('VPS license server activates key with time period, blocks second PC, and propagates revocation', async () => {
  const vpsDb = join(scratch, 'vps-keys.json');
  const srv = createServer({ dbFile: vpsDb, privKey, quiet: true });
  await new Promise((resolve) => srv.listen(0, '127.0.0.1', resolve));
  const { port } = srv.address();
  process.env.HV_LICENSE_SERVER = `http://127.0.0.1:${port}`;

  try {
    const rec = vpsStore.createKey({ customer: 'VPS Buyer', plan: 'pro', days: 45 }, vpsDb);
    assert.match(rec.key, /^HVK-/);
    const dataDir = mkdtempSync(join(scratch, 'd-vps-'));

    await assert.rejects(() => licMod.activateWithKey('HVK-0000-0000-0000-0000', dataDir, '0.1.0'), /not found/);

    const act = await licMod.activateWithKey(rec.key, dataDir, '0.1.0');
    assert.equal(act.status.ok, true);
    assert.equal(act.status.license.customer, 'VPS Buyer');
    assert.ok(act.status.license.remainingDays >= 44 && act.status.license.remainingDays <= 45);
    const firstExp = act.status.license.expiresAt;

    // Re-activating same key on same PC succeeds and keeps original expiry.
    const act2 = await licMod.activateWithKey(rec.key, dataDir, '0.1.0');
    assert.equal(act2.status.ok, true);
    assert.equal(act2.status.license.expiresAt, firstExp);

    // Same key from another PC (different SSD/MAC) is rejected with 403 KEY_ALREADY_USED.
    const otherBlob = 'HVREQ1:' + Buffer.from(JSON.stringify({
      v: 1, product: 'HashVault', displayId: 'HV-OTHER-00000-00000',
      hwid: 'a'.repeat(64), ssdH: 'b'.repeat(64), macH: ['c'.repeat(64)],
    })).toString('base64');
    const otherRes = await fetch(`http://127.0.0.1:${port}/api/activate`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ key: rec.key, requestBlob: otherBlob }),
    });
    assert.equal(otherRes.status, 403);
    const otherBody = await otherRes.json();
    assert.equal(otherBody.code, 'KEY_ALREADY_USED');

    // Revoking on VPS causes checkOnlineRevocation to lock & block offline re-import too.
    const portableLic = JSON.stringify(vpsStore.exportLicenseObject({ target: rec.key }, { dbFile: vpsDb, privKey }).license);
    vpsStore.revokeKeyOrId(rec.key, { dbFile: vpsDb });
    const revSt = await licMod.checkOnlineRevocation(dataDir, '0.1.0');
    assert.ok(revSt);
    assert.equal(revSt.ok, false);
    assert.equal(revSt.code, 'REVOKED');
    assert.equal(licMod.activateFromText(portableLic, { dataDir, appVersion: '0.1.0' }).code, 'REVOKED');
  } finally {
    delete process.env.HV_LICENSE_SERVER;
    await new Promise((resolve) => srv.close(resolve));
  }
});

test('all 4 plans enforce distinct feature tiers and VPS exportLicenseFile writes valid .lic files', () => {
  const vpsDb = join(scratch, 'vps-plans.json');
  const exportsDir = join(scratch, 'vps-exports');
  const req = licMod.createActivationRequest('0.1.0');

  // 1. Export directly from buyer request for each of the 4 plans
  const trialExp = vpsStore.exportLicenseFile(
    { requestInput: req.requestBlob, customer: 'Trial User', plan: 'trial', days: 14 },
    { dbFile: vpsDb, exportsDir, privKey },
  );
  const stdExp = vpsStore.exportLicenseFile(
    { requestInput: req.requestBlob, customer: 'Std User', plan: 'standard', days: 90 },
    { dbFile: vpsDb, exportsDir, privKey },
  );
  const proExp = vpsStore.exportLicenseFile(
    { requestInput: req.requestBlob, customer: 'Pro User', plan: 'pro', days: 365 },
    { dbFile: vpsDb, exportsDir, privKey },
  );
  const entExp = vpsStore.exportLicenseFile(
    { requestInput: req.requestBlob, customer: 'Ent User', plan: 'enterprise', perpetual: true },
    { dbFile: vpsDb, exportsDir, privKey },
  );

  const dataDir = mkdtempSync(join(scratch, 'd-plans-'));
  // Trial: hash/verify/tools allowed; compare/export/pdf/image/video/merkle blocked
  assert.equal(licMod.validateLicenseObject(trialExp.license, { dataDir, appVersion: '0.1.0', requiredFeature: 'hash' }).ok, true);
  assert.equal(licMod.validateLicenseObject(trialExp.license, { dataDir, appVersion: '0.1.0', requiredFeature: 'tools' }).ok, true);
  assert.equal(licMod.validateLicenseObject(trialExp.license, { dataDir, appVersion: '0.1.0', requiredFeature: 'export' }).code, 'FEATURE_LOCKED');
  assert.equal(licMod.validateLicenseObject(trialExp.license, { dataDir, appVersion: '0.1.0', requiredFeature: 'pdf' }).code, 'FEATURE_LOCKED');
  assert.equal(licMod.validateLicenseObject(trialExp.license, { dataDir, appVersion: '0.1.0', requiredFeature: 'image' }).code, 'FEATURE_LOCKED');

  // Standard: compare + export allowed; pdf/image/video/merkle blocked
  assert.equal(licMod.validateLicenseObject(stdExp.license, { dataDir, appVersion: '0.1.0', requiredFeature: 'compare' }).ok, true);
  assert.equal(licMod.validateLicenseObject(stdExp.license, { dataDir, appVersion: '0.1.0', requiredFeature: 'export' }).ok, true);
  assert.equal(licMod.validateLicenseObject(stdExp.license, { dataDir, appVersion: '0.1.0', requiredFeature: 'pdf' }).code, 'FEATURE_LOCKED');
  assert.equal(licMod.validateLicenseObject(stdExp.license, { dataDir, appVersion: '0.1.0', requiredFeature: 'video' }).code, 'FEATURE_LOCKED');

  // Pro & Enterprise: all features allowed, and exported .lic file activates cleanly
  assert.equal(licMod.validateLicenseObject(proExp.license, { dataDir, appVersion: '0.1.0', requiredFeature: 'pdf' }).ok, true);
  assert.equal(licMod.validateLicenseObject(proExp.license, { dataDir, appVersion: '0.1.0', requiredFeature: 'merkle' }).ok, true);
  assert.equal(licMod.validateLicenseObject(entExp.license, { dataDir, appVersion: '2.0.0', requiredFeature: 'video' }).ok, true);

  // Re-export by existing key and import the written .lic file
  const reExport = vpsStore.exportLicenseFile({ target: proExp.key }, { dbFile: vpsDb, exportsDir, privKey });
  const imported = licMod.activateFromText(readFileSync(reExport.filePath, 'utf8'), { dataDir, appVersion: '0.1.0' });
  assert.equal(imported.ok, true);
  assert.equal(imported.license.plan, 'pro');
});

test('Admin Web Portal serves /admin, requires auth cookie, creates/extends/exports/resets/revokes keys', async () => {
  const vpsDb = join(scratch, 'portal-keys.json');
  const eventsFile = join(scratch, 'portal-events.jsonl');
  const adminFile = join(scratch, 'portal-admin.json');
  const { setAdminPassword } = require(join(repoDir, 'tools', 'vps-license-server', 'auth.js'));
  setAdminPassword('portal-secret-123', adminFile);

  const srv = createServer({ dbFile: vpsDb, eventsFile, adminFile, privKey, quiet: true });
  await new Promise((resolve) => srv.listen(0, '127.0.0.1', resolve));
  const { port } = srv.address();
  const base = `http://127.0.0.1:${port}`;

  try {
    const pageRes = await fetch(`${base}/admin`);
    assert.equal(pageRes.status, 200);
    assert.match(await pageRes.text(), /HashVault License Portal/);

    // Unauthenticated overview must return 401
    const unauth = await fetch(`${base}/api/admin/overview`);
    assert.equal(unauth.status, 401);

    // Wrong password returns 401
    const badLogin = await fetch(`${base}/api/admin/login`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ password: 'wrong' }),
    });
    assert.equal(badLogin.status, 401);

    // Correct login issues signed HttpOnly cookie
    const okLogin = await fetch(`${base}/api/admin/login`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ password: 'portal-secret-123' }),
    });
    assert.equal(okLogin.status, 200);
    const cookie = okLogin.headers.get('set-cookie').split(';')[0];

    // Create key with offline request -> returns key + signed .lic
    const req = licMod.createActivationRequest('0.1.0');
    const created = await fetch(`${base}/api/admin/keys`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', Cookie: cookie },
      body: JSON.stringify({ customer: 'Portal Buyer', plan: 'standard', days: 30, requestBlob: req.requestBlob }),
    });
    assert.equal(created.status, 201);
    const createdJson = await created.json();
    assert.equal(createdJson.record.plan, 'standard');
    assert.equal(createdJson.license.v, 2);
    assert.ok(createdJson.license.ct);

    // Overview lists key + events
    const ov = await (await fetch(`${base}/api/admin/overview`, { headers: { Cookie: cookie } })).json();
    assert.equal(ov.counts.active, 1);
    assert.ok(ov.events.length >= 1);

    // Extend +30 days, export .lic, reset hardware, revoke, delete
    const ext = await fetch(`${base}/api/admin/extend`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', Cookie: cookie },
      body: JSON.stringify({ target: createdJson.record.key, addDays: 30 }),
    });
    assert.equal(ext.status, 200);
    assert.equal((await ext.json()).record.validityDays, 60);

    const exp = await fetch(`${base}/api/admin/export`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', Cookie: cookie },
      body: JSON.stringify({ target: createdJson.record.key }),
    });
    assert.equal(exp.status, 200);
    const expJson = await exp.json();
    assert.equal(expJson.license.v, 2);
    assert.ok(expJson.license.ct);

    const rst = await fetch(`${base}/api/admin/reset-hw`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', Cookie: cookie },
      body: JSON.stringify({ target: createdJson.record.key }),
    });
    assert.equal((await rst.json()).record.bound, null);

    const rev = await fetch(`${base}/api/admin/revoke`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', Cookie: cookie },
      body: JSON.stringify({ target: createdJson.record.key }),
    });
    assert.equal((await rev.json()).record.status, 'revoked');

    const del = await fetch(`${base}/api/admin/delete`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', Cookie: cookie },
      body: JSON.stringify({ target: createdJson.record.key }),
    });
    assert.equal(del.status, 200);
  } finally {
    await new Promise((resolve) => srv.close(resolve));
  }
});

test('encrypted .lic envelope and local AES-256-GCM storage hide all details and enforce Start Date', () => {
  const dataDir = mkdtempSync(join(scratch, 'd-enc-'));
  const req = licMod.createActivationRequest('0.1.0');
  const reqFile = join(scratch, 'enc.hvreq');
  const licFile = join(scratch, 'enc.lic');
  writeFileSync(reqFile, req.requestBlob, 'utf8');

  const futureStart = new Date(Date.now() + 5 * 86_400_000).toISOString().slice(0, 10);
  execFileSync(process.execPath, [
    join(repoDir, 'tools', 'license', 'issue.js'),
    '--req', reqFile,
    '--id', 'HV-ENC-1',
    '--customer', 'SecretBuyer',
    '--email', 'secret@example.com',
    '--org', 'CyberLab',
    '--start', futureStart,
    '--days', '30',
    '--out', licFile,
  ], { cwd: repoDir, encoding: 'utf8' });

  // Portable .lic file must be AES-256-GCM ciphertext (no plaintext customer/email/dates)
  const rawPortable = readFileSync(licFile, 'utf8');
  const portableJson = JSON.parse(rawPortable);
  assert.equal(portableJson.v, 2);
  assert.equal(portableJson.alg, 'aes-256-gcm+ed25519');
  assert.equal(rawPortable.includes('SecretBuyer'), false);
  assert.equal(rawPortable.includes('secret@example.com'), false);

  // Before start date -> NOT_YET_VALID
  const tooEarly = licMod.activateFromText(rawPortable, { dataDir, appVersion: '0.1.0' });
  assert.equal(tooEarly.ok, false);
  assert.equal(tooEarly.code, 'NOT_YET_VALID');

  // Inside start..expiry window -> activates & stores hardware-locked encrypted local license.lic
  const activeTime = Date.parse(`${futureStart}T12:00:00Z`);
  const okAct = licMod.activateFromText(rawPortable, { dataDir, appVersion: '0.1.0', nowMs: activeTime });
  assert.equal(okAct.ok, true);
  assert.equal(okAct.license.email, 'secret@example.com');
  assert.equal(okAct.license.organization, 'CyberLab');

  const onDisk = readFileSync(licMod.licenseFilePath(dataDir), 'utf8');
  const diskJson = JSON.parse(onDisk);
  assert.equal(diskJson.v, 2);
  assert.equal(diskJson.scope, 'local');
  assert.equal(onDisk.includes('SecretBuyer'), false);

  // After expiry -> exact support message
  const expired = licMod.guardLicense({ dataDir, appVersion: '0.1.0', nowMs: activeTime + 31 * 86_400_000 });
  assert.equal(expired.ok, false);
  assert.equal(expired.code, 'EXPIRED');
  assert.equal(expired.message, 'Your software license has expired. Please contact our support team to renew your license.');
});
