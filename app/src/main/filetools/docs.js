// Text and metadata from PDF, Office, OpenDocument, RTF and plain text files
const fs = require('fs/promises');
const path = require('path');
const { pathToFileURL } = require('url');
const { listZip, zipText } = require('./zip');
const { formatFileSize } = require('./system_info');

const MAX_BYTES = 200 * 1024 * 1024;

const unescapeXML = text => text.replace(/&(#x?[0-9a-f]+|amp|lt|gt|quot|apos);/gi, (match, code) => {
  if (code[0] !== '#') return { amp: '&', lt: '<', gt: '>', quot: '"', apos: "'" }[code.toLowerCase()];
  const n = code[1].toLowerCase() === 'x' ? parseInt(code.slice(2), 16) : parseInt(code.slice(1), 10);
  return n <= 0x10FFFF ? String.fromCodePoint(n) : match;
});

const attribute = (tag, name) => (tag.match(new RegExp(`\\b${name}="([^"]*)"`)) || [])[1];

// Word: page breaks stored in the file decide where a page ends
async function docx(file, entries) {
  const xml = await zipText(file, entries, 'word/document.xml');
  let text = '';
  const tokens = /<w:t(?:\s[^>]*)?>([^<]*)<\/w:t>|<w:tab\/>|<w:br\s+w:type="page"\s*\/>|<w:lastRenderedPageBreak\/>|<w:br\/>|<\/w:p>/g;
  for (const [token, content] of xml.matchAll(tokens)) {
    if (content !== undefined) text += unescapeXML(content);
    else if (token.includes('tab')) text += '\t';
    else if (token.includes('page') || token.includes('PageBreak')) text += '\f';
    else text += '\n';
  }
  return text.split('\f').filter((page, i) => page.trim() || i === 0);
}

// PowerPoint: one page per slide, in presentation order
async function pptx(file, entries) {
  const presentation = await zipText(file, entries, 'ppt/presentation.xml');
  const rels = await zipText(file, entries, 'ppt/_rels/presentation.xml.rels');
  const targets = new Map([...rels.matchAll(/<Relationship\s[^>]*>/g)]
    .map(([tag]) => [attribute(tag, 'Id'), attribute(tag, 'Target')]));
  const slides = [...presentation.matchAll(/<p:sldId\s[^>]*>/g)]
    .map(([tag]) => targets.get(attribute(tag, 'r:id')))
    .filter(Boolean)
    .map(target => target.startsWith('/') ? target.slice(1) : `ppt/${target}`);

  const pages = [];
  for (const slide of slides) {
    const xml = await zipText(file, entries, slide);
    pages.push([...xml.matchAll(/<a:t>([^<]*)<\/a:t>|<\/a:p>/g)]
      .map(m => m[1] === undefined ? '\n' : unescapeXML(m[1])).join(''));
  }
  return pages;
}

// Excel: one page per sheet, cells separated by tabs
async function xlsx(file, entries) {
  const shared = (await zipText(file, entries, 'xl/sharedStrings.xml'))
    .split('</si>').slice(0, -1)
    .map(si => [...si.matchAll(/<t(?:\s[^>]*)?>([^<]*)<\/t>/g)].map(m => unescapeXML(m[1])).join(''));
  const sheets = entries.map(e => e.name)
    .filter(name => /^xl\/worksheets\/sheet\d+\.xml$/.test(name))
    .sort((a, b) => a.localeCompare(b, undefined, { numeric: true }));

  const pages = [];
  for (const sheet of sheets) {
    const xml = await zipText(file, entries, sheet);
    const rows = [];
    for (const [, row] of xml.matchAll(/<row\b[^>]*>([\s\S]*?)<\/row>/g)) {
      const cells = [];
      for (const [, attrs, body = ''] of row.matchAll(/<c\b([^>]*?)(?:\/>|>([\s\S]*?)<\/c>)/g)) {
        const value = (body.match(/<v>([^<]*)<\/v>/) || body.match(/<t(?:\s[^>]*)?>([^<]*)<\/t>/) || [])[1];
        if (value === undefined) continue;
        cells.push(attribute(attrs, 't') === 's' ? shared[Number(value)] ?? '' : unescapeXML(value));
      }
      rows.push(cells.join('\t'));
    }
    pages.push(rows.join('\n'));
  }
  return pages;
}

async function openDocument(file, entries) {
  const xml = await zipText(file, entries, 'content.xml');
  const text = xml
    .replace(/<text:tab\/>/g, '\t')
    .replace(/<\/text:(p|h)>|<text:line-break\/>/g, '\n')
    .replace(/<\/draw:page>/g, '\f')
    .replace(/<[^>]+>/g, '');
  return unescapeXML(text).split('\f').filter((page, i) => page.trim() || i === 0);
}

const rtfText = raw => raw
  .replace(/\{\\(\*|fonttbl|colortbl|stylesheet|info|pict)(?:[^{}]|\{[^{}]*\})*\}/g, '')
  .replace(/\\par[d]?\b ?/g, '\n')
  .replace(/\\page\b ?/g, '\f')
  .replace(/\\u(-?\d+) ?\??/g, (m, n) => String.fromCharCode(Number(n) & 0xFFFF))
  .replace(/\\'([0-9a-f]{2})/gi, (m, h) => String.fromCharCode(parseInt(h, 16)))
  .replace(/\\[a-z]+-?\d* ?|[{}]/gi, '')
  .replace(/\r/g, '');

let pdfjs;
async function openPDF(file) {
  // pdf.js is copied next to the bundled main process by scripts/build-main.mjs
  pdfjs = pdfjs || await import(pathToFileURL(path.join(__dirname, 'pdfjs', 'pdf.mjs')).href);
  const fonts = path.join(__dirname, 'pdfjs', 'standard_fonts');
  return pdfjs.getDocument({
    data: new Uint8Array(await fs.readFile(file)),
    isEvalSupported: false, // never run code found inside a PDF
    standardFontDataUrl: pathToFileURL(fonts).href + '/',
    verbosity: 0
  }).promise;
}

async function checkSize(file) {
  const { size } = await fs.stat(file);
  if (size > MAX_BYTES) throw new Error('File is over 200 MB: too large to read as a document');
}

const extensionOf = file => path.extname(file).slice(1).toLowerCase();

// Returns an array of page texts
async function readPages(file, signal) {
  await checkSize(file);
  const ext = extensionOf(file);

  if (ext === 'pdf') {
    const document = await openPDF(file);
    try {
      const pages = [];
      for (let n = 1; n <= document.numPages; n++) {
        signal?.throwIfAborted();
        const content = await (await document.getPage(n)).getTextContent();
        pages.push(content.items.map(item => item.str + (item.hasEOL ? '\n' : '')).join(''));
      }
      return pages;
    } finally {
      await document.destroy();
    }
  }

  const office = { docx, pptx, xlsx, odt: openDocument, ods: openDocument, odp: openDocument }[ext];
  if (office) return office(file, listZip(file));

  if (['doc', 'xls', 'ppt'].includes(ext)) {
    throw new Error(`Old .${ext} format is not supported: save it as .${ext}x first`);
  }

  const data = await fs.readFile(file);
  if (data.subarray(0, 8192).includes(0)) throw new Error('This is a binary file, not a text document');
  const text = data.toString('utf8');
  return (ext === 'rtf' ? rtfText(text) : text).split('\f');
}

// Returns [label, value] pairs
async function readMetadata(file) {
  const stat = await fs.stat(file);
  const ext = extensionOf(file);
  const rows = [
    ['Size', formatFileSize(stat.size)],
    ['Created', stat.birthtime.toLocaleString()],
    ['Modified', stat.mtime.toLocaleString()]
  ];

  if (ext === 'pdf') {
    await checkSize(file);
    const document = await openPDF(file);
    try {
      rows.push(['Pages', String(document.numPages)]);
      const { info } = await document.getMetadata();
      for (const key of ['Title', 'Author', 'Subject', 'Keywords', 'Creator', 'Producer', 'CreationDate', 'ModDate', 'PDFFormatVersion']) {
        if (info[key]) rows.push([key, String(info[key])]);
      }
    } finally {
      await document.destroy();
    }
  } else if (['docx', 'xlsx', 'pptx', 'odt', 'ods', 'odp'].includes(ext)) {
    const entries = listZip(file);
    const xml = (await zipText(file, entries, 'docProps/core.xml'))
      + (await zipText(file, entries, 'docProps/app.xml'))
      + (await zipText(file, entries, 'meta.xml'));
    const wanted = /<(?:dc:|cp:|dcterms:|meta:)?(title|creator|subject|description|keywords|lastModifiedBy|revision|created|modified|creation-date|date|initial-creator|Application|Company|Pages|Words|Slides)(?:\s[^>]*)?>([^<]+)</g;
    for (const [, key, value] of xml.matchAll(wanted)) rows.push([key, unescapeXML(value)]);
  } else if (!['doc', 'xls', 'ppt'].includes(ext)) {
    const pages = await readPages(file);
    const text = pages.join('\n');
    rows.push(['Lines', String(text.split('\n').length)]);
    rows.push(['Words', String((text.match(/\S+/g) || []).length)]);
    rows.push(['Characters', String(text.length)]);
  }
  return rows;
}

module.exports = { readPages, readMetadata };
