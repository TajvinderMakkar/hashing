// Image EXIF data, and video details / per-frame hashes through FFmpeg
const fs = require('fs/promises');
const { spawn, execFile } = require('child_process');
const crypto = require('crypto');
const { formatFileSize } = require('./system_info');
const readline = require('readline');

const EXIF_TAGS = {
  0x010F: 'Camera make', 0x0110: 'Camera model', 0x0112: 'Orientation', 0x0131: 'Software', 0x0132: 'Date/time',
  0x013B: 'Artist', 0x8298: 'Copyright', 0x829A: 'Exposure time (s)', 0x829D: 'F-number', 0x8827: 'ISO',
  0x9003: 'Date taken', 0x920A: 'Focal length (mm)', 0xA002: 'EXIF width', 0xA003: 'EXIF height', 0xA434: 'Lens'
};

// Parse a TIFF block (the body of EXIF data) into [label, value] pairs
function parseTIFF(tiff) {
  const rows = [];
  const little = tiff.toString('latin1', 0, 2) === 'II';
  const u16 = o => little ? tiff.readUInt16LE(o) : tiff.readUInt16BE(o);
  const u32 = o => little ? tiff.readUInt32LE(o) : tiff.readUInt32BE(o);
  const seen = new Set();
  let gps = null;

  const valueOf = entry => {
    const type = u16(entry + 2);
    const count = u32(entry + 4);
    const unit = { 1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 7: 1, 9: 4, 10: 8 }[type];
    if (!unit || count > 1000) return null;
    const at = unit * count <= 4 ? entry + 8 : u32(entry + 8);
    if (type === 2) return tiff.toString('utf8', at, at + count).replace(/\0.*$/s, '').trim();
    const numbers = [];
    for (let i = 0; i < count; i++) {
      const o = at + i * unit;
      if (type === 5 || type === 10) numbers.push(u32(o + 4) ? u32(o) / u32(o + 4) : 0);
      else numbers.push(unit === 2 ? u16(o) : unit === 4 ? u32(o) : tiff[o]);
    }
    return numbers;
  };

  const walk = (offset, isGPS) => {
    if (offset <= 0 || offset + 2 > tiff.length || seen.has(offset)) return;
    seen.add(offset);
    const count = u16(offset);
    for (let i = 0; i < count; i++) {
      const entry = offset + 2 + i * 12;
      if (entry + 12 > tiff.length) return;
      const tag = u16(entry);
      try {
        if (isGPS) {
          if (tag >= 1 && tag <= 4) gps[tag] = valueOf(entry);
        } else if (tag === 0x8769) {
          walk(u32(entry + 8), false);
        } else if (tag === 0x8825) {
          gps = {};
          walk(u32(entry + 8), true);
        } else if (EXIF_TAGS[tag]) {
          const value = valueOf(entry);
          const text = Array.isArray(value) ? value.map(n => +n.toFixed(5)).join(', ') : value;
          if (text) rows.push([EXIF_TAGS[tag], String(text)]);
        }
      } catch (err) {
        // skip a damaged tag, keep the rest
      }
    }
  };

  walk(u32(4), false);

  if (gps && gps[2] && gps[4]) {
    const degrees = ([d, m = 0, s = 0], ref) => (d + m / 60 + s / 3600) * (ref === 'S' || ref === 'W' ? -1 : 1);
    rows.push(['GPS location', `${degrees(gps[2], gps[1]).toFixed(6)}, ${degrees(gps[4], gps[3]).toFixed(6)}`]);
  }
  return rows;
}

// Format, file dates and EXIF (the renderer adds the pixel dimensions)
async function imageMetadata(file) {
  const stat = await fs.stat(file);
  const handle = await fs.open(file, 'r');
  let data;
  try {
    const buffer = Buffer.alloc(Math.min(stat.size, 4 * 1024 * 1024));
    await handle.read(buffer, 0, buffer.length, 0);
    data = buffer;
  } finally {
    await handle.close();
  }

  const rows = [['Size', formatFileSize(stat.size)], ['Modified', stat.mtime.toLocaleString()]];
  let exif = null;

  try {
    if (data[0] === 0xFF && data[1] === 0xD8) {
      rows.unshift(['Format', 'JPEG']);
      for (let p = 2; p + 4 <= data.length && data[p] === 0xFF;) {
        const length = data.readUInt16BE(p + 2);
        if (data[p + 1] === 0xE1 && data.toString('latin1', p + 4, p + 8) === 'Exif') {
          exif = data.subarray(p + 10, p + 2 + length);
        }
        if (data[p + 1] === 0xDA) break;
        p += 2 + length;
      }
    } else if (data.toString('latin1', 1, 4) === 'PNG') {
      rows.unshift(['Format', 'PNG']);
      for (let p = 8; p + 12 <= data.length;) {
        const length = data.readUInt32BE(p);
        const type = data.toString('latin1', p + 4, p + 8);
        const body = data.subarray(p + 8, p + 8 + length);
        if (type === 'IHDR') {
          rows.push(['Bit depth', String(body[8])]);
          rows.push(['Colour type', { 0: 'Grayscale', 2: 'RGB', 3: 'Palette', 4: 'Gray + alpha', 6: 'RGBA' }[body[9]] || String(body[9])]);
        } else if (type === 'tEXt') {
          const split = body.indexOf(0);
          rows.push([body.toString('latin1', 0, split), body.toString('latin1', split + 1, split + 300)]);
        } else if (type === 'eXIf') {
          exif = body;
        } else if (type === 'IEND') {
          break;
        }
        p += 12 + length;
      }
    } else {
      const magic = data.toString('latin1', 0, 12);
      rows.unshift(['Format', magic.startsWith('GIF') ? 'GIF' : magic.startsWith('BM') ? 'BMP'
        : magic.endsWith('WEBP') ? 'WebP' : 'Other']);
    }
    if (exif) rows.push(...parseTIFF(exif));
  } catch (err) {
    rows.push(['Note', 'Some metadata is damaged and was skipped']);
  }

  if (!exif) rows.push(['EXIF', 'No EXIF data in this image']);
  return rows;
}

let ffmpegCheck = null;
const works = command => new Promise(resolve =>
  execFile(command, ['-version'], { windowsHide: true, timeout: 10000 }, err => resolve(!err)));
const ffmpegAvailable = () =>
  ffmpegCheck = ffmpegCheck || Promise.all([works('ffmpeg'), works('ffprobe')]).then(r => r.every(Boolean));

// Only local files may be opened, so a crafted playlist cannot reach the network
const SAFE_INPUT = ['-protocol_whitelist', 'file,pipe'];

function videoMetadata(file, signal) {
  return new Promise((resolve, reject) => {
    execFile('ffprobe', ['-v', 'error', ...SAFE_INPUT, '-print_format', 'json', '-show_format', '-show_streams', file],
      { windowsHide: true, maxBuffer: 16 * 1024 * 1024, signal }, (err, stdout, stderr) => {
        if (err) return reject(new Error(stderr.trim().split('\n').pop() || err.message));
        const { format = {}, streams = [] } = JSON.parse(stdout);
        const rows = [['Container', format.format_long_name || format.format_name || '?']];
        if (format.duration) rows.push(['Duration', `${Number(format.duration).toFixed(2)} s`]);
        if (format.bit_rate) rows.push(['Bit rate', `${Math.round(format.bit_rate / 1000)} kb/s`]);
        streams.forEach(s => {
          if (s.codec_type === 'video') {
            const [n, d] = String(s.avg_frame_rate).split('/').map(Number);
            rows.push(['Video', `${s.codec_name} ${s.width}×${s.height}, ${d ? (n / d).toFixed(2) : '?'} fps, ${s.pix_fmt}`]);
            if (s.nb_frames) rows.push(['Frames', s.nb_frames]);
          } else if (s.codec_type === 'audio') {
            rows.push(['Audio', `${s.codec_name}, ${s.sample_rate} Hz, ${s.channels} channel(s)`]);
          }
        });
        for (const [key, value] of Object.entries(format.tags || {})) rows.push([key, String(value)]);
        resolve(rows);
      });
  });
}

// SHA-256 of every decoded frame, plus one combined hash over all of them
function allFrameHashes(file, signal) {
  return new Promise((resolve, reject) => {
    const child = spawn('ffmpeg', ['-v', 'error', '-nostdin', ...SAFE_INPUT, '-i', file,
      '-map', '0:v:0', '-f', 'framehash', '-hash', 'sha256', '-'], { windowsHide: true, signal });
    const combined = crypto.createHash('sha256');
    const frames = [];
    let errors = '';

    child.stderr.on('data', d => errors = (errors + d).slice(-2000));
    const lines = readline.createInterface({ input: child.stdout });
    lines.on('line', line => {
      if (line.startsWith('#')) return;
      const hash = line.split(',').pop().trim();
      combined.update(hash);
      frames.push(hash);
    });
    child.on('error', reject);
    child.on('close', code => {
      if (code !== 0 || frames.length === 0) {
        return reject(new Error(errors.trim().split('\n').pop() || 'No video frames found'));
      }
      resolve({ frames, combined: combined.digest('hex') });
    });
  });
}

module.exports = { parseTIFF, imageMetadata, videoMetadata, allFrameHashes, ffmpegAvailable };
