// Google OAuth 2.0 (PKCE), HMAC-signed session cookies, and user session resolution.
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { DATA_DIR } = require('./store');
const { DEFAULT_OWNER_EMAIL, DEFAULT_USERS_FILE, getUserByEmail, upsertGoogleLogin } = require('./users');

const DEFAULT_ADMIN_FILE = path.join(DATA_DIR, 'admin.json');
const SESSION_TTL_MS = 12 * 3600 * 1000;
const OAUTH_TTL_MS = 10 * 60 * 1000;
const SESSION_COOKIE = 'hv_session';
const OAUTH_COOKIE = 'hv_oauth';

function loadOrCreateSecret(adminFile = DEFAULT_ADMIN_FILE) {
  if (fs.existsSync(adminFile)) {
    const rec = JSON.parse(fs.readFileSync(adminFile, 'utf8'));
    if (rec.sessionSecret) return rec;
    rec.sessionSecret = crypto.randomBytes(32).toString('hex');
    fs.writeFileSync(adminFile, JSON.stringify(rec, null, 2) + '\n', { encoding: 'utf8', mode: 0o600 });
    return rec;
  }
  const rec = {
    sessionSecret: crypto.randomBytes(32).toString('hex'),
    createdAt: new Date().toISOString(),
  };
  fs.mkdirSync(path.dirname(adminFile), { recursive: true });
  fs.writeFileSync(adminFile, JSON.stringify(rec, null, 2) + '\n', { encoding: 'utf8', mode: 0o600 });
  return rec;
}

function parseCookies(req) {
  const raw = req.headers.cookie || '';
  const out = {};
  for (const part of raw.split(';')) {
    const idx = part.indexOf('=');
    if (idx <= 0) continue;
    const k = part.slice(0, idx).trim();
    const v = part.slice(idx + 1).trim();
    try {
      out[k] = decodeURIComponent(v);
    } catch {
      out[k] = v;
    }
  }
  return out;
}

function signPayload(secret, obj) {
  const data = Buffer.from(JSON.stringify(obj), 'utf8').toString('base64url');
  const sig = crypto.createHmac('sha256', secret).update(data).digest('base64url');
  return `${data}.${sig}`;
}

function verifySignedPayload(secret, token, nowMs = Date.now()) {
  if (!token || !secret) return null;
  const parts = String(token).split('.');
  if (parts.length !== 2) return null;
  const [data, sig] = parts;
  const expected = crypto.createHmac('sha256', secret).update(data).digest('base64url');
  const a = Buffer.from(sig);
  const b = Buffer.from(expected);
  if (a.length !== b.length || !crypto.timingSafeEqual(a, b)) return null;
  try {
    const obj = JSON.parse(Buffer.from(data, 'base64url').toString('utf8'));
    if (!obj || typeof obj !== 'object') return null;
    if (!Number.isFinite(obj.exp) || nowMs > obj.exp) return null;
    return obj;
  } catch {
    return null;
  }
}

function timingEqualStr(a, b) {
  const ba = Buffer.from(String(a || ''));
  const bb = Buffer.from(String(b || ''));
  return ba.length === bb.length && crypto.timingSafeEqual(ba, bb);
}

function resolveOrigin(req, publicUrl) {
  if (publicUrl) return String(publicUrl).replace(/\/+$/, '');
  const proto = String(req.headers['x-forwarded-proto'] || 'http').split(',')[0].trim() || 'http';
  const host = String(req.headers['x-forwarded-host'] || req.headers.host || 'localhost').split(',')[0].trim();
  return `${proto}://${host}`;
}

function isHttpsRequest(req, publicUrl) {
  if (publicUrl && /^https:/i.test(publicUrl)) return true;
  return String(req.headers['x-forwarded-proto'] || '').toLowerCase().includes('https');
}

function formatCookie(req, publicUrl, name, value, maxAgeSec) {
  const secure = isHttpsRequest(req, publicUrl) ? '; Secure' : '';
  return `${name}=${encodeURIComponent(value)}; HttpOnly; Path=/; SameSite=Lax; Max-Age=${maxAgeSec}${secure}`;
}

async function defaultExchangeGoogleCode({ code, codeVerifier, redirectUri, clientId, clientSecret }) {
  const params = new URLSearchParams({
    code,
    client_id: clientId,
    client_secret: clientSecret,
    redirect_uri: redirectUri,
    grant_type: 'authorization_code',
    code_verifier: codeVerifier,
  });

  const tokRes = await fetch('https://oauth2.googleapis.com/token', {
    method: 'POST',
    headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
    body: params.toString(),
    signal: AbortSignal.timeout(12_000),
  });
  const tokJson = await tokRes.json();
  if (!tokRes.ok || !tokJson.access_token) {
    throw new Error(tokJson.error_description || tokJson.error || 'Failed to exchange Google OAuth code.');
  }

  const infoRes = await fetch('https://openidconnect.googleapis.com/v1/userinfo', {
    headers: { Authorization: `Bearer ${tokJson.access_token}` },
    signal: AbortSignal.timeout(10_000),
  });
  const profile = await infoRes.json();
  if (!infoRes.ok || !profile.email) {
    throw new Error('Could not retrieve verified Google profile.');
  }
  if (profile.email_verified === false) {
    throw new Error('Your Google account email is not verified.');
  }
  return {
    email: profile.email,
    name: profile.name || profile.email,
    picture: profile.picture || '',
    sub: profile.sub || '',
    email_verified: profile.email_verified !== false,
  };
}

function createAuthManager({
  adminFile = DEFAULT_ADMIN_FILE,
  usersFile = DEFAULT_USERS_FILE,
  ownerEmail = DEFAULT_OWNER_EMAIL,
  adminToken = process.env.HV_ADMIN_TOKEN || '',
  googleClientId = process.env.GOOGLE_CLIENT_ID || '',
  googleClientSecret = process.env.GOOGLE_CLIENT_SECRET || '',
  publicUrl = process.env.HV_PUBLIC_URL || '',
  exchangeCodeFn = defaultExchangeGoogleCode,
} = {}) {
  loadOrCreateSecret(adminFile);

  function secret() {
    return loadOrCreateSecret(adminFile).sessionSecret;
  }

  function isGoogleConfigured() {
    return Boolean(googleClientId && googleClientSecret);
  }

  function beginGoogleAuth(req) {
    if (!isGoogleConfigured()) {
      throw new Error('Google OAuth is not configured on the server (set GOOGLE_CLIENT_ID and GOOGLE_CLIENT_SECRET).');
    }
    const state = crypto.randomBytes(24).toString('hex');
    const codeVerifier = crypto.randomBytes(32).toString('base64url');
    const codeChallenge = crypto.createHash('sha256').update(codeVerifier).digest('base64url');
    const redirectUri = `${resolveOrigin(req, publicUrl)}/api/auth/google/callback`;

    const oauthToken = signPayload(secret(), {
      state,
      codeVerifier,
      redirectUri,
      exp: Date.now() + OAUTH_TTL_MS,
    });
    const cookie = formatCookie(req, publicUrl, OAUTH_COOKIE, oauthToken, Math.floor(OAUTH_TTL_MS / 1000));

    const authUrl = new URL('https://accounts.google.com/o/oauth2/v2/auth');
    authUrl.searchParams.set('client_id', googleClientId);
    authUrl.searchParams.set('redirect_uri', redirectUri);
    authUrl.searchParams.set('response_type', 'code');
    authUrl.searchParams.set('scope', 'openid email profile');
    authUrl.searchParams.set('state', state);
    authUrl.searchParams.set('code_challenge', codeChallenge);
    authUrl.searchParams.set('code_challenge_method', 'S256');
    authUrl.searchParams.set('prompt', 'select_account');

    return { url: authUrl.toString(), cookie };
  }

  async function finishGoogleAuth(req, query) {
    if (!isGoogleConfigured()) {
      throw new Error('Google OAuth is not configured on the server.');
    }
    if (query.error) {
      throw new Error(query.error === 'access_denied' ? 'Google sign-in was cancelled.' : `Google sign-in error: ${query.error}`);
    }
    const code = String(query.code || '');
    const state = String(query.state || '');
    if (!code || !state) throw new Error('Missing Google authorization code or state.');

    const cookies = parseCookies(req);
    const pending = verifySignedPayload(secret(), cookies[OAUTH_COOKIE]);
    if (!pending || !timingEqualStr(state, pending.state)) {
      throw new Error('Invalid or expired Google login state. Please try again.');
    }

    const profile = await exchangeCodeFn({
      code,
      codeVerifier: pending.codeVerifier,
      redirectUri: pending.redirectUri,
      clientId: googleClientId,
      clientSecret: googleClientSecret,
    });
    if (profile.email_verified === false) {
      throw new Error('Google email must be verified.');
    }

    const { user, isNewRequest } = upsertGoogleLogin(profile, { usersFile, ownerEmail });
    const sessionToken = signPayload(secret(), {
      email: user.email,
      exp: Date.now() + SESSION_TTL_MS,
    });

    return {
      user,
      isNewRequest,
      cookies: [
        formatCookie(req, publicUrl, SESSION_COOKIE, sessionToken, Math.floor(SESSION_TTL_MS / 1000)),
        formatCookie(req, publicUrl, OAUTH_COOKIE, '', 0),
      ],
    };
  }

  function resolveSession(req) {
    if (adminToken) {
      const auth = req.headers.authorization || '';
      if (timingEqualStr(auth, `Bearer ${adminToken}`)) {
        return {
          authenticated: true,
          viaToken: true,
          user: getUserByEmail(ownerEmail, { usersFile, ownerEmail }),
        };
      }
    }
    const cookies = parseCookies(req);
    const payload = verifySignedPayload(secret(), cookies[SESSION_COOKIE]);
    if (!payload || !payload.email) {
      return { authenticated: false, user: null };
    }
    const user = getUserByEmail(payload.email, { usersFile, ownerEmail });
    if (!user) {
      return { authenticated: false, user: null };
    }
    return { authenticated: true, viaToken: false, user };
  }

  function logoutCookies(req) {
    return [
      formatCookie(req, publicUrl, SESSION_COOKIE, '', 0),
      formatCookie(req, publicUrl, OAUTH_COOKIE, '', 0),
    ];
  }

  return {
    ownerEmail,
    isGoogleConfigured,
    beginGoogleAuth,
    finishGoogleAuth,
    resolveSession,
    logoutCookies,
  };
}

module.exports = {
  DEFAULT_ADMIN_FILE,
  loadOrCreateSecret,
  createAuthManager,
};
