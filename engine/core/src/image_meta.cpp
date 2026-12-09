// TIFF-structure parsing shared by EXIF blocks (JPEG APP1, PNG eXIf, WebP EXIF, HEIF Exif)
// and TIFF files themselves. Every offset is bounds-checked: these bytes come from
// untrusted files.
#include "image_internal.h"

#include <algorithm>
#include <cstring>

namespace hv::detail {

namespace {

size_t type_size(uint16_t type) {
  switch (type) {
    case 1: case 2: case 6: case 7: return 1;    // BYTE ASCII SBYTE UNDEFINED
    case 3: case 8: return 2;                    // SHORT SSHORT
    case 4: case 9: case 11: case 13: return 4;  // LONG SLONG FLOAT IFD
    case 5: case 10: case 12: case 16: case 17: case 18: return 8;  // RATIONAL SRATIONAL DOUBLE LONG8 SLONG8 IFD8
    default: return 0;
  }
}

constexpr size_t kMaxIfdEntries = 4096;

}  // namespace

uint16_t TiffView::u16(size_t off) const {
  if (off + 2 > d.size()) return 0;
  return le ? static_cast<uint16_t>(d[off] | (d[off + 1] << 8)) : static_cast<uint16_t>((d[off] << 8) | d[off + 1]);
}

uint32_t TiffView::u32(size_t off) const {
  if (off + 4 > d.size()) return 0;
  uint32_t v = 0;
  for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(d[off + (le ? i : 3 - i)]) << (8 * i);
  return v;
}

uint64_t TiffView::u64(size_t off) const {
  if (off + 8 > d.size()) return 0;
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(d[off + (le ? i : 7 - i)]) << (8 * i);
  return v;
}

std::optional<TiffView> open_tiff(std::span<const uint8_t> d) {
  if (d.size() < 8) return std::nullopt;
  TiffView v;
  v.d = d;
  if (d[0] == 'I' && d[1] == 'I') v.le = true;
  else if (d[0] == 'M' && d[1] == 'M') v.le = false;
  else return std::nullopt;
  const uint16_t magic = v.u16(2);
  if (magic == 42) {
    v.big = false;
    v.first_ifd = v.u32(4);
  } else if (magic == 43) {
    if (d.size() < 16 || v.u16(4) != 8) return std::nullopt;
    v.big = true;
    v.first_ifd = v.u64(8);
  } else {
    return std::nullopt;
  }
  return v;
}

bool read_ifd(const TiffView& t, uint64_t off, std::vector<IfdEntry>& out, uint64_t* next) {
  out.clear();
  if (next) *next = 0;
  const size_t count_size = t.big ? 8 : 2, entry_size = t.big ? 20 : 12, inline_cap = t.big ? 8 : 4;
  if (off == 0 || off + count_size > t.d.size()) return false;
  const uint64_t n = t.big ? t.u64(static_cast<size_t>(off)) : t.u16(static_cast<size_t>(off));
  if (n == 0 || n > kMaxIfdEntries) return false;
  const uint64_t table = off + count_size;
  if (table + n * entry_size > t.d.size()) return false;
  for (uint64_t i = 0; i < n; ++i) {
    const size_t e = static_cast<size_t>(table + i * entry_size);
    IfdEntry en;
    en.entry_off = e;
    en.tag = t.u16(e);
    en.type = t.u16(e + 2);
    en.count = t.big ? t.u64(e + 4) : t.u32(e + 4);
    const size_t ts = type_size(en.type);
    if (ts == 0 || en.count > t.d.size()) continue;  // unknown type or impossible count
    const uint64_t len = en.count * ts;
    const size_t field = e + (t.big ? 12 : 8);
    const uint64_t at = len <= inline_cap ? field : (t.big ? t.u64(field) : t.u32(field));
    if (at + len > t.d.size()) continue;  // value outside the data
    en.value_off = static_cast<size_t>(at);
    en.value_len = static_cast<size_t>(len);
    out.push_back(en);
  }
  if (next) {
    const size_t after = static_cast<size_t>(table + n * entry_size);
    *next = t.big ? t.u64(after) : t.u32(after);
  }
  return true;
}

uint64_t entry_uint(const TiffView& t, const IfdEntry& e) {
  if (e.count < 1) return 0;
  switch (e.type) {
    case 1: case 7: return t.d[e.value_off];
    case 3: return t.u16(e.value_off);
    case 4: case 13: return t.u32(e.value_off);
    case 16: case 18: return t.u64(e.value_off);
    default: return 0;
  }
}

std::string entry_ascii(const TiffView& t, const IfdEntry& e) {
  if (e.type != 2) return {};
  std::string s(reinterpret_cast<const char*>(t.d.data() + e.value_off), e.value_len);
  const auto nul = s.find('\0');
  if (nul != std::string::npos) s.resize(nul);
  while (!s.empty() && s.back() == ' ') s.pop_back();
  // Keep printable text only (the value is shown in the UI and reports).
  std::string clean;
  for (char c : s) clean.push_back(static_cast<unsigned char>(c) < 0x20 ? ' ' : c);
  return clean;
}

std::span<const uint8_t> strip_exif_header(std::span<const uint8_t> d) {
  if (d.size() >= 6 && std::memcmp(d.data(), "Exif\0\0", 6) == 0) return d.subspan(6);
  return d;
}

std::vector<MetadataBlock> tiff_metadata_blocks(std::span<const uint8_t> file) {
  std::vector<MetadataBlock> out;
  auto t = open_tiff(file);
  if (!t) return out;
  std::vector<IfdEntry> ifd;
  if (!read_ifd(*t, t->first_ifd, ifd, nullptr)) return out;
  auto name_of = [](uint16_t tag) -> const char* {
    switch (tag) {
      case 270: return "ImageDescription";
      case 271: return "Make";
      case 272: return "Model";
      case 305: return "Software";
      case 306: return "DateTime";
      case 315: return "Artist";
      case 316: return "HostComputer";
      case 700: return "XMP";
      case 33432: return "Copyright";
      case 33723: return "IPTC";
      case 34377: return "Photoshop";
      case 34665: return "EXIF";
      case 34675: return "ICC";
      case 34853: return "GPS";
      default: return nullptr;
    }
  };
  for (const auto& e : ifd) {
    const char* name = name_of(e.tag);
    if (!name) continue;
    MetadataBlock b;
    b.kind = name;
    if (e.tag == 34665 || e.tag == 34853) {
      // A sub-IFD: its entry table as stored, then each out-of-line value in entry order.
      std::vector<IfdEntry> sub;
      const uint64_t off = entry_uint(*t, e);
      if (!read_ifd(*t, off, sub, nullptr)) continue;
      const size_t count_size = t->big ? 8 : 2, entry_size = t->big ? 20 : 12;
      const auto* p = file.data() + off;
      const size_t n = t->big ? static_cast<size_t>(t->u64(static_cast<size_t>(off))) : t->u16(static_cast<size_t>(off));
      b.bytes.assign(p, p + count_size + n * entry_size);
      for (const auto& s : sub) {
        const bool out_of_line = s.value_off != s.entry_off + (t->big ? 12 : 8);
        if (out_of_line) b.bytes.insert(b.bytes.end(), file.begin() + s.value_off, file.begin() + s.value_off + s.value_len);
      }
    } else {
      b.bytes.assign(file.begin() + e.value_off, file.begin() + e.value_off + e.value_len);
    }
    out.push_back(std::move(b));
  }
  return out;
}

}  // namespace hv::detail

namespace hv {

std::optional<ExifSummary> parse_exif(std::span<const uint8_t> data) {
  auto t = detail::open_tiff(detail::strip_exif_header(data));
  if (!t) return std::nullopt;
  std::vector<detail::IfdEntry> ifd;
  if (!detail::read_ifd(*t, t->first_ifd, ifd, nullptr)) return std::nullopt;
  ExifSummary s;
  uint64_t exif_ifd = 0;
  for (const auto& e : ifd) {
    switch (e.tag) {
      case 274: {
        const auto o = detail::entry_uint(*t, e);
        s.orientation = (o >= 1 && o <= 8) ? static_cast<int>(o) : 1;
        break;
      }
      case 271: s.make = detail::entry_ascii(*t, e); break;
      case 272: s.model = detail::entry_ascii(*t, e); break;
      case 305: s.software = detail::entry_ascii(*t, e); break;
      case 306: s.date_time = detail::entry_ascii(*t, e); break;
      case 34665: exif_ifd = detail::entry_uint(*t, e); break;
      default: break;
    }
  }
  if (exif_ifd) {
    std::vector<detail::IfdEntry> sub;
    if (detail::read_ifd(*t, exif_ifd, sub, nullptr))
      for (const auto& e : sub)
        if (e.tag == 36867) s.date_time_original = detail::entry_ascii(*t, e);
  }
  return s;
}

}  // namespace hv
