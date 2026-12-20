/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvcMedia's FFmpeg decoder. See inc/cvc/media/decoder.h.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cvc/media/decoder.h>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#if CVC_MEDIA_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}
#endif

namespace cvc {
namespace media {

namespace am = cvc::ariadne::media;

bool have_media_decoder() {
#if CVC_MEDIA_FFMPEG
  return true;
#else
  return false;
#endif
}

#if CVC_MEDIA_FFMPEG
namespace {
void quiet_ffmpeg();
} // namespace
#endif

void warm_up_media_decoder() {
#if CVC_MEDIA_FFMPEG
  // One call into each library loads it (delay-loaded on Windows, src/cvcMedia/CMakeLists.txt).
  volatile unsigned v = avformat_version() ^ avcodec_version() ^ avutil_version() ^
                        swresample_version() ^ swscale_version();
  (void)v;
  quiet_ffmpeg();
#endif
}

#if CVC_MEDIA_FFMPEG
namespace {

std::string av_error(int err) {
  char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
  av_strerror(err, buf, sizeof(buf));
  return buf;
}

// The file's bytes, read by FFmpeg through an AVIOContext.
struct MemReader {
  std::string bytes;
  std::size_t pos = 0;
  static int read(void *opaque, uint8_t *buf, int size) {
    auto *r = static_cast<MemReader *>(opaque);
    const std::size_t left = r->bytes.size() - r->pos;
    const std::size_t n = std::min<std::size_t>(left, static_cast<std::size_t>(size));
    if (n == 0)
      return AVERROR_EOF;
    std::memcpy(buf, r->bytes.data() + r->pos, n);
    r->pos += n;
    return static_cast<int>(n);
  }
  static int64_t seek(void *opaque, int64_t offset, int whence) {
    auto *r = static_cast<MemReader *>(opaque);
    if (whence & AVSEEK_SIZE)
      return static_cast<int64_t>(r->bytes.size());
    whence &= ~AVSEEK_FORCE;
    int64_t at = offset;
    if (whence == SEEK_CUR)
      at = static_cast<int64_t>(r->pos) + offset;
    else if (whence == SEEK_END)
      at = static_cast<int64_t>(r->bytes.size()) + offset;
    if (at < 0 || at > static_cast<int64_t>(r->bytes.size()))
      return -1;
    r->pos = static_cast<std::size_t>(at);
    return at;
  }
};

// FFmpeg logs to stderr, which a terminal backend's full screen owns: quiet unless asked for
// (CVC_MEDIA_FFMPEG_LOG=1).
void quiet_ffmpeg() {
  static std::once_flag once;
  std::call_once(once, [] {
    const char *v = std::getenv("CVC_MEDIA_FFMPEG_LOG");
    av_log_set_level(v && *v && *v != '0' ? AV_LOG_WARNING : AV_LOG_QUIET);
  });
}

} // namespace

struct media_decoder::impl {
  MemReader reader;
  AVIOContext *io = nullptr;
  AVFormatContext *fmt = nullptr;
  AVCodecContext *vdec = nullptr, *adec = nullptr;
  int vidx = -1, aidx = -1;
  SwrContext *swr = nullptr;
  SwsContext *sws = nullptr;
  AVPacket *pkt = nullptr;
  AVFrame *frm = nullptr;
  int box_w = 0, box_h = 0;
  double duration = 0.0;

  ~impl() {
    av_frame_free(&frm);
    av_packet_free(&pkt);
    swr_free(&swr);
    if (sws)
      sws_freeContext(sws);
    sws = nullptr;
    avcodec_free_context(&vdec);
    avcodec_free_context(&adec);
    if (fmt)
      avformat_close_input(&fmt);
    if (io) {
      av_freep(&io->buffer);
      avio_context_free(&io);
    }
  }

  bool open(const am::FeedOptions &opt, std::string &why) {
    const int io_size = 64 * 1024;
    auto *io_buf = static_cast<unsigned char *>(av_malloc(io_size));
    io = avio_alloc_context(io_buf, io_size, 0, &reader, &MemReader::read, nullptr,
                            &MemReader::seek);
    if (!io)
      av_free(io_buf);
    fmt = avformat_alloc_context();
    if (!io || !fmt) {
      why = "out of memory";
      return false;
    }
    fmt->pb = io;
    fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
    int err = avformat_open_input(&fmt, nullptr, nullptr, nullptr);
    if (err < 0) {
      fmt = nullptr; // freed by avformat_open_input on failure
      why = "not a media file this build can read (" + av_error(err) + ")";
      return false;
    }
    if ((err = avformat_find_stream_info(fmt, nullptr)) < 0) {
      why = "could not read the media's streams (" + av_error(err) + ")";
      return false;
    }
    if (opt.video)
      vidx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    // A silent picture (a decorative video) takes no sound: no audio stream, no device.
    aidx = opt.audio
               ? av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, vidx >= 0 ? vidx : -1, nullptr, 0)
               : -1;
    if (vidx < 0 && aidx < 0) {
      why = opt.video ? "the file has no video or audio stream" : "the file has no audio stream";
      return false;
    }
    if (vidx >= 0 && !open_decoder(vidx, vdec))
      vidx = -1;
    if (aidx >= 0 && !open_decoder(aidx, adec))
      aidx = -1;
    if (vidx < 0 && aidx < 0) {
      why = "no decoder in this build for the file's streams";
      return false;
    }
    if (aidx >= 0) {
      AVChannelLayout out_layout;
      av_channel_layout_default(&out_layout, am::kFeedChannels);
      err = swr_alloc_set_opts2(&swr, &out_layout, AV_SAMPLE_FMT_FLT, am::kFeedRate,
                                &adec->ch_layout, adec->sample_fmt, adec->sample_rate, 0, nullptr);
      av_channel_layout_uninit(&out_layout);
      if (err < 0 || swr_init(swr) < 0) {
        swr_free(&swr);
        aidx = -1; // play it silent rather than not at all
      }
    }
    pkt = av_packet_alloc();
    frm = av_frame_alloc();
    if (!pkt || !frm) {
      why = "out of memory";
      return false;
    }
    duration = fmt->duration > 0 ? static_cast<double>(fmt->duration) / AV_TIME_BASE : 0.0;
    box_w = opt.box_w;
    box_h = opt.box_h;
    return true;
  }

  bool open_decoder(int idx, AVCodecContext *&ctx) {
    const AVCodecParameters *par = fmt->streams[idx]->codecpar;
    const AVCodec *codec = avcodec_find_decoder(par->codec_id);
    if (!codec)
      return false;
    ctx = avcodec_alloc_context3(codec);
    if (!ctx || avcodec_parameters_to_context(ctx, par) < 0)
      return false;
    ctx->thread_count = 2;
    return avcodec_open2(ctx, codec, nullptr) >= 0;
  }

  double pts_of(const AVFrame *f, int idx) const {
    const int64_t ts =
        f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
    if (ts == AV_NOPTS_VALUE)
      return -1.0;
    return static_cast<double>(ts) * av_q2d(fmt->streams[idx]->time_base);
  }

  // A decoded video frame as RGBA, scaled to fit the box (never up).
  cvc::image to_rgba(const AVFrame *f) {
    int w = f->width, h = f->height;
    if (box_w > 0 && box_h > 0) {
      const double k = std::min({1.0, double(box_w) / w, double(box_h) / h});
      w = std::max(2, static_cast<int>(w * k)) & ~1;
      h = std::max(2, static_cast<int>(h * k)) & ~1;
    }
    sws = sws_getCachedContext(sws, f->width, f->height, static_cast<AVPixelFormat>(f->format), w,
                               h, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws)
      return cvc::image();
    cvc::image out(w, h, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
    uint8_t *dst[4] = {out.data(), nullptr, nullptr, nullptr};
    int stride[4] = {w * 4, 0, 0, 0};
    sws_scale(sws, f->data, f->linesize, 0, f->height, dst, stride);
    return out;
  }

  // Sound for `f`, resampled to the feed's rate and channels.
  bool to_sound(const AVFrame *f, double pts, am::FeedSound &out) {
    if (!swr)
      return false;
    const int max_out = swr_get_out_samples(swr, f->nb_samples);
    if (max_out <= 0)
      return false;
    out.samples.resize(static_cast<std::size_t>(max_out) * am::kFeedChannels);
    uint8_t *dst[1] = {reinterpret_cast<uint8_t *>(out.samples.data())};
    const int got = swr_convert(swr, dst, max_out, const_cast<const uint8_t **>(f->extended_data),
                                f->nb_samples);
    if (got <= 0)
      return false;
    out.samples.resize(static_cast<std::size_t>(got) * am::kFeedChannels);
    out.pts = pts;
    return true;
  }

  bool step(std::vector<am::FeedPicture> &pictures, std::vector<am::FeedSound> &sound,
            double drop_before) {
    const int err = av_read_frame(fmt, pkt);
    const bool eof = err < 0;
    AVCodecContext *dec = nullptr;
    int idx = -1;
    if (eof) {
      // Drain both decoders.
      for (AVCodecContext *d : {vdec, adec})
        if (d)
          avcodec_send_packet(d, nullptr);
    } else if (pkt->stream_index == vidx) {
      dec = vdec;
      idx = vidx;
    } else if (pkt->stream_index == aidx) {
      dec = adec;
      idx = aidx;
    }
    if (dec)
      avcodec_send_packet(dec, pkt);
    av_packet_unref(pkt);
    const auto receive = [&](AVCodecContext *d, int i) {
      while (d && avcodec_receive_frame(d, frm) >= 0) {
        const double pts = pts_of(frm, i);
        if (drop_before > 0.0 && pts >= 0.0 && pts + 0.05 < drop_before) {
          av_frame_unref(frm);
          continue;
        }
        if (d == vdec) {
          cvc::image img = to_rgba(frm);
          if (!img.empty())
            pictures.push_back({std::move(img), pts});
        } else {
          am::FeedSound s;
          if (to_sound(frm, pts, s))
            sound.push_back(std::move(s));
        }
        av_frame_unref(frm);
      }
    };
    if (eof) {
      receive(vdec, vidx);
      receive(adec, aidx);
      return false;
    }
    receive(dec, idx);
    return true;
  }

  void seek(double to) {
    const int64_t ts = static_cast<int64_t>(to * AV_TIME_BASE);
    av_seek_frame(fmt, -1, ts, AVSEEK_FLAG_BACKWARD);
    for (AVCodecContext *d : {vdec, adec})
      if (d)
        avcodec_flush_buffers(d);
  }
};

media_decoder::media_decoder(std::unique_ptr<impl> m) : m_(std::move(m)) {}
media_decoder::~media_decoder() = default;

std::unique_ptr<media_decoder> media_decoder::open(std::string bytes, const am::FeedOptions &opt,
                                                   std::string &why) {
  quiet_ffmpeg();
  auto m = std::make_unique<impl>();
  m->reader.bytes = std::move(bytes);
  if (!m->open(opt, why))
    return nullptr;
  return std::unique_ptr<media_decoder>(new media_decoder(std::move(m)));
}

double media_decoder::duration() const { return m_->duration; }
bool media_decoder::has_video() const { return m_->vidx >= 0; }
bool media_decoder::has_audio() const { return m_->aidx >= 0; }
void media_decoder::set_box(int w, int h) {
  m_->box_w = w;
  m_->box_h = h;
}
bool media_decoder::step(std::vector<am::FeedPicture> &pictures, std::vector<am::FeedSound> &sound,
                         double drop_before) {
  return m_->step(pictures, sound, drop_before);
}
void media_decoder::seek(double seconds) { m_->seek(seconds); }

#else // no FFmpeg

struct media_decoder::impl {};
media_decoder::media_decoder(std::unique_ptr<impl> m) : m_(std::move(m)) {}
media_decoder::~media_decoder() = default;
std::unique_ptr<media_decoder> media_decoder::open(std::string, const am::FeedOptions &,
                                                   std::string &why) {
  why = "this build has no media decoder (no FFmpeg)";
  return nullptr;
}
double media_decoder::duration() const { return 0.0; }
bool media_decoder::has_video() const { return false; }
bool media_decoder::has_audio() const { return false; }
void media_decoder::set_box(int, int) {}
bool media_decoder::step(std::vector<am::FeedPicture> &, std::vector<am::FeedSound> &, double) {
  return false;
}
void media_decoder::seek(double) {}

#endif // CVC_MEDIA_FFMPEG

namespace {

class DecoderFeed : public am::MediaFeed {
public:
  bool open(std::string bytes, const am::FeedOptions &opt, am::FeedOpened &opened,
            std::string &why) override {
    d_ = media_decoder::open(std::move(bytes), opt, why);
    if (!d_)
      return false;
    opened.duration = d_->duration();
    opened.video = d_->has_video();
    opened.audio = d_->has_audio();
    return true;
  }
  bool step(std::vector<am::FeedPicture> &pictures, std::vector<am::FeedSound> &sound,
            double drop_before) override {
    return d_ && d_->step(pictures, sound, drop_before);
  }
  void seek(double seconds) override {
    if (d_)
      d_->seek(seconds);
  }
  void set_box(int w, int h) override {
    if (d_)
      d_->set_box(w, h);
  }

private:
  std::unique_ptr<media_decoder> d_;
};

} // namespace

std::unique_ptr<am::MediaFeed> make_decoder_feed() { return std::make_unique<DecoderFeed>(); }

} // namespace media
} // namespace cvc
