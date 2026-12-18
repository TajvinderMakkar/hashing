// Bundles the Electron main process and the (sandboxed) preload script.
// A sandboxed preload can only require 'electron', so it must be a single self-contained file.
import { build } from 'esbuild';
import { cpSync } from 'node:fs';

// pdf.js (document text and metadata in File Tools) is loaded at run time from next to main.cjs.
cpSync('vendor/pdfjs', 'out/main/pdfjs', { recursive: true });
// Signed revocation list is bundled inside out/main (protected by ASAR integrity validation).
cpSync('data/revocations.json', 'out/main/revocations.json');

const common = {
  bundle: true,
  platform: 'node',
  target: 'node22',
  format: 'cjs',
  sourcemap: false,
  external: ['electron'],
  logLevel: 'info',
  alias: { '@shared': './src/shared' },
};

await Promise.all([
  build({ ...common, entryPoints: ['src/main/main.ts'], outfile: 'out/main/main.cjs' }),
  build({ ...common, entryPoints: ['src/main/filetools/hash_worker.js'], outfile: 'out/main/hash_worker.js' }),
  build({ ...common, entryPoints: ['src/preload/preload.ts'], outfile: 'out/preload/preload.cjs' }),
]);
