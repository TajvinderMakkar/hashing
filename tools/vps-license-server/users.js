// User store and role-based approval workflow for the HashVault Portal.
const fs = require('node:fs');
const path = require('node:path');
const { DATA_DIR } = require('./store');

const DEFAULT_USERS_FILE = path.join(DATA_DIR, 'users.json');
const DEFAULT_OWNER_EMAIL = (process.env.HV_OWNER_EMAIL || 'tajvinder2004@gmail.com').trim().toLowerCase();

function normalizeEmail(email) {
  return String(email || '').trim().toLowerCase();
}

function loadUsers(usersFile = DEFAULT_USERS_FILE) {
  if (!fs.existsSync(usersFile)) return { users: {} };
  const parsed = JSON.parse(fs.readFileSync(usersFile, 'utf8'));
  return {
    users: parsed && typeof parsed.users === 'object' && parsed.users ? parsed.users : {},
  };
}

function saveUsers(data, usersFile = DEFAULT_USERS_FILE) {
  fs.mkdirSync(path.dirname(usersFile), { recursive: true });
  const tmp = `${usersFile}.tmp`;
  fs.writeFileSync(tmp, JSON.stringify(data, null, 2) + '\n', { encoding: 'utf8', mode: 0o600 });
  fs.renameSync(tmp, usersFile);
}

function withOwnerFlags(rec, ownerEmail = DEFAULT_OWNER_EMAIL) {
  if (!rec) return null;
  const email = normalizeEmail(rec.email);
  const isOwner = email === normalizeEmail(ownerEmail);
  return {
    ...rec,
    email,
    isOwner,
    status: isOwner ? 'approved' : rec.status,
    role: isOwner ? 'admin' : rec.role,
  };
}

function getUserByEmail(email, { usersFile = DEFAULT_USERS_FILE, ownerEmail = DEFAULT_OWNER_EMAIL } = {}) {
  const clean = normalizeEmail(email);
  if (!clean) return null;
  const db = loadUsers(usersFile);
  const rec = db.users[clean];
  if (!rec) {
    if (clean === normalizeEmail(ownerEmail)) {
      return withOwnerFlags({
        email: clean,
        name: 'Owner',
        picture: '',
        sub: '',
        status: 'approved',
        role: 'admin',
        requestedAt: null,
        approvedAt: null,
        approvedBy: 'system',
        lastLoginAt: null,
      }, ownerEmail);
    }
    return null;
  }
  return withOwnerFlags(rec, ownerEmail);
}

function upsertGoogleLogin(profile, { usersFile = DEFAULT_USERS_FILE, ownerEmail = DEFAULT_OWNER_EMAIL } = {}) {
  const email = normalizeEmail(profile?.email);
  if (!email) throw new Error('Google account did not return an email address.');
  const now = new Date().toISOString();
  const db = loadUsers(usersFile);
  const existing = db.users[email];
  const normOwner = normalizeEmail(ownerEmail);
  const isOwner = email === normOwner;

  if (isOwner) {
    const rec = {
      email,
      name: String(profile?.name || existing?.name || 'Owner').trim(),
      picture: String(profile?.picture || existing?.picture || ''),
      sub: String(profile?.sub || existing?.sub || ''),
      status: 'approved',
      role: 'admin',
      requestedAt: existing?.requestedAt || now,
      approvedAt: existing?.approvedAt || now,
      approvedBy: 'system',
      lastLoginAt: now,
    };
    db.users[email] = rec;
    saveUsers(db, usersFile);
    return { user: withOwnerFlags(rec, ownerEmail), isNewRequest: false };
  }

  if (existing) {
    const rec = {
      ...existing,
      email,
      name: String(profile?.name || existing.name || email).trim(),
      picture: String(profile?.picture || existing.picture || ''),
      sub: String(profile?.sub || existing.sub || ''),
      lastLoginAt: now,
    };
    db.users[email] = rec;
    saveUsers(db, usersFile);
    return { user: withOwnerFlags(rec, ownerEmail), isNewRequest: false };
  }

  const rec = {
    email,
    name: String(profile?.name || email).trim(),
    picture: String(profile?.picture || ''),
    sub: String(profile?.sub || ''),
    status: 'pending',
    role: 'viewer',
    requestedAt: now,
    approvedAt: null,
    approvedBy: null,
    lastLoginAt: now,
  };
  db.users[email] = rec;
  saveUsers(db, usersFile);
  return { user: withOwnerFlags(rec, ownerEmail), isNewRequest: true };
}

function listUsers({ usersFile = DEFAULT_USERS_FILE, ownerEmail = DEFAULT_OWNER_EMAIL } = {}) {
  const db = loadUsers(usersFile);
  const items = Object.values(db.users).map((u) => withOwnerFlags(u, ownerEmail));
  const normOwner = normalizeEmail(ownerEmail);
  if (!items.some((u) => u.email === normOwner)) {
    items.unshift(getUserByEmail(normOwner, { usersFile, ownerEmail }));
  }
  const order = { pending: 0, approved: 1, rejected: 2 };
  items.sort((a, b) => {
    if (a.isOwner !== b.isOwner) return a.isOwner ? -1 : 1;
    if (order[a.status] !== order[b.status]) return (order[a.status] ?? 9) - (order[b.status] ?? 9);
    return Date.parse(b.lastLoginAt || b.requestedAt || 0) - Date.parse(a.lastLoginAt || a.requestedAt || 0);
  });
  return items;
}

function decideUser({ email, action, actorEmail }, { usersFile = DEFAULT_USERS_FILE, ownerEmail = DEFAULT_OWNER_EMAIL } = {}) {
  const target = normalizeEmail(email);
  const normOwner = normalizeEmail(ownerEmail);
  if (!target) throw new Error('User email is required.');
  if (target === normOwner) throw new Error('Primary owner permissions cannot be modified.');

  const db = loadUsers(usersFile);
  const rec = db.users[target];
  if (!rec) throw new Error(`User not found: ${target}`);

  if (action === 'remove') {
    delete db.users[target];
    saveUsers(db, usersFile);
    return { removed: true, email: target };
  }

  const now = new Date().toISOString();
  if (action === 'approve_viewer') {
    rec.status = 'approved';
    rec.role = 'viewer';
    rec.approvedAt = now;
    rec.approvedBy = normalizeEmail(actorEmail) || normOwner;
  } else if (action === 'grant_admin') {
    rec.status = 'approved';
    rec.role = 'admin';
    rec.approvedAt = now;
    rec.approvedBy = normalizeEmail(actorEmail) || normOwner;
  } else if (action === 'revoke_admin') {
    rec.status = 'approved';
    rec.role = 'viewer';
    rec.approvedAt = rec.approvedAt || now;
    rec.approvedBy = normalizeEmail(actorEmail) || normOwner;
  } else if (action === 'reject') {
    rec.status = 'rejected';
    rec.role = 'viewer';
    rec.approvedAt = null;
    rec.approvedBy = normalizeEmail(actorEmail) || normOwner;
  } else {
    throw new Error(`Unknown action "${action}".`);
  }

  db.users[target] = rec;
  saveUsers(db, usersFile);
  return { removed: false, user: withOwnerFlags(rec, ownerEmail) };
}

module.exports = {
  DEFAULT_OWNER_EMAIL,
  DEFAULT_USERS_FILE,
  normalizeEmail,
  loadUsers,
  saveUsers,
  getUserByEmail,
  upsertGoogleLogin,
  listUsers,
  decideUser,
};
