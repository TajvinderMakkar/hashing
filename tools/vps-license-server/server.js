#!/usr/bin/env node
// HashVault VPS License Server + Admin Web Portal (zero external npm dependencies).
const fs = require('node:fs');
const http = require('node:http');
const path = require('node:path');
const { createAuthManager } = require('./auth');
const {
  DATA_DIR, EVENTS_FILE, KEYS_FILE, PLAN_FEATURES,
  activateKey, appendEvent, checkLicenseStatus, createKey, deleteKey,
  exportLicenseObject, extendKey, loadDb, readEvents, readPrivateKey,
  resetHardwareBinding, revokeKeyOrId,
} = require('./store');

const PORT = Number(process.env.PORT || 4000);
const HOST = process.env.HOST || '0.0.0.0';
const ADMIN_TOKEN = process.env.HV_ADMIN_TOKEN || '';
const PORTAL_HTML_PATH = path.join(__dirname, 'portal.html');

function readJsonBody(req, maxBytes = 256 * 1024) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    let total = 0;
    req.on('data', (c) => {
      total += c.length;
      if (total > maxBytes) {
        req.destroy();
        reject(new Error('Request body too large'));
        return;
      }
      chunks.push(c);
    });
    req.on('end', () => {
      try {
        const text = Buffer.concat(chunks).toString('utf8').trim();
        resolve(text ? JSON.parse(text) : {});
      } catch {
        reject(new Error('Invalid JSON body'));
      }
    });
    req.on('error', reject);
  });
}

function sendJson(res, status, data, extraHeaders = {}) {
  const body = JSON.stringify(data);
  res.writeHead(status, {
    'Content-Type': 'application/json; charset=utf-8',
    'Content-Length': Buffer.byteLength(body),
    'Cache-Control': 'no-store',
    ...extraHeaders,
  });
  res.end(body);
}

function readTunnelUrl(dataDir) {
  try {
    const p = path.join(dataDir, 'tunnel_url.txt');
    if (fs.existsSync(p)) return fs.readFileSync(p, 'utf8').trim();
  } catch { /* ignore */ }
  return '';
}

function summarizeKeys(keys, nowMs = Date.now()) {
  const counts = { total: keys.length, active: 0, unused: 0, expiringSoon: 0, expired: 0, revoked: 0 };
  const enriched = keys.map((r) => {
    let effectiveStatus = 'unused';
    let remainingDays = null;
    if (r.status === 'revoked') {
      effectiveStatus = 'revoked';
      counts.revoked++;
    } else if (r.expiresAt && nowMs > Date.parse(r.expiresAt)) {
      effectiveStatus = 'expired';
      remainingDays = 0;
      counts.expired++;
    } else if (r.status === 'active' || r.bound) {
      effectiveStatus = 'active';
      counts.active++;
      if (r.expiresAt) {
        remainingDays = Math.max(0, Math.ceil((Date.parse(r.expiresAt) - nowMs) / 86_400_000));
        if (remainingDays <= 14) counts.expiringSoon++;
      }
    } else {
      effectiveStatus = 'unused';
      counts.unused++;
    }
    return { ...r, effectiveStatus, remainingDays };
  });
  enriched.sort((a, b) => Date.parse(b.createdAt || 0) - Date.parse(a.createdAt || 0));
  return { counts, keys: enriched };
}

function createServer({
  dbFile = KEYS_FILE,
  eventsFile = EVENTS_FILE,
  adminFile = path.join(path.dirname(dbFile), 'admin.json'),
  adminToken = ADMIN_TOKEN,
  privKey = readPrivateKey(),
  quiet = false,
} = {}) {
  const log = (...args) => { if (!quiet) console.log(new Date().toISOString(), ...args); };
  const auth = createAuthManager({ adminFile, adminToken });
  const dataDir = path.dirname(dbFile);

  return http.createServer(async (req, res) => {
    const url = new URL(req.url || '/', 'http://localhost');

    if (req.method === 'GET' && url.pathname === '/health') {
      const db = loadDb(dbFile);
      return sendJson(res, 200, { ok: true, service: 'hashvault-license-server', keys: Object.keys(db.keys).length });
    }

    if (req.method === 'GET' && (url.pathname === '/' || url.pathname === '/admin' || url.pathname === '/admin/')) {
      if (url.pathname === '/') {
        res.writeHead(302, { Location: '/admin' });
        return res.end();
      }
      const html = fs.readFileSync(PORTAL_HTML_PATH, 'utf8');
      res.writeHead(200, {
        'Content-Type': 'text/html; charset=utf-8',
        'Content-Length': Buffer.byteLength(html),
        'Cache-Control': 'no-store',
        'X-Frame-Options': 'DENY',
        'X-Content-Type-Options': 'nosniff',
        'Content-Security-Policy': "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src 'self' data:;",
      });
      return res.end(html);
    }

    if (req.method === 'POST' && url.pathname === '/api/activate') {
      try {
        const body = await readJsonBody(req);
        const result = activateKey(body, { dbFile, privKey });
        log('ACTIVATE', body.key || '-', result.ok ? `OK ${result.record.licenseId} (${result.record.customer})` : `FAIL ${result.code}`);
        appendEvent({
          type: result.ok ? 'activate.ok' : 'activate.fail',
          key: String(body.key || '').trim().toUpperCase(),
          licenseId: result.record?.licenseId || null,
          customer: result.record?.customer || null,
          code: result.ok ? 'OK' : result.code,
          detail: result.ok ? `Bound to ${result.meta.hwid.slice(0, 12)}` : result.message,
        }, eventsFile);
        if (!result.ok) return sendJson(res, result.status, { ok: false, code: result.code, message: result.message });
        return sendJson(res, 200, { ok: true, license: result.license, record: result.record });
      } catch (err) {
        return sendJson(res, 400, { ok: false, code: 'BAD_REQUEST', message: err.message });
      }
    }

    if (req.method === 'POST' && url.pathname === '/api/check') {
      try {
        const body = await readJsonBody(req);
        const result = checkLicenseStatus(body, { dbFile });
        return sendJson(res, 200, result);
      } catch (err) {
        return sendJson(res, 400, { ok: false, code: 'BAD_REQUEST', message: err.message });
      }
    }

    // ---- Admin Portal Auth ----
    if (req.method === 'POST' && url.pathname === '/api/admin/login') {
      try {
        const body = await readJsonBody(req);
        const r = auth.login(req, body.password);
        if (!r.ok) return sendJson(res, r.status, { ok: false, message: r.message });
        appendEvent({ type: 'admin.login', detail: 'Web portal login' }, eventsFile);
        return sendJson(res, 200, { ok: true }, { 'Set-Cookie': r.cookie });
      } catch (err) {
        return sendJson(res, 400, { ok: false, message: err.message });
      }
    }

    if (req.method === 'POST' && url.pathname === '/api/admin/logout') {
      return sendJson(res, 200, { ok: true }, { 'Set-Cookie': auth.logoutCookie(req) });
    }

    if (req.method === 'GET' && url.pathname === '/api/admin/session') {
      return sendJson(res, 200, { ok: true, authenticated: auth.isAuthorized(req) });
    }

    // ---- Protected Admin Endpoints ----
    if (url.pathname.startsWith('/api/admin/')) {
      if (!auth.isAuthorized(req)) return sendJson(res, 401, { ok: false, message: 'Unauthorized' });

      if (req.method === 'GET' && url.pathname === '/api/admin/overview') {
        const db = loadDb(dbFile);
        const { counts, keys } = summarizeKeys(Object.values(db.keys));
        return sendJson(res, 200, {
          ok: true,
          epoch: db.epoch,
          tunnelUrl: readTunnelUrl(dataDir),
          plans: PLAN_FEATURES,
          counts,
          keys,
          events: readEvents(60, eventsFile),
        });
      }

      if (req.method === 'GET' && url.pathname === '/api/admin/keys') {
        return sendJson(res, 200, { ok: true, keys: summarizeKeys(Object.values(loadDb(dbFile).keys)).keys });
      }

      if (req.method === 'POST' && url.pathname === '/api/admin/keys') {
        try {
          const body = await readJsonBody(req);
          const rec = createKey(body, dbFile);
          let exported = null;
          if (body.requestBlob && String(body.requestBlob).trim()) {
            exported = exportLicenseObject({ target: rec.key, requestInput: body.requestBlob }, { dbFile, privKey });
          }
          appendEvent({
            type: 'key.created',
            key: rec.key,
            licenseId: rec.licenseId,
            customer: rec.customer,
            detail: `${rec.plan} • ${rec.perpetual ? 'perpetual' : rec.fixedExpiresAt ? `until ${rec.fixedExpiresAt.slice(0, 10)}` : `${rec.validityDays}d`}${exported ? ' (offline .lic exported)' : ''}`,
          }, eventsFile);
          log('ADMIN_CREATE', rec.key, rec.customer, rec.plan, rec.perpetual ? 'perpetual' : `${rec.validityDays}d`);
          return sendJson(res, 201, { ok: true, record: exported?.record || rec, license: exported?.license || null });
        } catch (err) {
          return sendJson(res, 400, { ok: false, message: err.message });
        }
      }

      if (req.method === 'POST' && url.pathname === '/api/admin/revoke') {
        try {
          const body = await readJsonBody(req);
          const rec = revokeKeyOrId(body.target, { unrevoke: Boolean(body.unrevoke), dbFile });
          appendEvent({
            type: rec.status === 'revoked' ? 'key.revoked' : 'key.unrevoked',
            key: rec.key,
            licenseId: rec.licenseId,
            customer: rec.customer,
            detail: `Status -> ${rec.status}`,
          }, eventsFile);
          log('ADMIN_REVOKE', rec.licenseId, rec.status);
          return sendJson(res, 200, { ok: true, record: rec });
        } catch (err) {
          return sendJson(res, 400, { ok: false, message: err.message });
        }
      }

      if (req.method === 'POST' && url.pathname === '/api/admin/extend') {
        try {
          const body = await readJsonBody(req);
          const rec = extendKey(body.target, { addDays: body.addDays, expires: body.expires, perpetual: Boolean(body.perpetual) }, { dbFile });
          appendEvent({
            type: 'key.extended',
            key: rec.key,
            licenseId: rec.licenseId,
            customer: rec.customer,
            detail: rec.perpetual ? 'Set to perpetual' : `Expires: ${rec.expiresAt || `${rec.validityDays}d on activation`}`,
          }, eventsFile);
          return sendJson(res, 200, { ok: true, record: rec });
        } catch (err) {
          return sendJson(res, 400, { ok: false, message: err.message });
        }
      }

      if (req.method === 'POST' && url.pathname === '/api/admin/reset-hw') {
        try {
          const body = await readJsonBody(req);
          const rec = resetHardwareBinding(body.target, { dbFile });
          appendEvent({
            type: 'key.hw_reset',
            key: rec.key,
            licenseId: rec.licenseId,
            customer: rec.customer,
            detail: 'Hardware binding cleared for re-activation',
          }, eventsFile);
          return sendJson(res, 200, { ok: true, record: rec });
        } catch (err) {
          return sendJson(res, 400, { ok: false, message: err.message });
        }
      }

      if (req.method === 'POST' && url.pathname === '/api/admin/export') {
        try {
          const body = await readJsonBody(req);
          const out = exportLicenseObject({ target: body.target, requestInput: body.requestBlob || null }, { dbFile, privKey });
          appendEvent({
            type: 'key.exported',
            key: out.key,
            licenseId: out.meta.licenseId,
            customer: out.meta.customer,
            detail: 'Encrypted & signed .lic exported from portal',
          }, eventsFile);
          return sendJson(res, 200, {
            ok: true,
            fileName: `${out.meta.licenseId}.lic`,
            license: out.license,
          });
        } catch (err) {
          return sendJson(res, 400, { ok: false, message: err.message });
        }
      }

      if (req.method === 'POST' && url.pathname === '/api/admin/delete') {
        try {
          const body = await readJsonBody(req);
          const removed = deleteKey(body.target, { dbFile });
          appendEvent({
            type: 'key.deleted',
            key: removed.key,
            licenseId: removed.licenseId,
            customer: removed.customer,
            detail: 'Key removed from store',
          }, eventsFile);
          return sendJson(res, 200, { ok: true });
        } catch (err) {
          return sendJson(res, 400, { ok: false, message: err.message });
        }
      }

      if (req.method === 'POST' && url.pathname === '/api/admin/password') {
        try {
          const body = await readJsonBody(req);
          const r = auth.changePassword(req, body.currentPassword, body.newPassword);
          if (!r.ok) return sendJson(res, r.status, { ok: false, message: r.message });
          appendEvent({ type: 'admin.password_changed', detail: 'Portal password updated' }, eventsFile);
          return sendJson(res, 200, { ok: true }, { 'Set-Cookie': r.cookie });
        } catch (err) {
          return sendJson(res, 400, { ok: false, message: err.message });
        }
      }
    }

    return sendJson(res, 404, { ok: false, message: 'Not found' });
  });
}

if (require.main === module) {
  readPrivateKey();
  const server = createServer();
  server.listen(PORT, HOST, () => {
    console.log(`HashVault License Server listening on http://${HOST}:${PORT}`);
  });
}

module.exports = { createServer };
