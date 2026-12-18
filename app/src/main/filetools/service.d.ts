export interface FileList { files: { name: string; size: number }[]; capped: boolean }
export function add(paths: string[]): Promise<FileList>;
export function list(): FileList;
export function clear(): FileList;
export function run(action: string, indexes: number[], options: object, data?: unknown): Promise<unknown>;
export function status(): unknown;
export function cancel(): boolean;
export function text(o: { text: string; algorithm: string; rounds: number; key?: string }): string;
export function save(kind: string, o: {
  ask: (name: string, ext: string) => Promise<string | null>;
  printPdf: (html: string, id?: string, licenseId?: string) => Promise<Buffer>;
  registry: string;
  license?: { licenseId: string; customer: string; expiresAt: string | null } | null;
}): Promise<unknown>;
export function trace(file: string, registry: string): Promise<unknown>;
export function info(): Promise<unknown>;
