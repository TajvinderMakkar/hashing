// App shell from the design: top bar, collapsible sidebar, breadcrumbs + local notice, status bar, tour.
import { useState, type ReactNode } from 'react';
import { native } from '../api/client';
import { useT } from '../i18n';
import { href, navigate } from '../router';
import { useApp } from '../store/app';
import { BO, Button, FV, HOVER, Icon, Modal, SUBTLE, T1, T2, Toasts } from './ui';

const SELECT = `min-h-[44px] rounded bg-light-surface dark:bg-dark-surface border ${BO} font-label text-label-md ${T1} px-sm ${FV}`;

function initials(name: string): string {
  const parts = name.trim().split(/\s+/).filter(Boolean);
  if (parts.length === 0) return '?';
  return ((parts[0]![0] ?? '') + (parts.length > 1 ? parts[parts.length - 1]![0] : '')).toUpperCase();
}

function Header({ onTour }: { onTour: () => void }) {
  const t = useT();
  const prefs = useApp((s) => s.prefs);
  const setPref = useApp((s) => s.setPref);
  const cases = useApp((s) => s.cases);
  const settings = useApp((s) => s.settings);
  const info = useApp((s) => s.engineInfo);
  const name = (typeof settings.examinerName === 'string' && settings.examinerName) || info?.windowsUser || '';
  const role = typeof settings.examinerRole === 'string' ? settings.examinerRole : '';
  const openCases = cases.filter((c) => !c.archived);
  const modeBtn = (active: boolean) =>
    `min-h-[36px] px-sm rounded-sm font-label text-label-md ${FV} ${active ? 'bg-primary text-on-primary' : `${T2} hover:text-light-on-surface dark:hover:text-dark-on-surface`}`;

  return (
    <header className={`hv-surface sticky top-0 z-30 bg-light-surface dark:bg-dark-surface border-b ${BO} px-md py-sm flex flex-wrap items-center justify-between gap-sm`}>
      <div className="flex items-center gap-md">
        <button type="button" onClick={() => setPref('sidebar', !prefs.sidebar)} aria-label={t('shell.toggleSidebar', 'Toggle navigation sidebar')} title={t('shell.toggleSidebar', 'Toggle navigation sidebar')}
          className={`inline-flex items-center justify-center min-h-[44px] min-w-[44px] rounded border ${BO} ${T1} ${HOVER} ${FV}`}>
          <Icon name="menu" />
        </button>
        <a href={href('dashboard')} className={`flex items-center gap-sm min-h-[44px] rounded px-xs ${FV}`}>
          <span className="inline-flex items-center justify-center w-9 h-9 rounded bg-primary text-on-primary"><Icon name="shield_lock" /></span>
          <div className="flex flex-col">
            <span className={`font-headline text-title-lg ${T1} leading-tight`}>{t('brand', 'HashVault')}</span>
            <span className={`font-label text-label-sm ${T2}`}>{t('brand.sub', 'Forensic Integrity Suite')}</span>
          </div>
        </a>
        <div className={`hidden lg:flex items-center gap-xs pl-md border-l ${BO}`}>
          <label htmlFor="case-selector" className={`font-label text-label-sm ${T2}`}>{t('shell.case', 'Case:')}</label>
          <select id="case-selector" aria-label={t('shell.caseAria', 'Active case or project')} value={prefs.activeCaseId ?? ''}
            onChange={(e) => setPref('activeCaseId', e.target.value ? Number(e.target.value) : null)}
            className={`min-h-[44px] rounded ${SUBTLE} border ${BO} font-label text-label-md ${T1} px-sm ${FV} max-w-[320px]`}>
            {openCases.map((c) => <option key={c.id} value={c.id}>{c.code} — {c.title}</option>)}
            <option value="">{t('shell.noCase', 'Quick Verification (No Case)')}</option>
          </select>
        </div>
      </div>
      <div className="flex flex-wrap items-center gap-sm">
        <div role="group" aria-label={t('shell.modeAria', 'Interface complexity mode')} className={`inline-flex rounded border ${BO} ${SUBTLE} p-xs`}>
          <button type="button" aria-pressed={prefs.mode === 'simple'} onClick={() => setPref('mode', 'simple')} className={modeBtn(prefs.mode === 'simple')}>{t('shell.simple', 'Simple Mode')}</button>
          <button type="button" aria-pressed={prefs.mode === 'expert'} onClick={() => setPref('mode', 'expert')} className={modeBtn(prefs.mode === 'expert')}>{t('shell.expert', 'Expert Mode')}</button>
        </div>
        <label className="sr-only" htmlFor="lang-select">{t('shell.language', 'Language')}</label>
        <select id="lang-select" value={prefs.lang} onChange={(e) => setPref('lang', e.target.value as 'en' | 'hi')} title={t('shell.languageTitle', 'Switch language (English / Hindi)')} className={SELECT}>
          <option value="en">EN</option>
          <option value="hi">हिन्दी (HI)</option>
        </select>
        <label className="sr-only" htmlFor="scale-select">{t('shell.textSize', 'Text size')}</label>
        <select id="scale-select" value={String(prefs.scale)} onChange={(e) => setPref('scale', Number(e.target.value))} title={t('shell.textSizeTitle', 'Adjust text size')} className={SELECT}>
          {[1, 1.25, 1.5, 1.75].map((v) => <option key={v} value={v}>{Math.round(v * 100)}%</option>)}
        </select>
        <label className="sr-only" htmlFor="theme-select">{t('shell.theme', 'Color theme')}</label>
        <select id="theme-select" value={prefs.theme} onChange={(e) => setPref('theme', e.target.value as 'light' | 'dark' | 'hc')} title={t('shell.themeTitle', 'Switch theme (Light, Dark, High-Contrast AAA)')} className={SELECT}>
          <option value="light">{t('shell.light', 'Light')}</option>
          <option value="dark">{t('shell.dark', 'Dark')}</option>
          <option value="hc">{t('shell.hc', 'High Contrast')}</option>
        </select>
        <button type="button" onClick={onTour} aria-label={t('shell.help', 'Open guided help tour')} title={t('shell.helpTitle', 'Help & 4-step tour')}
          className={`inline-flex items-center justify-center gap-xs min-h-[44px] px-sm rounded bg-light-surface dark:bg-dark-surface border ${BO} ${T1} ${HOVER} font-label text-label-md ${FV}`}>
          <Icon name="help" />
          <span className="hidden xl:inline">{t('shell.helpShort', 'Help')}</span>
        </button>
        <a href={href('settings')} title={t('shell.profileTitle', 'Examiner name and role (Settings)')} className={`flex items-center gap-xs pl-sm border-l ${BO} min-h-[44px] rounded ${FV}`}>
          <span className={`inline-flex items-center justify-center w-8 h-8 rounded-full ${SUBTLE} border ${BO} font-label text-label-sm ${T1}`}>{initials(name)}</span>
          <div className="hidden xl:flex flex-col">
            <span className={`font-label text-label-md ${T1} leading-tight`}>{name || t('shell.examiner', 'Examiner')}</span>
            {role && <span className={`font-label text-label-sm ${T2}`}>{role}</span>}
          </div>
        </a>
      </div>
    </header>
  );
}

interface NavItem {
  route: string;
  icon: string;
  key: string;
  en: string;
  feature?: string;
}
const PRIMARY_NAV: NavItem[] = [
  { route: 'dashboard', icon: 'dashboard', key: 'nav.dashboard', en: 'Dashboard' },
  { route: 'new', icon: 'add_circle', key: 'nav.new', en: 'New Hash Job', feature: 'hash' },
  { route: 'verify', icon: 'verified_user', key: 'nav.verify', en: 'Verify / Compare', feature: 'verify' },
  { route: 'results', icon: 'assignment_turned_in', key: 'nav.results', en: 'Results View' },
  { route: 'images', icon: 'photo_library', key: 'nav.images', en: 'Image Analysis', feature: 'image' },
  { route: 'videos', icon: 'video_library', key: 'nav.videos', en: 'Video Analysis', feature: 'video' },
  { route: 'tools', icon: 'construction', key: 'nav.tools', en: 'File Tools', feature: 'tools' },
];
const SECONDARY_NAV: NavItem[] = [
  { route: 'batch', icon: 'layers', key: 'nav.batch', en: 'Batch Jobs' },
  { route: 'cases', icon: 'folder_managed', key: 'nav.cases', en: 'Cases & Evidence' },
  { route: 'reports', icon: 'description', key: 'nav.reports', en: 'Reports' },
  { route: 'libraries', icon: 'library_books', key: 'nav.libraries', en: 'Hash Libraries' },
  { route: 'audit', icon: 'history', key: 'nav.audit', en: 'Audit Log' },
  { route: 'settings', icon: 'settings', key: 'nav.settings', en: 'Settings' },
];

function Sidebar({ active, open }: { active: string; open: boolean }) {
  const t = useT();
  const feats = useApp((s) => s.license?.license?.features);
  const hasFeat = (f?: string) => !f || !feats || feats.includes('*') || feats.includes(f);
  const link = (n: NavItem, secondary: boolean) => {
    const isActive = active === n.route || (n.route === 'results' && active === 'job');
    const locked = !hasFeat(n.feature);
    return (
      <a key={n.route} href={href(n.route)} aria-current={isActive ? 'page' : undefined} tabIndex={open ? undefined : -1}
        className={`flex items-center justify-between gap-sm min-h-[44px] px-sm rounded font-label text-label-md whitespace-nowrap transition-colors duration-state-change ${FV} ${
          isActive ? 'bg-primary text-on-primary' : `${secondary ? T2 : T1} ${HOVER}`}`}>
        <span className="flex items-center gap-sm">
          <Icon name={n.icon} />
          <span>{t(n.key, n.en)}</span>
        </span>
        {locked && <Icon name="lock" size={16} />}
      </a>
    );
  };
  return (
    <aside
      aria-label={t('shell.primaryNav', 'Primary navigation')}
      aria-hidden={!open}
      className={`hv-surface shrink-0 bg-light-surface dark:bg-dark-surface border-light-outline dark:border-dark-outline overflow-hidden transition-[width,opacity] duration-surface-enter ease-surface-enter ${
        open ? 'w-60 opacity-100 border-r' : 'w-0 opacity-0 border-r-0 pointer-events-none'
      }`}
    >
      <nav className="w-60 p-sm flex flex-col gap-xs h-full overflow-y-auto overflow-x-hidden">
        {PRIMARY_NAV.map((n) => link(n, false))}
        <div className={`my-xs border-t ${BO}`} />
        {SECONDARY_NAV.map((n) => link(n, true))}
      </nav>
    </aside>
  );
}

function StatusBar() {
  const t = useT();
  const status = useApp((s) => s.engineStatus);
  const info = useApp((s) => s.engineInfo);
  const health = useApp((s) => s.health);
  const license = useApp((s) => s.license);
  const openssl = info?.libraries.find((l) => l.name === 'OpenSSL');
  const state = status.state === 'ready' && health?.state === 'busy' ? 'busy' : status.state;
  const label = {
    starting: t('engine.starting', 'Engine Starting…'),
    ready: t('engine.ready', 'Engine Ready'),
    busy: t('engine.busy', 'Engine Working'),
    restarting: t('engine.restarting', 'Engine Restarting…'),
    failed: t('engine.failed', 'Engine Unavailable'),
  }[state];
  const color = state === 'failed' ? 'text-error' : state === 'ready' || state === 'busy' ? 'text-success' : 'text-warning';
  const dot = state === 'failed' ? 'bg-error' : state === 'ready' || state === 'busy' ? 'bg-success' : 'bg-warning';
  const gpu = info?.gpu.available ? t('status.gpuOn', 'GPU: {name}', { name: info.gpu.name ?? 'NVIDIA' }) : t('status.gpuOff', 'GPU: Not used');
  const lic = license?.ok ? license.license : undefined;
  const licExpiring = lic?.remainingDays != null && lic.remainingDays <= 14;
  const licLabel = lic
    ? (lic.expiresAt
      ? t('status.licensedDays', 'Licensed: {customer} ({days}d left)', { customer: lic.customer, days: lic.remainingDays ?? 0 })
      : t('status.licensedPerp', 'Licensed: {customer} (Perpetual)', { customer: lic.customer }))
    : null;
  return (
    <footer className={`hv-surface bg-light-surface dark:bg-dark-surface border-t ${BO} px-md py-xs flex flex-wrap items-center justify-between gap-md font-label text-label-sm ${T2}`}>
      <div className="flex items-center gap-md">
        <span className={`inline-flex items-center gap-xs ${color}`} title={status.message}>
          <span className={`inline-block w-2 h-2 rounded-full ${dot}`} aria-hidden="true" />
          <span>{label}{info ? ` (v${info.version})` : ''}</span>
        </span>
        <span className="tabular-nums" title={info?.gpu.reason}>{t('status.cpu', 'CPU: {pct}%', { pct: health ? Math.round(health.cpuPercent) : '—' })} | {gpu}</span>
        <span className="tabular-nums">{t('status.queue', 'Queue: {n}', { n: health ? health.activeJobs.length : 0 })}</span>
      </div>
      <div className="flex items-center gap-md">
        {licLabel && (
          <a href={href('settings')} className={`px-xs py-xs rounded-sm border ${licExpiring ? 'border-warning bg-warning-container text-on-warning-container' : `${BO} ${SUBTLE} ${T1}`} ${FV}`}>
            {licLabel}
          </a>
        )}
        <span>{t('status.offline', 'Offline / Local-Only')}</span>
        {openssl && <span className={`px-xs py-xs rounded-sm ${SUBTLE} ${T1} border ${BO}`}>{t('status.crypto', 'Crypto: OpenSSL {v}', { v: openssl.version })}</span>}
      </div>
    </footer>
  );
}

function TourModal({ onClose }: { onClose: () => void }) {
  const t = useT();
  const [step, setStep] = useState(0);
  const steps = [
    { title: t('tour.1t', '1. Local-Only Processing'), body: t('tour.1b', 'All files are hashed locally on this computer. Nothing is uploaded or transmitted.') },
    { title: t('tour.2t', '2. Choose Simple or Expert Mode'), body: t('tour.2b', 'Use Simple Mode for a guided 3-step workflow, or Expert Mode for full algorithm control.') },
    { title: t('tour.3t', '3. Verify & Compare'), body: t('tour.3b', 'Paste an expected hash, compare two files or folders, or check an entire folder against a checksum file.') },
    { title: t('tour.4t', '4. Audit & Chain of Custody'), body: t('tour.4b', 'Every action is recorded in a tamper-evident, hash-chained audit log, and results can be exported as a PDF report, DFXML, CSV or checksum file.') },
  ];
  const s = steps[step]!;
  return (
    <Modal title={s.title} onClose={onClose}
      footer={<>
        <Button kind="ghost" onClick={onClose}>{t('tour.dismiss', 'Dismiss')}</Button>
        <Button kind="primary" onClick={() => (step < 3 ? setStep(step + 1) : onClose())}>{step === 3 ? t('tour.finish', 'Finish') : t('tour.next', 'Next Step')}</Button>
      </>}>
      <span className={`font-label text-label-sm text-primary dark:text-dark-on-surface`}>{t('tour.step', 'Step {n} of 4', { n: step + 1 })}</span>
      <p className={`font-body text-body-md ${T2}`}>{s.body}</p>
    </Modal>
  );
}

export function PageHeader({ crumbs, title, subtitle, actions }: { crumbs: { label: string; href?: string }[]; title: string; subtitle?: ReactNode; actions?: ReactNode }) {
  const t = useT();
  return (
    <>
      <div className="flex flex-wrap items-center justify-between gap-md">
        <nav aria-label={t('shell.breadcrumb', 'Breadcrumb')}>
          <ol className={`flex items-center gap-xs font-label text-label-md ${T2}`}>
            {crumbs.map((c, i) => (
              <li key={i} className="flex items-center gap-xs">
                {i > 0 && <span aria-hidden="true">/</span>}
                {c.href ? <a href={c.href} className={`hover:underline ${FV}`}>{c.label}</a> : <span className={i === crumbs.length - 1 ? T1 : ''}>{c.label}</span>}
              </li>
            ))}
          </ol>
        </nav>
        <div role="status" className="inline-flex items-center gap-xs px-md py-xs rounded bg-info-container text-on-info-container border border-info/30 font-label text-label-md">
          <Icon name="lock" size={18} />
          <span>{t('shell.localNotice', 'Processed locally – files never leave this computer')}</span>
        </div>
      </div>
      <div className="flex flex-wrap items-end justify-between gap-md">
        <div>
          <h1 className={`font-headline text-headline-lg ${T1}`}>{title}</h1>
          {subtitle && <div className={`font-body text-body-md ${T2} mt-xs max-w-prose`}>{subtitle}</div>}
        </div>
        {actions && <div className="flex flex-wrap items-center gap-sm">{actions}</div>}
      </div>
    </>
  );
}

function EngineBanner() {
  const t = useT();
  const status = useApp((s) => s.engineStatus);
  if (status.state === 'ready' || status.state === 'busy') return null;
  if (status.state === 'failed')
    return (
      <div role="alert" className="hv-surface bg-error-container text-on-error-container border border-error rounded p-md flex flex-wrap items-center justify-between gap-md">
        <div className="flex items-start gap-sm">
          <Icon name="error" size={24} />
          <div>
            <div className="font-title text-title-lg">{t('engine.failedTitle', 'The hashing engine is not running')}</div>
            <div className="font-body text-body-md">{status.message}</div>
          </div>
        </div>
        <div className="flex gap-sm">
          <Button onClick={() => void native('shell.openLogs')} icon="description">{t('engine.openLogs', 'Open log folder')}</Button>
          <Button kind="danger" onClick={() => void native('engine.restart')} icon="restart_alt">{t('engine.restart', 'Restart engine')}</Button>
        </div>
      </div>
    );
  return (
    <div role="status" className="hv-surface bg-warning-container text-on-warning-container border border-warning rounded p-md flex items-center gap-sm">
      <Icon name="hourglass_top" />
      <span className="font-label text-label-md">{status.message ?? t('engine.startingLong', 'Starting the hashing engine…')}</span>
    </div>
  );
}

export function Shell({ route, children }: { route: string; children: ReactNode }) {
  const t = useT();
  const prefs = useApp((s) => s.prefs);
  const setPref = useApp((s) => s.setPref);
  const loaded = useApp((s) => s.prefsLoaded);
  const [tour, setTour] = useState(false);
  const showTour = tour || (loaded && !prefs.tourSeen);
  const closeTour = () => {
    setTour(false);
    if (!prefs.tourSeen) setPref('tourSeen', true);
  };
  return (
    <div className="h-full flex flex-col">
      <a href="#main-content" onClick={(e) => { e.preventDefault(); document.getElementById('main-content')?.focus(); }}
        className="sr-only focus:not-sr-only focus:absolute focus:z-50 focus:p-sm focus:bg-primary focus:text-on-primary">{t('shell.skip', 'Skip to content')}</a>
      <Header onTour={() => setTour(true)} />
      <div className="flex-1 flex min-h-0 overflow-hidden">
        <Sidebar active={route} open={prefs.sidebar} />
        <main id="main-content" tabIndex={-1} className="flex-1 min-w-0 overflow-y-auto outline-none">
          <div className="p-lg flex flex-col gap-lg w-full">
            <EngineBanner />
            <div key={route} className="hv-screen-enter flex flex-col gap-lg">
              {children}
            </div>
          </div>
        </main>
      </div>
      <StatusBar />
      {showTour && <TourModal onClose={closeTour} />}
      <Toasts />
    </div>
  );
}

export function go(name: string, param?: string | number, query?: Record<string, string>) {
  navigate(name, param, query);
}
