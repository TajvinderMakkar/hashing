// Zero-dependency store and Ed25519 signer for the HashVault VPS License Server.
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');

const SERVER_DIR = __dirname;
const DATA_DIR = process.env.HV_VPS_DATA_DIR || path.join(SERVER_DIR, 'data');
const KEYS_FILE = path.join(DATA_DIR, 'keys.json');
const EVENTS_FILE = path.join(DATA_DIR, 'events.jsonl');
const EXPORTS_DIR = process.env.HV_VPS_EXPORTS_DIR || path.join(SERVER_DIR, 'exports');

const PLAN_FEATURES = {
  trial: ['hash', 'verify', 'tools'],
  standard: ['hash', 'verify', 'compare', 'tools', 'export'],
  pro: ['hash', 'verify', 'compare', 'tools', 'export', 'pdf', 'image', 'video', 'merkle'],
  enterprise: ['hash', 'verify', 'compare', 'tools', 'export', 'pdf', 'image', 'video', 'merkle', 'enterprise'],
};
const ALL_FEATURES = PLAN_FEATURES.pro;
const LICENSE_SIGN_PREFIX = 'HV-LIC-V1\n';
const PORTABLE_KEY = crypto.createHash('sha256').update('hv-lic-env-v2-5a91f3c8d04e72b6a19c3f8e4d70b219').digest();
const PORTABLE_AAD = Buffer.from('HV-LIC-PORTABLE-V2', 'utf8');

function sealPortableLicense(signedLicense) {
  const iv = crypto.randomBytes(12);
  const cipher = crypto.createCipheriv('aes-256-gcm', PORTABLE_KEY, iv);
  cipher.setAAD(PORTABLE_AAD);
  const ct = Buffer.concat([cipher.update(JSON.stringify(signedLicense), 'utf8'), cipher.final()]);
  const tag = cipher.getAuthTag();
  return {
    v: 2,
    alg: 'aes-256-gcm+ed25519',
    iv: iv.toString('base64'),
    tag: tag.toString('base64'),
    ct: ct.toString('base64'),
  };
}

function openPortableLicense(lic) {
  if (!lic || typeof lic !== 'object') return null;
  if (lic.v === 2 && lic.alg === 'aes-256-gcm+ed25519' && lic.iv && lic.tag && lic.ct) {
    const decipher = crypto.createDecipheriv('aes-256-gcm', PORTABLE_KEY, Buffer.from(lic.iv, 'base64'));
    decipher.setAAD(PORTABLE_AAD);
    decipher.setAuthTag(Buffer.from(lic.tag, 'base64'));
    const pt = Buffer.concat([decipher.update(Buffer.from(lic.ct, 'base64')), decipher.final()]).toString('utf8');
    return JSON.parse(pt);
  }
  return lic.payload && lic.sig ? lic : null;
}

function parseDateIso(raw, endOfDay = false) {
  if (!raw) return null;
  const s = String(raw).trim();
  const ms = /^\d{4}-\d{2}-\d{2}$/.test(s)
    ? Date.parse(`${s}T${endOfDay ? '23:59:59.999' : '00:00:00.000'}Z`)
    : Date.parse(s);
  if (!Number.isFinite(ms)) throw new Error(`Invalid date: ${s}`);
  return new Date(ms).toISOString();
}

function featuresForPlan(plan, customFeatures) {
  if (Array.isArray(customFeatures) && customFeatures.length) return customFeatures;
  const p = String(plan || 'pro').trim().toLowerCase();
  return PLAN_FEATURES[p] ? [...PLAN_FEATURES[p]] : [...PLAN_FEATURES.pro];
}

function resolvePrivateKeyPath() {
  const candidates = [
    process.env.HV_VENDOR_PRIVATE_KEY,
    path.join(SERVER_DIR, 'vendor-private.pem'),
    path.join(SERVER_DIR, '..', 'license', 'vendor-private.pem'),
  ].filter(Boolean);
  for (const p of candidates) {
    if (fs.existsSync(p)) return p;
  }
  throw new Error(`vendor-private.pem not found (checked: ${candidates.join(', ')})`);
}

function readPrivateKey() {
  return fs.readFileSync(resolvePrivateKeyPath(), 'utf8');
}

function canonicalJson(value) {
  if (value === null || typeof value !== 'object') return JSON.stringify(value);
  if (Array.isArray(value)) return '[' + value.map(canonicalJson).join(',') + ']';
  const keys = Object.keys(value).filter((k) => value[k] !== undefined).sort();
  return '{' + keys.map((k) => JSON.stringify(k) + ':' + canonicalJson(value[k])).join(',') + '}';
}

function parseRequestBlob(raw) {
  const trimmed = String(raw || '').trim();
  let obj;
  if (trimmed.startsWith('HVREQ1:')) {
    obj = JSON.parse(Buffer.from(trimmed.slice(7).replace(/\s+/g, ''), 'base64').toString('utf8'));
  } else if (trimmed.startsWith('{')) {
    obj = JSON.parse(trimmed);
  } else {
    obj = JSON.parse(Buffer.from(trimmed.replace(/\s+/g, ''), 'base64').toString('utf8'));
  }
  if (!obj || obj.product !== 'HashVault' || !obj.ssdH || !Array.isArray(obj.macH) || !obj.macH.length || !obj.hwid) {
    throw new Error('Invalid HashVault machine activation request.');
  }
  return obj;
}

function loadDb(dbFile = KEYS_FILE) {
  if (!fs.existsSync(dbFile)) return { epoch: 1, keys: {} };
  const parsed = JSON.parse(fs.readFileSync(dbFile, 'utf8'));
  return {
    epoch: Number(parsed.epoch) || 1,
    keys: parsed.keys && typeof parsed.keys === 'object' ? parsed.keys : {},
  };
}

function saveDb(db, dbFile = KEYS_FILE) {
  fs.mkdirSync(path.dirname(dbFile), { recursive: true });
  const tmp = dbFile + '.tmp';
  fs.writeFileSync(tmp, JSON.stringify(db, null, 2) + '\n', { encoding: 'utf8', mode: 0o600 });
  fs.renameSync(tmp, dbFile);
}

function generateKeyCode() {
  const seg = () => crypto.randomBytes(2).toString('hex').toUpperCase();
  return `HVK-${seg()}-${seg()}-${seg()}-${seg()}`;
}

function generateLicenseId(db) {
  const year = new Date().getUTCFullYear();
  const count = Object.keys(db.keys).length + 1;
  return `HV-${year}-${String(count).padStart(4, '0')}`;
}

function createKey({ customer, email = '', organization = '', plan = 'pro', startDate = null, days = 365, expires = null, perpetual = false, licenseId = null, maxMajor = null, features = null }, dbFile = KEYS_FILE) {
  if (!customer || !String(customer).trim()) throw new Error('Customer name is required.');
  const normPlan = String(plan || 'pro').trim().toLowerCase();
  if (!PLAN_FEATURES[normPlan]) {
    throw new Error(`Unknown plan "${plan}". Choose one of: ${Object.keys(PLAN_FEATURES).join(', ')}`);
  }
  const db = loadDb(dbFile);
  let key = generateKeyCode();
  while (db.keys[key]) key = generateKeyCode();

  let id = licenseId ? String(licenseId).trim() : generateLicenseId(db);
  const existingIds = new Set(Object.values(db.keys).map((k) => k.licenseId));
  let n = 2;
  const baseId = id;
  while (existingIds.has(id)) {
    id = `${baseId}-${n++}`;
  }

  const parsedStart = startDate ? parseDateIso(startDate, false) : null;
  const startMs = parsedStart ? Date.parse(parsedStart) : Date.now();

  let fixedExpiresAt = null;
  let validityDays = null;
  if (perpetual) {
    fixedExpiresAt = null;
    validityDays = null;
  } else if (expires) {
    fixedExpiresAt = parseDateIso(expires, true);
    const expMs = Date.parse(fixedExpiresAt);
    if (expMs <= startMs) throw new Error('Expiry date must be after the start date.');
    validityDays = Math.max(1, Math.ceil((expMs - startMs) / 86_400_000));
  } else {
    const d = Number(days);
    if (!Number.isFinite(d) || d <= 0) throw new Error(`Invalid days: ${days}`);
    validityDays = d;
    if (parsedStart) {
      fixedExpiresAt = new Date(startMs + d * 86_400_000).toISOString();
    }
  }

  const record = {
    key,
    licenseId: id,
    customer: String(customer).trim(),
    email: String(email || '').trim(),
    organization: String(organization || '').trim(),
    plan: normPlan,
    startDate: parsedStart,
    validityDays,
    fixedExpiresAt,
    perpetual: Boolean(perpetual),
    maxMajor: Number(maxMajor ?? (normPlan === 'enterprise' ? 2 : 1)),
    features: featuresForPlan(normPlan, features),
    status: 'unused', // unused | active | revoked
    createdAt: new Date().toISOString(),
    activatedAt: null,
    expiresAt: fixedExpiresAt,
    revokedAt: null,
    bound: null, // { displayId, hwid, ssdH, macH }
  };

  db.keys[key] = record;
  saveDb(db, dbFile);
  return record;
}

function sameHardware(bound, req) {
  if (!bound || !req) return false;
  if (!bound.ssdH || bound.ssdH !== req.ssdH) return false;
  if (!Array.isArray(bound.macH) || !Array.isArray(req.macH)) return false;
  return bound.macH.some((m) => req.macH.includes(m));
}

function activateKey({ key, requestBlob }, { dbFile = KEYS_FILE, privKey = readPrivateKey(), nowMs = Date.now() } = {}) {
  const normKey = String(key || '').trim().toUpperCase();
  if (!normKey) return { ok: false, status: 400, code: 'KEY_REQUIRED', message: 'License key is required.' };

  let req;
  try {
    req = parseRequestBlob(requestBlob);
  } catch (err) {
    return { ok: false, status: 400, code: 'BAD_REQUEST', message: err.message };
  }

  const db = loadDb(dbFile);
  const rec = db.keys[normKey];
  if (!rec) {
    return { ok: false, status: 404, code: 'KEY_INVALID', message: 'License key not found.' };
  }
  if (rec.status === 'revoked') {
    return { ok: false, status: 403, code: 'REVOKED', message: 'This license key has been revoked.' };
  }

  if (rec.bound) {
    if (!sameHardware(rec.bound, req)) {
      return {
        ok: false,
        status: 403,
        code: 'KEY_ALREADY_USED',
        message: 'This license key is already bound to another computer (SSD/MAC mismatch).',
      };
    }
  } else {
    rec.bound = {
      displayId: req.displayId || '',
      hwid: req.hwid,
      ssdH: req.ssdH,
      macH: req.macH.slice(0, 3),
    };
    rec.activatedAt = new Date(nowMs).toISOString();
    rec.status = 'active';
    const startIso = rec.startDate || rec.activatedAt;
    if (rec.perpetual) {
      rec.expiresAt = null;
    } else if (rec.fixedExpiresAt) {
      rec.expiresAt = rec.fixedExpiresAt;
    } else {
      rec.expiresAt = new Date(Date.parse(startIso) + (rec.validityDays || 365) * 86_400_000).toISOString();
    }
    saveDb(db, dbFile);
  }

  if (rec.expiresAt && nowMs > Date.parse(rec.expiresAt)) {
    return { ok: false, status: 403, code: 'EXPIRED', message: 'This license key time period has expired.' };
  }

  const startIso = rec.startDate || rec.activatedAt;
  const payload = {
    v: 1,
    product: 'HashVault',
    licenseId: rec.licenseId,
    customer: rec.customer,
    ...(rec.email ? { email: rec.email } : {}),
    ...(rec.organization ? { organization: rec.organization } : {}),
    plan: rec.plan,
    issuedAt: rec.activatedAt,
    notBefore: startIso,
    expiresAt: rec.expiresAt,
    validityDays: rec.validityDays,
    maxMajor: rec.maxMajor,
    features: rec.features,
    hwid: rec.bound.hwid,
    ssdH: rec.bound.ssdH,
    macH: rec.bound.macH,
    epoch: db.epoch,
  };
  const sig = crypto.sign(null, Buffer.from(LICENSE_SIGN_PREFIX + canonicalJson(payload), 'utf8'), privKey).toString('base64');

  return {
    ok: true,
    status: 200,
    license: sealPortableLicense({ payload, sig }),
    meta: payload,
    record: {
      key: rec.key,
      licenseId: rec.licenseId,
      customer: rec.customer,
      email: rec.email || '',
      organization: rec.organization || '',
      plan: rec.plan,
      notBefore: startIso,
      expiresAt: rec.expiresAt,
      validityDays: rec.validityDays,
    },
  };
}

function checkLicenseStatus({ licenseId, hwid }, { dbFile = KEYS_FILE, nowMs = Date.now() } = {}) {
  const db = loadDb(dbFile);
  const rec = Object.values(db.keys).find((k) => k.licenseId === licenseId);
  if (!rec) return { ok: true, found: false, revoked: false, expired: false };
  const revoked = rec.status === 'revoked';
  const expired = Boolean(rec.expiresAt && nowMs > Date.parse(rec.expiresAt));
  const hwMatch = !rec.bound || !hwid || rec.bound.hwid === hwid;
  return {
    ok: true,
    found: true,
    revoked,
    expired,
    hwMatch,
    code: revoked ? 'REVOKED' : expired ? 'EXPIRED' : !hwMatch ? 'HW_MISMATCH' : 'OK',
  };
}

function revokeKeyOrId(target, { unrevoke = false, dbFile = KEYS_FILE } = {}) {
  const norm = String(target || '').trim();
  const db = loadDb(dbFile);
  const rec = db.keys[norm.toUpperCase()] || Object.values(db.keys).find((k) => k.licenseId === norm);
  if (!rec) throw new Error(`No key or licenseId found matching: ${target}`);
  if (unrevoke) {
    rec.status = rec.bound ? 'active' : 'unused';
    rec.revokedAt = null;
  } else {
    rec.status = 'revoked';
    rec.revokedAt = new Date().toISOString();
  }
  db.epoch = (Number(db.epoch) || 1) + 1;
  saveDb(db, dbFile);
  return rec;
}

function extendKey(target, { addDays = null, expires = null, perpetual = false }, { dbFile = KEYS_FILE, nowMs = Date.now() } = {}) {
  const norm = String(target || '').trim();
  const db = loadDb(dbFile);
  const rec = db.keys[norm.toUpperCase()] || Object.values(db.keys).find((k) => k.licenseId === norm);
  if (!rec) throw new Error(`No key or licenseId found matching: ${target}`);

  if (perpetual) {
    rec.perpetual = true;
    rec.fixedExpiresAt = null;
    rec.expiresAt = null;
    rec.validityDays = null;
  } else if (expires) {
    const raw = String(expires).trim();
    const ms = /^\d{4}-\d{2}-\d{2}$/.test(raw) ? Date.parse(`${raw}T23:59:59.999Z`) : Date.parse(raw);
    if (!Number.isFinite(ms)) throw new Error(`Invalid expiry date: ${raw}`);
    const iso = new Date(ms).toISOString();
    rec.perpetual = false;
    rec.fixedExpiresAt = iso;
    rec.expiresAt = rec.bound ? iso : iso;
    rec.validityDays = Math.max(1, Math.ceil((ms - nowMs) / 86_400_000));
  } else {
    const d = Number(addDays);
    if (!Number.isFinite(d) || d <= 0) throw new Error(`Invalid addDays: ${addDays}`);
    rec.perpetual = false;
    if (rec.expiresAt) {
      const base = Math.max(nowMs, Date.parse(rec.expiresAt));
      rec.expiresAt = new Date(base + d * 86_400_000).toISOString();
      if (rec.fixedExpiresAt) rec.fixedExpiresAt = rec.expiresAt;
    }
    rec.validityDays = (Number(rec.validityDays) || 0) + d;
  }
  saveDb(db, dbFile);
  return rec;
}

function resetHardwareBinding(target, { dbFile = KEYS_FILE } = {}) {
  const norm = String(target || '').trim();
  const db = loadDb(dbFile);
  const rec = db.keys[norm.toUpperCase()] || Object.values(db.keys).find((k) => k.licenseId === norm);
  if (!rec) throw new Error(`No key or licenseId found matching: ${target}`);
  rec.bound = null;
  if (rec.status !== 'revoked') rec.status = 'unused';
  if (rec.expiresAt && !rec.fixedExpiresAt) rec.fixedExpiresAt = rec.expiresAt;
  saveDb(db, dbFile);
  return rec;
}

function deleteKey(target, { dbFile = KEYS_FILE } = {}) {
  const norm = String(target || '').trim();
  const db = loadDb(dbFile);
  const key = db.keys[norm.toUpperCase()]
    ? norm.toUpperCase()
    : Object.keys(db.keys).find((k) => db.keys[k].licenseId === norm);
  if (!key) throw new Error(`No key or licenseId found matching: ${target}`);
  const removed = db.keys[key];
  delete db.keys[key];
  saveDb(db, dbFile);
  return removed;
}

const MAX_EVENTS_BYTES = 2 * 1024 * 1024;

function appendEvent(evt, eventsFile = EVENTS_FILE) {
  try {
    fs.mkdirSync(path.dirname(eventsFile), { recursive: true });
    if (fs.existsSync(eventsFile) && fs.statSync(eventsFile).size >= MAX_EVENTS_BYTES) {
      fs.renameSync(eventsFile, `${eventsFile}.1`);
    }
    const row = { ts: new Date().toISOString(), ...evt };
    fs.appendFileSync(eventsFile, JSON.stringify(row) + '\n', { encoding: 'utf8', mode: 0o600 });
  } catch {
    /* ignore log write errors */
  }
}

function readEvents(limit = 100, eventsFile = EVENTS_FILE) {
  if (!fs.existsSync(eventsFile)) return [];
  try {
    const lines = fs.readFileSync(eventsFile, 'utf8').trim().split(/\r?\n/).filter(Boolean);
    return lines.slice(-limit).reverse().map((l) => {
      try { return JSON.parse(l); } catch { return null; }
    }).filter(Boolean);
  } catch {
    return [];
  }
}

function exportLicenseObject(
  { target = null, requestInput = null, customer = null, email = '', organization = '', plan = 'pro', startDate = null, days = 365, expires = null, perpetual = false, licenseId = null },
  { dbFile = KEYS_FILE, privKey = readPrivateKey(), nowMs = Date.now() } = {},
) {
  let reqRaw = requestInput;
  if (reqRaw && fs.existsSync(reqRaw) && fs.statSync(reqRaw).isFile()) {
    reqRaw = fs.readFileSync(reqRaw, 'utf8');
  }

  const db = loadDb(dbFile);
  let rec = null;
  if (target) {
    const norm = String(target).trim();
    rec = db.keys[norm.toUpperCase()] || Object.values(db.keys).find((k) => k.licenseId === norm) || null;
    if (!rec) throw new Error(`No key or licenseId found matching: ${target}`);
    if (rec.status === 'revoked') throw new Error(`License ${rec.licenseId} is REVOKED.`);
  }

  if (!rec) {
    if (!reqRaw) {
      throw new Error('Provide either --key <HVK-...> (for an already-bound key) or --req <HVREQ1 / .hvreq file>.');
    }
    rec = createKey({ customer, email, organization, plan, startDate, days, expires, perpetual, licenseId }, dbFile);
  }

  if (rec.bound && !reqRaw) {
    const startIso = rec.startDate || rec.activatedAt;
    const payload = {
      v: 1,
      product: 'HashVault',
      licenseId: rec.licenseId,
      customer: rec.customer,
      ...(rec.email ? { email: rec.email } : {}),
      ...(rec.organization ? { organization: rec.organization } : {}),
      plan: rec.plan,
      issuedAt: rec.activatedAt,
      notBefore: startIso,
      expiresAt: rec.expiresAt,
      validityDays: rec.validityDays,
      maxMajor: rec.maxMajor,
      features: rec.features,
      hwid: rec.bound.hwid,
      ssdH: rec.bound.ssdH,
      macH: rec.bound.macH,
      epoch: db.epoch,
    };
    if (rec.expiresAt && nowMs > Date.parse(rec.expiresAt)) {
      throw new Error(`License ${rec.licenseId} expired on ${rec.expiresAt}.`);
    }
    const sig = crypto.sign(null, Buffer.from(LICENSE_SIGN_PREFIX + canonicalJson(payload), 'utf8'), privKey).toString('base64');
    return { key: rec.key, license: sealPortableLicense({ payload, sig }), meta: payload, record: rec };
  }

  if (!reqRaw) {
    throw new Error(`Key ${rec.key} is UNUSED (not bound to any PC yet). Pass buyer's HVREQ1 request code to bind and export a .lic file.`);
  }
  const result = activateKey({ key: rec.key, requestBlob: reqRaw }, { dbFile, privKey, nowMs });
  if (!result.ok) throw new Error(result.message);
  const updatedRec = loadDb(dbFile).keys[rec.key];
  return { key: rec.key, license: result.license, meta: result.meta, record: updatedRec };
}

function exportLicenseFile(opts, ctx = {}) {
  const { exportsDir = EXPORTS_DIR } = ctx;
  const out = exportLicenseObject(opts, ctx);
  const safeId = out.meta.licenseId.replace(/[^A-Za-z0-9._-]/g, '_');
  const dest = path.resolve(opts.outPath || path.join(exportsDir, `${safeId}.lic`));
  fs.mkdirSync(path.dirname(dest), { recursive: true });
  fs.writeFileSync(dest, JSON.stringify(out.license, null, 2) + '\n', 'utf8');
  return { filePath: dest, key: out.key, license: out.license, meta: out.meta };
}

module.exports = {
  SERVER_DIR,
  DATA_DIR,
  KEYS_FILE,
  EVENTS_FILE,
  EXPORTS_DIR,
  PLAN_FEATURES,
  ALL_FEATURES,
  featuresForPlan,
  sealPortableLicense,
  openPortableLicense,
  loadDb,
  saveDb,
  createKey,
  activateKey,
  checkLicenseStatus,
  revokeKeyOrId,
  extendKey,
  resetHardwareBinding,
  deleteKey,
  appendEvent,
  readEvents,
  exportLicenseObject,
  exportLicenseFile,
  readPrivateKey,
};
