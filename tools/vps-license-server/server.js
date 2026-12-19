#!/usr/bin/env node
// HashVault VPS License Server + Google-OAuth Role-Based Admin Portal (zero external dependencies).
const fs = require('node:fs');
const http = require('node:http');
const path = require('node:path');
const { createAuthManager } = require('./auth');
const {
  EVENTS_FILE, KEYS_FILE, PLAN_FEATURES,
  activateKey, appendEvent, checkLicenseStatus, createKey, deleteKey,
  exportLicenseObject, extendKey, loadDb, readEvents, readPrivateKey,
  resetHardwareBinding, revokeKeyOrId,
} = require('./store');
const { DEFAULT_OWNER_EMAIL, DEFAULT_USERS_FILE, decideUser, listUsers } = require('./users');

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

function sendJson(res, status, data, extraHeaders = {}, req = null) {
  const body = JSON.stringify(data);
  const httpsHdr = req && String(req.headers['x-forwarded-proto'] || '').toLowerCase().includes('https')
    ? { 'Strict-Transport-Security': 'max-age=31536000; includeSubDomains' }
    : {};
  res.writeHead(status, {
    'Content-Type': 'application/json; charset=utf-8',
    'Content-Length': Buffer.byteLength(body),
    'Cache-Control': 'no-store',
    'X-Content-Type-Options': 'nosniff',
    'Referrer-Policy': 'strict-origin-when-cross-origin',
    ...httpsHdr,
    ...extraHeaders,
  });
  res.end(body);
}

function clientIp(req) {
  return String(req.headers['cf-connecting-ip'] || req.headers['x-forwarded-for'] || req.socket?.remoteAddress || 'unknown')
    .split(',')[0]
    .trim();
}

function createRateLimiter({ maxEntries = 10_000 } = {}) {
  const buckets = new Map();
  function check(bucket, ip, limit, windowMs, nowMs = Date.now()) {
    const key = `${bucket}:${ip}`;
    let entry = buckets.get(key);
    if (!entry || nowMs >= entry.resetAt) {
      if (buckets.size >= maxEntries) {
        for (const [k, v] of buckets) {
          if (nowMs >= v.resetAt) buckets.delete(k);
        }
        if (buckets.size >= maxEntries) buckets.clear();
      }
      entry = { count: 1, resetAt: nowMs + windowMs };
      buckets.set(key, entry);
      return { allowed: true, retryAfterSec: 0 };
    }
    entry.count += 1;
    if (entry.count > limit) {
      return { allowed: false, retryAfterSec: Math.max(1, Math.ceil((entry.resetAt - nowMs) / 1000)) };
    }
    return { allowed: true, retryAfterSec: 0 };
  }
  return { check };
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

// Strict sanitization for entry-approved viewers: ONLY key count, status, and remaining time.
function sanitizeForViewer(keys) {
  return keys.map((r) => ({
    licenseId: r.licenseId,
    plan: r.plan,
    effectiveStatus: r.effectiveStatus,
    createdAt: r.createdAt,
    startDate: r.startDate,
    activatedAt: r.activatedAt,
    expiresAt: r.expiresAt,
    validityDays: r.validityDays,
    perpetual: r.perpetual,
    remainingDays: r.remainingDays,
  }));
}

function publicUser(u) {
  if (!u) return null;
  return {
    email: u.email,
    name: u.name,
    picture: u.picture,
    status: u.status,
    role: u.role,
    isOwner: Boolean(u.isOwner),
    requestedAt: u.requestedAt,
    approvedAt: u.approvedAt,
  };
}

function createServer({
  dbFile = KEYS_FILE,
  eventsFile = EVENTS_FILE,
  adminFile = path.join(path.dirname(dbFile), 'admin.json'),
  usersFile = path.join(path.dirname(dbFile), 'users.json') || DEFAULT_USERS_FILE,
  ownerEmail = DEFAULT_OWNER_EMAIL,
  adminToken = ADMIN_TOKEN,
  googleClientId = process.env.GOOGLE_CLIENT_ID || '',
  googleClientSecret = process.env.GOOGLE_CLIENT_SECRET || '',
  publicUrl = process.env.HV_PUBLIC_URL || '',
  exchangeCodeFn = undefined,
  privKey = readPrivateKey(),
  quiet = false,
} = {}) {
  const log = (...args) => { if (!quiet) console.log(new Date().toISOString(), ...args); };
  const limiter = createRateLimiter();
  const auth = createAuthManager({
    adminFile,
    usersFile,
    ownerEmail,
    adminToken,
    googleClientId,
    googleClientSecret,
    publicUrl,
    exchangeCodeFn,
  });
  const dataDir = path.dirname(dbFile);

  const server = http.createServer(async (req, res) => {
    try {
    const url = new URL(req.url || '/', 'http://localhost');
    const ip = clientIp(req);

    const enforceLimit = (bucket, limit, windowMs) => {
      const r = limiter.check(bucket, ip, limit, windowMs);
      if (!r.allowed) {
        sendJson(res, 429, {
          ok: false,
          code: 'RATE_LIMITED',
          message: `Too many requests. Please wait ${r.retryAfterSec}s and try again.`,
        }, { 'Retry-After': String(r.retryAfterSec) }, req);
        return false;
      }
      return true;
    };

    if (req.method === 'GET' && url.pathname === '/favicon.ico') {
      res.writeHead(204, { 'Cache-Control': 'public, max-age=86400' });
      return res.end();
    }

    if (req.method === 'GET' && url.pathname === '/health') {
      const db = loadDb(dbFile);
      return sendJson(res, 200, {
        ok: true,
        service: 'hashvault-license-server',
        keys: Object.keys(db.keys).length,
        googleConfigured: auth.isGoogleConfigured(),
      }, {}, req);
    }

    if (req.method === 'GET' && url.pathname === '/privacy') {
      const privacyHtml = `<!DOCTYPE html><html lang="en"><head><meta charset="utf-8"><title>HashIntact — Privacy Policy</title></head><body style="font-family:system-ui,sans-serif;max-width:680px;margin:40px auto;padding:0 20px;line-height:1.6"><h1>HashIntact License Portal Privacy Policy</h1><p>This portal uses Google Sign-In strictly to authenticate authorized administrators and viewers by email address, display name, and profile image. No data is shared with third parties.</p><p>Contact: tajvinder2004@gmail.com</p></body></html>`;
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Content-Length': Buffer.byteLength(privacyHtml) });
      return res.end(privacyHtml);
    }

    if (req.method === 'GET' && url.pathname === '/terms') {
      const termsHtml = `<!DOCTYPE html><html lang="en"><head><meta charset="utf-8"><title>HashIntact — Terms of Service</title></head><body style="font-family:system-ui,sans-serif;max-width:680px;margin:40px auto;padding:0 20px;line-height:1.6"><h1>HashIntact License Portal Terms of Service</h1><p>Access to the HashIntact License Portal is restricted to authorized users approved by the portal owner (tajvinder2004@gmail.com). Unauthorized access attempts are logged and denied.</p></body></html>`;
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Content-Length': Buffer.byteLength(termsHtml) });
      return res.end(termsHtml);
    }

    if (req.method === 'GET' && (url.pathname === '/' || url.pathname === '/admin' || url.pathname === '/admin/')) {
      const html = fs.readFileSync(PORTAL_HTML_PATH, 'utf8');
      res.writeHead(200, {
        'Content-Type': 'text/html; charset=utf-8',
        'Content-Length': Buffer.byteLength(html),
        'Cache-Control': 'no-store',
        'X-Frame-Options': 'DENY',
        'X-Content-Type-Options': 'nosniff',
        'Referrer-Policy': 'strict-origin-when-cross-origin',
        'Content-Security-Policy': "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src 'self' data: https://lh3.googleusercontent.com https://*.googleusercontent.com;",
      });
      return res.end(html);
    }

    // ---- Desktop Licensing Endpoints ----
    if (req.method === 'POST' && url.pathname === '/api/activate') {
      if (!enforceLimit('activate', 25, 15 * 60_000)) return;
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
      if (!enforceLimit('check', 60, 5 * 60_000)) return;
      try {
        const body = await readJsonBody(req);
        const result = checkLicenseStatus(body, { dbFile });
        return sendJson(res, 200, result);
      } catch (err) {
        return sendJson(res, 400, { ok: false, code: 'BAD_REQUEST', message: err.message });
      }
    }

    // ---- Google-Only Auth Endpoints ----
    if (req.method === 'GET' && url.pathname === '/api/auth/google') {
      if (!enforceLimit('oauth', 30, 10 * 60_000)) return;
      try {
        const { url: authUrl, cookie } = auth.beginGoogleAuth(req);
        res.writeHead(302, {
          Location: authUrl,
          'Set-Cookie': cookie,
          'Cache-Control': 'no-store',
        });
        return res.end();
      } catch (err) {
        res.writeHead(302, {
          Location: `/?auth_error=${encodeURIComponent(err.message)}`,
          'Cache-Control': 'no-store',
        });
        return res.end();
      }
    }

    if (req.method === 'GET' && url.pathname === '/api/auth/google/callback') {
      if (!enforceLimit('oauth', 30, 10 * 60_000)) return;
      try {
        const query = Object.fromEntries(url.searchParams.entries());
        const { user, isNewRequest, cookies } = await auth.finishGoogleAuth(req, query);
        if (isNewRequest) {
          appendEvent({
            type: 'auth.access_requested',
            detail: `${user.name} (${user.email}) requested portal access`,
          }, eventsFile);
          log('ACCESS_REQUEST', user.email, user.name);
        } else {
          appendEvent({
            type: 'auth.google_login',
            detail: `${user.email} (${user.status}/${user.role})`,
          }, eventsFile);
        }
        res.writeHead(302, {
          Location: '/',
          'Set-Cookie': cookies,
          'Cache-Control': 'no-store',
        });
        return res.end();
      } catch (err) {
        res.writeHead(302, {
          Location: `/?auth_error=${encodeURIComponent(err.message)}`,
          'Set-Cookie': auth.logoutCookies(req),
          'Cache-Control': 'no-store',
        });
        return res.end();
      }
    }

    if (req.method === 'POST' && (url.pathname === '/api/auth/logout' || url.pathname === '/api/admin/logout')) {
      return sendJson(res, 200, { ok: true }, { 'Set-Cookie': auth.logoutCookies(req) });
    }

    if (req.method === 'GET' && (url.pathname === '/api/auth/session' || url.pathname === '/api/admin/session')) {
      const sess = auth.resolveSession(req);
      return sendJson(res, 200, {
        ok: true,
        authenticated: sess.authenticated,
        googleConfigured: auth.isGoogleConfigured(),
        user: publicUser(sess.user),
      });
    }

    if (req.method === 'POST' && (url.pathname === '/api/admin/login' || url.pathname === '/api/admin/password')) {
      return sendJson(res, 403, {
        ok: false,
        code: 'GOOGLE_ONLY',
        message: 'Password login is disabled. Sign in with Google only.',
      });
    }

    // ---- Protected Admin / Portal Endpoints ----
    if (url.pathname.startsWith('/api/admin/')) {
      if (req.method !== 'GET' && !enforceLimit('admin_write', 120, 60_000)) return;
      const sess = auth.resolveSession(req);
      if (!sess.authenticated || !sess.user) {
        return sendJson(res, 401, { ok: false, code: 'UNAUTHENTICATED', message: 'Google Sign-In required.' });
      }
      const user = sess.user;
      if (user.status === 'pending') {
        return sendJson(res, 403, { ok: false, code: 'APPROVAL_PENDING', message: 'Approval submitted. Waiting for owner approval.' });
      }
      if (user.status !== 'approved') {
        return sendJson(res, 403, { ok: false, code: 'ACCESS_DENIED', message: 'Your access request was denied or revoked.' });
      }

      const isAdmin = user.role === 'admin' || user.isOwner;
      const isOwner = Boolean(user.isOwner);

      // Overview: Viewers ONLY receive key counts + key time periods / remaining time.
      if (req.method === 'GET' && url.pathname === '/api/admin/overview') {
        const db = loadDb(dbFile);
        const { counts, keys } = summarizeKeys(Object.values(db.keys));
        if (!isAdmin) {
          return sendJson(res, 200, {
            ok: true,
            user: publicUser(user),
            role: 'viewer',
            isOwner: false,
            counts,
            keys: sanitizeForViewer(keys),
          });
        }
        return sendJson(res, 200, {
          ok: true,
          user: publicUser(user),
          role: 'admin',
          isOwner,
          epoch: db.epoch,
          tunnelUrl: readTunnelUrl(dataDir),
          plans: PLAN_FEATURES,
          counts,
          keys,
          events: readEvents(60, eventsFile),
          ...(isOwner ? { users: listUsers({ usersFile, ownerEmail }) } : {}),
        });
      }

      if (req.method === 'GET' && url.pathname === '/api/admin/keys') {
        const { keys } = summarizeKeys(Object.values(loadDb(dbFile).keys));
        return sendJson(res, 200, {
          ok: true,
          keys: isAdmin ? keys : sanitizeForViewer(keys),
        });
      }

      // Owner-only user approval & admin role management
      if (url.pathname === '/api/admin/users' && req.method === 'GET') {
        if (!isOwner) return sendJson(res, 403, { ok: false, code: 'OWNER_REQUIRED', message: 'Owner access required.' });
        return sendJson(res, 200, { ok: true, users: listUsers({ usersFile, ownerEmail }) });
      }

      if (url.pathname === '/api/admin/users/decision' && req.method === 'POST') {
        if (!isOwner) return sendJson(res, 403, { ok: false, code: 'OWNER_REQUIRED', message: 'Owner access required.' });
        try {
          const body = await readJsonBody(req);
          const result = decideUser({ email: body.email, action: body.action, actorEmail: user.email }, { usersFile, ownerEmail });
          appendEvent({
            type: 'auth.user_updated',
            detail: `${body.action} -> ${String(body.email || '').trim().toLowerCase()} by ${user.email}`,
          }, eventsFile);
          log('USER_DECISION', body.action, body.email);
          return sendJson(res, 200, { ok: true, ...result, users: listUsers({ usersFile, ownerEmail }) });
        } catch (err) {
          return sendJson(res, 400, { ok: false, message: err.message });
        }
      }

      // Admin-only key mutation endpoints (strictly blocked for View-Only users)
      if (!isAdmin) {
        return sendJson(res, 403, { ok: false, code: 'ADMIN_REQUIRED', message: 'Admin access required for this action.' });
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
    }

    return sendJson(res, 404, { ok: false, message: 'Not found' }, {}, req);
    } catch (err) {
      log('UNHANDLED_HTTP_ERROR', err?.stack || err);
      if (!res.headersSent) {
        return sendJson(res, 500, { ok: false, code: 'INTERNAL_ERROR', message: 'Internal server error' }, {}, req);
      }
      res.end();
    }
  });

  server.requestTimeout = 15_000;
  server.headersTimeout = 10_000;
  server.keepAliveTimeout = 65_000;
  return server;
}

if (require.main === module) {
  readPrivateKey();
  const server = createServer();
  server.listen(PORT, HOST, () => {
    console.log(`HashVault License Server listening on http://${HOST}:${PORT}`);
  });
  const shutdown = () => {
    server.close(() => process.exit(0));
    setTimeout(() => process.exit(0), 5000).unref();
  };
  process.on('SIGTERM', shutdown);
  process.on('SIGINT', shutdown);
  process.on('unhandledRejection', (err) => console.error('UnhandledRejection:', err));
}

module.exports = { createServer, sanitizeForViewer };
