// Every user-visible string in the renderer must have a Hindi translation, and each
// translation must keep the same {placeholders} as the English text.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { collectKeys } from '../../scripts/i18n-keys.mjs';

const hiSrc = readFileSync(join(dirname(fileURLToPath(import.meta.url)), '..', '..', 'src', 'renderer', 'i18n', 'hi.ts'), 'utf8');
const hi = new Map([...hiSrc.matchAll(/^\s*'([\w.-]+)':\s*'((?:\\.|[^'])*)',?\s*$/gm)].map((m) => [m[1], m[2]]));
const placeholders = (s) => [...s.matchAll(/\{(\w+)\}/g)].map((m) => m[1]).sort();

test('Hindi catalog covers every key', () => {
  const missing = [...collectKeys().keys()].filter((k) => !hi.has(k));
  assert.deepEqual(missing, []);
});

test('Hindi translations keep the placeholders', () => {
  const bad = [];
  for (const [k, en] of collectKeys()) {
    const h = hi.get(k);
    if (h !== undefined && placeholders(h).join() !== placeholders(en).join()) bad.push(`${k}: en ${placeholders(en)} / hi ${placeholders(h)}`);
  }
  assert.deepEqual(bad, []);
});

test('Hindi catalog has no stale keys', () => {
  const keys = collectKeys();
  // state.cancelled is used through a computed key (t(`state.${f}`)).
  const stale = [...hi.keys()].filter((k) => !keys.has(k) && k !== 'state.cancelled');
  assert.deepEqual(stale, []);
});
