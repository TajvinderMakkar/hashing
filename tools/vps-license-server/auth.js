// Admin authentication, scrypt password hashing, signed session cookies, and rate limiting.
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { DATA_DIR } = require('./store');

const DEFAULT_ADMIN_FILE = path.join(DATA_DIR, 'admin.json');
const SESSION_TTL_MS = 12 * 3600 * 1000;
const COOKIE_NAME = 'hv_admin';

function hashPassword(password, salt = crypto.randomBytes(16).toString('hex')) {
  const hash = crypto.scryptSync(String(password), salt, 64).toString('hex');
  return { salt, hash };
}

function verifyPassword(password, record) {
  if (!record || !record.salt || !record.hash) return false;
  const derived = crypto.scryptSync(String(password || ''), record.salt, 64);
  const stored = Buffer.from(record.hash, 'hex');
  if (derived.length !== stored.length) return false;
  return crypto.timingSafeEqual(derived, stored);
}

function loadOrCreateAdmin(adminFile = DEFAULT_ADMIN_FILE, initialPassword = process.env.HV_ADMIN_PASSWORD || '') {
  if (fs.existsSync(adminFile)) {
    return { created: false, password: null, record: JSON.parse(fs.readFileSync(adminFile, 'utf8')) };
  }
  const password = initialPassword || crypto.randomBytes(12).toString('base64url');
  const { salt, hash } = hashPassword(password);
  const record = {
    salt,
    hash,
    sessionSecret: crypto.randomBytes(32).toString('hex'),
    createdAt: new Date().toISOString(),
  };
  fs.mkdirSync(path.dirname(adminFile), { recursive: true });
  fs.writeFileSync(adminFile, JSON.stringify(record, null, 2) + '\n', { encoding: 'utf8', mode: 0o600 });
  return { created: true, password, record };
}

function setAdminPassword(newPassword, adminFile = DEFAULT_ADMIN_FILE) {
  const clean = String(newPassword || '');
  if (clean.length < 6) throw new Error('Password must be at least 6 characters.');
  const { record } = loadOrCreateAdmin(adminFile, clean);
  const { salt, hash } = hashPassword(clean);
  const updated = {
    ...record,
    salt,
    hash,
    sessionSecret: crypto.randomBytes(32).toString('hex'), // invalidates old sessions
    updatedAt: new Date().toISOString(),
  };
  fs.writeFileSync(adminFile, JSON.stringify(updated, null, 2) + '\n', { encoding: 'utf8', mode: 0o600 });
  return updated;
}

function parseCookies(req) {
  const raw = req.headers.cookie || '';
  const out = {};
  for (const part of raw.split(';')) {
    const idx = part.indexOf('=');
    if (idx <= 0) continue;
    const k = part.slice(0, idx).trim();
    const v = part.slice(idx + 1).trim();
    out[k] = decodeURIComponent(v);
  }
  return out;
}

function signSession(sessionSecret, expMs) {
  const payload = String(expMs);
  const sig = crypto.createHmac('sha256', sessionSecret).update(payload).digest('base64url');
  return `${payload}.${sig}`;
}

function verifySessionToken(token, sessionSecret, nowMs = Date.now()) {
  if (!token || !sessionSecret) return false;
  const parts = String(token).split('.');
  if (parts.length !== 2) return false;
  const expMs = Number(parts[0]);
  if (!Number.isFinite(expMs) || nowMs > expMs) return false;
  const expected = signSession(sessionSecret, expMs);
  const a = Buffer.from(token);
  const b = Buffer.from(expected);
  return a.length === b.length && crypto.timingSafeEqual(a, b);
}

function createAuthManager({ adminFile = DEFAULT_ADMIN_FILE, adminToken = process.env.HV_ADMIN_TOKEN || '' } = {}) {
  const init = loadOrCreateAdmin(adminFile);
  if (init.created && init.password) {
    console.log(`[HashVault Admin] Initialized web portal password: ${init.password}`);
  }
  const attempts = new Map();

  function clientIp(req) {
    return String(req.headers['cf-connecting-ip'] || req.headers['x-forwarded-for'] || req.socket?.remoteAddress || 'unknown').split(',')[0].trim();
  }

  function isRateLimited(req, nowMs = Date.now()) {
    const ip = clientIp(req);
    const entry = attempts.get(ip);
    if (!entry) return false;
    if (nowMs > entry.resetAt) {
      attempts.delete(ip);
      return false;
    }
    return entry.count >= 8;
  }

  function recordFailure(req, nowMs = Date.now()) {
    const ip = clientIp(req);
    const entry = attempts.get(ip);
    if (!entry || nowMs > entry.resetAt) {
      attempts.set(ip, { count: 1, resetAt: nowMs + 5 * 60_000 });
    } else {
      entry.count += 1;
    }
  }

  function clearFailures(req) {
    attempts.delete(clientIp(req));
  }

  function currentRecord() {
    return loadOrCreateAdmin(adminFile).record;
  }

  function isAuthorized(req) {
    if (adminToken) {
      const auth = req.headers.authorization || '';
      if (auth === `Bearer ${adminToken}`) return true;
    }
    const cookies = parseCookies(req);
    const tok = cookies[COOKIE_NAME];
    return verifySessionToken(tok, currentRecord().sessionSecret);
  }

  function cookieHeader(req, token, maxAgeSec) {
    const isHttps = String(req.headers['x-forwarded-proto'] || '').toLowerCase() === 'https';
    return `${COOKIE_NAME}=${encodeURIComponent(token)}; HttpOnly; Path=/; SameSite=Strict; Max-Age=${maxAgeSec}${isHttps ? '; Secure' : ''}`;
  }

  function login(req, password) {
    if (isRateLimited(req)) {
      return { ok: false, status: 429, message: 'Too many failed login attempts. Wait 5 minutes.' };
    }
    const rec = currentRecord();
    if (!verifyPassword(password, rec)) {
      recordFailure(req);
      return { ok: false, status: 401, message: 'Invalid admin password.' };
    }
    clearFailures(req);
    const token = signSession(rec.sessionSecret, Date.now() + SESSION_TTL_MS);
    return { ok: true, cookie: cookieHeader(req, token, Math.floor(SESSION_TTL_MS / 1000)) };
  }

  function logoutCookie(req) {
    return cookieHeader(req, '', 0);
  }

  function changePassword(req, currentPassword, nextPassword) {
    const rec = currentRecord();
    if (!verifyPassword(currentPassword, rec)) {
      return { ok: false, status: 401, message: 'Current password is incorrect.' };
    }
    const updated = setAdminPassword(nextPassword, adminFile);
    const token = signSession(updated.sessionSecret, Date.now() + SESSION_TTL_MS);
    return { ok: true, cookie: cookieHeader(req, token, Math.floor(SESSION_TTL_MS / 1000)) };
  }

  return { isAuthorized, login, logoutCookie, changePassword };
}

module.exports = {
  DEFAULT_ADMIN_FILE,
  loadOrCreateAdmin,
  setAdminPassword,
  createAuthManager,
};
