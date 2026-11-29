// Fuzz the media player's reader (fuzz_harness.h): the bytes of a video: or audio: widget's source,
// opened through FFmpeg from memory as cvcMedia's player opens them (ffmpeg_player.cpp: an
// AVIOContext over the fetched bytes, every format FFmpeg probes), each stream's decoder opened
// and fed the first packets. First in 4.12's order: a sandboxed document's MP4 reaches it.

#include "fuzz_harness.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/frame.h>
#include <libavutil/log.h>
#include <libavutil/mem.h>
}

namespace {

struct Mem {
  const std::uint8_t *data;
  std::size_t size;
  std::size_t pos;
};

int mem_read(void *opaque, std::uint8_t *buf, int n) {
  auto *m = static_cast<Mem *>(opaque);
  const std::size_t left = m->size - m->pos;
  const std::size_t k = std::min<std::size_t>(left, static_cast<std::size_t>(n));
  if (k == 0)
    return AVERROR_EOF;
  std::memcpy(buf, m->data + m->pos, k);
  m->pos += k;
  return static_cast<int>(k);
}

std::int64_t mem_seek(void *opaque, std::int64_t offset, int whence) {
  auto *m = static_cast<Mem *>(opaque);
  if (whence & AVSEEK_SIZE)
    return static_cast<std::int64_t>(m->size);
  whence &= ~AVSEEK_FORCE;
  std::int64_t at = offset;
  if (whence == SEEK_CUR)
    at = static_cast<std::int64_t>(m->pos) + offset;
  else if (whence == SEEK_END)
    at = static_cast<std::int64_t>(m->size) + offset;
  if (at < 0 || at > static_cast<std::int64_t>(m->size))
    return -1;
  m->pos = static_cast<std::size_t>(at);
  return at;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  av_log_set_level(AV_LOG_QUIET);
  Mem mem{data, size, 0};
  constexpr int kIoSize = 4096;
  auto *io_buf = static_cast<unsigned char *>(av_malloc(kIoSize));
  AVIOContext *io = avio_alloc_context(io_buf, kIoSize, 0, &mem, &mem_read, nullptr, &mem_seek);
  if (!io) {
    av_free(io_buf);
    return 0;
  }
  AVFormatContext *fmt = avformat_alloc_context();
  if (fmt) {
    fmt->pb = io;
    fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
    fmt->probesize = 1 << 20;
    fmt->max_analyze_duration = 5 * AV_TIME_BASE;
  }
  // On failure avformat_open_input frees the context (not the custom I/O, freed below).
  if (fmt && avformat_open_input(&fmt, nullptr, nullptr, nullptr) == 0) {
    if (avformat_find_stream_info(fmt, nullptr) >= 0) {
      std::vector<AVCodecContext *> dec(fmt->nb_streams, nullptr);
      for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        const AVCodecParameters *par = fmt->streams[i]->codecpar;
        const AVCodec *codec = avcodec_find_decoder(par->codec_id);
        if (!codec)
          continue;
        AVCodecContext *c = avcodec_alloc_context3(codec);
        if (!c)
          continue;
        c->thread_count = 1;
        if (avcodec_parameters_to_context(c, par) < 0 || avcodec_open2(c, codec, nullptr) < 0) {
          avcodec_free_context(&c);
          continue;
        }
        dec[i] = c;
      }
      AVPacket *pkt = av_packet_alloc();
      AVFrame *frame = av_frame_alloc();
      const auto drain = [&](AVCodecContext *c) {
        while (avcodec_receive_frame(c, frame) >= 0)
          av_frame_unref(frame);
      };
      for (int n = 0; pkt && frame && n < 256 && av_read_frame(fmt, pkt) >= 0; ++n) {
        const int s = pkt->stream_index;
        if (s >= 0 && static_cast<std::size_t>(s) < dec.size() && dec[s] &&
            avcodec_send_packet(dec[s], pkt) >= 0)
          drain(dec[s]);
        av_packet_unref(pkt);
      }
      for (AVCodecContext *c : dec)
        if (c && frame && avcodec_send_packet(c, nullptr) >= 0)
          drain(c);
      av_frame_free(&frame);
      av_packet_free(&pkt);
      for (AVCodecContext *&c : dec)
        avcodec_free_context(&c);
    }
    avformat_close_input(&fmt);
  } else if (fmt) {
    avformat_free_context(fmt);
  }
  av_freep(&io->buffer);
  avio_context_free(&io);
  return 0;
}

// A few frames of 16x16 MPEG-4 in a fragmented MP4 (an ISO base media file, as the sandbox takes a
// video by its signature), made with this FFmpeg's own encoder and muxer.
std::vector<std::string> cvc_fuzz_seeds() {
  std::vector<std::string> out;
  const AVCodec *enc = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
  AVFormatContext *mux = nullptr;
  if (!enc || avformat_alloc_output_context2(&mux, nullptr, "mp4", nullptr) < 0 || !mux) {
    out.push_back(std::string("\0\0\0\x18"
                              "ftypisom\0\0\x02\0isomiso2",
                              24));
    return out;
  }
  AVStream *st = avformat_new_stream(mux, nullptr);
  AVCodecContext *c = avcodec_alloc_context3(enc);
  AVFrame *frame = av_frame_alloc();
  AVPacket *pkt = av_packet_alloc();
  AVDictionary *opts = nullptr;
  bool ok = st && c && frame && pkt;
  if (ok) {
    c->width = 16;
    c->height = 16;
    c->pix_fmt = AV_PIX_FMT_YUV420P;
    c->time_base = AVRational{1, 10};
    c->framerate = AVRational{10, 1};
    c->gop_size = 2;
    if (mux->oformat->flags & AVFMT_GLOBALHEADER)
      c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    ok = avcodec_open2(c, enc, nullptr) >= 0 &&
         avcodec_parameters_from_context(st->codecpar, c) >= 0;
  }
  if (ok) {
    st->time_base = c->time_base;
    av_dict_set(&opts, "movflags", "frag_keyframe+empty_moov", 0); // a stream, not a seek back
    ok = avio_open_dyn_buf(&mux->pb) >= 0 && avformat_write_header(mux, &opts) >= 0;
  }
  const auto write_packets = [&] {
    while (avcodec_receive_packet(c, pkt) >= 0) {
      av_packet_rescale_ts(pkt, c->time_base, st->time_base);
      pkt->stream_index = st->index;
      av_interleaved_write_frame(mux, pkt);
    }
  };
  if (ok) {
    frame->format = c->pix_fmt;
    frame->width = c->width;
    frame->height = c->height;
    ok = av_frame_get_buffer(frame, 0) >= 0;
    for (int i = 0; ok && i < 4; ++i) {
      ok = av_frame_make_writable(frame) >= 0;
      for (int p = 0; ok && p < 3; ++p)
        for (int y = 0; y < (p ? 8 : 16); ++y)
          std::memset(frame->data[p] + y * frame->linesize[p], 16 * i + y + 40 * p, p ? 8 : 16);
      frame->pts = i;
      if (ok && avcodec_send_frame(c, frame) >= 0)
        write_packets();
    }
    if (ok && avcodec_send_frame(c, nullptr) >= 0)
      write_packets();
    if (ok)
      av_write_trailer(mux);
  }
  if (mux->pb) {
    std::uint8_t *buf = nullptr;
    const int n = avio_close_dyn_buf(mux->pb, &buf);
    mux->pb = nullptr;
    if (ok && n > 0)
      out.emplace_back(reinterpret_cast<const char *>(buf), static_cast<std::size_t>(n));
    av_free(buf);
  }
  av_dict_free(&opts);
  av_packet_free(&pkt);
  av_frame_free(&frame);
  avcodec_free_context(&c);
  avformat_free_context(mux);
  if (out.empty())
    out.push_back(std::string("\0\0\0\x18"
                              "ftypisom\0\0\x02\0isomiso2",
                              24));
  return out;
}
