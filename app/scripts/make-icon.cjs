// Renders the app icon (the same shield_lock mark as the title bar, on the
// primary colour) at every Windows icon size and writes build-resources/icon.ico.
// Run: npx electron scripts/make-icon.cjs
// The .ico is committed; run this again only when the mark changes.
const { app, BrowserWindow } = require('electron');
const { writeFileSync, mkdirSync } = require('node:fs');
const { join } = require('node:path');
const { pathToFileURL } = require('node:url');

const SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256];
const GAP = 8;
const font = pathToFileURL(join(__dirname, '..', 'node_modules', 'material-symbols', 'material-symbols-outlined.woff2')).href;

function tile(size, top) {
  // Small sizes get a squarer tile and a relatively larger, bolder glyph so they stay legible.
  const radius = size <= 24 ? 0.16 : 0.22;
  const glyph = size <= 24 ? 0.86 : 0.7;
  const wght = size <= 32 ? 500 : 400;
  const opsz = Math.min(48, Math.max(20, size));
  return `<div class="tile" style="top:${top}px;width:${size}px;height:${size}px;border-radius:${radius * size}px">` +
    `<span class="g" style="font-size:${Math.round(glyph * size)}px;font-variation-settings:'FILL' 0,'wght' ${wght},'GRAD' 0,'opsz' ${opsz}">shield_lock</span></div>`;
}

// ICO with PNG-compressed entries (supported since Windows Vista).
function ico(pngs) {
  const header = Buffer.alloc(6 + 16 * pngs.length);
  header.writeUInt16LE(0, 0);
  header.writeUInt16LE(1, 2);
  header.writeUInt16LE(pngs.length, 4);
  let offset = header.length;
  pngs.forEach(({ size, data }, i) => {
    const e = 6 + 16 * i;
    header.writeUInt8(size >= 256 ? 0 : size, e);
    header.writeUInt8(size >= 256 ? 0 : size, e + 1);
    header.writeUInt16LE(1, e + 4);
    header.writeUInt16LE(32, e + 6);
    header.writeUInt32LE(data.length, e + 8);
    header.writeUInt32LE(offset, e + 12);
    offset += data.length;
  });
  return Buffer.concat([header, ...pngs.map((p) => p.data)]);
}

app.whenReady().then(async () => {
  const tops = [];
  let y = 0;
  for (const s of SIZES) { tops.push(y); y += s + GAP; }
  const page = `<!doctype html><html><head><style>
    @font-face { font-family: 'MS'; src: url('${font}') format('woff2'); }
    html, body { margin: 0; background: transparent; }
    .tile { position: absolute; left: 0; background: #1F3A5F; display: flex; align-items: center; justify-content: center; }
    .g { font-family: 'MS'; line-height: 1; color: #FFFFFF; }
  </style></head><body>${SIZES.map((s, i) => tile(s, tops[i])).join('')}</body></html>`;
  const file = join(app.getPath('temp'), `hv-icon-${process.pid}.html`);
  writeFileSync(file, page);

  const win = new BrowserWindow({
    width: 256, height: y, show: false, frame: false, transparent: true, useContentSize: true,
    webPreferences: { offscreen: true, sandbox: true, contextIsolation: true, zoomFactor: 1 },
  });
  await win.loadFile(file);
  const ok = await win.webContents.executeJavaScript('document.fonts.ready.then(() => document.fonts.check("16px MS"))');
  if (!ok) throw new Error('icon font did not load');
  await new Promise((r) => setTimeout(r, 300));
  const all = await win.webContents.capturePage();
  const scale = all.getSize().width / 256;  // device pixel ratio of the capture
  const pngs = SIZES.map((size, i) => {
    const part = all.crop({ x: 0, y: Math.round(tops[i] * scale), width: Math.round(size * scale), height: Math.round(size * scale) });
    return { size, data: (scale === 1 ? part : part.resize({ width: size, height: size, quality: 'best' })).toPNG() };
  });
  const dir = join(__dirname, '..', 'build-resources');
  mkdirSync(dir, { recursive: true });
  writeFileSync(join(dir, 'icon.ico'), ico(pngs));
  writeFileSync(join(dir, 'icon-256.png'), pngs[pngs.length - 1].data);
  console.log(`wrote ${join(dir, 'icon.ico')} (${SIZES.join(', ')} px, capture scale ${scale})`);
  app.quit();
}).catch((e) => {
  console.error(e);
  app.exit(1);
});
