// File Tools: the main-process side of the Tools screen. The renderer only sends file
// numbers from the list kept here, plus options; everything else happens in this file.
const fs = require('fs');
const fsp = require('fs/promises');
const path = require('path');
const crypto = require('crypto');
const { createJob, gpuBackendReady } = require('./hash_engine');
const { createHasher, createHmacHasher } = require('./hashers');
const { runTool } = require('./tools');
const { ffmpegAvailable } = require('./media_meta');
const { describeFiles } = require('./metadata');
const { getMACAddress, displayMAC, formatFileSize } = require('./system_info');
const report = require('./report');

const LABELS = { md5: 'MD5', sha1: 'SHA-1', sha256: 'SHA-256', sha384: 'SHA-384', sha512: 'SHA-512', sha3: 'SHA3-256', blake3: 'BLAKE3', crc32: 'CRC32', xxh32: 'xxHash32' };
const MAX_FILES = 200000;
const MAX_ROWS = 500, MAX_LINES = 200;

let files = [];          // { path, name, size }
let last = null;         // the result on screen: full rows plus what can be saved
let running = null;      // { cancel, abort, progress }

async function add(paths) {
  if (running) throw new Error('Wait for the running task to finish, or cancel it.');
  const known = new Set(files.map(f => f.path));
  const visit = async (full, name) => {
    if (files.length >= MAX_FILES) return;
    const stat = await fsp.lstat(full).catch(() => null);
    if (!stat) return;
    if (stat.isDirectory()) {
      const entries = await fsp.readdir(full).catch(() => []);
      for (const entry of entries.sort()) await visit(path.join(full, entry), `${name}/${entry}`);
    } else if (stat.isFile() && !known.has(full)) {
      known.add(full);
      files.push({ path: full, name, size: stat.size });
    }
  };
  for (const p of paths) await visit(path.resolve(p), path.basename(p));
  return list();
}

const list = () => ({ files: files.map(({ name, size }) => ({ name, size })), capped: files.length >= MAX_FILES });

function clear() {
  if (running) throw new Error('Wait for the running task to finish, or cancel it.');
  files = [];
  last = null;
  return list();
}

function show(title, rows, summary, saves = {}, extra = {}) {
  last = { title, rows, saves, ...extra };
  return {
    title, summary,
    totalRows: rows.length,
    rows: rows.slice(0, MAX_ROWS).map(r => ({ name: r.name, error: r.error, lines: (r.lines || []).slice(0, MAX_LINES) })),
    saves: ['csv', ...Object.keys(saves)]
  };
}

class Cancelled extends Error {
  constructor() { super('Cancelled'); }
}
const check = () => { if (running.abort.signal.aborted) throw new Cancelled(); };

async function hashMany(chosen, algorithms, rounds = 1, engine = 'cpu', key) {
  const results = new Array(chosen.length);
  const job = createJob({ files: chosen, algorithms, rounds, engine: engine === 'gpu' ? 'cuda' : 'auto', key }, p => {
    for (const r of p.results) results[r.index] = r;
    running.progress = { label: `${p.done} / ${p.total} files`, value: p.totalBytes ? Math.min(1, p.doneBytes / p.totalBytes) : 0 };
  });
  running.cancel = () => job.cancel();
  const outcome = await job.run();
  running.cancel = null;
  check();
  return { results, warning: outcome.warning };
}

async function eachFile(chosen, work) {
  const rows = [];
  for (const [i, f] of chosen.entries()) {
    check();
    running.progress = { label: `${i + 1} / ${chosen.length}: ${f.name}`, value: i / chosen.length };
    try {
      rows.push({ name: f.name, ...await work(f) });
    } catch (err) {
      rows.push({ name: f.name, lines: [], error: err.message });
    }
  }
  check();
  return rows;
}

const byName = (a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0);
const sha256 = data => crypto.createHash('sha256').update(data).digest('hex');

async function sha256Entries(chosen) {
  const { results } = await hashMany(chosen, ['sha256']);
  const entries = chosen.map((f, i) => ({ ...f, hash: results[i]?.hashes?.sha256, error: results[i]?.error || (results[i] ? undefined : 'Not hashed') }));
  return entries.sort(byName);
}

function requireAll(entries) {
  const failed = entries.filter(e => e.error);
  if (failed.length) throw new Error(`Not created: ${failed.length} file(s) could not be read. First: ${failed[0].name} (${failed[0].error})`);
}

// leaf = SHA256(0x00 | path | 0x00 | file hash), node = SHA256(0x01 | left | right); an odd node moves up.
function merkleLevels(entries) {
  let level = entries.map(e => sha256(Buffer.concat([Buffer.from([0]), Buffer.from(e.name), Buffer.from([0]), Buffer.from(e.hash, 'hex')])));
  const levels = [level];
  while (level.length > 1) {
    const next = [];
    for (let i = 0; i < level.length; i += 2) {
      next.push(i + 1 < level.length ? sha256(Buffer.concat([Buffer.from([1]), Buffer.from(level[i], 'hex'), Buffer.from(level[i + 1], 'hex')])) : level[i]);
    }
    levels.push(level = next);
  }
  return levels;
}

const json = (name, value) => ({ name, ext: 'json', content: JSON.stringify(value, null, 2) });

// ---------- verify against pasted checksums ----------
const BY_LENGTH = { 8: ['crc32', 'xxh32'], 32: ['md5'], 40: ['sha1'], 64: ['sha256', 'sha3', 'blake3'], 96: ['sha384'], 128: ['sha512'] };

function parseChecksums(text) {
  const entries = [];
  for (const raw of String(text).split(/\r?\n/)) {
    const line = raw.trim();
    if (!line || line.startsWith('#') || line.startsWith(';')) continue;
    let m = line.match(/^[A-Za-z0-9-]+\s*\((.+)\)\s*=\s*([0-9a-fA-F]+)$/);
    if (m) { if (BY_LENGTH[m[2].length]) entries.push({ name: m[1], hash: m[2].toLowerCase() }); continue; }
    m = line.match(/^([0-9a-fA-F]+)(?:\s+[*]?(.+))?$/);
    if (m && BY_LENGTH[m[1].length]) entries.push({ name: m[2] || null, hash: m[1].toLowerCase() });
  }
  return entries;
}

const baseName = p => String(p).split(/[\\/]/).pop().toLowerCase();

async function verify(chosen, { text }) {
  const entries = parseChecksums(text || '');
  if (!entries.length) throw new Error('No valid checksum found. Paste a hash or a checksum list.');
  const algorithms = [...new Set(entries.flatMap(e => BY_LENGTH[e.hash.length]))];
  const { results } = await hashMany(chosen, algorithms);
  const named = entries.filter(e => e.name), used = new Set();
  let ok = 0, bad = 0;
  const rows = chosen.map((f, i) => {
    const r = results[i];
    if (!r || r.error) return { name: f.name, lines: [], error: r?.error || 'Not hashed' };
    const own = named.filter(e => baseName(e.name) === baseName(f.name));
    const candidates = own.length ? own : entries.filter(e => !e.name);
    if (!candidates.length) return { name: f.name, lines: [['Status', 'No checksum listed for this file']] };
    own.forEach(e => used.add(e));
    for (const e of candidates) {
      const a = BY_LENGTH[e.hash.length].find(x => r.hashes[x] === e.hash);
      if (a) { ok++; return { name: f.name, lines: [['Status', 'MATCH ✔'], ['Algorithm', LABELS[a]], ['Hash', e.hash]] }; }
    }
    bad++;
    const e = candidates[0], a = BY_LENGTH[e.hash.length][0];
    return { name: f.name, lines: [['Status', 'MISMATCH ✘ (file is different or damaged)'], ['Expected', e.hash], [`Actual ${LABELS[a]}`, r.hashes[a]]] };
  });
  named.filter(e => !used.has(e)).forEach(e => rows.push({ name: e.name, lines: [['Status', 'Listed in the checksum list but not selected here']] }));
  return show('Checksum verification', rows, `${ok} match, ${bad} mismatch, ${rows.length - ok - bad} other`);
}

// ---------- actions ----------
const hashRows = (chosen, results, algorithms, prefix = '') => chosen.map((f, i) => {
  const r = results[i];
  if (!r || r.error) return { name: f.name, lines: [], error: r?.error || 'Not hashed' };
  return { name: f.name, lines: [['Size', formatFileSize(f.size)], ...algorithms.map(a => [prefix + LABELS[a], r.hashes[a]]), ['Engine', r.engine]] };
});

async function collectRecords(chosen, options) {
  const algorithms = options.algorithms;
  const needed = [...new Set([...algorithms, 'sha256'])];
  const { results } = await hashMany(chosen, needed, options.rounds);
  // The master hash is over plain SHA-256, so it is left out when extra rounds are on.
  let merkleRoot = null;
  if (options.masterHash && options.rounds === 1 && results.every(r => r && !r.error)) {
    const entries = chosen.map((f, i) => ({ name: f.name, hash: results[i].hashes.sha256 })).sort(byName);
    merkleRoot = merkleLevels(entries).at(-1)[0];
  }
  const records = chosen.map((f, i) => {
    const r = results[i];
    const error = r?.error || (r ? undefined : 'Not hashed');
    return { ...f, error, hashes: error ? {} : Object.fromEntries(algorithms.map(a => [a, r.hashes[a]])) };
  }).sort(byName);
  return { records, merkleRoot, algorithms };
}

const recordRows = data => data.records.map(r => ({
  name: r.name, error: r.error, lines: r.error ? [] : data.algorithms.map(a => [LABELS[a], r.hashes[a]])
}));

const PER_FILE = {
  signature: 'File signatures',
  entropy: 'Entropy analysis',
  'archive-list': 'Archive contents',
  'archive-hash': 'Hash of every file inside (SHA-256)',
  'archive-verify': 'Archive integrity',
  'doc-text': 'Extracted text',
  'doc-meta': 'Document metadata',
  'doc-pages': 'Hash per page (SHA-256 of page text)',
  'image-meta': 'Image metadata (EXIF)',
  'video-meta': 'Video metadata',
  'video-frames': 'All video frames (SHA-256)'
};

const ACTIONS = {
  async hash(chosen, o) {
    const { results, warning } = await hashMany(chosen, o.algorithms, o.rounds, o.engine);
    const rows = hashRows(chosen, results, o.algorithms);
    return show('Hashes', rows, `${chosen.length} file(s), ${o.rounds} round(s)${warning ? `. ${warning}` : ''}`);
  },
  async hmac(chosen, o) {
    if (!o.key) throw new Error('Enter a secret key or salt.');
    const a = o.hmacAlgorithm;
    if (!['md5', 'sha1', 'sha256', 'sha384', 'sha512', 'sha3'].includes(a)) throw new Error(`HMAC is not available for ${LABELS[a] || a}`);
    const { results } = await hashMany(chosen, [a], 1, 'cpu', o.key);
    return show(`HMAC-${LABELS[a]}`, hashRows(chosen, results, [a], 'HMAC-'), `${chosen.length} file(s). The key is not saved.`);
  },
  verify,
  async merkle(chosen) {
    const entries = await sha256Entries(chosen);
    requireAll(entries);
    const levels = merkleLevels(entries);
    const root = levels.at(-1)[0];
    const rows = [{ name: 'Folder master hash', lines: [['MASTER HASH (Merkle root)', root]] }];
    levels.slice(0, -1).reverse().forEach((level, depth) => {
      const leaves = depth === levels.length - 2;
      rows.push({ name: leaves ? 'Leaves (one per file)' : `Level ${depth + 1}`, lines: level.map((h, i) => [leaves ? entries[i].name : `Node ${i + 1}`, h]) });
    });
    return show('Merkle tree (SHA-256)', rows, `${entries.length} file(s), ${levels.length} level(s)`,
      { tree: json('merkle-tree.json', { root, files: entries.map(e => ({ path: e.name, sha256: e.hash })), levels }) });
  },
  async duplicates(chosen) {
    const bySize = new Map();
    for (const f of chosen) (bySize.get(f.size) || bySize.set(f.size, []).get(f.size)).push(f);
    const candidates = [...bySize.values()].filter(g => g.length > 1).flat();
    const entries = candidates.length ? await sha256Entries(candidates) : [];
    const groups = new Map();
    for (const e of entries) if (!e.error) (groups.get(e.hash) || groups.set(e.hash, []).get(e.hash)).push(e);
    const duplicates = [...groups.values()].filter(g => g.length > 1);
    const wasted = duplicates.reduce((sum, g) => sum + g[0].size * (g.length - 1), 0);
    const rows = duplicates.map((g, i) => ({
      name: `Group ${i + 1}: ${g.length} identical files (${formatFileSize(g[0].size)} each)`,
      lines: [['SHA-256', g[0].hash], ...g.map((e, n) => [`Copy ${n + 1}`, e.name])]
    }));
    entries.filter(e => e.error).forEach(e => rows.push({ name: e.name, lines: [], error: e.error }));
    if (!duplicates.length) rows.unshift({ name: 'No duplicates found', lines: [] });
    return show('Duplicate detection', rows, `${chosen.length} file(s) checked, ${duplicates.length} group(s), ${formatFileSize(wasted)} can be freed`);
  },
  async compare(chosen) {
    if (chosen.length < 2) throw new Error('Select at least 2 files to compare.');
    const [reference, ...others] = chosen;
    const rows = await eachFile(others, async f => {
      const r = await runTool('compare', reference.path, { other: f.path }, running.abort.signal);
      return { name: `${reference.name}  ⇄  ${f.name}`, lines: r.lines, error: r.error };
    });
    return show('Byte-by-byte comparison', rows, `Every file is compared with the first one: ${reference.name}`);
  },
  async details(chosen, o) {
    running.progress = { label: 'Reading file owners...', value: 0 };
    const found = await describeFiles(chosen.map(f => f.path), { full: o.full });
    const rows = await eachFile(chosen, async f => {
      const meta = found.get(f.path);
      if (meta.error) throw new Error(meta.error);
      return { lines: meta.rows };
    });
    return show(o.full ? 'Full metadata' : 'File details', rows, 'Only what is stored in each file or on this disk is listed.');
  },
  async json(chosen, o) {
    const data = await collectRecords(chosen, o);
    return show('Export JSON', recordRows(data), `${data.records.length} file(s) ready. Press Save JSON.`, {
      json: json('hashes.json', {
        generatedAt: new Date().toISOString(), fileCount: data.records.length, algorithms: data.algorithms, rounds: o.rounds,
        ...(data.merkleRoot && { merkleRoot: data.merkleRoot }),
        files: data.records.map(r => ({ file: r.name, size: r.size, ...r.hashes, error: r.error }))
      })
    });
  },
  async report(chosen, o) {
    const data = await collectRecords(chosen, o);
    return show('Report', recordRows(data), `${data.records.length} file(s) hashed. Press Save PDF or Save HTML.`, { pdf: true, html: true },
      { report: { files: data.records, algorithms: data.algorithms, rounds: o.rounds, merkleRoot: data.merkleRoot, includeMetadata: o.metadata !== false } });
  },
  async chain(chosen) {
    const entries = await sha256Entries(chosen);
    requireAll(entries);
    let previous = '0'.repeat(64);
    const chain = entries.map((e, index) => {
      const link = { index, file: e.name, size: e.size, sha256: e.hash, previous };
      previous = link.hash = sha256(JSON.stringify([previous, index, e.name, e.size, e.hash]));
      return link;
    });
    return show('Audit chain', [{ name: 'Chain head', lines: [['HEAD', previous]] },
      ...chain.map(c => ({ name: `#${c.index} ${c.file}`, lines: [['SHA-256', c.sha256], ['Link', c.hash]] }))],
    `${chain.length} link(s). Save it now, verify later to see what changed.`,
    { chain: json('audit-chain.json', { createdAt: new Date().toISOString(), head: previous, chain }) });
  },
  async 'chain-verify'(chosen, o, data) {
    const chain = data?.chain;
    if (!Array.isArray(chain)) throw new Error('This is not an audit chain file.');
    const entries = await sha256Entries(chosen);
    const problems = [];
    let previous = '0'.repeat(64);
    for (const e of chain) {
      if (e.previous !== previous || e.hash !== sha256(JSON.stringify([previous, e.index, e.file, e.size, e.sha256]))) problems.push(['Chain broken', `entry ${e.index} (${e.file}) was edited`]);
      previous = e.hash;
    }
    if (chain.length && data.head !== previous) problems.push(['Chain broken', 'entries were added or removed at the end']);
    const now = new Map(entries.map(e => [e.name, e]));
    for (const e of chain) {
      const file = now.get(e.file);
      if (!file) problems.push(['Missing', e.file]);
      else if (file.error) problems.push(['Unreadable', `${e.file}: ${file.error}`]);
      else if (file.hash !== e.sha256) problems.push(['Changed', e.file]);
      now.delete(e.file);
    }
    now.forEach((e, name) => problems.push(['New file', name]));
    return show('Audit chain verification', [problems.length
      ? { name: `${problems.length} problem(s) found`, lines: problems }
      : { name: 'Chain is intact and every file is unchanged', lines: [['Entries', String(chain.length)]] }],
    'Compared the saved chain with the files selected now.');
  }
};

for (const [tool, title] of Object.entries(PER_FILE)) {
  ACTIONS[tool] = async chosen => {
    const texts = [];
    const rows = await eachFile(chosen, async f => {
      const r = await runTool(tool, f.path, {}, running.abort.signal);
      if (r.fullText !== undefined) texts.push(`===== ${f.name} =====\n${r.fullText}`);
      const lines = r.all || r.lines || [];
      // long text (extracted text, archive listings) is shown as one more line
      return { lines: r.text ? [...lines, ['Text', r.text]] : lines, error: r.error };
    });
    return show(title, rows, `${rows.length} file(s)`, texts.length ? { text: { name: 'extracted-text.txt', ext: 'txt', content: texts.join('\n\n') } } : {});
  };
}

async function run(action, indexes, options, data) {
  if (running) throw new Error('Another task is already running.');
  const chosen = indexes.map(i => files[i]).filter(Boolean);
  if (!chosen.length) throw new Error('Select at least one file.');
  running = { abort: new AbortController(), cancel: null, progress: { label: '', value: 0 } };
  try {
    return await ACTIONS[action](chosen, options, data);
  } finally {
    running = null;
  }
}

const status = () => running ? { running: true, ...running.progress } : { running: false };

function cancel() {
  if (running) {
    running.abort.abort();
    running.cancel?.();
  }
  return true;
}

function text({ text, algorithm, rounds, key }) {
  if (key) return createHmacHasher(algorithm, key).update(Buffer.from(text)).digest();
  let hex = createHasher(algorithm).update(Buffer.from(text)).digest();
  for (let r = 1; r < rounds; r++) hex = createHasher(algorithm).update(hex).digest();
  return hex;
}

// ---------- saving ----------
const csvCell = value => {
  let s = String(value ?? '');
  if (/^[=+\-@\t\r]/.test(s)) s = `'${s}`; // spreadsheets would run it as a formula
  return `"${s.replace(/"/g, '""')}"`;
};

// ask(defaultName, extension) -> chosen path or null; printPdf(html) -> Buffer
async function save(kind, { ask, printPdf, registry, license }) {
  if (!last) throw new Error('There is nothing to save yet.');
  if (kind === 'csv' || kind === 'pdf' || kind === 'html') {
    let prepared, algorithms = [];
    if (kind === 'csv') {
      const rows = [['File', 'Field', 'Value']];
      for (const r of last.rows) {
        if (r.error) rows.push([r.name, 'Error', r.error]);
        for (const [k, v] of r.lines || []) rows.push([r.name, k, v]);
      }
      prepared = await report.prepareCSV({ text: rows.map(r => r.map(csvCell).join(',')).join('\r\n'), fileCount: last.rows.length, algorithms, license }, registry);
    } else {
      if (!last.report) throw new Error('Make a report first.');
      prepared = await report.buildReport({ ...last.report, license }, registry);
    }
    const target = await ask(`${prepared.id}.${kind}`, kind);
    if (!target) return null;
    if (kind === 'pdf') await fsp.writeFile(target, await printPdf(prepared.html, prepared.id, license?.licenseId || ''));
    else await fsp.writeFile(target, kind === 'csv' ? prepared.data : prepared.html, 'utf8');
    const hash = await report.remember(prepared, target, registry);
    return { path: target, id: prepared.id, hash };
  }
  const item = Object.hasOwn(last.saves, kind) ? last.saves[kind] : null;
  if (!item || !item.content) throw new Error('This result cannot be saved that way.');
  const target = await ask(item.name, item.ext);
  if (!target) return null;
  await fsp.writeFile(target, item.content, 'utf8');
  return { path: target };
}

async function trace(file, registry) {
  const traced = await report.traceReport(file, registry);
  return show('Trace report', [{ name: path.basename(file), lines: [['Result', traced.status], ...traced.rows] }], traced.status);
}

async function info() {
  return { mac: displayMAC(await getMACAddress()), gpu: gpuBackendReady(), ffmpeg: await ffmpegAvailable() };
}

module.exports = { add, list, clear, run, status, cancel, text, save, trace, info, ACTION_NAMES: Object.keys(ACTIONS) };
