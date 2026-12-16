// Everything a file says about itself. Nothing is guessed: a value is listed
// only when it is stored in the file or by the file system.
const fs = require('fs/promises');
const os = require('os');
const path = require('path');
const { execFile } = require('child_process');
const { imageMetadata, videoMetadata, ffmpegAvailable, parseTIFF } = require('./media_meta');
const { readMetadata } = require('./docs');
const { listZip, zipText } = require('./zip');
const { formatFileSize } = require('./system_info');

const IMAGE = ['jpg', 'jpeg', 'png', 'gif', 'bmp', 'webp', 'tif', 'tiff', 'heic', 'ico'];
const VIDEO = ['mp4', 'mov', 'avi', 'mkv', 'webm', 'mpg', 'mpeg', 'ts', 'wmv', 'asf', 'flv', '3gp', 'm4v', 'vob', 'dav', 'h264', '264', 'h265', '265', 'hevc', 'sec'];
const AUDIO = ['mp3', 'wav', 'aac', 'm4a', 'flac', 'ogg', 'opus', 'wma', 'amr', 'mka', 'ac3', 'aiff'];
const DOCUMENT = ['pdf', 'docx', 'xlsx', 'pptx', 'odt', 'ods', 'odp'];
const TEXT = ['txt', 'log', 'csv', 'json', 'xml', 'html', 'htm', 'md', 'rtf', 'ini'];
const APPLICATION = ['exe', 'dll', 'msi', 'apk', 'jar', 'bat', 'ps1'];
const ARCHIVE = ['zip', 'rar', '7z', 'tar', 'gz', 'iso'];
const TEXT_LIMIT = 50 * 1024 * 1024;

const two = n => String(n).padStart(2, '0');
const MONTHS = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];

// 14 Dec 2026, 16:05:09 (UTC+05:30)
function formatDate(date) {
  const offset = -date.getTimezoneOffset();
  const zone = `UTC${offset < 0 ? '-' : '+'}${two(Math.floor(Math.abs(offset) / 60))}:${two(Math.abs(offset) % 60)}`;
  return `${two(date.getDate())} ${MONTHS[date.getMonth()]} ${date.getFullYear()}, `
    + `${two(date.getHours())}:${two(date.getMinutes())}:${two(date.getSeconds())} (${zone})`;
}

async function head(file, length) {
  const handle = await fs.open(file, 'r');
  try {
    const buffer = Buffer.alloc(length);
    const { bytesRead } = await handle.read(buffer, 0, length, 0);
    return buffer.subarray(0, bytesRead);
  } finally {
    await handle.close();
  }
}

// Recognised from the first bytes
function signature(bytes) {
  const at = (offset, text) => bytes.toString('latin1', offset, offset + text.length) === text;
  if (at(0, 'DHAV') || at(0, 'DAHUA')) return 'DVR video (Dahua / CP Plus DAV)';
  if (at(0, 'IMKH')) return 'DVR video (Hikvision)';
  if (at(0, '\x89PNG')) return 'PNG image';
  if (at(0, '\xFF\xD8\xFF')) return 'JPEG image';
  if (at(0, 'GIF8')) return 'GIF image';
  if (at(0, 'BM')) return 'BMP image';
  if (at(0, 'II*\0') || at(0, 'MM\0*')) return 'TIFF image';
  if (at(0, 'RIFF')) return at(8, 'WEBP') ? 'WebP image' : at(8, 'WAVE') ? 'WAV audio' : at(8, 'AVI ') ? 'AVI video' : 'RIFF file';
  if (at(4, 'ftyp')) return at(8, 'M4A') ? 'M4A audio' : /^(heic|heix|mif1|avif)/.test(bytes.toString('latin1', 8, 12)) ? 'HEIF image' : 'MP4 / MOV media';
  if (at(0, '\x1A\x45\xDF\xA3')) return 'MKV / WebM media';
  if (at(0, '0&\xB2u\x8Ef\xCF\x11')) return 'ASF (WMV / WMA) media';
  if (at(0, 'FLV')) return 'FLV video';
  if (at(0, '\0\0\x01\xBA')) return 'MPEG program stream';
  if (bytes[0] === 0x47 && bytes[188] === 0x47) return 'MPEG transport stream';
  if (at(0, '\0\0\0\x01') || at(0, '\0\0\x01\x67')) return 'Raw H.264 / H.265 video';
  if (at(0, 'ID3') || (bytes[0] === 0xFF && (bytes[1] & 0xE6) === 0xE2)) return 'MP3 audio';
  if (at(0, 'fLaC')) return 'FLAC audio';
  if (at(0, 'OggS')) return 'Ogg audio';
  if (at(0, '#!AMR')) return 'AMR audio';
  if (bytes[0] === 0xFF && (bytes[1] & 0xF6) === 0xF0) return 'AAC audio';
  if (at(0, '%PDF')) return 'PDF document';
  if (at(0, 'PK\x03\x04')) return 'ZIP based file';
  if (at(0, 'Rar!')) return 'RAR archive';
  if (at(0, '7z\xBC\xAF')) return '7-Zip archive';
  if (at(0, '\x1F\x8B')) return 'GZip archive';
  if (at(257, 'ustar')) return 'TAR archive';
  if (at(0, 'MZ')) return 'Windows program (EXE / DLL)';
  if (at(0, '\xD0\xCF\x11\xE0')) return 'Old Office / MSI file';
  return null;
}

// First frame of a Dahua-style DAV file: camera channel and recording time
function davDetails(bytes) {
  const i = bytes.indexOf('DHAV', 0, 'latin1');
  if (i < 0 || i + 20 > bytes.length) return [];
  const t = bytes.readUInt32LE(i + 16);
  const year = 2000 + (t >>> 26), month = (t >>> 22) & 15, day = (t >>> 17) & 31;
  const hour = (t >>> 12) & 31, minute = (t >>> 6) & 63, second = t & 63;
  if (!month || month > 12 || !day || hour > 23) return [];
  return [['Camera channel', String(bytes[i + 6] + 1)],
    ['Recorded (DVR clock)', `${two(day)} ${MONTHS[month - 1]} ${year}, ${two(hour)}:${two(minute)}:${two(second)}`]];
}

// When a Windows program was built, stored in its header
function programDetails(bytes) {
  if (bytes.length < 64) return [];
  const pe = bytes.readUInt32LE(60);
  if (pe + 12 > bytes.length || bytes.toString('latin1', pe, pe + 2) !== 'PE') return [];
  const machine = { 0x14c: '32-bit (x86)', 0x8664: '64-bit (x64)', 0xaa64: 'ARM64' }[bytes.readUInt16LE(pe + 4)];
  const built = bytes.readUInt32LE(pe + 8);
  return [...(machine ? [['Built for', machine]] : []),
    ...(built ? [['Build stamp in header (not always a real date)', formatDate(new Date(built * 1000))]] : [])];
}

// Windows notes where a downloaded file came from
async function downloadSource(file) {
  try {
    const text = await fs.readFile(`${file}:Zone.Identifier`, 'utf8');
    const rows = [];
    const host = text.match(/^HostUrl=(.+)$/m), page = text.match(/^ReferrerUrl=(.+)$/m);
    if (host) rows.push(['Downloaded from', host[1].trim()]);
    if (page) rows.push(['Download page', page[1].trim()]);
    if (!rows.length && /ZoneId=[34]/.test(text)) rows.push(['Downloaded from', 'The internet (address not recorded)']);
    return rows;
  } catch (err) {
    return [];
  }
}

// WhatsApp "Export chat" text, Android and iPhone styles
function chatDetails(text) {
  const line = /^‎?\[?(\d{1,2}[/.]\d{1,2}[/.]\d{2,4}),?\s+(\d{1,2}[:.]\d{2}(?:[:.]\d{2})?(?:\s?[apAP]\.?[mM]\.?)?)\]?(?:\s+-)?\s+([^:\n]{1,60}):\s/;
  const people = new Set();
  let messages = 0, media = 0, first = null, last = null;
  for (const raw of text.split('\n')) {
    const m = raw.replace(/ /g, ' ').match(line);
    if (!m) continue;
    messages++;
    people.add(m[3].trim());
    first = first || `${m[1]}, ${m[2]}`;
    last = `${m[1]}, ${m[2]}`;
    if (/<Media omitted>|omitted$|\(file attached\)/.test(raw.trim())) media++;
  }
  if (messages < 2) return null;
  const names = [...people];
  return [['Looks like', 'WhatsApp chat export'], ['Messages', String(messages)], ['Media messages', String(media)],
    ['Participants', `${names.length}: ${names.slice(0, 10).join(', ')}${names.length > 10 ? ', ...' : ''}`],
    ['First message', first], ['Last message', last]];
}

function logDetails(text) {
  const stamps = text.match(/\d{4}-\d{2}-\d{2}[ T]\d{2}:\d{2}:\d{2}/g) || [];
  return stamps.length ? [['First log time', stamps[0]], ['Last log time', stamps[stamps.length - 1]]] : [];
}

async function textDetails(file, size, ext) {
  if (size > TEXT_LIMIT) return [['Note', 'Too large to count lines']];
  const data = await fs.readFile(file);
  if (data.subarray(0, 8192).includes(0)) return [];
  const text = data.toString('utf8');
  const rows = [['Lines', String(text.split('\n').length - (text.endsWith('\n') ? 1 : 0))],
    ['Words', String((text.match(/\S+/g) || []).length)]];
  return rows.concat(chatDetails(text) || (ext === 'log' ? logDetails(text) : []));
}

function isoLocation(value) {
  const m = String(value).match(/^([+-]\d+(?:\.\d+)?)([+-]\d+(?:\.\d+)?)/);
  return m ? `${Number(m[1]).toFixed(6)}, ${Number(m[2]).toFixed(6)}` : null;
}

async function mediaDetails(file) {
  if (!await ffmpegAvailable()) return [['Note', 'Install FFmpeg to read video and audio details']];
  const names = { creation_time: 'Recorded / created', title: 'Title', artist: 'Artist', album: 'Album', encoder: 'Made with software', make: 'Device make', model: 'Device model' };
  const rows = [];
  for (const [key, value] of await videoMetadata(file)) {
    const tag = key.toLowerCase();
    if (/location/.test(tag)) {
      const place = isoLocation(value);
      if (place && !rows.some(r => r[0] === 'GPS location')) rows.push(['GPS location', place]);
    } else if (tag === 'creation_time' && !isNaN(Date.parse(value))) {
      rows.push([names[tag], formatDate(new Date(value))]);
    } else {
      const label = names[tag.replace(/^com\.apple\.quicktime\./, '')] || key;
      if (!/^(major_brand|minor_version|compatible_brands)$/.test(tag)) rows.push([label, value]);
    }
  }
  return rows;
}

// PDF dates look like D:20261214160509+05'30'
function pdfDate(value) {
  const m = String(value).match(/^D:(\d{4})(\d{2})(\d{2})(\d{2})?(\d{2})?(\d{2})?(Z|[+-]\d{2}'?\d{2})?/);
  if (!m) return value;
  const zone = !m[7] ? '' : m[7] === 'Z' ? 'Z' : `${m[7].slice(0, 3)}:${m[7].replace(/'/g, '').slice(3, 5)}`;
  const date = new Date(`${m[1]}-${m[2]}-${m[3]}T${m[4] || '00'}:${m[5] || '00'}:${m[6] || '00'}${zone}`);
  return isNaN(date) ? value : formatDate(date);
}

async function documentDetails(file) {
  const names = { creator: 'Author stored in file', Author: 'Author stored in file', Creator: 'Made with software', Application: 'Made with software', Producer: 'PDF produced by',
    created: 'Created (inside file)', CreationDate: 'Created (inside file)', 'creation-date': 'Created (inside file)', modified: 'Modified (inside file)', ModDate: 'Modified (inside file)', date: 'Modified (inside file)',
    lastModifiedBy: 'Last saved by', 'initial-creator': 'Author stored in file', title: 'Title' };
  return (await readMetadata(file))
    .filter(([key]) => !['Size', 'Created', 'Modified'].includes(key))
    .map(([key, value]) => {
      const label = names[key] || key;
      if (/Date$/.test(key)) return [label, pdfDate(value)];
      if (/^(created|modified|creation-date|date)$/.test(key) && !isNaN(Date.parse(value))) return [label, formatDate(new Date(value))];
      return [label, value];
    });
}

async function zipDetails(file) {
  const entries = listZip(file);
  const rows = [['Files inside', String(entries.filter(e => !e.name.endsWith('/')).length)]];
  const chat = entries.find(e => /(_chat|WhatsApp Chat[^/]*)\.txt$/i.test(e.name));
  if (chat) rows.push(...(chatDetails(await zipText(file, entries, chat.name)) || []));
  return rows;
}

function categoryOf(ext, format) {
  if (/DVR/.test(format || '')) return 'DVR video';
  if (IMAGE.includes(ext)) return 'Photo / image';
  if (VIDEO.includes(ext)) return 'Video';
  if (AUDIO.includes(ext)) return 'Audio';
  if (DOCUMENT.includes(ext)) return 'Document';
  if (ext === 'log') return 'Log';
  if (TEXT.includes(ext)) return 'Text';
  if (APPLICATION.includes(ext)) return 'Application';
  if (ARCHIVE.includes(ext)) return 'Archive';
  return /image/.test(format) ? 'Photo / image' : /audio/.test(format) ? 'Audio' : /video|media|stream/.test(format) ? 'Video' : 'Other file';
}

// Who owns each file on this disk, and for programs the company / product / version written
// inside them. One PowerShell call per 400 files; paths are passed in a file, never in the command.
const WINDOWS_INFO = `
[Console]::OutputEncoding = [Text.Encoding]::UTF8
$out = @(foreach ($p in [IO.File]::ReadAllLines($env:HV_LIST, [Text.Encoding]::UTF8)) {
  $o = [ordered]@{ owner = ''; company = ''; product = ''; version = ''; description = '' }
  try { $o.owner = [string](Get-Acl -LiteralPath $p).Owner } catch {}
  if ($p -match '\\.(exe|dll|sys|scr)$') {
    try {
      $v = [Diagnostics.FileVersionInfo]::GetVersionInfo($p)
      $o.company = [string]$v.CompanyName; $o.product = [string]$v.ProductName
      $o.version = [string]$v.FileVersion; $o.description = [string]$v.FileDescription
    } catch {}
  }
  [pscustomobject]$o
})
ConvertTo-Json -InputObject $out -Compress
`;

async function windowsInfo(files) {
  const found = new Map();
  if (process.platform !== 'win32') return found;
  for (let start = 0; start < files.length; start += 400) {
    const part = files.slice(start, start + 400).filter(f => !/[\r\n]/.test(f));
    const folder = await fs.mkdtemp(path.join(os.tmpdir(), 'hashvault-meta-'));
    try {
      const list = path.join(folder, 'paths.txt');
      await fs.writeFile(list, part.join('\n'), 'utf8');
      const stdout = await new Promise(resolve => execFile('powershell.exe',
        ['-NoProfile', '-NonInteractive', '-EncodedCommand', Buffer.from(WINDOWS_INFO, 'utf16le').toString('base64')],
        { windowsHide: true, timeout: 180000, maxBuffer: 16 * 1024 * 1024, env: { ...process.env, HV_LIST: list } },
        (err, out) => resolve(err ? '[]' : out)));
      let rows = [];
      try { rows = [].concat(JSON.parse(stdout)); } catch (e) { /* owner is left out */ }
      if (rows.length === part.length) part.forEach((f, i) => found.set(f, rows[i]));
    } finally {
      await fs.rm(folder, { recursive: true, force: true });
    }
  }
  return found;
}

function windowsRows(info) {
  if (!info) return [];
  return [['Owner (Windows user on this disk)', info.owner], ['Program: company', info.company], ['Program: product', info.product],
    ['Program: version', info.version], ['Program: description', info.description]].filter(([, v]) => v);
}

// Details of many files at once: Map of path -> { size, category, rows } or { error }
async function describeFiles(files, { full = false, each } = {}) {
  const info = await windowsInfo(files);
  const out = new Map();
  for (const [i, file] of files.entries()) {
    each?.(i, file);
    try {
      out.set(file, await (full ? fullMetadata : fileMetadata)(file, info.get(file)));
    } catch (err) {
      out.set(file, { error: err.message });
    }
  }
  return out;
}

// Returns { size, category, rows: [[label, value], ...] }
async function fileMetadata(file, info) {
  const stat = await fs.stat(file);
  const ext = path.extname(file).slice(1).toLowerCase();
  const bytes = await head(file, 64 * 1024);
  const format = signature(bytes);
  let category = categoryOf(ext, format);
  const inside = [];

  try {
    if (category === 'DVR video') inside.push(...davDetails(bytes), ...await mediaDetails(file).catch(() => []));
    else if (/^(JPEG|PNG)/.test(format)) {
      inside.push(...(await imageMetadata(file)).filter(([key]) => !['Size', 'Modified', 'Format'].includes(key)));
    } else if (format === 'HEIF image') {
      // iPhone photos (HEIC) keep their EXIF block somewhere inside the file
      const data = await head(file, Math.min(stat.size, 64 * 1024 * 1024));
      const at = data.indexOf('Exif\0\0', 0, 'latin1');
      if (at >= 0 && /^(II|MM)/.test(data.toString('latin1', at + 6, at + 8))) inside.push(...parseTIFF(data.subarray(at + 6)));
    } else if (format === 'TIFF image') inside.push(...parseTIFF(await head(file, 4 * 1024 * 1024)));
    else if (['Video', 'Audio'].includes(category) || category === 'Photo / image') inside.push(...await mediaDetails(file));
    else if (DOCUMENT.includes(ext)) inside.push(...await documentDetails(file));
    else if (category === 'Text' || category === 'Log') inside.push(...await textDetails(file, stat.size, ext));
    else if (format === 'ZIP based file') inside.push(...await zipDetails(file));
    else if (/Windows program/.test(format || '')) inside.push(...programDetails(bytes));
  } catch (err) {
    inside.push(['Note', `Details inside the file could not be read (${String(err.message).slice(0, 120)})`]);
  }
  if (inside.some(([key, value]) => key === 'Looks like' && /WhatsApp/.test(value))) category = 'WhatsApp chat';

  const rows = [
    ['Category', category],
    ['Real format (from content)', format || (TEXT.includes(ext) ? 'Text' : 'Unknown')],
    ['File size', formatFileSize(stat.size)],
    ['Location (folder)', path.dirname(file)],
    ...windowsRows(info),
    ['Created on this disk', formatDate(stat.birthtime)],
    ['Last modified', formatDate(stat.mtime)],
    ['Last opened', formatDate(stat.atime)],
    ...await downloadSource(file),
    ...inside
  ];
  return { size: stat.size, category, rows: rows.map(([key, value]) => [String(key), String(value).slice(0, 500)]) };
}

// ---------- Full metadata: every stored tag, not only the common ones ----------
const TAG_NAMES = {
  0x0100: 'ImageWidth', 0x0101: 'ImageLength', 0x0102: 'BitsPerSample', 0x0103: 'Compression', 0x0106: 'PhotometricInterpretation',
  0x010E: 'ImageDescription', 0x010F: 'Make', 0x0110: 'Model', 0x0112: 'Orientation', 0x0115: 'SamplesPerPixel', 0x011A: 'XResolution',
  0x011B: 'YResolution', 0x0128: 'ResolutionUnit', 0x0131: 'Software', 0x0132: 'DateTime', 0x013B: 'Artist', 0x0213: 'YCbCrPositioning',
  0x8298: 'Copyright', 0x829A: 'ExposureTime', 0x829D: 'FNumber', 0x8822: 'ExposureProgram', 0x8827: 'ISO', 0x9000: 'ExifVersion',
  0x9003: 'DateTimeOriginal', 0x9004: 'DateTimeDigitized', 0x9010: 'OffsetTime', 0x9201: 'ShutterSpeed', 0x9202: 'Aperture', 0x9204: 'ExposureBias',
  0x9207: 'MeteringMode', 0x9209: 'Flash', 0x920A: 'FocalLength', 0x927C: 'MakerNote', 0x9286: 'UserComment', 0x9291: 'SubSecTimeOriginal',
  0xA001: 'ColorSpace', 0xA002: 'PixelXDimension', 0xA003: 'PixelYDimension', 0xA402: 'ExposureMode', 0xA403: 'WhiteBalance',
  0xA405: 'FocalLengthIn35mm', 0xA420: 'ImageUniqueID', 0xA431: 'BodySerialNumber', 0xA433: 'LensMake', 0xA434: 'LensModel'
};
const GPS_NAMES = ['VersionID', 'LatitudeRef', 'Latitude', 'LongitudeRef', 'Longitude', 'AltitudeRef', 'Altitude', 'TimeStamp', 'Satellites',
  'Status', 'MeasureMode', 'DOP', 'SpeedRef', 'Speed', 'TrackRef', 'Track', 'ImgDirectionRef', 'ImgDirection', 'MapDatum'];

function allTags(tiff) {
  const rows = [];
  const little = tiff.toString('latin1', 0, 2) === 'II';
  const u16 = o => little ? tiff.readUInt16LE(o) : tiff.readUInt16BE(o);
  const u32 = o => little ? tiff.readUInt32LE(o) : tiff.readUInt32BE(o);
  const seen = new Set();
  const read = entry => {
    const type = u16(entry + 2), count = u32(entry + 4);
    const unit = { 1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 6: 1, 7: 1, 8: 2, 9: 4, 10: 8 }[type];
    if (!unit) return null;
    const at = unit * count <= 4 ? entry + 8 : u32(entry + 8);
    if (at + unit * count > tiff.length) return null;
    if (type === 2) return tiff.toString('utf8', at, at + count).replace(/\0+$/, '').trim();
    if (count > 32) return `(${unit * count} bytes of data)`;
    return Array.from({ length: count }, (_, i) => {
      const o = at + i * unit;
      if (type === 5 || type === 10) return `${u32(o)}/${u32(o + 4)}`;
      return unit === 2 ? u16(o) : unit === 4 ? u32(o) : tiff[o];
    }).join(', ');
  };
  const walk = (offset, group) => {
    if (offset <= 0 || offset + 2 > tiff.length || seen.has(offset)) return;
    seen.add(offset);
    const count = u16(offset);
    for (let i = 0; i < count; i++) {
      const entry = offset + 2 + i * 12;
      if (entry + 12 > tiff.length) return;
      const tag = u16(entry);
      if (tag === 0x8769) walk(u32(entry + 8), 'Exif');
      else if (tag === 0x8825) walk(u32(entry + 8), 'GPS');
      else if (tag === 0xA005) walk(u32(entry + 8), 'Interop');
      else {
        const value = read(entry);
        const name = (group === 'GPS' ? GPS_NAMES[tag] : TAG_NAMES[tag]) || `Tag 0x${tag.toString(16).padStart(4, '0')}`;
        if (value !== null && value !== '') rows.push([`${group}: ${name}`, value]);
      }
    }
    const next = offset + 2 + count * 12;
    if (group === 'Image' && next + 4 <= tiff.length) walk(u32(next), 'Thumbnail');
  };
  if (tiff.length > 8) walk(u32(4), 'Image');
  return rows;
}

// The TIFF block with the EXIF data inside a JPEG, PNG, WebP or TIFF file
function exifBlock(data) {
  if (data[0] === 0xFF && data[1] === 0xD8) {
    for (let p = 2; p + 4 <= data.length && data[p] === 0xFF && data[p + 1] !== 0xDA;) {
      const length = data.readUInt16BE(p + 2);
      if (data[p + 1] === 0xE1 && data.toString('latin1', p + 4, p + 8) === 'Exif') return data.subarray(p + 10, p + 2 + length);
      p += 2 + length;
    }
  } else if (/^(II\*\0|MM\0\*)/.test(data.toString('latin1', 0, 4))) {
    return data;
  } else {
    for (const marker of ['eXIf', 'EXIF']) {
      const i = data.indexOf(marker, 0, 'latin1');
      if (i < 0) continue;
      let start = i + (marker === 'EXIF' ? 8 : 4);
      if (data.toString('latin1', start, start + 4) === 'Exif') start += 6;
      return data.subarray(start);
    }
  }
  return null;
}

// Nested JSON from FFprobe as "stream 1: width" style rows
function flatten(value, prefix, rows) {
  if (value !== null && typeof value === 'object') {
    for (const [key, child] of Object.entries(value)) {
      if (key === 'filename' || (key === 'disposition' && typeof child === 'object')) continue;
      flatten(child, prefix ? `${prefix}: ${Array.isArray(value) ? Number(key) + 1 : key}` : key, rows);
    }
  } else rows.push([prefix, value]);
}

const probe = file => new Promise(resolve => execFile('ffprobe',
  ['-v', 'error', '-protocol_whitelist', 'file,pipe', '-print_format', 'json', '-show_format', '-show_streams', '-show_chapters', file],
  { windowsHide: true, maxBuffer: 16 * 1024 * 1024, timeout: 60000 }, (err, stdout) => {
    const rows = [];
    try { if (!err) flatten(JSON.parse(stdout), '', rows); } catch (e) { /* nothing readable */ }
    resolve(rows);
  }));

// Company, product and version written inside a Windows program
const versionInfo = file => new Promise(resolve => execFile('powershell.exe',
  ['-NoProfile', '-NonInteractive', '-Command', '[Console]::OutputEncoding=[Text.Encoding]::UTF8; (Get-Item -LiteralPath $env:HASHXX_FILE).VersionInfo | Select-Object CompanyName,ProductName,ProductVersion,FileVersion,FileDescription,OriginalFilename,InternalName,LegalCopyright,Language | ConvertTo-Json'],
  { windowsHide: true, timeout: 20000, env: { ...process.env, HASHXX_FILE: file } }, (err, stdout) => {
    try {
      resolve(Object.entries(JSON.parse(stdout)).filter(([, v]) => v).map(([k, v]) => [`Program: ${k}`, v]));
    } catch (e) {
      resolve([]);
    }
  }));

async function documentTags(file, ext) {
  const rows = [];
  if (ext === 'pdf') {
    for (const [key, value] of await readMetadata(file)) if (!['Size', 'Created', 'Modified'].includes(key)) rows.push([`PDF: ${key}`, value]);
    const text = (await head(file, 8 * 1024 * 1024)).toString('utf8');
    const xmp = text.match(/<x:xmpmeta[\s\S]*?<\/x:xmpmeta>/);
    if (xmp) for (const [, key, value] of xmp[0].matchAll(/<((?:dc|xmp|pdf|xmpMM):[A-Za-z]+)[^>]*>\s*([^<\s][^<]*)</g)) rows.push([`XMP: ${key}`, value.trim()]);
  }
  return rows;
}

async function zipTags(file) {
  const entries = listZip(file);
  const rows = [];
  for (const { name } of entries.filter(e => /^(docProps\/[^/]+\.xml|meta\.xml)$/.test(e.name))) {
    const xml = await zipText(file, entries, name);
    for (const [, key, value] of xml.matchAll(/<([A-Za-z][\w:-]*)(?:\s[^<>]*)?>([^<]+)<\/\1>/g)) rows.push([`${name}: ${key}`, value]);
  }
  entries.filter(e => !e.name.endsWith('/')).slice(0, 200).forEach((e, i) => rows.push([`Inside ${i + 1}`, e.name]));
  return rows;
}

// Returns the short details plus every other stored tag
async function fullMetadata(file, info) {
  const short = await fileMetadata(file, info);
  const ext = path.extname(file).slice(1).toLowerCase();
  const data = await head(file, 4 * 1024 * 1024);
  const format = signature(data) || '';
  const rows = [...short.rows];
  const add = async read => {
    try { rows.push(...await read()); } catch (err) { rows.push(['Note', `Part of the metadata could not be read (${String(err.message).slice(0, 120)})`]); }
  };
  if (/image/.test(format)) await add(() => { const block = exifBlock(data); return block ? allTags(block) : []; });
  if (/image|video|audio|media|stream|DVR/i.test(format) || [...VIDEO, ...AUDIO].includes(ext)) {
    if (await ffmpegAvailable()) await add(() => probe(file));
  }
  if (ext === 'pdf') await add(() => documentTags(file, ext));
  if (format === 'ZIP based file') await add(() => zipTags(file));
  if (/Windows program/.test(format) && process.platform === 'win32') await add(() => versionInfo(file));
  return { ...short, rows: rows.slice(0, 1000).map(([key, value]) => [String(key), String(value).slice(0, 500)]) };
}

module.exports = { fileMetadata, fullMetadata, describeFiles, formatDate };
