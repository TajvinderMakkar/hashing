// i18n: t(key, english, vars). English text lives at the call site; other languages are
// keyed catalogs. Missing translations fall back to English (and are caught by a unit test).
import { useApp } from '../store/app';
import { hi } from './hi';

export type Lang = 'en' | 'hi';
const catalogs: Record<Lang, Record<string, string>> = { en: {}, hi };

export function translate(lang: Lang, key: string, en: string, vars?: Record<string, string | number>): string {
  let s = (lang !== 'en' && catalogs[lang][key]) || en;
  if (vars) for (const [k, v] of Object.entries(vars)) s = s.split(`{${k}}`).join(String(v));
  return s;
}

export type T = (key: string, en: string, vars?: Record<string, string | number>) => string;

export function useT(): T {
  const lang = useApp((s) => s.prefs.lang);
  return (key, en, vars) => translate(lang, key, en, vars);
}

export function locale(lang: Lang): string {
  return lang === 'hi' ? 'hi-IN' : 'en-US';
}
