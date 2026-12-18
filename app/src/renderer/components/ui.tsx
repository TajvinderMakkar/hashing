// Shared building blocks, ported from the design's markup (same Tailwind classes).
import { useEffect, useRef, useState, type ReactNode } from 'react';
import { native } from '../api/client';
import type { ItemStatus } from '../api/types';
import { useT, type T } from '../i18n';
import { group8 } from '../lib/format';
import { useApp } from '../store/app';

export const T1 = 'text-light-on-surface dark:text-dark-on-surface';
export const T2 = 'text-light-on-surface-secondary dark:text-dark-on-surface-secondary';
export const FV = 'focus-visible:outline focus-visible:outline-2 focus-visible:outline-accent';
export const BO = 'border-light-outline dark:border-dark-outline';
export const BOS = 'border-light-outline-strong dark:border-dark-outline-strong';
export const SURF = 'hv-surface bg-light-surface dark:bg-dark-surface border border-light-outline dark:border-dark-outline rounded';
export const SUBTLE = 'bg-light-surface-subtle dark:bg-dark-surface-subtle';
export const HOVER = 'hover:bg-light-surface-subtle dark:hover:bg-dark-surface-subtle';
export const INPUT = `min-h-[44px] px-md rounded bg-light-surface dark:bg-dark-surface border ${BOS} ${T1} focus:outline focus:outline-2 focus:outline-accent`;
export const TH = `px-md py-sm font-label text-label-md ${T2}`;
export const THEAD = `${SUBTLE} border-b ${BO}`;
export const TBODY = 'divide-y divide-light-outline dark:divide-dark-outline';

// Tailwind only generates classes it can see literally, so icon sizes come from this table.
const ICON_SIZE: Record<number, string> = {
  16: 'text-[16px]', 18: 'text-[18px]', 20: 'text-[20px]', 24: 'text-[24px]', 28: 'text-[28px]', 36: 'text-[36px]', 48: 'text-[48px]',
};

export function Icon({ name, size = 20, className = '' }: { name: string; size?: 16 | 18 | 20 | 24 | 28 | 36 | 48; className?: string }) {
  return (
    <span className={`material-symbols-outlined ${ICON_SIZE[size]} ${className}`} aria-hidden="true">
      {name}
    </span>
  );
}

type BtnKind = 'primary' | 'secondary' | 'danger' | 'ghost';
const btnClass: Record<BtnKind, string> = {
  primary: `bg-primary hover:bg-primary-hover text-on-primary`,
  secondary: `bg-light-surface dark:bg-dark-surface border ${BOS} ${T1} ${HOVER}`,
  danger: `bg-error text-on-error hover:opacity-90`,
  ghost: `${T1} ${HOVER}`,
};

export function Button({
  kind = 'secondary', icon, children, onClick, disabled, type = 'button', className = '', label, size = 'md', title,
}: {
  kind?: BtnKind; icon?: string; children?: ReactNode; onClick?: () => void; disabled?: boolean; type?: 'button' | 'submit';
  className?: string; label?: string; size?: 'md' | 'lg'; title?: string;
}) {
  return (
    <button
      type={type}
      onClick={onClick}
      disabled={disabled}
      aria-label={label}
      title={title ?? label}
      className={`inline-flex items-center justify-center gap-xs min-h-[44px] ${size === 'lg' ? 'px-lg font-label text-label-lg' : 'px-md font-label text-label-md'} rounded transition-[background-color,border-color,color,transform,opacity] duration-state-change active:scale-[0.99] disabled:opacity-50 disabled:cursor-not-allowed ${btnClass[kind]} ${FV} focus-visible:outline-offset-2 ${className}`}
    >
      {icon && <Icon name={icon} size={18} />}
      {children}
    </button>
  );
}

export function Card({ children, className = '', label }: { children: ReactNode; className?: string; label?: string }) {
  return (
    <section aria-label={label} className={`${SURF} p-lg flex flex-col gap-md ${className}`}>
      {children}
    </section>
  );
}

type Tone = 'success' | 'error' | 'warning' | 'info' | 'neutral';
const toneClass: Record<Tone, string> = {
  success: 'bg-success-container text-on-success-container border border-success/30',
  error: 'bg-error-container text-on-error-container border border-error/30',
  warning: 'bg-warning-container text-on-warning-container border border-warning/30',
  info: 'bg-info-container text-on-info-container border border-info/30',
  neutral: `${SUBTLE} ${T1} border ${BO}`,
};

export function Badge({ tone, icon, children }: { tone: Tone; icon?: string; children: ReactNode }) {
  return (
    <span role="status" className={`inline-flex items-center gap-xs px-sm py-xs rounded-sm font-label text-label-sm whitespace-nowrap ${toneClass[tone]}`}>
      {icon && <Icon name={icon} size={16} />}
      <span>{children}</span>
    </span>
  );
}

export function statusMeta(t: T, s: string): { tone: Tone; icon: string; label: string } {
  switch (s as ItemStatus | 'running' | 'queued' | 'paused' | 'completed' | 'failed' | 'interrupted' | 'verified') {
    case 'ok': return { tone: 'success', icon: 'check_circle', label: t('status.ok', '✓ Hashed') };
    case 'match': return { tone: 'success', icon: 'check_circle', label: t('status.match', '✓ Match') };
    case 'verified': return { tone: 'success', icon: 'check_circle', label: t('status.verified', '✓ Verified') };
    case 'mismatch': return { tone: 'error', icon: 'cancel', label: t('status.mismatch', '✕ Mismatch') };
    case 'changed': return { tone: 'warning', icon: 'warning', label: t('status.changed', '! Changed') };
    case 'missing': return { tone: 'warning', icon: 'warning', label: t('status.missing', '! Missing') };
    case 'new': return { tone: 'info', icon: 'add_circle', label: t('status.new', '+ New') };
    case 'moved': return { tone: 'info', icon: 'drive_file_move', label: t('status.moved', '→ Moved') };
    case 'error': return { tone: 'error', icon: 'error', label: t('status.error', '✕ Error') };
    case 'cancelled': return { tone: 'neutral', icon: 'block', label: t('status.cancelled', 'Cancelled') };
    case 'running': return { tone: 'info', icon: 'autorenew', label: t('state.running', 'Running') };
    case 'queued': return { tone: 'neutral', icon: 'schedule', label: t('state.queued', 'Queued') };
    case 'paused': return { tone: 'warning', icon: 'pause_circle', label: t('state.paused', 'Paused') };
    case 'completed': return { tone: 'success', icon: 'check_circle', label: t('state.completed', 'Completed') };
    case 'failed': return { tone: 'error', icon: 'error', label: t('state.failed', 'Failed') };
    case 'interrupted': return { tone: 'warning', icon: 'warning', label: t('state.interrupted', 'Interrupted') };
    default: return { tone: 'neutral', icon: 'help', label: s };
  }
}

export function StatusBadge({ status }: { status: string }) {
  const t = useT();
  const m = statusMeta(t, status);
  // Labels that start with a symbol (✓ ✕ ! + →) carry their own marker; others get the icon.
  return <Badge tone={m.tone} icon={/^[✓✕!+→]/.test(m.label) ? undefined : m.icon}>{m.label}</Badge>;
}

export function HashText({ value, className = '' }: { value: string; className?: string }) {
  return <span className={`hv-hash font-mono text-mono-sm tabular-nums ${T1} ${className}`}>{group8(value)}</span>;
}

export function CopyButton({ text, label, compact }: { text: string; label?: string; compact?: boolean }) {
  const t = useT();
  const toast = useApp((s) => s.toast);
  const [done, setDone] = useState(false);
  return (
    <button
      type="button"
      aria-label={label ?? t('common.copy', 'Copy')}
      onClick={async () => {
        try {
          await native('clipboard.write', { text });
          setDone(true);
          setTimeout(() => setDone(false), 1500);
        } catch (e) {
          toast('error', (e as Error).message);
        }
      }}
      className={`inline-flex items-center gap-xs min-h-[44px] px-sm rounded border ${BO} ${HOVER} font-label text-label-sm transition-colors duration-state-change ${FV}`}
    >
      <Icon name={done ? 'check' : 'content_copy'} size={16} />
      {!compact && <span>{done ? t('common.copied', 'Copied') : t('common.copy', 'Copy')}</span>}
    </button>
  );
}

export function Modal({ title, onClose, children, footer, wide }: { title: string; onClose: () => void; children: ReactNode; footer?: ReactNode; wide?: boolean }) {
  const t = useT();
  const ref = useRef<HTMLDivElement>(null);
  useEffect(() => {
    const prev = document.activeElement as HTMLElement | null;
    ref.current?.querySelector<HTMLElement>('button, input, select, textarea, a[href]')?.focus();
    const onKey = (e: KeyboardEvent) => e.key === 'Escape' && onClose();
    window.addEventListener('keydown', onKey);
    return () => {
      window.removeEventListener('keydown', onKey);
      prev?.focus();
    };
  }, [onClose]);
  return (
    <div role="dialog" aria-modal="true" aria-label={title} className="hv-backdrop-in fixed inset-0 z-50 bg-dark-background/60 flex items-center justify-center p-md">
      <div ref={ref} className={`hv-modal-in ${SURF} rounded-lg ${wide ? 'max-w-3xl' : 'max-w-lg'} w-full p-lg shadow-lg flex flex-col gap-md max-h-[90vh] overflow-y-auto`}>
        <div className="flex items-center justify-between gap-md">
          <h2 className={`font-headline text-headline-md ${T1}`}>{title}</h2>
          <button type="button" aria-label={t('common.close', 'Close')} onClick={onClose} className={`min-h-[44px] min-w-[44px] inline-flex items-center justify-center rounded transition-colors duration-state-change ${HOVER} ${FV}`}>
            <Icon name="close" />
          </button>
        </div>
        {children}
        {footer && <div className={`flex flex-wrap items-center justify-end gap-sm pt-sm border-t ${BO}`}>{footer}</div>}
      </div>
    </div>
  );
}

export function ProgressBar({ value, label }: { value: number; label: string }) {
  const pct = Math.max(0, Math.min(100, value * 100));
  return (
    <div role="progressbar" aria-label={label} aria-valuemin={0} aria-valuemax={100} aria-valuenow={Math.round(pct)} className={`w-full h-3 rounded-full ${SUBTLE} border ${BO} overflow-hidden`}>
      <div className="hv-progress h-full bg-primary" style={{ width: `${pct}%` }} />
    </div>
  );
}

export function Alert({ tone, icon, title, children, action }: { tone: 'error' | 'warning' | 'info' | 'success'; icon: string; title: string; children?: ReactNode; action?: ReactNode }) {
  const cls = {
    error: 'bg-error-container text-on-error-container border-error',
    warning: 'bg-warning-container text-on-warning-container border-warning',
    info: 'bg-info-container text-on-info-container border-info',
    success: 'bg-success-container text-on-success-container border-success',
  }[tone];
  return (
    <div role={tone === 'error' ? 'alert' : 'status'} className={`hv-surface ${cls} border rounded p-md flex flex-wrap items-center justify-between gap-md`}>
      <div className="flex items-start gap-sm">
        <Icon name={icon} size={24} className="mt-0.5" />
        <div>
          <h2 className="font-title text-title-lg">{title}</h2>
          {children && <div className="font-body text-body-md mt-xs">{children}</div>}
        </div>
      </div>
      {action}
    </div>
  );
}

export function EmptyState({ icon, text, action }: { icon: string; text: string; action?: ReactNode }) {
  return (
    <div className={`flex flex-col items-center justify-center gap-sm py-xl text-center ${T2}`}>
      <Icon name={icon} size={36} />
      <p className="font-body text-body-md max-w-prose">{text}</p>
      {action}
    </div>
  );
}

export function Field({ label, htmlFor, children, hint }: { label: string; htmlFor?: string; children: ReactNode; hint?: string }) {
  return (
    <div className="flex flex-col gap-xs">
      <label htmlFor={htmlFor} className={`font-label text-label-md ${T1}`}>{label}</label>
      {children}
      {hint && <span className={`font-body text-label-sm ${T2}`}>{hint}</span>}
    </div>
  );
}

export function Toasts() {
  const toasts = useApp((s) => s.toasts);
  const dismiss = useApp((s) => s.dismissToast);
  const t = useT();
  return (
    <div aria-live="polite" className="fixed bottom-12 right-md z-50 flex flex-col gap-sm max-w-md">
      {toasts.map((x) => (
        <div key={x.id} className={`hv-toast-in hv-surface rounded border p-md shadow-lg flex items-start gap-sm ${
          x.kind === 'error' ? 'bg-error-container text-on-error-container border-error' : x.kind === 'success' ? 'bg-success-container text-on-success-container border-success' : 'bg-info-container text-on-info-container border-info'}`}>
          <Icon name={x.kind === 'error' ? 'error' : x.kind === 'success' ? 'check_circle' : 'info'} />
          <p className="font-body text-label-md flex-1">{x.text}</p>
          <button type="button" aria-label={t('common.close', 'Close')} onClick={() => dismiss(x.id)} className={`min-h-[32px] min-w-[32px] rounded transition-colors duration-state-change ${FV}`}>
            <Icon name="close" size={16} />
          </button>
        </div>
      ))}
    </div>
  );
}

export function Pager({ offset, limit, total, onChange }: { offset: number; limit: number; total: number; onChange: (o: number) => void }) {
  const t = useT();
  if (total <= limit) return null;
  return (
    <div className={`flex items-center justify-between gap-md font-label text-label-md ${T2}`}>
      <span className="tabular-nums">{t('pager.range', '{from}–{to} of {total}', { from: offset + 1, to: Math.min(offset + limit, total), total })}</span>
      <div className="flex gap-sm">
        <Button icon="chevron_left" disabled={offset === 0} onClick={() => onChange(Math.max(0, offset - limit))}>{t('pager.prev', 'Previous')}</Button>
        <Button icon="chevron_right" disabled={offset + limit >= total} onClick={() => onChange(offset + limit)}>{t('pager.next', 'Next')}</Button>
      </div>
    </div>
  );
}
