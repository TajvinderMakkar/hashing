// Video analysis with FFmpeg (LGPL, shared DLLs). See docs/VIDEO_HASHING.md for the
// frame-hash specification, the sampling modes and the fingerprint.
#include "hashvault/video.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>

#include "hashvault/algorithms.h"
#include "hashvault/compute.h"
#include "hashvault/error.h"
#include "hashvault/hv_kernels_math.h"
#include "hashvault/image_analysis.h"
#include "hashvault/log.h"
#include "hashvault/text.h"
#include "hashvault/win.h"

namespace hv {

namespace {

// ---------------------------------------------------------------------------------------
// FFmpeg plumbing

std::string av_err(int e) {
  char buf[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(e, buf, sizeof buf);
  return buf;
}

void ffmpeg_log(void*, int level, const char* fmt, va_list vl) {
  if (level > AV_LOG_WARNING) return;
  char line[1024];
  int prefix = 1;
  av_log_format_line2(nullptr, level, fmt, vl, line, sizeof line, &prefix);
  std::string s(line);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
  if (!s.empty()) log::debug("ffmpeg", {{"level", level}, {"message", s}});
}

void init_ffmpeg() {
  static std::once_flag once;
  std::call_once(once, [] {
    av_log_set_level(AV_LOG_WARNING);
    av_log_set_callback(ffmpeg_log);
  });
}

struct FmtDeleter {
  void operator()(AVFormatContext* f) const { avformat_close_input(&f); }
};
struct CodecDeleter {
  void operator()(AVCodecContext* c) const { avcodec_free_context(&c); }
};
struct FrameDeleter {
  void operator()(AVFrame* f) const { av_frame_free(&f); }
};
struct PacketDeleter {
  void operator()(AVPacket* p) const { av_packet_free(&p); }
};
struct SwsDeleter {
  void operator()(SwsContext* s) const { sws_freeContext(s); }
};
struct BufferRefDeleter {
  void operator()(AVBufferRef* b) const { av_buffer_unref(&b); }
};
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;

// File access through the engine's own handle: long paths, shared read, byte progress,
// cancellation. Nested opens (playlists, references to other files) are refused.
struct FileIo {
  UniqueHandle h;
  uint64_t size = 0;
  JobControl* ctl = nullptr;
  const std::function<void(uint64_t)>* on_bytes = nullptr;
  std::string path_utf8;
  bool read_error = false;
  DWORD last_error = 0;
};

int io_read(void* opaque, uint8_t* buf, int n) {
  auto* io = static_cast<FileIo*>(opaque);
  if (io->ctl && io->ctl->cancelled()) return AVERROR_EXIT;
  DWORD got = 0;
  if (!::ReadFile(io->h.get(), buf, static_cast<DWORD>(n), &got, nullptr)) {
    io->read_error = true;
    io->last_error = ::GetLastError();
    return AVERROR(EIO);
  }
  if (got == 0) return AVERROR_EOF;
  if (io->on_bytes && *io->on_bytes) (*io->on_bytes)(got);
  return static_cast<int>(got);
}

int64_t io_seek(void* opaque, int64_t off, int whence) {
  auto* io = static_cast<FileIo*>(opaque);
  if (whence & AVSEEK_SIZE) return static_cast<int64_t>(io->size);
  whence &= ~AVSEEK_FORCE;
  LARGE_INTEGER d, out;
  d.QuadPart = off;
  const DWORD method = whence == SEEK_SET ? FILE_BEGIN : whence == SEEK_CUR ? FILE_CURRENT : FILE_END;
  if (!::SetFilePointerEx(io->h.get(), d, &out, method)) return AVERROR(EIO);
  return out.QuadPart;
}

int deny_io_open(AVFormatContext*, AVIOContext**, const char*, int, AVDictionary**) { return AVERROR(EPERM); }

int interrupt_cb(void* opaque) {
  auto* ctl = static_cast<JobControl*>(opaque);
  return ctl && ctl->cancelled() ? 1 : 0;
}

struct OpenInput {
  std::unique_ptr<FileIo> io;
  AVIOContext* avio = nullptr;
  std::unique_ptr<AVFormatContext, FmtDeleter> fmt;
  ~OpenInput() {
    fmt.reset();
    if (avio) {
      av_freep(&avio->buffer);
      avio_context_free(&avio);
    }
  }
};

std::unique_ptr<OpenInput> open_input(const std::filesystem::path& p, JobControl* ctl,
                                      const std::function<void(uint64_t)>* on_bytes) {
  init_ffmpeg();
  auto in = std::make_unique<OpenInput>();
  in->io = std::make_unique<FileIo>();
  FileIo& io = *in->io;
  io.path_utf8 = path_to_utf8(p);
  io.ctl = ctl;
  io.on_bytes = on_bytes;
  io.h.reset(::CreateFileW(to_extended_path(p).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
  if (!io.h.valid()) throw win32_error(::GetLastError(), "open", io.path_utf8);
  LARGE_INTEGER sz;
  if (!::GetFileSizeEx(io.h.get(), &sz)) throw win32_error(::GetLastError(), "read the size of", io.path_utf8);
  io.size = static_cast<uint64_t>(sz.QuadPart);

  constexpr int kBuf = 1 << 16;
  auto* buf = static_cast<uint8_t*>(av_malloc(kBuf));
  if (!buf) throw Error(ErrorCode::Internal, "Out of memory.");
  in->avio = avio_alloc_context(buf, kBuf, 0, &io, io_read, nullptr, io_seek);
  if (!in->avio) {
    av_free(buf);
    throw Error(ErrorCode::Internal, "Out of memory.");
  }
  AVFormatContext* fmt = avformat_alloc_context();
  if (!fmt) throw Error(ErrorCode::Internal, "Out of memory.");
  fmt->pb = in->avio;
  fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
  fmt->io_open = deny_io_open;
  fmt->interrupt_callback.callback = interrupt_cb;
  fmt->interrupt_callback.opaque = ctl;
  // The file name only helps format detection by extension; nothing is opened by name.
  const int r = avformat_open_input(&fmt, io.path_utf8.c_str(), nullptr, nullptr);
  if (r < 0) {
    // avformat_open_input frees the context on failure.
    if (ctl) ctl->checkpoint();
    if (io.read_error) throw win32_error(io.last_error, "read", io.path_utf8);
    throw Error(ErrorCode::Corrupt, "The file is not a recognised audio/video container (" + av_err(r) + ").");
  }
  in->fmt.reset(fmt);
  const int s = avformat_find_stream_info(fmt, nullptr);
  if (ctl) ctl->checkpoint();
  if (s < 0) throw Error(ErrorCode::Corrupt, "The container could not be read (" + av_err(s) + ").");
  return in;
}

int64_t to_ms(int64_t v, AVRational tb) {
  if (v == AV_NOPTS_VALUE) return 0;
  return av_rescale_q_rnd(v, tb, AVRational{1, 1000}, static_cast<AVRounding>(AV_ROUND_NEAR_INF | AV_ROUND_PASS_MINMAX));
}

const char* media_type(AVMediaType t) {
  switch (t) {
    case AVMEDIA_TYPE_VIDEO: return "video";
    case AVMEDIA_TYPE_AUDIO: return "audio";
    case AVMEDIA_TYPE_SUBTITLE: return "subtitle";
    case AVMEDIA_TYPE_ATTACHMENT: return "attachment";
    default: return "data";
  }
}

VideoProbe fill_probe(AVFormatContext* fmt) {
  VideoProbe p;
  p.container = fmt->iformat->name ? fmt->iformat->name : "";
  p.container_long = fmt->iformat->long_name ? fmt->iformat->long_name : "";
  p.duration_ms = fmt->duration != AV_NOPTS_VALUE ? av_rescale(fmt->duration, 1000, AV_TIME_BASE) : 0;
  p.bitrate = fmt->bit_rate;
  const AVDictionaryEntry* e = nullptr;
  while ((e = av_dict_iterate(fmt->metadata, e))) p.tags[e->key] = e->value;
  int best = -1;
  for (unsigned i = 0; i < fmt->nb_streams; ++i) {
    const AVStream* st = fmt->streams[i];
    const AVCodecParameters* cp = st->codecpar;
    VideoStreamInfo s;
    s.index = static_cast<int>(i);
    s.type = media_type(cp->codec_type);
    s.codec = avcodec_get_name(cp->codec_id);
    if (const AVCodecDescriptor* d = avcodec_descriptor_get(cp->codec_id); d && d->long_name) s.codec_long = d->long_name;
    if (const char* pr = avcodec_profile_name(cp->codec_id, cp->profile)) s.profile = pr;
    s.bitrate = cp->bit_rate;
    s.frames = st->nb_frames;
    s.duration_ms = st->duration != AV_NOPTS_VALUE ? to_ms(st->duration, st->time_base) : 0;
    s.attached_pic = (st->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
    // "und" is ISO 639-2 for "undetermined": no language was recorded.
    if (const AVDictionaryEntry* lang = av_dict_get(st->metadata, "language", nullptr, 0); lang && std::strcmp(lang->value, "und") != 0)
      s.language = lang->value;
    if (cp->codec_type == AVMEDIA_TYPE_VIDEO) {
      s.width = cp->width;
      s.height = cp->height;
      if (cp->format >= 0) {
        const auto pf = static_cast<AVPixelFormat>(cp->format);
        if (const char* n = av_get_pix_fmt_name(pf)) s.pix_fmt = n;
        if (const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(pf)) s.bit_depth = d->comp[0].depth;
      }
      if (cp->bits_per_raw_sample > 0 && s.bit_depth == 0) s.bit_depth = cp->bits_per_raw_sample;
      const AVRational fr = st->avg_frame_rate.num ? st->avg_frame_rate : st->r_frame_rate;
      s.fps = fr.den ? av_q2d(fr) : 0;
      if (!s.attached_pic && (best < 0 || (st->disposition & AV_DISPOSITION_DEFAULT))) {
        if (best < 0 || !(fmt->streams[best]->disposition & AV_DISPOSITION_DEFAULT)) best = s.index;
      }
    } else if (cp->codec_type == AVMEDIA_TYPE_AUDIO) {
      s.sample_rate = cp->sample_rate;
      s.channels = cp->ch_layout.nb_channels;
    }
    p.streams.push_back(std::move(s));
  }
  p.video_stream = best;
  return p;
}

// Clockwise rotation (0, 90, 180, 270) the player applies from the display matrix.
int display_rotation(const AVStream* st) {
  const AVPacketSideData* sd = av_packet_side_data_get(st->codecpar->coded_side_data, st->codecpar->nb_coded_side_data,
                                                       AV_PKT_DATA_DISPLAYMATRIX);
  if (!sd || sd->size < 9 * sizeof(int32_t)) return 0;
  const double ccw = av_display_rotation_get(reinterpret_cast<const int32_t*>(sd->data));
  if (std::isnan(ccw)) return 0;
  int cw = static_cast<int>(std::lround(-ccw)) % 360;
  if (cw < 0) cw += 360;
  return (cw + 45) / 90 % 4 * 90;
}

// ---------------------------------------------------------------------------------------
// Canonical frame access (docs/VIDEO_HASHING.md §2)

class FrameReader {
 public:
  explicit FrameReader(const AVFrame* f) : f_(f) {
    d_ = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(f->format));
    if (!d_) throw Error(ErrorCode::Unsupported, "Unknown pixel format.");
    if (d_->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_FLOAT | AV_PIX_FMT_FLAG_BAYER))
      throw Error(ErrorCode::Unsupported, std::string("Frame hashing does not support the pixel format ") + d_->name + ".");
    pal_ = (d_->flags & AV_PIX_FMT_FLAG_PAL) != 0;
    rgb_ = pal_ || (d_->flags & AV_PIX_FMT_FLAG_RGB) != 0;
    alpha_ = !pal_ && (d_->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
    if (pal_) {
      comps_ = 3;
      depth_ = 8;
    } else {
      comps_ = d_->nb_components;
      for (int c = 0; c < comps_; ++c) depth_ = std::max(depth_, static_cast<int>(d_->comp[c].depth));
    }
    gray_ = !rgb_ && comps_ <= 2;
    if (depth_ > 16) throw Error(ErrorCode::Unsupported, std::string("Frame hashing does not support ") + d_->name + ".");
    bps_ = depth_ <= 8 ? 1 : 2;
    if (rgb_) layout_ = 4;
    else if (gray_) layout_ = 0;
    else if (d_->log2_chroma_w == 1 && d_->log2_chroma_h == 1) layout_ = 1;
    else if (d_->log2_chroma_w == 1 && d_->log2_chroma_h == 0) layout_ = 2;
    else if (d_->log2_chroma_w == 0 && d_->log2_chroma_h == 0) layout_ = 3;
    else layout_ = 8 + d_->log2_chroma_w * 4 + d_->log2_chroma_h;
    if (alpha_) layout_ |= 0x10;
  }

  int width() const { return f_->width; }
  int height() const { return f_->height; }
  int components() const { return comps_; }
  int depth() const { return depth_; }
  bool rgb() const { return rgb_; }
  bool gray() const { return gray_; }
  uint8_t layout() const { return static_cast<uint8_t>(layout_); }
  bool full_range() const { return f_->color_range == AVCOL_RANGE_JPEG; }
  const char* name() const { return d_->name; }

  int comp_w(int c) const {
    const bool chroma = !rgb_ && !gray_ && (c == 1 || c == 2);
    return chroma ? AV_CEIL_RSHIFT(f_->width, d_->log2_chroma_w) : f_->width;
  }
  int comp_h(int c) const {
    const bool chroma = !rgb_ && !gray_ && (c == 1 || c == 2);
    return chroma ? AV_CEIL_RSHIFT(f_->height, d_->log2_chroma_h) : f_->height;
  }

  // Row y of component c as canonical bytes when the stored row already has that form.
  const uint8_t* direct_row(int c, int y) const {
    if (pal_ || (d_->flags & AV_PIX_FMT_FLAG_BITSTREAM)) return nullptr;
    const AVComponentDescriptor& cd = d_->comp[c];
    if (cd.shift != 0) return nullptr;
    if (bps_ == 1 && cd.step != 1) return nullptr;
    if (bps_ == 2 && (cd.step != 2 || (d_->flags & AV_PIX_FMT_FLAG_BE) || cd.depth != depth_)) return nullptr;
    return f_->data[cd.plane] + static_cast<ptrdiff_t>(y) * f_->linesize[cd.plane] + cd.offset;
  }

  // Row y of component c as sample values (0 .. 2^depth - 1).
  void read_row(int c, int y, uint16_t* out) const {
    const int w = comp_w(c);
    if (pal_) {
      const uint8_t* idx = f_->data[0] + static_cast<ptrdiff_t>(y) * f_->linesize[0];
      const auto* pal = reinterpret_cast<const uint32_t*>(f_->data[1]);
      const int sh = c == 0 ? 16 : c == 1 ? 8 : 0;  // palette entries are native-endian 0xAARRGGBB
      for (int x = 0; x < w; ++x) out[x] = static_cast<uint16_t>((pal[idx[x]] >> sh) & 0xFF);
      return;
    }
    const AVComponentDescriptor& cd = d_->comp[c];
    if (d_->flags & AV_PIX_FMT_FLAG_BITSTREAM) {
      const uint8_t* data[4] = {f_->data[0], f_->data[1], f_->data[2], f_->data[3]};
      av_read_image_line2(out, data, f_->linesize, d_, 0, y, c, w, 0, 2);
      return;
    }
    const uint8_t* row = f_->data[cd.plane] + static_cast<ptrdiff_t>(y) * f_->linesize[cd.plane] + cd.offset;
    const uint32_t mask = (1u << cd.depth) - 1;
    const bool be = (d_->flags & AV_PIX_FMT_FLAG_BE) != 0;
    const int bits = cd.shift + cd.depth;
    for (int x = 0; x < w; ++x) {
      const uint8_t* p = row + static_cast<ptrdiff_t>(x) * cd.step;
      uint32_t v;
      if (bits <= 8) v = p[0];
      else if (bits <= 16) v = be ? (uint32_t{p[0]} << 8 | p[1]) : (p[0] | uint32_t{p[1]} << 8);
      else v = be ? (uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3])
                  : (p[0] | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24);
      out[x] = static_cast<uint16_t>((v >> cd.shift) & mask);
    }
  }

  // Frame hash = SHA-256("HVVF1" || u32le w || u32le h || u8 layout || u8 depth || u8 full_range ||
  //                      component planes in canonical order, row-major, 1 or 2 bytes LE per sample)
  Hash256 hash() const {
    auto h = make_hasher(Algo::SHA256);
    uint8_t head[16] = {'H', 'V', 'V', 'F', '1'};
    const uint32_t w = static_cast<uint32_t>(f_->width), hh = static_cast<uint32_t>(f_->height);
    for (int i = 0; i < 4; ++i) {
      head[5 + i] = static_cast<uint8_t>(w >> (8 * i));
      head[9 + i] = static_cast<uint8_t>(hh >> (8 * i));
    }
    head[13] = layout();
    head[14] = static_cast<uint8_t>(depth_);
    head[15] = full_range() ? 1 : 0;
    h->update(head, sizeof head);
    std::vector<uint16_t> vals(static_cast<size_t>(f_->width));
    std::vector<uint8_t> bytes(static_cast<size_t>(f_->width) * bps_);
    for (int c = 0; c < comps_; ++c) {
      const int cw = comp_w(c), ch = comp_h(c);
      for (int y = 0; y < ch; ++y) {
        if (const uint8_t* r = direct_row(c, y)) {
          h->update(r, static_cast<size_t>(cw) * bps_);
          continue;
        }
        read_row(c, y, vals.data());
        if (bps_ == 1) {
          for (int x = 0; x < cw; ++x) bytes[x] = static_cast<uint8_t>(vals[x]);
        } else {
          for (int x = 0; x < cw; ++x) {
            bytes[2 * x] = static_cast<uint8_t>(vals[x]);
            bytes[2 * x + 1] = static_cast<uint8_t>(vals[x] >> 8);
          }
        }
        h->update(bytes.data(), static_cast<size_t>(cw) * bps_);
      }
    }
    auto d = h->finish();
    Hash256 out;
    std::copy(d.begin(), d.end(), out.begin());
    return out;
  }

  // 8-bit luma for perceptual hashes: the Y plane for YUV/gray, BT.601 luma for RGB.
  LumaPlane luma() const {
    LumaPlane l;
    l.width = static_cast<uint32_t>(f_->width);
    l.height = static_cast<uint32_t>(f_->height);
    l.y.resize(static_cast<size_t>(l.width) * l.height);
    const uint32_t maxv = (1u << depth_) - 1;
    auto to8 = [&](uint32_t v) -> uint32_t { return depth_ == 8 ? v : (v * 255u + maxv / 2) / maxv; };
    std::vector<uint16_t> r(l.width), g(l.width), b(l.width);
    for (uint32_t y = 0; y < l.height; ++y) {
      uint8_t* dst = l.y.data() + static_cast<size_t>(y) * l.width;
      if (!rgb_) {
        if (depth_ == 8) {
          if (const uint8_t* src = direct_row(0, static_cast<int>(y))) {
            std::memcpy(dst, src, l.width);
            continue;
          }
        }
        read_row(0, static_cast<int>(y), r.data());
        for (uint32_t x = 0; x < l.width; ++x) dst[x] = static_cast<uint8_t>(to8(r[x]));
      } else {
        read_row(0, static_cast<int>(y), r.data());
        read_row(1, static_cast<int>(y), g.data());
        read_row(2, static_cast<int>(y), b.data());
        for (uint32_t x = 0; x < l.width; ++x) dst[x] = static_cast<uint8_t>(kernels::luma(to8(r[x]), to8(g[x]), to8(b[x])));
      }
    }
    return l;
  }

  std::string describe() const {
    std::string s = rgb_ ? "RGB" : gray_ ? "gray" : layout_ == 1 || layout_ == 0x11 ? "4:2:0" : layout_ == 2 || layout_ == 0x12 ? "4:2:2"
                                                 : layout_ == 3 || layout_ == 0x13 ? "4:4:4" : "YUV";
    if (alpha_) s += " + alpha";
    s += " " + std::to_string(depth_) + "-bit";
    if (!rgb_) s += full_range() ? " full range" : " limited range";
    return s;
  }

 private:
  const AVFrame* f_;
  const AVPixFmtDescriptor* d_ = nullptr;
  bool pal_ = false, rgb_ = false, alpha_ = false, gray_ = false;
  int comps_ = 0, depth_ = 0, bps_ = 1, layout_ = 0;
};

LumaPlane rotate_luma(const LumaPlane& in, int cw) {
  if (cw == 0) return in;
  LumaPlane out;
  const uint32_t W = in.width, H = in.height;
  out.width = cw == 180 ? W : H;
  out.height = cw == 180 ? H : W;
  out.y.resize(in.y.size());
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      uint32_t nx, ny;
      if (cw == 90) { nx = H - 1 - y; ny = x; }
      else if (cw == 180) { nx = W - 1 - x; ny = H - 1 - y; }
      else { nx = y; ny = W - 1 - x; }
      out.y[static_cast<size_t>(ny) * out.width + nx] = in.y[static_cast<size_t>(y) * W + x];
    }
  return out;
}

struct Tiles {
  uint64_t phash = 0, dhash = 0;
  bool flat = false;
};

Tiles perceptual_of(const LumaPlane& l) {
  Tiles t;
  const auto t32 = area_tile(l, 32, 32);
  const auto t98 = area_tile(l, 9, 8);
  t.phash = kernels::phash_32x32(t32.data());
  t.dhash = kernels::dhash_9x8(t98.data());
  uint64_t sum = 0;
  for (uint8_t v : t32) sum += v;
  const int mean = static_cast<int>((sum + 512) / 1024);
  uint64_t dev = 0;
  for (uint8_t v : t32) dev += static_cast<uint64_t>(std::abs(static_cast<int>(v) - mean));
  t.flat = dev < 3u * 1024u;  // mean absolute deviation below 3 grey levels
  return t;
}

// Picture for the thumbnail: RGB24 at display aspect ratio, at most 512 px.
std::optional<DecodedImage> thumbnail_image(const AVFrame* f, int rotation) {
  int dw = f->width, dh = f->height;
  if (f->sample_aspect_ratio.num > 0 && f->sample_aspect_ratio.den > 0)
    dw = static_cast<int>(std::lround(static_cast<double>(dw) * f->sample_aspect_ratio.num / f->sample_aspect_ratio.den));
  const double s = std::min(1.0, 512.0 / std::max(dw, dh));
  dw = std::max(1, static_cast<int>(std::lround(dw * s)));
  dh = std::max(1, static_cast<int>(std::lround(dh * s)));
  std::unique_ptr<SwsContext, SwsDeleter> sws(sws_getContext(f->width, f->height, static_cast<AVPixelFormat>(f->format), dw, dh,
                                                             AV_PIX_FMT_RGB24, SWS_AREA, nullptr, nullptr, nullptr));
  if (!sws) return std::nullopt;
  const int cs = f->colorspace == AVCOL_SPC_BT709 ? SWS_CS_ITU709 : f->colorspace == AVCOL_SPC_BT2020_NCL ? SWS_CS_BT2020 : SWS_CS_DEFAULT;
  sws_setColorspaceDetails(sws.get(), sws_getCoefficients(cs), f->color_range == AVCOL_RANGE_JPEG ? 1 : 0,
                           sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
  DecodedImage img;
  img.width = static_cast<uint32_t>(dw);
  img.height = static_cast<uint32_t>(dh);
  img.channels = 3;
  img.pixels.resize(static_cast<size_t>(dw) * dh * 3);
  uint8_t* dst[4] = {img.pixels.data(), nullptr, nullptr, nullptr};
  int dst_ls[4] = {dw * 3, 0, 0, 0};
  if (sws_scale(sws.get(), f->data, f->linesize, 0, f->height, dst, dst_ls) <= 0) return std::nullopt;
  if (rotation == 90) apply_orientation(img, 6);
  else if (rotation == 180) apply_orientation(img, 3);
  else if (rotation == 270) apply_orientation(img, 8);
  return img;
}

// ---------------------------------------------------------------------------------------
// Hardware decoding: NVDEC (FFmpeg's CUDA hwaccel; only when the compute router has an
// active NVIDIA GPU) or D3D11VA. Frames are copied to system memory before hashing, so the
// hashes do not depend on the decoder (decoding is bit-exact by the codec specifications).

enum AVPixelFormat pick_hw(AVCodecContext* c, const enum AVPixelFormat* fmts) {
  const auto want = static_cast<enum AVPixelFormat>(reinterpret_cast<intptr_t>(c->opaque));
  for (const enum AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p)
    if (*p == want) return *p;
  return fmts[0];  // falls back to software inside the decoder
}

bool is_hw_format(int f) { return f == AV_PIX_FMT_D3D11 || f == AV_PIX_FMT_CUDA; }

bool try_hw(AVCodecContext* c, const AVCodec* dec, AVHWDeviceType type, AVPixelFormat fmt) {
  for (int i = 0;; ++i) {
    const AVCodecHWConfig* cfg = avcodec_get_hw_config(dec, i);
    if (!cfg) return false;
    if (cfg->device_type == type && cfg->pix_fmt == fmt && (cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) break;
  }
  AVBufferRef* dev = nullptr;
  if (av_hwdevice_ctx_create(&dev, type, nullptr, nullptr, 0) < 0) return false;
  c->hw_device_ctx = dev;  // the codec context owns the reference
  c->opaque = reinterpret_cast<void*>(static_cast<intptr_t>(fmt));
  c->get_format = pick_hw;
  return true;
}

// Returns the hardware decoder used ("NVDEC", "D3D11VA") or "" for software.
std::string try_hw_decoders(AVCodecContext* c, const AVCodec* dec) {
  if (compute::Router::global().gpu_active() && try_hw(c, dec, AV_HWDEVICE_TYPE_CUDA, AV_PIX_FMT_CUDA)) return "NVDEC";
  if (try_hw(c, dec, AV_HWDEVICE_TYPE_D3D11VA, AV_PIX_FMT_D3D11)) return "D3D11VA";
  return "";
}

std::string friendly_codec(const std::string& c) {
  static const std::map<std::string, std::string> names = {
      {"h264", "H.264"},     {"hevc", "HEVC"},       {"av1", "AV1"},        {"vp9", "VP9"},        {"vp8", "VP8"},
      {"mpeg4", "MPEG-4"},   {"mpeg2video", "MPEG-2"}, {"mpeg1video", "MPEG-1"}, {"prores", "ProRes"}, {"ffv1", "FFV1"},
      {"mjpeg", "MJPEG"},    {"theora", "Theora"},   {"wmv3", "WMV 9"},     {"vc1", "VC-1"},       {"dnxhd", "DNxHD"},
      {"aac", "AAC"},        {"mp3", "MP3"},         {"opus", "Opus"},      {"vorbis", "Vorbis"},  {"flac", "FLAC"},
      {"ac3", "AC-3"},       {"eac3", "E-AC-3"},     {"alac", "ALAC"},      {"wmav2", "WMA"},      {"amr_nb", "AMR"},
      {"dts", "DTS"},        {"truehd", "TrueHD"},   {"mov_text", "Timed text"}, {"subrip", "SubRip"}};
  if (auto it = names.find(c); it != names.end()) return it->second;
  if (c.rfind("pcm_", 0) == 0) return "PCM";
  std::string u = c;
  for (auto& ch : u) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return u;
}

}  // namespace

// ---------------------------------------------------------------------------------------

const char* sample_mode_name(SampleMode m) {
  switch (m) {
    case SampleMode::All: return "all";
    case SampleMode::Keyframes: return "keyframes";
    case SampleMode::Interval: return "interval";
    case SampleMode::Scene: return "scene";
  }
  return "keyframes";
}

std::optional<SampleMode> parse_sample_mode(std::string_view s) {
  if (s == "all") return SampleMode::All;
  if (s == "keyframes") return SampleMode::Keyframes;
  if (s == "interval") return SampleMode::Interval;
  if (s == "scene") return SampleMode::Scene;
  return std::nullopt;
}

bool is_video_extension(const std::filesystem::path& p) {
  static const char* exts[] = {".mp4", ".m4v", ".mov", ".mkv", ".webm", ".avi", ".wmv", ".asf", ".flv", ".f4v", ".ts",
                               ".mts", ".m2ts", ".m2t", ".mpg", ".mpeg", ".vob", ".3gp", ".3g2", ".ogv", ".mxf", ".dv",
                               ".divx", ".y4m", ".ivf", ".264", ".h264", ".265", ".h265", ".hevc", ".mjpeg", ".nut"};
  const std::string e = ascii_lower(path_to_utf8(p.extension()));
  for (const char* x : exts)
    if (e == x) return true;
  return false;
}

VideoProbe probe_video_file(const std::filesystem::path& p) {
  auto in = open_input(p, nullptr, nullptr);
  return fill_probe(in->fmt.get());
}

bool looks_like_video(const std::filesystem::path& p) {
  try {
    const VideoProbe pr = probe_video_file(p);
    if (pr.video_stream < 0) return false;
    // Still images open as one-frame "videos" through the image demuxers.
    if (pr.container.find("_pipe") != std::string::npos || pr.container == "image2" || pr.container == "gif" ||
        pr.container == "webp_pipe" || pr.container == "apng")
      return false;
    return true;
  } catch (const Error&) {
    return false;
  }
}

std::string describe_video(const VideoProbe& p, const std::filesystem::path& file) {
  std::string ext = path_to_utf8(file.extension());
  if (!ext.empty() && ext[0] == '.') ext.erase(0, 1);
  for (auto& c : ext) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  std::vector<std::string> codecs;
  bool video = false;
  for (const auto& s : p.streams) {
    if (s.type == "video" && !s.attached_pic) video = true;
    if ((s.type == "video" && !s.attached_pic) || s.type == "audio") {
      const std::string n = friendly_codec(s.codec);
      if (std::find(codecs.begin(), codecs.end(), n) == codecs.end()) codecs.push_back(n);
    }
  }
  std::string label = (ext.empty() ? std::string("Media") : ext) + (video ? " Video" : " Audio");
  if (!codecs.empty()) {
    label += " (";
    for (size_t i = 0; i < codecs.size(); ++i) label += (i ? " + " : "") + codecs[i];
    label += ")";
  }
  return label;
}

std::vector<std::pair<std::string, std::string>> ffmpeg_versions() {
  auto v = [](unsigned x) {
    return std::to_string(AV_VERSION_MAJOR(x)) + "." + std::to_string(AV_VERSION_MINOR(x)) + "." + std::to_string(AV_VERSION_MICRO(x));
  };
  return {{"FFmpeg", av_version_info()},
          {"FFmpeg license", avcodec_license()},
          {"libavformat", v(avformat_version())},
          {"libavcodec", v(avcodec_version())},
          {"libavutil", v(avutil_version())},
          {"libswscale", v(swscale_version())}};
}

bool hw_decode_available() {
  static const bool ok = [] {
    init_ffmpeg();
    AVBufferRef* dev = nullptr;
    if (av_hwdevice_ctx_create(&dev, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) < 0) return false;
    av_buffer_unref(&dev);
    return true;
  }();
  return ok;
}

bool nvdec_built_in() {
  init_ffmpeg();
  for (AVCodecID id : {AV_CODEC_ID_H264, AV_CODEC_ID_HEVC}) {
    const AVCodec* dec = avcodec_find_decoder(id);
    if (!dec) return false;
    bool found = false;
    for (int i = 0; const AVCodecHWConfig* cfg = avcodec_get_hw_config(dec, i); ++i)
      if (cfg->device_type == AV_HWDEVICE_TYPE_CUDA && cfg->pix_fmt == AV_PIX_FMT_CUDA) found = true;
    if (!found) return false;
  }
  return true;
}

std::vector<std::string> hw_decoders_in_use() {
  std::vector<std::string> v;
  if (compute::Router::global().gpu_active() && nvdec_built_in()) v.push_back("NVDEC");
  if (hw_decode_available()) v.push_back("D3D11VA");
  return v;
}

VideoAnalysis analyze_video_file(const std::filesystem::path& path, const VideoOptions& opt, JobControl* ctl,
                                 const std::filesystem::path& thumbs_dir, const std::function<void(uint64_t)>& on_bytes) {
  auto in = open_input(path, ctl, &on_bytes);
  AVFormatContext* fmt = in->fmt.get();
  VideoAnalysis va;
  va.probe = fill_probe(fmt);
  va.mode = opt.mode;
  va.interval_ms = opt.mode == SampleMode::Interval ? opt.interval_ms : 0;
  va.scene_threshold = opt.mode == SampleMode::Scene ? opt.scene_threshold : 0;
  const int vs = va.probe.video_stream;

  // Per-stream packet hashes.
  std::vector<std::unique_ptr<Hasher>> stream_hashers;
  if (opt.streams) {
    for (const auto& s : va.probe.streams) {
      StreamHash sh;
      sh.index = s.index;
      sh.type = s.type;
      sh.codec = s.codec;
      va.streams.push_back(sh);
      stream_hashers.push_back(make_hasher(Algo::SHA256));
    }
  }

  const bool want_frames = opt.frames || opt.fingerprint || (opt.thumbnail && !thumbs_dir.empty());
  std::unique_ptr<AVCodecContext, CodecDeleter> dec;
  AVStream* vst = nullptr;
  int rotation = 0;
  std::string hw;  // hardware decoder name, empty for software
  if (want_frames && vs >= 0) {
    vst = fmt->streams[vs];
    rotation = display_rotation(vst);
    const AVCodec* codec = nullptr;
    if (vst->codecpar->codec_id == AV_CODEC_ID_AV1) codec = avcodec_find_decoder_by_name("libdav1d");
    if (!codec) codec = avcodec_find_decoder(vst->codecpar->codec_id);
    if (!codec) {
      va.notes.push_back("No decoder is available for the " + friendly_codec(avcodec_get_name(vst->codecpar->codec_id)) +
                         " video stream, so frames were not analysed.");
    } else {
      dec.reset(avcodec_alloc_context3(codec));
      if (!dec) throw Error(ErrorCode::Internal, "Out of memory.");
      if (avcodec_parameters_to_context(dec.get(), vst->codecpar) < 0)
        throw Error(ErrorCode::Corrupt, "The video stream parameters are invalid.");
      dec->pkt_timebase = vst->time_base;
      const unsigned hwc = std::max(1u, std::thread::hardware_concurrency());
      // Jobs decode several files at once, so each decoder takes a share of the cores.
      dec->thread_count = opt.threads > 0 ? opt.threads : static_cast<int>(std::min(16u, std::max(2u, hwc / 4)));
      if (opt.hw_decode) hw = try_hw_decoders(dec.get(), codec);
      const bool key_only = opt.mode == SampleMode::Keyframes && !opt.fingerprint;
      if (key_only) dec->skip_frame = AVDISCARD_NONKEY;
      const int r = avcodec_open2(dec.get(), codec, nullptr);
      if (r < 0) {
        va.notes.push_back("The " + friendly_codec(codec->name) + " decoder could not be opened (" + av_err(r) +
                           "), so frames were not analysed.");
        dec.reset();
      } else {
        va.decoder = std::string(codec->name) + (hw.empty() ? " (software)" : " (" + hw + ")");
      }
    }
  }
  if (opt.mode == SampleMode::Keyframes && !opt.fingerprint && dec)
    va.notes.push_back("Only key frames were decoded (key-frame sampling without a fingerprint).");
  if (rotation)
    va.notes.push_back("The video carries a " + std::to_string(rotation) +
                       "° rotation; it is applied to perceptual hashes and the thumbnail. Frame hashes cover the stored "
                       "pictures without rotation.");

  // Frame processing state.
  const int64_t start_pts = vst && vst->start_time != AV_NOPTS_VALUE ? vst->start_time : 0;
  int64_t base_ms = INT64_MIN;           // pts of the first frame (fingerprint and interval origin)
  int64_t next_fp_ms = 0, next_sample_ms = 0, last_pts_ms = INT64_MIN, last_cut_ms = INT64_MIN;
  int64_t frame_index = 0;
  std::vector<uint8_t> prev_tile;
  const int64_t thumb_at_ms = va.probe.duration_ms > 0 ? va.probe.duration_ms / 10 : 0;
  bool thumb_done = !(opt.thumbnail && !thumbs_dir.empty());
  const bool key_only = opt.mode == SampleMode::Keyframes && !opt.fingerprint;
  FramePtr sw(av_frame_alloc());
  std::string frame_format;

  auto process = [&](AVFrame* raw) {
    AVFrame* f = raw;
    if (is_hw_format(raw->format)) {
      av_frame_unref(sw.get());
      if (av_hwframe_transfer_data(sw.get(), raw, 0) < 0) {
        ++va.decode_errors;
        return;
      }
      av_frame_copy_props(sw.get(), raw);
      f = sw.get();
    }
    if (f->decode_error_flags || (f->flags & AV_FRAME_FLAG_CORRUPT)) ++va.decode_errors;
    ++va.frames_decoded;
    const int64_t idx = frame_index++;
    int64_t pts = f->best_effort_timestamp;
    int64_t pts_ms = pts != AV_NOPTS_VALUE ? to_ms(pts - start_pts, vst->time_base)
                                           : (last_pts_ms == INT64_MIN ? 0 : last_pts_ms + 1);
    if (last_pts_ms != INT64_MIN && pts_ms <= last_pts_ms && pts == AV_NOPTS_VALUE) pts_ms = last_pts_ms + 1;
    last_pts_ms = pts_ms;
    if (base_ms == INT64_MIN) {
      base_ms = pts_ms;
      next_fp_ms = 0;
      next_sample_ms = 0;
    }
    const int64_t rel = pts_ms - base_ms;
    const bool key = (f->flags & AV_FRAME_FLAG_KEY) != 0;
    if (key) ++va.keyframes;

    FrameReader fr(f);
    if (frame_format.empty()) frame_format = fr.describe();

    std::optional<LumaPlane> luma;
    auto get_luma = [&]() -> const LumaPlane& {
      if (!luma) luma = fr.luma();
      return *luma;
    };
    std::optional<Tiles> tiles;
    auto get_tiles = [&]() -> const Tiles& {
      if (!tiles) tiles = perceptual_of(rotation ? rotate_luma(get_luma(), rotation) : get_luma());
      return *tiles;
    };

    bool cut = false;
    if (opt.mode == SampleMode::Scene) {
      auto t32 = area_tile(get_luma(), 32, 32);
      if (prev_tile.empty()) {
        cut = true;
      } else {
        uint64_t sad = 0;
        for (size_t i = 0; i < t32.size(); ++i) sad += static_cast<uint64_t>(std::abs(int{t32[i]} - int{prev_tile[i]}));
        const int64_t diff = static_cast<int64_t>((sad + 512) / 1024);
        cut = diff >= opt.scene_threshold && pts_ms - last_cut_ms >= 400;
      }
      prev_tile = std::move(t32);
      if (cut) {
        last_cut_ms = pts_ms;
        ++va.scenes;
      }
    }

    if (opt.fingerprint) {
      while (next_fp_ms <= rel) {
        const Tiles& t = get_tiles();
        va.fingerprint.push_back({t.phash, t.flat});
        next_fp_ms += kFingerprintStepMs;
      }
    }

    bool sampled = false;
    switch (opt.mode) {
      case SampleMode::All: sampled = true; break;
      case SampleMode::Keyframes: sampled = key; break;
      case SampleMode::Scene: sampled = cut; break;
      case SampleMode::Interval:
        if (rel >= next_sample_ms) {
          sampled = true;
          next_sample_ms = (rel / opt.interval_ms + 1) * opt.interval_ms;
        }
        break;
    }
    std::optional<Hash256> sha;
    if (sampled && opt.frames) {
      if (va.frames.size() < kMaxStoredFrames) {
        FrameRecord r;
        r.index = idx;
        r.pts_ms = pts_ms;
        r.key = key;
        r.scene = cut;
        r.sha256 = fr.hash();
        sha = r.sha256;
        const Tiles& t = get_tiles();
        r.phash = t.phash;
        r.dhash = t.dhash;
        va.frames.push_back(r);
      } else {
        va.frames_truncated = true;
      }
    }
    if (!thumb_done && (rel >= thumb_at_ms)) {
      thumb_done = true;
      if (auto img = thumbnail_image(f, rotation)) {
        const Hash256 k = sha ? *sha : fr.hash();
        if (ensure_thumbnail(*img, k, thumbs_dir)) va.thumbnail = k;
      }
    }
  };

  auto drain = [&]() {
    FramePtr frame(av_frame_alloc());
    for (;;) {
      const int r = avcodec_receive_frame(dec.get(), frame.get());
      if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return;
      if (r < 0) {
        ++va.decode_errors;
        return;
      }
      try {
        process(frame.get());
      } catch (const Error& e) {
        if (e.code() == ErrorCode::Cancelled) throw;
        if (e.code() != ErrorCode::Unsupported) throw;
        va.notes.push_back(e.what());
        dec.reset();  // unsupported pixel format: stop decoding, keep stream hashes
        av_frame_unref(frame.get());
        return;
      }
      av_frame_unref(frame.get());
    }
  };

  std::unique_ptr<AVPacket, PacketDeleter> pkt(av_packet_alloc());
  int64_t packets = 0, video_packets = 0, last_end_ms = 0;
  bool stopped_early = false;
  for (;;) {
    if (ctl && (++packets & 63) == 0) ctl->checkpoint();
    const int r = av_read_frame(fmt, pkt.get());
    if (r == AVERROR_EOF) break;
    if (r < 0) {
      if (ctl) ctl->checkpoint();
      if (in->io->read_error) throw win32_error(in->io->last_error, "read", in->io->path_utf8);
      va.notes.push_back("Reading stopped early: " + av_err(r) + ". The file may be truncated or damaged.");
      stopped_early = true;
      break;
    }
    const int si = pkt->stream_index;
    if (si == vs) ++video_packets;
    if (si >= 0 && static_cast<unsigned>(si) < fmt->nb_streams && pkt->pts != AV_NOPTS_VALUE) {
      const AVStream* st = fmt->streams[si];
      const int64_t start = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
      last_end_ms = std::max(last_end_ms, to_ms(pkt->pts - start + std::max<int64_t>(0, pkt->duration), st->time_base));
    }
    if (opt.streams && si >= 0 && static_cast<size_t>(si) < stream_hashers.size() && pkt->size > 0) {
      stream_hashers[si]->update(pkt->data, static_cast<size_t>(pkt->size));
      ++va.streams[si].packets;
      va.streams[si].bytes += pkt->size;
    }
    if (dec && si == vs && !(key_only && !(pkt->flags & AV_PKT_FLAG_KEY))) {
      int s = avcodec_send_packet(dec.get(), pkt.get());
      while (s == AVERROR(EAGAIN)) {
        drain();
        if (!dec) break;
        s = avcodec_send_packet(dec.get(), pkt.get());
      }
      if (s < 0 && s != AVERROR(EAGAIN) && dec) ++va.decode_errors;
      if (dec) drain();
    }
    av_packet_unref(pkt.get());
  }
  if (dec) {
    avcodec_send_packet(dec.get(), nullptr);
    drain();
  }
  if (ctl) ctl->checkpoint();

  for (size_t i = 0; i < stream_hashers.size(); ++i) {
    const auto d = stream_hashers[i]->finish();
    std::copy(d.begin(), d.end(), va.streams[i].sha256.begin());
  }
  va.frame_format = frame_format;
  if (vs < 0) va.notes.push_back("The file has no video stream; only stream hashes were computed.");
  if (want_frames && vs >= 0 && dec && va.frames_decoded == 0)
    throw Error(ErrorCode::Corrupt, "No video frame could be decoded. The file may be truncated or damaged.");
  // The demuxer ends quietly when the data runs out; compare with what the container promised.
  if (!stopped_early) {
    const int64_t listed = vs >= 0 ? fmt->streams[vs]->nb_frames : 0;
    if (listed > 0 && video_packets < listed) {
      va.notes.push_back("The file looks truncated: the container lists " + std::to_string(listed) +
                         " video frames but only " + std::to_string(video_packets) + " are present.");
    } else if (listed <= 0 && va.probe.duration_ms > 0 &&
               last_end_ms + std::max<int64_t>(2000, va.probe.duration_ms / 20) < va.probe.duration_ms) {
      va.notes.push_back("The file looks truncated: the media ends at " + std::to_string(last_end_ms / 1000) +
                         " s but the container says " + std::to_string(va.probe.duration_ms / 1000) + " s.");
    }
  }
  if (va.decode_errors > 0)
    va.notes.push_back(std::to_string(va.decode_errors) + (va.decode_errors == 1 ? " decoding error" : " decoding errors") +
                       ": parts of the video are damaged, so their frames may show artefacts.");
  if (va.frames_truncated)
    va.notes.push_back("Only the first " + std::to_string(kMaxStoredFrames) + " sampled frames were stored.");
  if (!hw.empty()) va.notes.push_back("Decoded with " + hw + " hardware acceleration.");
  return va;
}

}  // namespace hv
