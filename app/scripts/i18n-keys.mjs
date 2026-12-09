// Lists every t('key', 'English', …) call in the renderer. Used by the i18n coverage test
// and by `node scripts/i18n-keys.mjs` to print the keys that the Hindi catalog is missing.
import { readFileSync, readdirSync, statSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..', 'src', 'renderer');

function files(dir) {
  return readdirSync(dir).flatMap((n) => {
    const p = join(dir, n);
    return statSync(p).isDirectory() ? files(p) : /\.tsx?$/.test(n) && !n.endsWith('hi.ts') ? [p] : [];
  });
}

// Matches t('key', 'text' or "text" or `text`.
const re = /\bt\(\s*(['"`])([\w.-]+)\1\s*,\s*(['"`])((?:\\.|(?!\3).)*)\3/gs;

export function collectKeys() {
  const keys = new Map();
  for (const f of files(root)) {
    const src = readFileSync(f, 'utf8');
    for (const m of src.matchAll(re)) {
      if (!keys.has(m[2])) keys.set(m[2], m[4].replace(/\\(.)/g, '$1'));
    }
    // Tables of { key: '…', en: '…' } that are translated later with t(x.key, x.en).
    for (const m of src.matchAll(/\bkey:\s*'([\w.-]+)',\s*en:\s*'((?:\\.|[^'])*)'/g)) {
      if (!keys.has(m[1])) keys.set(m[1], m[2].replace(/\\(.)/g, '$1'));
    }
  }
  return keys;
}

if (process.argv[1] && fileURLToPath(import.meta.url) === process.argv[1]) {
  const keys = collectKeys();
  const mode = process.argv[2];
  if (mode === '--missing') {
    const hiSrc = readFileSync(join(root, 'i18n', 'hi.ts'), 'utf8');
    for (const [k, v] of keys) if (!hiSrc.includes(`'${k}':`)) console.log(`${k}\t${v}`);
  } else {
    for (const [k, v] of keys) console.log(`${k}\t${v}`);
  }
  console.error(`${keys.size} keys`);
}
