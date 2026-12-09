// Bundles the Electron main process and the (sandboxed) preload script.
// A sandboxed preload can only require 'electron', so it must be a single self-contained file.
import { build } from 'esbuild';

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
  build({ ...common, entryPoints: ['src/preload/preload.ts'], outfile: 'out/preload/preload.cjs' }),
]);
