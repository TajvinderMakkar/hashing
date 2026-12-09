// Runs hashvault_engine.exe as a sidecar and speaks JSON-RPC 2.0 with it over stdio
// (one JSON object per line). Restarts it with backoff if it exits unexpectedly.
import { spawn, type ChildProcessWithoutNullStreams } from 'node:child_process';
import { EventEmitter } from 'node:events';
import { createInterface } from 'node:readline';
import type { EngineEvent, EngineStatus } from '../shared/ipc';
import { log } from './log';

export const PROTOCOL_VERSION = 1;
const BACKOFF_MS = [1000, 2000, 5000];
const MAX_RESTARTS_PER_MINUTE = 3;

export class EngineError extends Error {
  constructor(message: string, public kind: string, public code?: number) {
    super(message);
  }
}

interface Pending {
  resolve: (v: unknown) => void;
  reject: (e: Error) => void;
  timer: NodeJS.Timeout;
  method: string;
}

export interface EngineHostOptions {
  exePath: string;
  dataDir?: string;
}

export class EngineHost extends EventEmitter {
  private proc: ChildProcessWithoutNullStreams | null = null;
  private nextId = 1;
  private pending = new Map<number, Pending>();
  private status: EngineStatus = { state: 'starting', restarts: 0 };
  private restartTimes: number[] = [];
  private stopping = false;
  private readyWaiters: Array<{ resolve: () => void; reject: (e: Error) => void }> = [];

  constructor(private opts: EngineHostOptions) {
    super();
  }

  getStatus(): EngineStatus {
    return this.status;
  }

  start(): void {
    this.stopping = false;
    this.spawn();
  }

  private setStatus(s: Partial<EngineStatus>): void {
    this.status = { ...this.status, ...s };
    this.emit('status', this.status);
  }

  private spawn(): void {
    const args = ['--rpc'];
    if (this.opts.dataDir) args.push('--data-dir', this.opts.dataDir);
    this.setStatus({ state: this.status.restarts > 0 ? 'restarting' : 'starting', message: undefined });
    log('info', 'engine.spawn', { exe: this.opts.exePath, args });
    let proc: ChildProcessWithoutNullStreams;
    try {
      proc = spawn(this.opts.exePath, args, { stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true });
    } catch (e) {
      this.fail(`The HashVault engine could not be started: ${(e as Error).message}`);
      return;
    }
    this.proc = proc;
    proc.stdin.setDefaultEncoding('utf8');
    const rl = createInterface({ input: proc.stdout, crlfDelay: Infinity });
    rl.on('line', (line) => this.onLine(line));
    proc.stderr.on('data', (d: Buffer) => log('warn', 'engine.stderr', { text: d.toString('utf8').slice(0, 2000) }));
    proc.on('error', (e) => {
      log('error', 'engine.process_error', { error: e.message });
      if ((e as NodeJS.ErrnoException).code === 'ENOENT') this.fail(`The HashVault engine was not found at ${this.opts.exePath}. Reinstall HashVault.`);
    });
    proc.on('exit', (code, signal) => this.onExit(proc, code, signal));
  }

  private onLine(line: string): void {
    if (!line.trim()) return;
    let msg: { id?: number | string | null; method?: string; params?: unknown; result?: unknown; error?: { code: number; message: string; data?: { kind?: string } } };
    try {
      msg = JSON.parse(line);
    } catch {
      log('error', 'engine.bad_line', { line: line.slice(0, 500) });
      return;
    }
    if (msg.method) {
      if (msg.method === 'engine.ready') {
        const p = msg.params as { protocolVersion?: number; version?: string };
        if (p?.protocolVersion !== PROTOCOL_VERSION) {
          this.fail(`This engine speaks protocol ${p?.protocolVersion}, but the app needs ${PROTOCOL_VERSION}. Reinstall HashVault.`);
          this.proc?.kill();
          return;
        }
        this.setStatus({ state: 'ready', version: p.version, message: undefined });
        log('info', 'engine.ready', { version: p.version });
        for (const w of this.readyWaiters.splice(0)) w.resolve();
      }
      this.emit('event', { method: msg.method, params: msg.params } satisfies EngineEvent);
      return;
    }
    if (typeof msg.id !== 'number') return;
    const p = this.pending.get(msg.id);
    if (!p) return;
    this.pending.delete(msg.id);
    clearTimeout(p.timer);
    if (msg.error) p.reject(new EngineError(msg.error.message, msg.error.data?.kind ?? 'Error', msg.error.code));
    else p.resolve(msg.result);
  }

  private onExit(proc: ChildProcessWithoutNullStreams, code: number | null, signal: string | null): void {
    if (this.proc !== proc) return;
    this.proc = null;
    for (const [, p] of this.pending) {
      clearTimeout(p.timer);
      p.reject(new EngineError('The engine stopped before answering. Try again.', 'EngineStopped'));
    }
    this.pending.clear();
    if (this.stopping || this.status.state === 'failed') return;
    log('error', 'engine.exited', { code, signal });
    const now = Date.now();
    this.restartTimes = this.restartTimes.filter((t) => now - t < 60_000);
    if (this.restartTimes.length >= MAX_RESTARTS_PER_MINUTE) {
      this.fail('The HashVault engine stopped repeatedly. Open the log file from Settings for details, then use "Restart engine".');
      return;
    }
    const delay = BACKOFF_MS[Math.min(this.restartTimes.length, BACKOFF_MS.length - 1)];
    this.restartTimes.push(now);
    this.setStatus({ state: 'restarting', restarts: this.status.restarts + 1, message: `Engine stopped unexpectedly (exit code ${code}). Restarting…` });
    setTimeout(() => {
      if (!this.stopping) this.spawn();
    }, delay);
  }

  private fail(message: string): void {
    log('error', 'engine.failed', { message });
    this.setStatus({ state: 'failed', message });
    for (const w of this.readyWaiters.splice(0)) w.reject(new EngineError(message, 'EngineUnavailable'));
  }

  // Manual restart after a "failed" state (button in the UI).
  restart(): void {
    this.restartTimes = [];
    if (this.proc) {
      this.stopping = true;
      this.proc.kill();
      this.proc = null;
    }
    this.stopping = false;
    this.status = { state: 'starting', restarts: this.status.restarts };
    this.spawn();
  }

  private waitReady(timeoutMs: number): Promise<void> {
    if (this.status.state === 'ready' || this.status.state === 'busy') return Promise.resolve();
    if (this.status.state === 'failed') return Promise.reject(new EngineError(this.status.message ?? 'Engine unavailable', 'EngineUnavailable'));
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => reject(new EngineError('The engine is still starting. Try again in a moment.', 'EngineUnavailable')), timeoutMs);
      this.readyWaiters.push({
        resolve: () => {
          clearTimeout(t);
          resolve();
        },
        reject: (e) => {
          clearTimeout(t);
          reject(e);
        },
      });
    });
  }

  async call<T = unknown>(method: string, params: unknown = {}, timeoutMs = 120_000): Promise<T> {
    await this.waitReady(30_000);
    const proc = this.proc;
    if (!proc) throw new EngineError('The engine is not running.', 'EngineUnavailable');
    const id = this.nextId++;
    const line = JSON.stringify({ jsonrpc: '2.0', id, method, params }) + '\n';
    return new Promise<T>((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new EngineError(`The engine did not answer "${method}" in time.`, 'Timeout'));
      }, timeoutMs);
      this.pending.set(id, { resolve: resolve as (v: unknown) => void, reject, timer, method });
      proc.stdin.write(line, (err) => {
        if (err) {
          clearTimeout(timer);
          this.pending.delete(id);
          reject(new EngineError('Could not send the request to the engine.', 'EngineUnavailable'));
        }
      });
    });
  }

  async stop(): Promise<void> {
    this.stopping = true;
    const proc = this.proc;
    if (!proc) return;
    const exited = new Promise<void>((r) => proc.once('exit', () => r()));
    try {
      proc.stdin.write(JSON.stringify({ jsonrpc: '2.0', id: this.nextId++, method: 'engine.shutdown', params: {} }) + '\n');
      proc.stdin.end();
    } catch {
      /* already gone */
    }
    const timeout = new Promise<'timeout'>((r) => setTimeout(() => r('timeout'), 5000));
    if ((await Promise.race([exited, timeout])) === 'timeout') {
      log('warn', 'engine.kill_after_timeout');
      proc.kill();
    }
  }
}
