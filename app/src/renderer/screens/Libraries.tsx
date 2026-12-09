import { useCallback, useEffect, useState } from 'react';
import { call, errorMessage, native } from '../api/client';
import type { Job, Library, LibraryHit } from '../api/types';
import { PageHeader } from '../components/Shell';
import {
  Alert, Badge, Button, EmptyState, Field, INPUT, Modal, ProgressBar, SURF, T1, T2, TBODY, TH, THEAD,
} from '../components/ui';
import { locale, useT, type T } from '../i18n';
import { baseName, formatBytes, formatNumber, normalizeHexInput, utcString } from '../lib/format';
import { href } from '../router';
import { useApp } from '../store/app';

type Cls = Library['classification'];

export function classificationMeta(t: T, c: Cls): { tone: 'success' | 'error' | 'neutral'; icon: string; label: string } {
  if (c === 'known_good') return { tone: 'success', icon: 'verified', label: t('lib.good', 'Known good') };
  if (c === 'known_bad') return { tone: 'error', icon: 'dangerous', label: t('lib.bad', 'Known bad') };
  return { tone: 'neutral', icon: 'help', label: t('lib.unknown', 'Unclassified') };
}

function ImportDialog({ onClose, onStarted }: { onClose: () => void; onStarted: (jobId: number) => void }) {
  const t = useT();
  const [path, setPath] = useState('');
  const [name, setName] = useState('');
  const [cls, setCls] = useState<Cls>('known_good');
  const [format, setFormat] = useState<'auto' | 'nsrl' | 'list'>('auto');
  const [error, setError] = useState('');
  const pick = async () => {
    const r = await native<string[]>('dialog.open', { kind: 'library', title: t('lib.pickTitle', 'Choose a hash list or NSRL RDS database') });
    if (r[0]) {
      setPath(r[0]);
      if (!name) setName(baseName(r[0]).replace(/\.[^.]+$/, ''));
    }
  };
  const start = async () => {
    try {
      const j = await call<Job>('job.start', { kind: 'library_import', params: { path, name: name.trim(), classification: cls, format } });
      onStarted(j.id);
      onClose();
    } catch (e) {
      setError(errorMessage(e));
    }
  };
  return (
    <Modal title={t('lib.importTitle', 'Import a hash library')} onClose={onClose}
      footer={<>
        <Button kind="ghost" onClick={onClose}>{t('common.cancel', 'Cancel')}</Button>
        <Button kind="primary" icon="upload_file" disabled={!path || !name.trim()} onClick={() => void start()}>{t('lib.import', 'Import')}</Button>
      </>}>
      <Field label={t('lib.file', 'File')} hint={t('lib.fileHint', 'NSRL RDS v3 SQLite database (.db), hashdeep or HashVault CSV, or a plain list with one hash per line (md5sum / sha256sum style also works).')}>
        <div className="flex gap-sm items-center">
          <span className={`flex-1 font-mono text-mono-sm ${path ? T1 : T2} break-all`}>{path || '—'}</span>
          <Button icon="folder_open" onClick={() => void pick()}>{t('verify.chooseFile', 'Choose file')}</Button>
        </div>
      </Field>
      <Field label={t('lib.name', 'Library name')} htmlFor="lib-name">
        <input id="lib-name" className={INPUT} value={name} maxLength={200} onChange={(e) => setName(e.target.value)} />
      </Field>
      <Field label={t('lib.classification', 'What do matches mean?')} htmlFor="lib-cls">
        <select id="lib-cls" className={INPUT} value={cls} onChange={(e) => setCls(e.target.value as Cls)}>
          <option value="known_good">{t('lib.goodLong', 'Known good — e.g. NSRL, operating-system files (can be ignored)')}</option>
          <option value="known_bad">{t('lib.badLong', 'Known bad — files of interest (alert on match)')}</option>
          <option value="unknown">{t('lib.unknownLong', 'Unclassified — reference only')}</option>
        </select>
      </Field>
      <Field label={t('lib.format', 'Format')} htmlFor="lib-format">
        <select id="lib-format" className={INPUT} value={format} onChange={(e) => setFormat(e.target.value as 'auto' | 'nsrl' | 'list')}>
          <option value="auto">{t('lib.formatAuto', 'Detect automatically')}</option>
          <option value="nsrl">{t('lib.formatNsrl', 'NSRL RDS (SQLite)')}</option>
          <option value="list">{t('lib.formatList', 'Hash list (text / CSV)')}</option>
        </select>
      </Field>
      {error && <p role="alert" className="font-label text-label-md text-error">{error}</p>}
    </Modal>
  );
}

function Lookup() {
  const t = useT();
  const [value, setValue] = useState('');
  const [hits, setHits] = useState<LibraryHit[] | null>(null);
  const algorithms = useApp((s) => s.algorithms);
  const [error, setError] = useState('');
  const hex = normalizeHexInput(value);
  const search = async () => {
    setError('');
    try {
      setHits(await call<LibraryHit[]>('libraries.lookup', { value: hex }));
    } catch (e) {
      setError(errorMessage(e));
    }
  };
  return (
    <section className={`${SURF} p-lg flex flex-col gap-md`} aria-label={t('lib.lookup', 'Look up a hash')}>
      <h2 className={`font-title text-title-lg ${T1}`}>{t('lib.lookup', 'Look up a hash')}</h2>
      <form className="flex flex-wrap gap-sm" onSubmit={(e) => { e.preventDefault(); if (hex) void search(); }}>
        <label htmlFor="lib-lookup" className="sr-only">{t('lib.lookup', 'Look up a hash')}</label>
        <input id="lib-lookup" className={`${INPUT} flex-1 min-w-[280px] font-mono text-mono-sm`} spellCheck={false} value={value}
          onChange={(e) => { setValue(e.target.value); setHits(null); }} placeholder={t('lib.lookupPlaceholder', 'MD5, SHA-1 or SHA-256 digest')} />
        <Button kind="primary" type="submit" icon="search" disabled={!/^[0-9a-f]{32,128}$/.test(hex)}>{t('lib.search', 'Search libraries')}</Button>
      </form>
      {error && <p role="alert" className="font-label text-label-md text-error">{error}</p>}
      {hits && hits.length === 0 && <p className={`font-body text-body-md ${T2}`}>{t('lib.noHit', 'Not found in any imported library.')}</p>}
      {hits && hits.length > 0 && (
        <ul className="flex flex-col gap-sm">
          {hits.map((h, i) => {
            const m = classificationMeta(t, h.classification);
            return (
              <li key={i} className="flex flex-wrap items-center gap-sm">
                <Badge tone={m.tone} icon={m.icon}>{m.label}</Badge>
                <span className={`font-label text-label-md ${T1}`}>{h.libraryName}</span>
                {h.fileName && <span className={`font-mono text-mono-sm ${T2} break-all`}>{h.fileName}</span>}
                <span className={`font-label text-label-sm ${T2}`}>({algorithms.find((a) => a.key === h.algorithm)?.name ?? h.algorithm})</span>
              </li>
            );
          })}
        </ul>
      )}
    </section>
  );
}

export function Libraries() {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const live = useApp((s) => s.live);
  const jobEvents = useApp((s) => s.jobEvents);
  const toast = useApp((s) => s.toast);
  const [libs, setLibs] = useState<Library[] | null>(null);
  const [error, setError] = useState('');
  const [importing, setImporting] = useState(false);
  const [pending, setPending] = useState<number | null>(null);
  const [pendingJob, setPendingJob] = useState<Job | null>(null);
  const [confirm, setConfirm] = useState<Library | null>(null);
  const algorithms = useApp((s) => s.algorithms);
  const algoName = (k: string) => algorithms.find((a) => a.key === k)?.name ?? k;

  const load = useCallback(() => {
    call<Library[]>('libraries.list').then((l) => { setLibs(l); setError(''); }).catch((e) => setError(errorMessage(e)));
  }, []);
  useEffect(load, [load, jobEvents]);
  useEffect(() => {
    if (pending == null) return;
    void call<Job>('job.get', { jobId: pending }).then(setPendingJob).catch(() => undefined);
  }, [pending, jobEvents]);
  const pl = pending != null ? live[pending] : undefined;
  const remove = async (l: Library) => {
    try {
      await call('libraries.delete', { libraryId: l.id });
      load();
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  return (
    <>
      <PageHeader crumbs={[{ label: t('nav.dashboard', 'Dashboard'), href: href('dashboard') }, { label: t('nav.libraries', 'Hash Libraries') }]}
        title={t('lib.title', 'Hash Libraries')}
        subtitle={t('lib.subtitle', 'Reference hash sets such as the NIST NSRL. When a hashed file matches a library entry, the result is marked known good or known bad, so examiners can skip known files and spot files of interest.')}
        actions={<Button kind="primary" icon="upload_file" onClick={() => setImporting(true)}>{t('lib.importBtn', 'Import library')}</Button>} />
      {pendingJob && !['completed', 'cancelled', 'failed'].includes(pendingJob.state) && (
        <section className={`${SURF} p-md flex flex-col gap-sm`} role="status" aria-live="polite">
          <div className="flex flex-wrap justify-between gap-sm">
            <span className={`font-label text-label-md ${T1}`}>{t('lib.importing', 'Importing {name}…', { name: pendingJob.params?.name ?? '' })}</span>
            <span className={`font-mono text-mono-sm ${T2}`}>{formatBytes(pl?.bytesDone ?? 0, loc)} / {formatBytes(pl?.bytesTotal ?? 0, loc)}</span>
            <Button icon="stop" kind="danger" onClick={() => void call('job.cancel', { jobId: pendingJob.id })}>{t('job.cancel', 'Cancel')}</Button>
          </div>
          <ProgressBar value={pl && pl.bytesTotal > 0 ? pl.bytesDone / pl.bytesTotal : 0} label={t('job.progressLabel', 'Progress')} />
        </section>
      )}
      {pendingJob?.state === 'failed' && <Alert tone="error" icon="error" title={t('lib.importFailed', 'The import failed')}>{pendingJob.error}</Alert>}
      {error && <Alert tone="error" icon="error" title={t('lib.loadFailed', 'Libraries could not be loaded')}>{error}</Alert>}
      <section className={`${SURF} overflow-x-auto`} aria-label={t('lib.title', 'Hash Libraries')}>
        {libs && libs.length === 0 ? (
          <EmptyState icon="library_books" text={t('lib.none', 'No libraries imported. The NSRL Reduced Data Set can be downloaded from nist.gov and imported here; it is used offline.')}
            action={<Button kind="primary" icon="upload_file" onClick={() => setImporting(true)}>{t('lib.importBtn', 'Import library')}</Button>} />
        ) : (
          <table className="w-full text-left border-collapse">
            <thead className={THEAD}><tr>
              <th className={TH}>{t('lib.name', 'Library name')}</th>
              <th className={TH}>{t('lib.classificationShort', 'Classification')}</th>
              <th className={TH}>{t('lib.entries', 'Entries')}</th>
              <th className={TH}>{t('lib.algorithms', 'Algorithms')}</th>
              <th className={TH}>{t('lib.imported', 'Imported (UTC)')}</th>
              <th className={TH}><span className="sr-only">{t('batch.colActions', 'Actions')}</span></th>
            </tr></thead>
            <tbody className={TBODY}>
              {libs?.map((l) => {
                const m = classificationMeta(t, l.classification);
                return (
                  <tr key={l.id} className="align-top">
                    <td className="px-md py-sm">
                      <div className={`font-label text-label-md ${T1}`}>{l.name}</div>
                      <div className={`font-mono text-mono-sm ${T2} break-all`}>{l.source}</div>
                    </td>
                    <td className="px-md py-sm"><Badge tone={m.tone} icon={m.icon}>{m.label}</Badge></td>
                    <td className="px-md py-sm font-mono text-mono-sm tabular-nums">{formatNumber(l.entries, loc)}</td>
                    <td className={`px-md py-sm font-label text-label-sm ${T2}`}>{l.algorithms.map(algoName).join(', ')}</td>
                    <td className={`px-md py-sm font-mono text-mono-sm ${T2} whitespace-nowrap`}>{utcString(l.importedUtc, false)}</td>
                    <td className="px-md py-sm text-right"><Button icon="delete" kind="ghost" label={t('lib.delete', 'Remove library')} onClick={() => setConfirm(l)} /></td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        )}
      </section>
      <Lookup />
      {importing && <ImportDialog onClose={() => setImporting(false)} onStarted={setPending} />}
      {confirm && (
        <Modal title={t('lib.deleteTitle', 'Remove {name}?', { name: confirm.name })} onClose={() => setConfirm(null)}
          footer={<>
            <Button kind="ghost" onClick={() => setConfirm(null)}>{t('common.cancel', 'Cancel')}</Button>
            <Button kind="danger" icon="delete" onClick={() => { void remove(confirm); setConfirm(null); }}>{t('lib.deleteConfirm', 'Remove')}</Button>
          </>}>
          <p className={`font-body text-body-md ${T2}`}>{t('lib.deleteText', 'Its {n} entries are removed from HashVault. Results already recorded keep their known-file marks. The source file is not touched.', { n: formatNumber(confirm.entries, loc) })}</p>
        </Modal>
      )}
    </>
  );
}
