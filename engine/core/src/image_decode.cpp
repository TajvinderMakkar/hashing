// Image decoders. Each produces the first frame as interleaved RGB or RGBA, 8 or 16 bits
// per sample (16-bit little-endian), and collects the raw metadata blocks in file order.
// Inputs are untrusted: dimensions are checked before any allocation and every decoder
// reports damage as Error(Corrupt) instead of returning partial pixels.
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>

#include "hashvault/win.h"

// clang-format off
#include <jpeglib.h>
#include <jerror.h>
// clang-format on
#include <gif_lib.h>
#include <libheif/heif.h>
#include <libheif/heif_plugin.h>
#include <png.h>
#include <tiffio.h>
#include <webp/decode.h>
#include <webp/demux.h>

#include "hashvault/error.h"
#include "image_internal.h"

#pragma warning(disable : 4611)  // setjmp and C++ destructors: no C++ objects live in the skipped C frames
#pragma warning(disable : 4324)  // jmp_buf is over-aligned: padding is expected

namespace hv::detail {

void check_dimensions(uint64_t w, uint64_t h, const char* format) {
  if (w == 0 || h == 0) throw Error(ErrorCode::Corrupt, std::string("The ") + format + " image has no pixels (width or height is 0).");
  if (w * h > kMaxImagePixels)
    throw Error(ErrorCode::Unsupported, std::string("The ") + format + " image is " + std::to_string(w) + " x " +
                                            std::to_string(h) + " pixels, larger than the 250-megapixel limit.");
}

namespace {

// Scales a sample of `bits` bits to 8 or 16 bits with rounding.
inline uint32_t scale_sample(uint32_t v, uint32_t max_in, uint32_t max_out) {
  return max_in == max_out ? v : static_cast<uint32_t>((static_cast<uint64_t>(v) * max_out + max_in / 2) / max_in);
}

inline void put16(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v & 0xFF);
  p[1] = static_cast<uint8_t>(v >> 8);
}

void alloc_pixels(DecodedImage& out, uint32_t w, uint32_t h, uint8_t channels, uint8_t depth) {
  out.width = w;
  out.height = h;
  out.channels = channels;
  out.bit_depth = depth;
  out.pixels.assign(static_cast<size_t>(w) * h * channels * (depth / 8), 0);
}

// =============================== JPEG ===============================
struct JpegErr {
  jpeg_error_mgr pub;
  std::jmp_buf jb;
  char msg[JMSG_LENGTH_MAX];
  char warn[JMSG_LENGTH_MAX];
  int warnings;
  int eof;
};

void jpeg_error_exit(j_common_ptr c) {
  auto* e = reinterpret_cast<JpegErr*>(c->err);
  (*c->err->format_message)(c, e->msg);
  std::longjmp(e->jb, 1);
}

void jpeg_emit_message(j_common_ptr c, int level) {
  if (level >= 0) return;  // trace messages
  auto* e = reinterpret_cast<JpegErr*>(c->err);
  if (c->err->msg_code == JWRN_JPEG_EOF) e->eof = 1;
  if (e->warnings++ == 0) (*c->err->format_message)(c, e->warn);
}

void jpeg_output_message(j_common_ptr) {}

bool starts_with(const uint8_t* p, size_t n, const char* lit, size_t lit_len) {
  return n >= lit_len && std::memcmp(p, lit, lit_len) == 0;
}

void jpeg_collect_markers(jpeg_decompress_struct& ci, DecodedImage& out, std::span<const uint8_t>& exif) {
  for (jpeg_saved_marker_ptr m = ci.marker_list; m; m = m->next) {
    const uint8_t* p = m->data;
    const size_t n = m->data_length;
    std::string kind;
    if (m->marker == JPEG_COM) {
      kind = "Comment";
    } else if (m->marker == JPEG_APP0) {
      if (starts_with(p, n, "JFIF\0", 5) || starts_with(p, n, "JFXX\0", 5)) continue;  // codec parameters
      kind = "APP0";
    } else if (m->marker == JPEG_APP0 + 1) {
      if (starts_with(p, n, "Exif\0\0", 6)) {
        kind = "EXIF";
        if (exif.empty()) exif = {p + 6, n - 6};
      } else if (starts_with(p, n, "http://ns.adobe.com/xap/1.0/\0", 29) ||
                 starts_with(p, n, "http://ns.adobe.com/xmp/extension/\0", 35)) {
        kind = "XMP";
      } else {
        kind = "APP1";
      }
    } else if (m->marker == JPEG_APP0 + 2) {
      kind = starts_with(p, n, "ICC_PROFILE\0", 12) ? "ICC" : "APP2";
    } else if (m->marker == JPEG_APP0 + 13) {
      kind = starts_with(p, n, "Photoshop 3.0\0", 14) ? "IPTC" : "APP13";
    } else if (m->marker == JPEG_APP0 + 14) {
      if (starts_with(p, n, "Adobe", 5)) continue;  // colour transform flag: codec parameter
      kind = "APP14";
    } else {
      kind = "APP" + std::to_string(m->marker - JPEG_APP0);
    }
    out.metadata.push_back({kind, std::vector<uint8_t>(p, p + n)});
  }
}

}  // namespace

void decode_jpeg(std::span<const uint8_t> f, DecodedImage& out) {
  jpeg_decompress_struct ci;
  JpegErr err;
  std::memset(&ci, 0, sizeof ci);
  std::memset(&err, 0, sizeof err);
  ci.err = jpeg_std_error(&err.pub);
  err.pub.error_exit = jpeg_error_exit;
  err.pub.emit_message = jpeg_emit_message;
  err.pub.output_message = jpeg_output_message;
  std::vector<uint16_t> line;  // declared before setjmp: survives a longjmp
  std::span<const uint8_t> exif;
  if (setjmp(err.jb)) {
    jpeg_destroy_decompress(&ci);
    throw Error(ErrorCode::Corrupt, std::string("The JPEG file is damaged: ") + err.msg + ".");
  }
  jpeg_create_decompress(&ci);
  jpeg_mem_src(&ci, f.data(), static_cast<unsigned long>(f.size()));
  jpeg_save_markers(&ci, JPEG_COM, 0xFFFF);
  for (int i = 0; i < 16; ++i) jpeg_save_markers(&ci, JPEG_APP0 + i, 0xFFFF);
  jpeg_read_header(&ci, TRUE);
  check_dimensions(ci.image_width, ci.image_height, "JPEG");  // throws a C++ exception: no libjpeg frame is active here
  jpeg_collect_markers(ci, out, exif);

  const bool cmyk = ci.jpeg_color_space == JCS_CMYK || ci.jpeg_color_space == JCS_YCCK;
  const bool gray = ci.jpeg_color_space == JCS_GRAYSCALE;
  ci.out_color_space = cmyk ? JCS_CMYK : gray ? JCS_GRAYSCALE : JCS_RGB;
  jpeg_start_decompress(&ci);
  const int prec = ci.data_precision;
  const uint32_t max_in = (1u << prec) - 1;
  const uint8_t depth = prec <= 8 ? 8 : 16;
  const uint32_t max_out = depth == 8 ? 255u : 65535u;
  const uint32_t w = ci.output_width, h = ci.output_height;
  const int comps = ci.output_components;
  alloc_pixels(out, w, h, 3, depth);
  if (cmyk) out.notes.push_back("CMYK JPEG: converted to RGB without colour management.");
  line.resize(static_cast<size_t>(w) * comps);
  std::vector<uint8_t> line8(prec <= 8 ? line.size() : 0);
  const size_t row_bytes = out.row_bytes();
  const bool adobe_inverted = cmyk && ci.saw_Adobe_marker;
  for (uint32_t y = 0; y < h; ++y) {
    if (prec <= 8) {
      JSAMPROW r = line8.data();
      jpeg_read_scanlines(&ci, &r, 1);
      for (size_t i = 0; i < line.size(); ++i) line[i] = line8[i];
    } else if (prec <= 12) {
      J12SAMPROW r = reinterpret_cast<J12SAMPROW>(line.data());
      jpeg12_read_scanlines(&ci, &r, 1);
    } else {
      J16SAMPROW r = reinterpret_cast<J16SAMPROW>(line.data());
      jpeg16_read_scanlines(&ci, &r, 1);
    }
    uint8_t* dst = out.pixels.data() + static_cast<size_t>(y) * row_bytes;
    for (uint32_t x = 0; x < w; ++x) {
      uint32_t rgb[3];
      const uint16_t* s = line.data() + static_cast<size_t>(x) * comps;
      if (gray) {
        rgb[0] = rgb[1] = rgb[2] = s[0];
      } else if (cmyk) {
        // Adobe writes CMYK inverted (0 = full ink); otherwise 0 = no ink.
        const uint32_t k = adobe_inverted ? s[3] : max_in - s[3];
        for (int c = 0; c < 3; ++c) {
          const uint32_t v = adobe_inverted ? s[c] : max_in - s[c];
          rgb[c] = (v * k + max_in / 2) / max_in;
        }
      } else {
        rgb[0] = s[0];
        rgb[1] = s[1];
        rgb[2] = s[2];
      }
      for (int c = 0; c < 3; ++c) {
        const uint32_t v = scale_sample(rgb[c], max_in, max_out);
        if (depth == 8) dst[x * 3 + c] = static_cast<uint8_t>(v);
        else put16(dst + (static_cast<size_t>(x) * 3 + c) * 2, v);
      }
    }
  }
  jpeg_finish_decompress(&ci);
  jpeg_destroy_decompress(&ci);
  if (err.eof) throw Error(ErrorCode::Corrupt, "The JPEG file is truncated: the image data ends before the last row.");
  if (err.warnings) out.notes.push_back(std::string("The JPEG decoder reported: ") + err.warn + ".");
  if (prec != 8) out.notes.push_back(std::to_string(prec) + "-bit JPEG.");
  if (!exif.empty()) out.exif = parse_exif(exif);
}

// =============================== PNG ===============================
namespace {

struct PngCtx {
  std::span<const uint8_t> f;
  size_t pos = 0;
  char msg[256] = {};
};

void png_read_mem(png_structp png, png_bytep out, size_t len) {
  auto* c = static_cast<PngCtx*>(png_get_io_ptr(png));
  if (len > c->f.size() - c->pos) png_error(png, "the file ends early");
  std::memcpy(out, c->f.data() + c->pos, len);
  c->pos += len;
}

void png_on_error(png_structp png, png_const_charp msg) {
  auto* c = static_cast<PngCtx*>(png_get_error_ptr(png));
  std::snprintf(c->msg, sizeof c->msg, "%s", msg ? msg : "unknown error");
  png_longjmp(png, 1);
}

void png_on_warning(png_structp, png_const_charp) {}

uint32_t be32(const uint8_t* p) { return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3]; }

// Walks the chunk list for metadata and the APNG frame count (libpng does not report file order).
void png_scan_chunks(std::span<const uint8_t> f, DecodedImage& out, std::span<const uint8_t>& exif) {
  size_t pos = 8;
  bool saw_end = false;
  while (pos + 12 <= f.size()) {
    const uint32_t len = be32(&f[pos]);
    if (len > f.size() - pos - 12) break;
    const char* type = reinterpret_cast<const char*>(&f[pos + 4]);
    const uint8_t* data = &f[pos + 8];
    std::string kind;
    if (std::memcmp(type, "eXIf", 4) == 0) {
      kind = "EXIF";
      if (exif.empty()) exif = {data, len};
    } else if (std::memcmp(type, "iCCP", 4) == 0) {
      kind = "ICC";
    } else if (std::memcmp(type, "tEXt", 4) == 0 || std::memcmp(type, "zTXt", 4) == 0 ||
               std::memcmp(type, "iTXt", 4) == 0) {
      size_t k = 0;
      while (k < len && k < 79 && data[k] != 0) ++k;
      const std::string keyword(reinterpret_cast<const char*>(data), k);
      kind = keyword == "XML:com.adobe.xmp" ? "XMP" : "Text:" + keyword;
    } else if (std::memcmp(type, "tIME", 4) == 0) {
      kind = "Time";
    } else if (std::memcmp(type, "acTL", 4) == 0 && len >= 8) {
      out.frames = std::max<uint32_t>(1, be32(data));
    } else if (std::memcmp(type, "IEND", 4) == 0) {
      saw_end = true;
      break;
    }
    if (!kind.empty()) out.metadata.push_back({kind, std::vector<uint8_t>(data, data + len)});
    pos += 12 + static_cast<size_t>(len);
  }
  if (!saw_end) out.notes.push_back("The PNG file has no end marker (IEND); it may be truncated after the image data.");
  if (out.frames > 1) out.notes.push_back("Animated PNG: the default image is used.");
}

}  // namespace

void decode_png(std::span<const uint8_t> f, DecodedImage& out) {
  std::span<const uint8_t> exif;
  png_scan_chunks(f, out, exif);
  PngCtx ctx;
  ctx.f = f;
  png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, &ctx, png_on_error, png_on_warning);
  if (!png) throw Error(ErrorCode::Internal, "Out of memory creating the PNG decoder.");
  png_infop info = png_create_info_struct(png);
  std::vector<png_bytep> rows;  // before setjmp
  bool dims_ok = true;
  uint64_t bad_w = 0, bad_h = 0;
  if (setjmp(png_jmpbuf(png))) {
    png_destroy_read_struct(&png, &info, nullptr);
    if (!dims_ok) check_dimensions(bad_w, bad_h, "PNG");
    throw Error(ErrorCode::Corrupt, std::string("The PNG file is damaged: ") + ctx.msg + ".");
  }
  if (!info) png_error(png, "out of memory");
  png_set_read_fn(png, &ctx, png_read_mem);
  png_set_user_limits(png, 0x7FFFFFFF, 0x7FFFFFFF);
  png_read_info(png, info);
  png_uint_32 w = 0, h = 0;
  int depth = 0, color = 0, interlace = 0;
  png_get_IHDR(png, info, &w, &h, &depth, &color, &interlace, nullptr, nullptr);
  if (w == 0 || h == 0 || static_cast<uint64_t>(w) * h > kMaxImagePixels) {
    dims_ok = false;
    bad_w = w;
    bad_h = h;
    png_error(png, "image too large");
  }
  png_set_expand(png);  // palette -> RGB, gray < 8 bits -> 8, tRNS -> alpha
  png_set_gray_to_rgb(png);
  if (depth == 16) png_set_swap(png);  // canonical 16-bit samples are little-endian
  png_set_interlace_handling(png);
  png_read_update_info(png, info);
  const uint8_t channels = png_get_channels(png, info);
  const uint8_t out_depth = png_get_bit_depth(png, info) == 16 ? 16 : 8;
  if (channels != 3 && channels != 4) png_error(png, "unexpected channel layout");
  alloc_pixels(out, w, h, channels, out_depth);
  rows.resize(h);
  for (png_uint_32 y = 0; y < h; ++y) rows[y] = out.pixels.data() + static_cast<size_t>(y) * out.row_bytes();
  png_read_image(png, rows.data());
  png_destroy_read_struct(&png, &info, nullptr);
  if (!exif.empty()) out.exif = parse_exif(exif);
}

// =============================== GIF ===============================
namespace {

struct GifCtx {
  std::span<const uint8_t> f;
  size_t pos = 0;
};

int gif_read_mem(GifFileType* g, GifByteType* buf, int len) {
  auto* c = static_cast<GifCtx*>(g->UserData);
  const size_t n = std::min(static_cast<size_t>(len), c->f.size() - c->pos);
  std::memcpy(buf, c->f.data() + c->pos, n);
  c->pos += n;
  return static_cast<int>(n);
}

struct GifCloser {
  GifFileType* g;
  ~GifCloser() {
    int e = 0;
    if (g) DGifCloseFile(g, &e);
  }
};

[[noreturn]] void gif_fail(GifFileType* g, const char* what) {
  const char* m = GifErrorString(g ? g->Error : 0);
  throw Error(ErrorCode::Corrupt, std::string("The GIF file is damaged: ") + what + " (" + (m ? m : "unknown error") + ").");
}

}  // namespace

void decode_gif(std::span<const uint8_t> f, DecodedImage& out) {
  GifCtx ctx{f, 0};
  int open_err = 0;
  GifFileType* g = DGifOpen(&ctx, gif_read_mem, &open_err);
  if (!g) {
    const char* m = GifErrorString(open_err);
    throw Error(ErrorCode::Corrupt, std::string("The GIF file is damaged: ") + (m ? m : "cannot read the header") + ".");
  }
  GifCloser closer{g};
  uint32_t cw = static_cast<uint32_t>(std::max(0, g->SWidth)), ch = static_cast<uint32_t>(std::max(0, g->SHeight));
  bool have_frame = false;
  int transparent = -1;  // from the graphic control extension preceding the first frame
  uint32_t frames = 0;
  for (;;) {
    GifRecordType rt;
    if (DGifGetRecordType(g, &rt) == GIF_ERROR) {
      if (have_frame) {
        out.notes.push_back("The GIF file ends early after frame " + std::to_string(frames) + ".");
        break;
      }
      gif_fail(g, "unexpected data");
    }
    if (rt == TERMINATE_RECORD_TYPE) break;
    if (rt == EXTENSION_RECORD_TYPE) {
      int code = 0;
      GifByteType* ext = nullptr;
      if (DGifGetExtension(g, &code, &ext) == GIF_ERROR) {
        if (have_frame) break;
        gif_fail(g, "bad extension block");
      }
      std::vector<uint8_t> raw;  // sub-blocks as stored: [length][data]...
      std::string app_id;
      if (ext) {
        if (code == GRAPHICS_EXT_FUNC_CODE && !have_frame) {
          GraphicsControlBlock gcb{};
          if (DGifExtensionToGCB(ext[0], ext + 1, &gcb) == GIF_OK) transparent = gcb.TransparentColor;
        }
        if (code == APPLICATION_EXT_FUNC_CODE && ext[0] >= 11) app_id.assign(reinterpret_cast<const char*>(ext + 1), 11);
        raw.insert(raw.end(), ext, ext + 1 + ext[0]);
        for (;;) {
          if (DGifGetExtensionNext(g, &ext) == GIF_ERROR) {
            if (have_frame) break;
            gif_fail(g, "bad extension block");
          }
          if (!ext) break;
          raw.insert(raw.end(), ext, ext + 1 + ext[0]);
        }
      }
      if (code == COMMENT_EXT_FUNC_CODE) out.metadata.push_back({"Comment", std::move(raw)});
      else if (code == APPLICATION_EXT_FUNC_CODE && app_id != "NETSCAPE2.0" && app_id != "ANIMEXTS1.0")
        out.metadata.push_back({app_id == "XMP DataXMP" ? "XMP" : "Application", std::move(raw)});
      continue;
    }
    if (rt != IMAGE_DESC_RECORD_TYPE) continue;
    if (DGifGetImageDesc(g) == GIF_ERROR) {
      if (have_frame) break;
      gif_fail(g, "bad image descriptor");
    }
    ++frames;
    const GifImageDesc& d = g->Image;
    if (have_frame) {  // later frames: skip the compressed data without decoding it
      int code_size = 0;
      GifByteType* block = nullptr;
      if (DGifGetCode(g, &code_size, &block) == GIF_ERROR) break;
      while (block)
        if (DGifGetCodeNext(g, &block) == GIF_ERROR) break;
      continue;
    }
    if (d.Width <= 0 || d.Height <= 0) gif_fail(g, "frame has no pixels");
    if (cw == 0 || ch == 0) {
      cw = static_cast<uint32_t>(d.Left + d.Width);
      ch = static_cast<uint32_t>(d.Top + d.Height);
    }
    check_dimensions(cw, ch, "GIF");
    const ColorMapObject* cmap = d.ColorMap ? d.ColorMap : g->SColorMap;
    if (!cmap) gif_fail(g, "no colour table");
    alloc_pixels(out, cw, ch, 4, 8);  // canvas starts fully transparent
    std::vector<GifPixelType> line(static_cast<size_t>(d.Width));
    // Interlaced frames arrive in four passes: rows 0,8,16..; 4,12..; 2,6..; 1,3..
    std::vector<int> order;
    order.reserve(static_cast<size_t>(d.Height));
    if (d.Interlace) {
      const int start[4] = {0, 4, 2, 1}, step[4] = {8, 8, 4, 2};
      for (int pass = 0; pass < 4; ++pass)
        for (int y = start[pass]; y < d.Height; y += step[pass]) order.push_back(y);
    } else {
      for (int y = 0; y < d.Height; ++y) order.push_back(y);
    }
    for (int y : order) {
      if (DGifGetLine(g, line.data(), d.Width) == GIF_ERROR) gif_fail(g, "the image data ends early");
      const int64_t cy = int64_t{d.Top} + y;
      if (cy < 0 || cy >= ch) continue;
      for (int x = 0; x < d.Width; ++x) {
        const int64_t cx = int64_t{d.Left} + x;
        if (cx < 0 || cx >= cw) continue;
        const int idx = line[static_cast<size_t>(x)];
        if (idx == transparent) continue;
        uint8_t* p = out.pixels.data() + (static_cast<size_t>(cy) * cw + static_cast<size_t>(cx)) * 4;
        if (idx < cmap->ColorCount) {
          p[0] = cmap->Colors[idx].Red;
          p[1] = cmap->Colors[idx].Green;
          p[2] = cmap->Colors[idx].Blue;
        }
        p[3] = 255;
      }
    }
    have_frame = true;
  }
  if (!have_frame) throw Error(ErrorCode::Corrupt, "The GIF file contains no image.");
  out.frames = std::max<uint32_t>(1, frames);
  if (out.frames > 1) out.notes.push_back("Animated GIF: the first frame is used.");
}

// =============================== WebP ===============================
void decode_webp(std::span<const uint8_t> f, DecodedImage& out) {
  WebPData wd{f.data(), f.size()};
  WebPDemuxState state = WEBP_DEMUX_PARSE_ERROR;
  WebPDemuxer* dm = WebPDemuxPartial(&wd, &state);
  struct DmFree {
    WebPDemuxer* d;
    ~DmFree() { WebPDemuxDelete(d); }
  } dm_free{dm};
  if (!dm || state == WEBP_DEMUX_PARSE_ERROR) throw Error(ErrorCode::Corrupt, "The WebP file is damaged (the container cannot be parsed).");
  if (state != WEBP_DEMUX_DONE) throw Error(ErrorCode::Corrupt, "The WebP file is truncated.");
  const uint32_t cw = WebPDemuxGetI(dm, WEBP_FF_CANVAS_WIDTH), ch = WebPDemuxGetI(dm, WEBP_FF_CANVAS_HEIGHT);
  check_dimensions(cw, ch, "WebP");
  out.frames = std::max<uint32_t>(1, WebPDemuxGetI(dm, WEBP_FF_FRAME_COUNT));
  // Container order defined by the WebP specification: ICCP, (frames), EXIF, XMP.
  std::span<const uint8_t> exif;
  const std::pair<const char*, const char*> chunks[] = {{"ICCP", "ICC"}, {"EXIF", "EXIF"}, {"XMP ", "XMP"}};
  for (const auto& [fourcc, kind] : chunks) {
    WebPChunkIterator ci;
    if (WebPDemuxGetChunk(dm, fourcc, 1, &ci)) {
      do {
        out.metadata.push_back({kind, std::vector<uint8_t>(ci.chunk.bytes, ci.chunk.bytes + ci.chunk.size)});
        if (std::string(kind) == "EXIF" && exif.empty()) exif = {ci.chunk.bytes, ci.chunk.size};
      } while (WebPDemuxNextChunk(&ci));
      WebPDemuxReleaseChunkIterator(&ci);
    }
  }
  WebPIterator it;
  if (!WebPDemuxGetFrame(dm, 1, &it)) throw Error(ErrorCode::Corrupt, "The WebP file contains no image.");
  struct ItFree {
    WebPIterator* i;
    ~ItFree() { WebPDemuxReleaseIterator(i); }
  } it_free{&it};
  if (it.width <= 0 || it.height <= 0 || static_cast<uint32_t>(it.x_offset + it.width) > cw ||
      static_cast<uint32_t>(it.y_offset + it.height) > ch)
    throw Error(ErrorCode::Corrupt, "The WebP frame lies outside the canvas.");
  std::vector<uint8_t> frame(static_cast<size_t>(it.width) * it.height * 4);
  WebPDecoderConfig cfg;
  if (!WebPInitDecoderConfig(&cfg)) throw Error(ErrorCode::Internal, "libwebp version mismatch.");
  cfg.output.colorspace = MODE_RGBA;
  cfg.output.is_external_memory = 1;
  cfg.output.u.RGBA.rgba = frame.data();
  cfg.output.u.RGBA.stride = it.width * 4;
  cfg.output.u.RGBA.size = frame.size();
  const VP8StatusCode st = WebPDecode(it.fragment.bytes, it.fragment.size, &cfg);
  WebPFreeDecBuffer(&cfg.output);
  if (st != VP8_STATUS_OK) {
    throw Error(ErrorCode::Corrupt, st == VP8_STATUS_NOT_ENOUGH_DATA ? "The WebP file is truncated."
                                                                     : "The WebP image data is damaged (decoder status " +
                                                                           std::to_string(static_cast<int>(st)) + ").");
  }
  alloc_pixels(out, cw, ch, 4, 8);
  for (int y = 0; y < it.height; ++y)
    std::memcpy(out.pixels.data() + (static_cast<size_t>(it.y_offset + y) * cw + it.x_offset) * 4,
                frame.data() + static_cast<size_t>(y) * it.width * 4, static_cast<size_t>(it.width) * 4);
  if (out.frames > 1) out.notes.push_back("Animated WebP: the first frame is used.");
  if (!exif.empty()) out.exif = parse_exif(exif);
}

// =============================== TIFF ===============================
namespace {

struct TiffMem {
  std::span<const uint8_t> f;
  uint64_t pos = 0;
  std::string error;
};

tmsize_t tiff_read(thandle_t h, void* buf, tmsize_t n) {
  auto* m = static_cast<TiffMem*>(h);
  if (n <= 0 || m->pos >= m->f.size()) return 0;
  const uint64_t k = std::min<uint64_t>(static_cast<uint64_t>(n), m->f.size() - m->pos);
  std::memcpy(buf, m->f.data() + m->pos, static_cast<size_t>(k));
  m->pos += k;
  return static_cast<tmsize_t>(k);
}
tmsize_t tiff_write(thandle_t, void*, tmsize_t) { return 0; }
toff_t tiff_seek(thandle_t h, toff_t off, int whence) {
  auto* m = static_cast<TiffMem*>(h);
  uint64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? m->pos : m->f.size();
  m->pos = base + off;
  return m->pos;
}
int tiff_close(thandle_t) { return 0; }
toff_t tiff_size(thandle_t h) { return static_cast<TiffMem*>(h)->f.size(); }
int tiff_map(thandle_t, void**, toff_t*) { return 0; }
void tiff_unmap(thandle_t, void*, toff_t) {}

int tiff_on_error(TIFF*, void* user, const char* module, const char* fmt, va_list ap) {
  auto* m = static_cast<TiffMem*>(user);
  if (m->error.empty()) {
    char buf[512];
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    m->error = buf;
    (void)module;
  }
  return 1;
}
int tiff_on_warning(TIFF*, void*, const char*, const char*, va_list) { return 1; }

void flip_h(DecodedImage& img) { apply_orientation(img, 2); }
void flip_v(DecodedImage& img) { apply_orientation(img, 4); }

}  // namespace

void decode_tiff(std::span<const uint8_t> f, DecodedImage& out) {
  TiffMem mem{f, 0, {}};
  TIFFOpenOptions* opts = TIFFOpenOptionsAlloc();
  TIFFOpenOptionsSetErrorHandlerExtR(opts, tiff_on_error, &mem);
  TIFFOpenOptionsSetWarningHandlerExtR(opts, tiff_on_warning, &mem);
  TIFFOpenOptionsSetMaxSingleMemAlloc(opts, static_cast<tmsize_t>(1) << 31);
  TIFF* tif = TIFFClientOpenExt("image.tif", "rm", &mem, tiff_read, tiff_write, tiff_seek, tiff_close, tiff_size,
                                tiff_map, tiff_unmap, opts);
  TIFFOpenOptionsFree(opts);
  if (!tif) throw Error(ErrorCode::Corrupt, "The TIFF file is damaged: " + (mem.error.empty() ? std::string("cannot read the header") : mem.error) + ".");
  struct Closer {
    TIFF* t;
    ~Closer() { TIFFClose(t); }
  } closer{tif};
  out.frames = std::max<uint32_t>(1, static_cast<uint32_t>(TIFFNumberOfDirectories(tif)));
  uint32_t w = 0, h = 0;
  TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
  TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h);
  check_dimensions(w, h, "TIFF");
  uint16_t orient = ORIENTATION_TOPLEFT, bps = 8, extra = 0;
  uint16_t* extra_types = nullptr;
  TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &orient);
  TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bps);
  TIFFGetFieldDefaulted(tif, TIFFTAG_EXTRASAMPLES, &extra, &extra_types);
  char emsg[1024] = {};
  if (!TIFFRGBAImageOK(tif, emsg)) throw Error(ErrorCode::Unsupported, std::string("This TIFF layout is not supported: ") + emsg + ".");
  std::vector<uint32_t> raster(static_cast<size_t>(w) * h);
  if (!TIFFReadRGBAImageOriented(tif, w, h, raster.data(), ORIENTATION_TOPLEFT, 1))
    throw Error(ErrorCode::Corrupt, "The TIFF image data is damaged or truncated" + (mem.error.empty() ? std::string() : ": " + mem.error) + ".");
  alloc_pixels(out, w, h, 4, 8);
  for (size_t i = 0; i < raster.size(); ++i) {
    const uint32_t p = raster[i];
    out.pixels[i * 4 + 0] = static_cast<uint8_t>(TIFFGetR(p));
    out.pixels[i * 4 + 1] = static_cast<uint8_t>(TIFFGetG(p));
    out.pixels[i * 4 + 2] = static_cast<uint8_t>(TIFFGetB(p));
    out.pixels[i * 4 + 3] = static_cast<uint8_t>(TIFFGetA(p));
  }
  // libtiff's RGBA reader honours orientations 1-4 but cannot transpose: for 5-8 it applies
  // only a flip. Undo that flip to get the stored raster, then apply the real orientation.
  if (orient >= 5 && orient <= 8) {
    if (orient == 6 || orient == 7) flip_h(out);
    if (orient == 7 || orient == 8) flip_v(out);
    apply_orientation(out, orient);
  }
  out.orientation = (orient >= 1 && orient <= 8) ? orient : 1;
  if (bps > 8) out.notes.push_back("TIFF with " + std::to_string(bps) + "-bit samples: reduced to 8 bits by libtiff's RGBA reader.");
  if (extra > 0) out.notes.push_back("TIFF with an alpha channel: colour values are premultiplied by alpha (libtiff RGBA reader).");
  if (out.frames > 1) out.notes.push_back("Multi-page TIFF: the first page is used.");
  out.metadata = tiff_metadata_blocks(f);
  out.exif = parse_exif(f);
}

// =============================== BMP ===============================
namespace {

struct Bits {
  uint32_t mask = 0;
  int shift = 0, bits = 0;
  static Bits of(uint32_t m) {
    Bits b{m, 0, 0};
    if (!m) return b;
    while (!((m >> b.shift) & 1)) ++b.shift;
    while (b.shift + b.bits < 32 && ((m >> (b.shift + b.bits)) & 1)) ++b.bits;
    return b;
  }
  uint8_t get(uint32_t v) const {
    if (!mask) return 0;
    const uint32_t x = (v & mask) >> shift;
    const uint32_t mx = bits >= 32 ? 0xFFFFFFFFu : (1u << bits) - 1;
    return static_cast<uint8_t>((static_cast<uint64_t>(x) * 255 + mx / 2) / mx);
  }
};

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }

[[noreturn]] void bmp_fail(const std::string& why) { throw Error(ErrorCode::Corrupt, "The BMP file is damaged: " + why + "."); }

}  // namespace

void decode_bmp(std::span<const uint8_t> f, DecodedImage& out) {
  if (f.size() < 26) bmp_fail("the header is incomplete");
  const uint32_t data_off = le32(&f[10]);
  const uint32_t hsize = le32(&f[14]);
  if (hsize < 12 || 14ull + hsize > f.size()) bmp_fail("the header is incomplete");
  const uint8_t* h = &f[14];
  int64_t w = 0, hh = 0;
  uint32_t bpp = 0, comp = 0, colors_used = 0;
  bool core = hsize == 12;
  if (core) {
    w = le16(h + 4);
    hh = le16(h + 6);
    bpp = le16(h + 10);
  } else {
    if (hsize < 40) bmp_fail("unknown header size");
    w = static_cast<int32_t>(le32(h + 4));
    hh = static_cast<int32_t>(le32(h + 8));
    bpp = le16(h + 14);
    comp = le32(h + 16);
    colors_used = le32(h + 32);
  }
  const bool top_down = hh < 0;
  const uint64_t width = static_cast<uint64_t>(w < 0 ? -w : w), height = static_cast<uint64_t>(hh < 0 ? -hh : hh);
  if (w <= 0) bmp_fail("invalid width");
  check_dimensions(width, height, "BMP");
  if (comp == 4 || comp == 5) throw Error(ErrorCode::Unsupported, "BMP files that embed JPEG or PNG data are not supported.");
  if (comp != 0 && comp != 1 && comp != 2 && comp != 3 && comp != 6) throw Error(ErrorCode::Unsupported, "Unknown BMP compression " + std::to_string(comp) + ".");
  if ((comp == 1 && bpp != 8) || (comp == 2 && bpp != 4)) bmp_fail("compression does not match the bit depth");

  // Channel masks (16/32-bit). BITFIELDS masks follow a 40-byte header or live inside larger ones.
  uint32_t rm = 0, gm = 0, bm = 0, am = 0;
  if (bpp == 16) rm = 0x7C00, gm = 0x03E0, bm = 0x001F;
  if (bpp == 32) rm = 0x00FF0000, gm = 0x0000FF00, bm = 0x000000FF;
  size_t after_header = 14 + hsize;
  if (comp == 3 || comp == 6) {
    const uint8_t* m = nullptr;
    if (hsize == 40) {
      const size_t n = comp == 6 ? 16 : 12;
      if (after_header + n > f.size()) bmp_fail("the colour masks are missing");
      m = &f[after_header];
      after_header += n;
      if (comp == 6) am = le32(m + 12);
    } else if (hsize >= 52) {
      m = h + 40;
      if (hsize >= 56) am = le32(h + 52);
    }
    if (!m) bmp_fail("the colour masks are missing");
    rm = le32(m), gm = le32(m + 4), bm = le32(m + 8);
  }
  const Bits R = Bits::of(rm), G = Bits::of(gm), B = Bits::of(bm), A = Bits::of(am);

  // Palette
  std::vector<uint8_t> pal;  // RGB triples
  if (bpp <= 8) {
    if (bpp != 1 && bpp != 2 && bpp != 4 && bpp != 8) bmp_fail("invalid bit depth");
    const size_t entry = core ? 3 : 4;
    size_t n = colors_used ? colors_used : (size_t{1} << bpp);
    n = std::min<size_t>(n, 256);
    if (after_header + n * entry > f.size()) bmp_fail("the colour table is incomplete");
    for (size_t i = 0; i < n; ++i) {
      const uint8_t* e = &f[after_header + i * entry];
      pal.insert(pal.end(), {e[2], e[1], e[0]});
    }
  } else if (bpp != 16 && bpp != 24 && bpp != 32) {
    bmp_fail("invalid bit depth");
  }
  if (data_off >= f.size()) bmp_fail("the pixel data is missing");

  // V5 embedded ICC profile ('MBED'): offset is relative to the info header.
  if (hsize >= 124 && le32(h + 56) == 0x4D424544) {
    const uint64_t poff = 14ull + le32(h + 112), psize = le32(h + 116);
    if (psize > 0 && poff + psize <= f.size()) out.metadata.push_back({"ICC", std::vector<uint8_t>(f.begin() + poff, f.begin() + poff + psize)});
  }

  const uint32_t W = static_cast<uint32_t>(width), H = static_cast<uint32_t>(height);
  const bool rle = comp == 1 || comp == 2;
  alloc_pixels(out, W, H, 4, 8);
  auto px = [&](uint32_t x, uint32_t row_from_bottom) {
    const uint32_t y = top_down ? row_from_bottom : H - 1 - row_from_bottom;
    return out.pixels.data() + (static_cast<size_t>(y) * W + x) * 4;
  };
  auto put_index = [&](uint8_t* p, uint32_t idx) {
    if (idx * 3 + 2 < pal.size()) {
      p[0] = pal[idx * 3];
      p[1] = pal[idx * 3 + 1];
      p[2] = pal[idx * 3 + 2];
    }
    p[3] = 255;
  };

  if (rle) {
    if (top_down) bmp_fail("compressed BMPs cannot be stored top-down");
    // Pixels skipped by RLE escapes stay transparent, as in web browsers.
    size_t pos = data_off;
    uint32_t x = 0, y = 0;  // y counts rows from the bottom
    bool done = false;
    while (!done && pos + 1 < f.size()) {
      const uint8_t n = f[pos], v = f[pos + 1];
      pos += 2;
      if (n > 0) {  // run
        for (uint32_t i = 0; i < n && x < W && y < H; ++i, ++x) {
          const uint32_t idx = comp == 1 ? v : ((i & 1) ? (v & 0x0F) : (v >> 4));
          put_index(px(x, y), idx);
        }
      } else if (v == 0) {  // end of line
        x = 0;
        ++y;
      } else if (v == 1) {  // end of bitmap
        done = true;
      } else if (v == 2) {  // delta
        if (pos + 1 >= f.size()) break;
        x += f[pos];
        y += f[pos + 1];
        pos += 2;
      } else {  // absolute run of v pixels, padded to 16 bits
        const size_t bytes = comp == 1 ? v : (v + 1u) / 2;
        if (pos + bytes > f.size()) bmp_fail("the compressed data ends early");
        for (uint32_t i = 0; i < v; ++i, ++x) {
          const uint8_t b = f[pos + (comp == 1 ? i : i / 2)];
          const uint32_t idx = comp == 1 ? b : ((i & 1) ? (b & 0x0F) : (b >> 4));
          if (x < W && y < H) put_index(px(x, y), idx);
        }
        pos += bytes + (bytes & 1);
      }
      if (y >= H) done = true;
    }
    if (!done) bmp_fail("the compressed data ends early");
    return;
  }

  const uint64_t stride = ((static_cast<uint64_t>(W) * bpp + 31) / 32) * 4;
  if (data_off + stride * H > f.size()) bmp_fail("the pixel data is truncated");
  for (uint32_t r = 0; r < H; ++r) {
    const uint8_t* row = &f[data_off + static_cast<size_t>(stride) * r];
    for (uint32_t x = 0; x < W; ++x) {
      uint8_t* p = px(x, r);
      if (bpp <= 8) {
        const uint32_t per = 8 / bpp, bit = (per - 1 - (x % per)) * bpp;
        put_index(p, (row[x / per] >> bit) & ((1u << bpp) - 1));
      } else if (bpp == 24) {
        p[0] = row[x * 3 + 2];
        p[1] = row[x * 3 + 1];
        p[2] = row[x * 3];
        p[3] = 255;
      } else {
        const uint32_t v = bpp == 16 ? le16(row + x * 2) : le32(row + x * 4);
        p[0] = R.get(v);
        p[1] = G.get(v);
        p[2] = B.get(v);
        p[3] = am ? A.get(v) : 255;
      }
    }
  }
}

// =============================== HEIF / AVIF ===============================
namespace {

std::once_flag g_heif_once;

// libheif loads its AV1 decoder (dav1d) as a plugin DLL. It ships next to the engine
// executable; it is loaded from there only (never from the current directory or PATH) and
// registered directly, which also keeps Unicode install paths working.
void register_heif_plugins() {
  heif_init(nullptr);
  wchar_t exe[32768];
  const DWORD n = ::GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
  if (n == 0 || n >= std::size(exe)) return;
  const std::filesystem::path plugin = std::filesystem::path(exe).parent_path() / L"heif-dav1d.dll";
  HMODULE m = ::LoadLibraryExW(plugin.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!m) return;  // AVIF then reports "no decoding plugin" per file
  const auto* info = reinterpret_cast<const heif_plugin_info*>(::GetProcAddress(m, "plugin_info"));
  if (info && info->type == heif_plugin_type_decoder)
    heif_register_decoder_plugin(static_cast<const heif_decoder_plugin*>(info->plugin));
}

[[noreturn]] void heif_fail(const heif_error& e, const char* what) {
  throw Error(e.code == heif_error_Unsupported_feature || e.code == heif_error_Unsupported_filetype ? ErrorCode::Unsupported
                                                                                                    : ErrorCode::Corrupt,
              std::string("The HEIF/AVIF file could not be ") + what + ": " + (e.message ? e.message : "unknown error") + ".");
}

}  // namespace

void decode_heif(std::span<const uint8_t> f, DecodedImage& out) {
  std::call_once(g_heif_once, register_heif_plugins);
  heif_context* ctx = heif_context_alloc();
  if (!ctx) throw Error(ErrorCode::Internal, "Out of memory creating the HEIF decoder.");
  heif_image_handle* handle = nullptr;
  heif_image* img = nullptr;
  struct Free {
    heif_context*& c;
    heif_image_handle*& h;
    heif_image*& i;
    ~Free() {
      if (i) heif_image_release(i);
      if (h) heif_image_handle_release(h);
      heif_context_free(c);
    }
  } guard{ctx, handle, img};
  heif_context_set_max_decoding_threads(ctx, 1);  // files are already decoded in parallel
  heif_error e = heif_context_read_from_memory_without_copy(ctx, f.data(), f.size(), nullptr);
  if (e.code != heif_error_Ok) heif_fail(e, "read");
  e = heif_context_get_primary_image_handle(ctx, &handle);
  if (e.code != heif_error_Ok) heif_fail(e, "read");
  out.frames = std::max(1, heif_context_get_number_of_top_level_images(ctx));
  const bool alpha = heif_image_handle_has_alpha_channel(handle) != 0;
  const int luma_bits = heif_image_handle_get_luma_bits_per_pixel(handle);
  const bool hdr = luma_bits > 8;
  check_dimensions(static_cast<uint64_t>(std::max(0, heif_image_handle_get_width(handle))),
                   static_cast<uint64_t>(std::max(0, heif_image_handle_get_height(handle))), "HEIF");

  // Metadata: colour profile first (it is a property of the image item), then metadata items.
  std::span<const uint8_t> exif_span;
  std::vector<uint8_t> exif_store;
  if (heif_image_handle_get_color_profile_type(handle) == heif_color_profile_type_prof ||
      heif_image_handle_get_color_profile_type(handle) == heif_color_profile_type_rICC) {
    std::vector<uint8_t> icc(heif_image_handle_get_raw_color_profile_size(handle));
    if (!icc.empty() && heif_image_handle_get_raw_color_profile(handle, icc.data()).code == heif_error_Ok)
      out.metadata.push_back({"ICC", std::move(icc)});
  }
  const int nmeta = heif_image_handle_get_number_of_metadata_blocks(handle, nullptr);
  if (nmeta > 0) {
    std::vector<heif_item_id> ids(static_cast<size_t>(nmeta));
    heif_image_handle_get_list_of_metadata_block_IDs(handle, nullptr, ids.data(), nmeta);
    for (heif_item_id id : ids) {
      const std::string type = heif_image_handle_get_metadata_type(handle, id);
      const char* ct = heif_image_handle_get_metadata_content_type(handle, id);
      std::vector<uint8_t> data(heif_image_handle_get_metadata_size(handle, id));
      if (data.empty() || heif_image_handle_get_metadata(handle, id, data.data()).code != heif_error_Ok) continue;
      std::string kind = type == "Exif" ? "EXIF" : (ct && std::string(ct) == "application/rdf+xml") ? "XMP" : "Metadata:" + type;
      if (kind == "EXIF" && exif_store.empty() && data.size() > 4) {
        // First 4 bytes: offset from the end of this field to the TIFF header.
        const uint32_t skip = (uint32_t{data[0]} << 24) | (uint32_t{data[1]} << 16) | (uint32_t{data[2]} << 8) | data[3];
        if (4ull + skip < data.size()) exif_store.assign(data.begin() + 4 + skip, data.end());
      }
      out.metadata.push_back({kind, std::move(data)});
    }
  }

  const heif_chroma chroma = hdr ? (alpha ? heif_chroma_interleaved_RRGGBBAA_LE : heif_chroma_interleaved_RRGGBB_LE)
                                 : (alpha ? heif_chroma_interleaved_RGBA : heif_chroma_interleaved_RGB);
  e = heif_decode_image(handle, &img, heif_colorspace_RGB, chroma, nullptr);
  if (e.code != heif_error_Ok) heif_fail(e, "decoded");
  const int w = heif_image_get_primary_width(img), h = heif_image_get_primary_height(img);
  check_dimensions(static_cast<uint64_t>(std::max(0, w)), static_cast<uint64_t>(std::max(0, h)), "HEIF");
  size_t stride = 0;
  const uint8_t* plane = heif_image_get_plane_readonly2(img, heif_channel_interleaved, &stride);
  if (!plane) throw Error(ErrorCode::Corrupt, "The HEIF/AVIF image has no pixel data.");
  const uint8_t ch = alpha ? 4 : 3;
  alloc_pixels(out, static_cast<uint32_t>(w), static_cast<uint32_t>(h), ch, hdr ? 16 : 8);
  const size_t row = out.row_bytes();
  if (stride < row) throw Error(ErrorCode::Corrupt, "The HEIF/AVIF decoder returned an invalid row size.");
  if (!hdr) {
    for (int y = 0; y < h; ++y) std::memcpy(out.pixels.data() + static_cast<size_t>(y) * row, plane + static_cast<size_t>(y) * stride, row);
  } else {
    const int bits = heif_image_get_bits_per_pixel_range(img, heif_channel_interleaved);
    const uint32_t max_in = (1u << std::clamp(bits, 9, 16)) - 1;
    for (int y = 0; y < h; ++y) {
      const uint8_t* s = plane + static_cast<size_t>(y) * stride;
      uint8_t* d = out.pixels.data() + static_cast<size_t>(y) * row;
      for (size_t i = 0; i < row / 2; ++i) put16(d + i * 2, scale_sample(std::min<uint32_t>(le16(s + i * 2), max_in), max_in, 65535));
    }
    out.notes.push_back(std::to_string(luma_bits) + "-bit HEIF/AVIF: samples scaled to 16 bits.");
  }
  if (out.frames > 1) out.notes.push_back("The HEIF/AVIF file holds " + std::to_string(out.frames) + " images: the primary image is used.");
  if (!exif_store.empty()) {
    out.exif = parse_exif(exif_store);
    if (out.exif) out.exif->orientation = 1;  // HEIF orientation is in the container (irot/imir), never EXIF
  }
}

}  // namespace hv::detail
