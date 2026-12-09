import { useState } from 'react';
import { call, errorMessage } from '../api/client';
import type { Case } from '../api/types';
import { PageHeader } from '../components/Shell';
import { Badge, Button, EmptyState, FV, Field, INPUT, Modal, SURF, T1, T2, TBODY, TH, THEAD } from '../components/ui';
import { locale, useT } from '../i18n';
import { formatNumber, utcString } from '../lib/format';
import { href } from '../router';
import { useApp } from '../store/app';

function CaseForm({ existing, onClose }: { existing?: Case; onClose: () => void }) {
  const t = useT();
  const refresh = useApp((s) => s.refreshCases);
  const setPref = useApp((s) => s.setPref);
  const [code, setCode] = useState(existing?.code ?? '');
  const [title, setTitle] = useState(existing?.title ?? '');
  const [error, setError] = useState('');
  const [busy, setBusy] = useState(false);
  const save = async () => {
    setBusy(true);
    try {
      if (existing) await call('cases.update', { caseId: existing.id, title: title.trim(), archived: existing.archived });
      else {
        const r = await call<{ id: number }>('cases.create', { code: code.trim(), title: title.trim() });
        setPref('activeCaseId', r.id);
      }
      await refresh();
      onClose();
    } catch (e) {
      setError(errorMessage(e));
    } finally {
      setBusy(false);
    }
  };
  const valid = code.trim().length > 0 && code.trim().length <= 64 && title.trim().length > 0 && title.trim().length <= 200;
  return (
    <Modal title={existing ? t('cases.editTitle', 'Rename case {code}', { code: existing.code }) : t('cases.newTitle', 'New case')} onClose={onClose}
      footer={<>
        <Button kind="ghost" onClick={onClose}>{t('common.cancel', 'Cancel')}</Button>
        <Button kind="primary" icon="save" disabled={!valid || busy} onClick={() => void save()}>{existing ? t('common.save', 'Save') : t('cases.create', 'Create case')}</Button>
      </>}>
      <form className="flex flex-col gap-md" onSubmit={(e) => { e.preventDefault(); if (valid) void save(); }}>
        <Field label={t('cases.code', 'Case number')} htmlFor="case-code" hint={existing ? t('cases.codeFixed', 'The case number cannot be changed after creation.') : t('cases.codeHint', 'Your agency or project reference, e.g. 2026-CR-0142. Must be unique.')}>
          <input id="case-code" className={INPUT} value={code} maxLength={64} disabled={!!existing} onChange={(e) => setCode(e.target.value)} />
        </Field>
        <Field label={t('cases.titleLabel', 'Title')} htmlFor="case-title">
          <input id="case-title" className={INPUT} value={title} maxLength={200} onChange={(e) => setTitle(e.target.value)} />
        </Field>
        {error && <p role="alert" className="font-label text-label-md text-error">{error}</p>}
        <button type="submit" hidden />
      </form>
    </Modal>
  );
}

export function Cases() {
  const t = useT();
  const loc = locale(useApp((s) => s.prefs.lang));
  const cases = useApp((s) => s.cases);
  const active = useApp((s) => s.prefs.activeCaseId);
  const setPref = useApp((s) => s.setPref);
  const refresh = useApp((s) => s.refreshCases);
  const toast = useApp((s) => s.toast);
  const [form, setForm] = useState<{ existing?: Case } | null>(null);
  const [showArchived, setShowArchived] = useState(false);
  const visible = cases.filter((c) => showArchived || !c.archived);
  const toggleArchive = async (c: Case) => {
    try {
      await call('cases.update', { caseId: c.id, title: c.title, archived: !c.archived });
      if (!c.archived && active === c.id) setPref('activeCaseId', null);
      await refresh();
    } catch (e) {
      toast('error', errorMessage(e));
    }
  };
  return (
    <>
      <PageHeader crumbs={[{ label: t('nav.dashboard', 'Dashboard'), href: href('dashboard') }, { label: t('nav.cases', 'Cases & Evidence') }]}
        title={t('cases.title', 'Cases & Evidence')}
        subtitle={t('cases.subtitle', 'Group jobs by case. New jobs are filed under the case selected in the top bar; reports include the case number and title.')}
        actions={<Button kind="primary" icon="create_new_folder" onClick={() => setForm({})}>{t('cases.new', 'New case')}</Button>} />
      <label className={`inline-flex items-center gap-xs font-label text-label-md ${T1}`}>
        <input type="checkbox" className="text-primary" checked={showArchived} onChange={(e) => setShowArchived(e.target.checked)} />
        {t('cases.showArchived', 'Show archived cases')}
      </label>
      <section className={`${SURF} overflow-x-auto`} aria-label={t('cases.title', 'Cases & Evidence')}>
        {visible.length === 0 ? (
          <EmptyState icon="folder_managed" text={t('cases.none', 'No cases yet. Without a case, jobs are recorded as Quick Verification.')}
            action={<Button kind="primary" icon="create_new_folder" onClick={() => setForm({})}>{t('cases.new', 'New case')}</Button>} />
        ) : (
          <table className="w-full text-left border-collapse">
            <thead className={THEAD}><tr>
              <th className={TH}>{t('cases.code', 'Case number')}</th>
              <th className={TH}>{t('cases.titleLabel', 'Title')}</th>
              <th className={TH}>{t('cases.created', 'Created (UTC)')}</th>
              <th className={TH}>{t('cases.jobs', 'Jobs')}</th>
              <th className={TH}><span className="sr-only">{t('batch.colActions', 'Actions')}</span></th>
            </tr></thead>
            <tbody className={TBODY}>
              {visible.map((c) => (
                <tr key={c.id}>
                  <td className={`px-md py-sm font-mono text-mono-sm ${T1}`}>
                    {c.code}
                    {active === c.id && <span className="ml-sm"><Badge tone="info" icon="radio_button_checked">{t('cases.active', 'Active')}</Badge></span>}
                    {c.archived && <span className="ml-sm"><Badge tone="neutral" icon="archive">{t('cases.archived', 'Archived')}</Badge></span>}
                  </td>
                  <td className={`px-md py-sm font-label text-label-md ${T1}`}>{c.title}</td>
                  <td className={`px-md py-sm font-mono text-mono-sm ${T2} whitespace-nowrap`}>{utcString(c.createdUtc, false)}</td>
                  <td className="px-md py-sm font-mono text-mono-sm tabular-nums">{formatNumber(c.jobCount, loc)}</td>
                  <td className="px-md py-sm">
                    <div className="flex flex-wrap gap-xs justify-end">
                      {!c.archived && active !== c.id && <Button onClick={() => setPref('activeCaseId', c.id)}>{t('cases.makeActive', 'Make active')}</Button>}
                      <Button icon="edit" kind="ghost" onClick={() => setForm({ existing: c })} label={t('cases.rename', 'Rename')} />
                      <Button icon={c.archived ? 'unarchive' : 'archive'} kind="ghost" onClick={() => void toggleArchive(c)} label={c.archived ? t('cases.unarchive', 'Restore') : t('cases.archive', 'Archive')} />
                    </div>
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        )}
      </section>
      <p className={`font-body text-label-md ${T2}`}>
        {t('cases.jobsHint', 'To see the jobs of a case, open')} <a href={href('reports')} className={`underline ${FV}`}>{t('nav.reports', 'Reports')}</a> {t('cases.jobsHint2', 'and filter by case.')}
      </p>
      {form && <CaseForm existing={form.existing} onClose={() => setForm(null)} />}
    </>
  );
}
