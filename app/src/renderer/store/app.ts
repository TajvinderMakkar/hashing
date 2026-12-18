// Global app state: preferences, engine status/info/health, cases, live job progress, toasts.
import { create } from 'zustand';
import type { EngineStatus, LicenseStatusInfo } from '@shared/ipc';
import { call, native, onEngineEvent, onEngineStatus, onLicenseStatus } from '../api/client';
import type { Algorithm, Case, EngineHealth, EngineInfo, LiveJob } from '../api/types';

export interface Prefs {
  theme: 'light' | 'dark' | 'hc';
  scale: number;
  lang: 'en' | 'hi';
  mode: 'simple' | 'expert';
  sidebar: boolean;
  expertTerms: boolean;
  activeCaseId: number | null;
  tourSeen: boolean;
}

const defaultPrefs: Prefs = {
  theme: 'light',
  scale: 1,
  lang: 'en',
  mode: 'expert',
  sidebar: true,
  expertTerms: false,
  activeCaseId: null,
  tourSeen: false,
};

// Settings -> Hashing & reports (engine settings key "hashing"; main.ts enforces the two switches).
export interface HashingSettings {
  algorithms: string[];
  allowMerkle: boolean;
  reportMetadata: boolean;
}
export const FACTORY_ALGORITHMS = ['sha256', 'sha512', 'md5'];
export const DEFAULTABLE_ALGORITHMS: [string, string][] = [
  ['sha256', 'SHA-256'], ['sha512', 'SHA-512'], ['md5', 'MD5'], ['sha1', 'SHA-1'], ['sha3-256', 'SHA3-256'], ['blake3', 'BLAKE3'], ['crc32', 'CRC32'],
];
export function hashingSettings(settings: Record<string, unknown>): HashingSettings {
  const s = (settings.hashing ?? {}) as Partial<HashingSettings>;
  const chosen = Array.isArray(s.algorithms) ? s.algorithms.filter((k) => DEFAULTABLE_ALGORITHMS.some(([a]) => a === k)) : [];
  return {
    algorithms: chosen.length ? chosen : FACTORY_ALGORITHMS,
    allowMerkle: s.allowMerkle === true,
    reportMetadata: s.reportMetadata !== false,
  };
}

export interface Toast {
  id: number;
  kind: 'success' | 'error' | 'info';
  text: string;
}

interface AppState {
  prefs: Prefs;
  prefsLoaded: boolean;
  license: LicenseStatusInfo | null;
  settings: Record<string, unknown>;
  engineStatus: EngineStatus;
  engineInfo: EngineInfo | null;
  health: EngineHealth | null;
  algorithms: Algorithm[];
  cases: Case[];
  live: Record<number, LiveJob>;
  jobEvents: number; // increments on every job.state notification (screens refetch on change)
  toasts: Toast[];
  setPref<K extends keyof Prefs>(k: K, v: Prefs[K]): void;
  setSetting(key: string, value: unknown): Promise<void>;
  refreshCases(): Promise<void>;
  toast(kind: Toast['kind'], text: string): void;
  dismissToast(id: number): void;
}

let toastId = 1;

export const useApp = create<AppState>((set, get) => ({
  prefs: defaultPrefs,
  prefsLoaded: false,
  license: null,
  settings: {},
  engineStatus: { state: 'starting', restarts: 0 },
  engineInfo: null,
  health: null,
  algorithms: [],
  cases: [],
  live: {},
  jobEvents: 0,
  toasts: [],
  setPref(k, v) {
    const prefs = { ...get().prefs, [k]: v };
    set({ prefs });
    applyPrefs(prefs);
    // Persisted in the engine's settings table so preferences survive reinstalls of the UI.
    void call('settings.set', { key: 'ui', value: prefs }).catch(() => undefined);
  },
  async setSetting(key, value) {
    await call('settings.set', { key, value });
    set({ settings: { ...get().settings, [key]: value } });
  },
  async refreshCases() {
    try {
      const cases = await call<Case[]>('cases.list', { includeArchived: true });
      set({ cases });
    } catch {
      /* engine not ready; the next status change retries */
    }
  },
  toast(kind, text) {
    const id = toastId++;
    set({ toasts: [...get().toasts, { id, kind, text }] });
    setTimeout(() => get().dismissToast(id), kind === 'error' ? 9000 : 4000);
  },
  dismissToast(id) {
    set({ toasts: get().toasts.filter((t) => t.id !== id) });
  },
}));

export function applyPrefs(p: Prefs): void {
  const root = document.documentElement;
  root.classList.remove('dark', 'high-contrast');
  if (p.theme === 'dark') root.classList.add('dark');
  if (p.theme === 'hc') root.classList.add('high-contrast');
  root.style.setProperty('--hv-scale', String(p.scale));
  root.lang = p.lang;
}

async function loadEngineData(): Promise<void> {
  const st = useApp.getState();
  try {
    const [info, algorithms, settings] = await Promise.all([
      call<EngineInfo>('engine.info'),
      call<Algorithm[]>('algorithms.list'),
      call<Record<string, unknown>>('settings.get'),
    ]);
    const saved = (settings.ui ?? {}) as Partial<Prefs>;
    const prefs = st.prefsLoaded ? st.prefs : { ...defaultPrefs, ...saved };
    useApp.setState({ engineInfo: info, algorithms, settings, prefs, prefsLoaded: true });
    applyPrefs(prefs);
    await st.refreshCases();
  } catch {
    /* status listener will retry when the engine becomes ready */
  }
}

async function pollHealth(): Promise<void> {
  const s = useApp.getState().engineStatus.state;
  if (s !== 'ready' && s !== 'busy') return;
  try {
    const health = await call<EngineHealth>('engine.health');
    const live: Record<number, LiveJob> = {};
    for (const j of health.activeJobs) live[j.jobId] = j;
    useApp.setState({ health, live });
  } catch {
    /* transient */
  }
}

export function startAppStore(): void {
  applyPrefs(defaultPrefs);
  onEngineStatus((s) => {
    const prev = useApp.getState().engineStatus.state;
    useApp.setState({ engineStatus: s });
    if (s.state === 'ready' && prev !== 'ready') void loadEngineData();
  });
  onEngineEvent((e) => {
    if (e.method === 'job.progress') {
      const l = e.params as LiveJob;
      useApp.setState((st) => ({ live: { ...st.live, [l.jobId]: l } }));
    } else if (e.method === 'job.state') {
      const j = e.params as { id: number; state: string };
      useApp.setState((st) => {
        const live = { ...st.live };
        if (['completed', 'cancelled', 'failed'].includes(j.state)) delete live[j.id];
        else if (live[j.id]) live[j.id] = { ...live[j.id], state: j.state as LiveJob['state'] };
        return { live, jobEvents: st.jobEvents + 1 };
      });
    }
  });
  onLicenseStatus((license) => {
    const prevOk = useApp.getState().license?.ok;
    useApp.setState({ license });
    if (license.ok && !prevOk) void useApp.getState().refreshCases();
  });
  void native<LicenseStatusInfo>('license.status').then((license) => {
    useApp.setState({ license });
  }).catch(() => undefined);
  // The engine may already be ready before this window subscribed.
  void native<{ engineStatus: EngineStatus }>('app.info').then((i) => {
    useApp.setState({ engineStatus: i.engineStatus });
    if (i.engineStatus.state === 'ready') void loadEngineData();
  });
  setInterval(pollHealth, 1000);
}
