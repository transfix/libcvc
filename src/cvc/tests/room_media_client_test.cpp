/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// room_media_client (room_media.h, ARIADNE_CALLS.md §3.2): what a participant sends on its link,
// and what it makes of the peers' frames, with a fake link in place of a transport.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cvc/ariadne/conference/audio_tone.h>
#include <cvc/ariadne/conference/room_media.h>
#include <cvc/ariadne/conference/room_net.h>
#include <cvc/ariadne/stream/stream.h>
#include <cvc/ariadne/stream/stream_channel.h>
#include <cvc/ariadne/stream/stream_registry.h>
#include <cvc/core/app.h>
#include <cvc/media/media_opus.h>
#include <cvc/media/voice_mixer.h>
#include <cvc/state/state.h>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace cf = cvc::ariadne::conference;
namespace sx = cvc::ariadne::stream;

constexpr int kRate = 48000;
constexpr int kChunk = 960; // 20 ms
constexpr double kPi = 3.14159265358979323846;

std::string get(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

// What a client sent on its fake link.
struct link {
  std::mutex mu;
  std::vector<cvc::media_frame> sent;
  cf::room_media_client::send_fn fn() {
    return [this](const cvc::media_frame &m) {
      std::lock_guard<std::mutex> lk(mu);
      sent.push_back(m);
    };
  }
  std::vector<cvc::media_frame> take() {
    std::lock_guard<std::mutex> lk(mu);
    return std::exchange(sent, {});
  }
  std::size_t count() {
    std::lock_guard<std::mutex> lk(mu);
    return sent.size();
  }
};

cf::room_media_client::options opts(const std::string &pid, bool threads = false) {
  cf::room_media_client::options o;
  o.base = "doc";
  o.room = "r";
  o.pid = pid;
  o.audio_threads = threads;
  o.log_prefix = "room_media_client_test";
  return o;
}

std::unique_ptr<sx::stream> open_mic(cvc::app &app, const std::string &id = "mic") {
  sx::stream_params p;
  p.id = id;
  p.format.kind = sx::frame_kind::audio_pcm;
  p.format.codec = "f32";
  p.format.sample_rate = kRate;
  p.format.channels = 1;
  p.format.bytes = kChunk * sizeof(float);
  p.subscriber_depth = 8;
  p.expected_subscribers = 2;
  return sx::stream::open(app, p);
}

std::unique_ptr<sx::stream> open_camera(cvc::app &app) {
  sx::stream_params p;
  p.id = "camera";
  p.format.kind = sx::frame_kind::video_raw;
  p.format.codec = "mjpeg";
  p.format.w = 4;
  p.format.h = 4;
  p.format.stride = 16;
  p.expected_subscribers = 2;
  return sx::stream::open(app, p);
}

// A 440 Hz chunk at AMP (0: silence), published into S.
void put_chunk(sx::stream &s, float amp, double pts) {
  auto pcm = std::make_shared<std::vector<float>>(kChunk);
  for (int i = 0; i < kChunk; ++i)
    (*pcm)[i] = amp * static_cast<float>(std::sin(2.0 * kPi * 440.0 * i / kRate));
  s.channel().publish_external(reinterpret_cast<const std::uint8_t *>(pcm->data()),
                               pcm->size() * sizeof(float), pts, pcm);
}

void put_picture(sx::stream &s, std::uint8_t fill, double pts) {
  auto px = std::make_shared<std::vector<std::uint8_t>>(64, fill);
  s.channel().publish_external(px->data(), px->size(), pts, px);
}

cvc::media_frame peer_mic(const std::string &from, float amp, double pts, std::int64_t seq) {
  cvc::media_frame m;
  m.origin_node_id = from;
  m.stream_id = "mic";
  m.codec = "f32";
  m.sample_rate = kRate;
  m.channels = 1;
  m.seq = seq;
  m.pts_seconds = pts;
  std::vector<float> pcm(kChunk, amp);
  m.payload.resize(pcm.size() * sizeof(float));
  std::memcpy(m.payload.data(), pcm.data(), m.payload.size());
  return m;
}

cvc::media_frame peer_camera(const std::string &from, std::uint8_t fill, double pts,
                             std::int64_t seq) {
  cvc::media_frame m;
  m.origin_node_id = from;
  m.stream_id = "camera";
  m.codec = "mjpeg";
  m.width = 4;
  m.height = 4;
  m.seq = seq;
  m.pts_seconds = pts;
  m.payload.assign(64, fill);
  return m;
}

TEST(RoomMediaClient, TheMicGoesOutStampedAndNotThroughASilence) {
  cvc::app app;
  link l;
  cf::room_media_client c(app, nullptr, opts("alice"));
  c.attach(l.fn());
  auto mic = open_mic(app);
  ASSERT_TRUE(mic);
  c.publish("mic", mic->token());
  c.set_clock(5.0, 100.0);
  c.forward(5.0); // binds the stream
  put_chunk(*mic, 0.25f, 0.0);
  c.forward(5.0);
  std::vector<cvc::media_frame> sent = l.take();
  ASSERT_FALSE(sent.empty());
  for (const cvc::media_frame &m : sent) {
    EXPECT_EQ(m.origin_node_id, "alice");
    EXPECT_EQ(m.stream_id, "mic");
    EXPECT_EQ(m.codec, cvc::opus_available() ? "opus" : "f32");
    EXPECT_DOUBLE_EQ(m.pts_seconds, 5.0); // the frame's clock, not the source's pts
  }
  // Silence within the hold after the voice still goes; past it, nothing does.
  c.set_clock(5.5, 100.5);
  put_chunk(*mic, 0.0f, 0.02);
  c.forward(5.5);
  EXPECT_FALSE(l.take().empty());
  c.set_clock(6.5, 101.5);
  put_chunk(*mic, 0.0f, 0.04);
  c.forward(6.5);
  EXPECT_TRUE(l.take().empty());
}

TEST(RoomMediaClient, TheCameraSendsItsNewestFrameOnceAndNoneWhileOff) {
  cvc::app app;
  link l;
  cf::room_media_client c(app, nullptr, opts("alice"));
  c.attach(l.fn());
  auto cam = open_camera(app);
  ASSERT_TRUE(cam);
  c.publish("camera", cam->token());
  c.set_clock(1.0, 10.0);
  c.forward(1.0);
  put_picture(*cam, 1, 0.0);
  put_picture(*cam, 2, 0.1);
  c.forward(1.0);
  std::vector<cvc::media_frame> sent = l.take();
  ASSERT_EQ(sent.size(), 1u);
  EXPECT_EQ(sent[0].stream_id, "camera");
  EXPECT_EQ(sent[0].payload.front(), 2); // the newest
  EXPECT_EQ(sent[0].width, 4u);
  c.forward(1.0);
  EXPECT_TRUE(l.take().empty()); // nothing new
  c.set_camera_off(true);
  put_picture(*cam, 3, 0.2);
  c.forward(1.0);
  EXPECT_TRUE(l.take().empty());
  c.publish_activity(nullptr);
  bool off = false;
  EXPECT_TRUE(cf::read_participant_video_off(app, "r", "alice", off));
  EXPECT_TRUE(off);
}

TEST(RoomMediaClient, APeersCameraGetsAStreamThatShowsItsFrames) {
  cvc::app app;
  cf::room_media_client c(app, nullptr, opts("alice"));
  c.set_clock(1.0, 10.0);
  c.on_frame(peer_camera("bob", 7, 2.0, 1));
  c.drain();
  const std::string token = get(app, "doc.media.bob.camera");
  ASSERT_FALSE(token.empty());
  sx::stream_channel *ch = sx::stream_registry::for_app(app).lookup(token);
  ASSERT_NE(ch, nullptr);
  std::shared_ptr<sx::subscription> sub = ch->subscribe(sx::deliver_mode::latest, 1);
  ASSERT_TRUE(sub);
  c.show(); // no output open: its newest frame shows at once
  sx::frame_ptr f = sub->latest();
  ASSERT_TRUE(f);
  ASSERT_EQ(f->size, 64u);
  EXPECT_EQ(f->data[0], 7);
}

TEST(RoomMediaClient, APeersVoiceReachesTheMixerAndLightsItsName) {
  cvc::app app;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  cf::room_media_client c(app, out, opts("alice"));
  c.set_clock(1.0, 10.0);
  c.on_frame(peer_mic("bob", 0.25f, 1.0, 1));
  c.on_frame(peer_mic("alice", 0.25f, 1.0, 1)); // our own, echoed: never a peer
  c.drain();
  EXPECT_EQ(c.voice_chunks("bob"), 1u);
  EXPECT_EQ(c.voice_chunks("alice"), 0u);
  EXPECT_EQ(c.peer_count(), 1u);
  EXPECT_GT(out->mixer().buffered_s("bob"), 0.0);
  c.publish_activity(nullptr);
  EXPECT_EQ(get(app, "doc.media.bob.talking"), "1");
  EXPECT_EQ(get(app, "doc.media.alice.talking"), "0");
  // Its jitter buffer is described where the Audio window reads it.
  c.mix(nullptr);
  EXPECT_FALSE(get(app, "doc.media.bob.jb.buffered").empty());
}

TEST(RoomMediaClient, AMutedPeerIsMixedAtNothing) {
  cvc::app app;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  cf::room_media_client c(app, out, opts("alice"));
  c.set_clock(1.0, 10.0);
  c.on_frame(peer_mic("bob", 0.25f, 1.0, 1));
  c.drain();
  c.set_peer_controls("bob", 0.5f, /*audio_muted=*/true, false);
  c.mix(nullptr);
  std::vector<float> mixed(kChunk, 1.0f);
  out->mixer().pull(mixed.data(), mixed.size(), 20.0);
  float peak = 0.0f;
  for (float s : mixed)
    peak = (std::max)(peak, std::fabs(s));
  EXPECT_EQ(peak, 0.0f);
}

TEST(RoomMediaClient, OneClientsMicIsAnothersVoice) {
  cvc::app a_app, b_app;
  link l;
  cf::room_media_client a(a_app, nullptr, opts("alice"));
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  cf::room_media_client b(b_app, out, opts("bob"));
  a.attach(l.fn());
  auto mic = open_mic(a_app);
  ASSERT_TRUE(mic);
  a.publish("mic", mic->token());
  a.set_clock(1.0, 10.0);
  a.forward(1.0);
  for (int i = 0; i < 5; ++i)
    put_chunk(*mic, 0.25f, 0.02 * i);
  a.forward(1.0);
  std::vector<cvc::media_frame> sent = l.take();
  ASSERT_FALSE(sent.empty());
  b.set_clock(2.0, 20.0);
  for (const cvc::media_frame &m : sent)
    b.on_frame(m);
  b.drain();
  EXPECT_EQ(b.voice_chunks("alice"), sent.size());
  EXPECT_GT(out->mixer().buffered_s("alice"), 0.0); // decoded (Opus) or taken as it is (f32)
}

TEST(RoomMediaClient, TheMicsSenderSendsOffTheFrameAndStopsWithTheClient) {
  cvc::app app;
  link l;
  auto c = std::make_unique<cf::room_media_client>(app, nullptr, opts("alice", /*threads=*/true));
  c->attach(l.fn());
  auto mic = open_mic(app);
  ASSERT_TRUE(mic);
  c->publish("mic", mic->token());
  c->set_clock(1.0, 10.0);
  c->forward(1.0); // binds it and hands it to the sender
  put_chunk(*mic, 0.25f, 0.0);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (l.count() == 0 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  EXPECT_GT(l.count(), 0u);
  c->stop(); // joins the sender
  l.take();
  put_chunk(*mic, 0.25f, 0.02);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(l.count(), 0u);
  c.reset();
}

TEST(RoomMediaClient, NothingIsSentDetached) {
  cvc::app app;
  link l;
  cf::room_media_client c(app, nullptr, opts("alice"));
  c.attach(l.fn());
  auto cam = open_camera(app);
  ASSERT_TRUE(cam);
  c.publish("camera", cam->token());
  c.forward(1.0);
  c.detach();
  put_picture(*cam, 1, 0.0);
  c.forward(1.0);
  EXPECT_EQ(l.count(), 0u);
}

// A relay link's client (options::link) beside arigl's conference's, on one output.
cf::room_media_client::options link_opts(const std::string &pid, const std::string &base) {
  cf::room_media_client::options o = opts(pid);
  o.base = base;
  o.link = true;
  return o;
}

TEST(RoomMediaClient, ALinksVoicesAreItsOwnInTheSharedMixerAndGoWithIt) {
  cvc::app app;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  cf::room_media_client conference(app, out, opts("alice"));
  auto call =
      std::make_unique<cf::room_media_client>(app, out, link_opts("alice_c", "doc.relays.rl1"));
  conference.set_clock(1.0, 10.0);
  call->set_clock(1.0, 10.0);
  conference.on_frame(peer_mic("bob", 0.25f, 1.0, 1));
  call->on_frame(peer_mic("carol", 0.25f, 1.0, 1));
  conference.drain();
  call->drain();
  EXPECT_GT(out->mixer().buffered_s("bob"), 0.0);
  EXPECT_GT(out->mixer().buffered_s("doc.relays.rl1/carol"), 0.0);
  conference.mix(nullptr);
  call->mix(nullptr);
  // Each describes its own voices, where its document reads them.
  EXPECT_FALSE(get(app, "doc.media.bob.jb.buffered").empty());
  EXPECT_FALSE(get(app, "doc.relays.rl1.media.carol.jb.buffered").empty());
  EXPECT_EQ(app.root().findDescendant("doc.relays.rl1.media.bob"), nullptr);
  EXPECT_EQ(app.root().findDescendant("doc.media.carol"), nullptr);
  // The link closes: its voices leave the mix, and its state goes; the conference's stay.
  call.reset();
  cvc::voice_mixer::peer_stats st;
  EXPECT_FALSE(out->mixer().stats("doc.relays.rl1/carol", st));
  EXPECT_TRUE(out->mixer().stats("bob", st));
  EXPECT_EQ(app.root().findDescendant("doc.relays.rl1.media"), nullptr);
  EXPECT_FALSE(get(app, "doc.media.bob.jb.buffered").empty());
}

TEST(RoomMediaClient, ALinksPublishingStopsWithItsCapture) {
  cvc::app app;
  link l;
  cf::room_media_client c(app, nullptr, link_opts("alice", "doc.relays.rl1"));
  c.attach(l.fn());
  auto cam = open_camera(app);
  ASSERT_TRUE(cam);
  const std::string token = cam->token();
  c.publish("camera", token);
  EXPECT_EQ(get(app, "doc.relays.rl1.publish.camera"), token);
  c.set_clock(1.0, 10.0);
  c.forward(1.0);
  put_picture(*cam, 1, 0.0);
  c.forward(1.0);
  EXPECT_EQ(l.take().size(), 1u);
  cam.reset(); // the capture's stream closes
  c.forward(1.0);
  EXPECT_TRUE(l.take().empty());
  EXPECT_EQ(get(app, "doc.relays.rl1.publish.camera"), "");
  c.publish_activity(nullptr);
  bool off = false;
  EXPECT_TRUE(cf::read_participant_video_off(app, "r", "alice", off));
  EXPECT_TRUE(off); // viewers show its camera as off
}

TEST(RoomMediaClient, AMuteNamesTheStreamByItsToken) {
  cvc::app app;
  link l;
  cf::room_media_client c(app, nullptr, link_opts("alice", "doc.relays.rl1"));
  c.attach(l.fn());
  auto mic = open_mic(app);
  auto cam = open_camera(app);
  ASSERT_TRUE(mic && cam);
  c.publish("mic", mic->token());
  c.publish("camera", cam->token());
  EXPECT_FALSE(c.mute("streams.nothing", true));
  EXPECT_TRUE(c.mute(cam->token(), true));
  c.publish_activity(nullptr);
  bool off = false;
  EXPECT_TRUE(cf::read_participant_video_off(app, "r", "alice", off));
  EXPECT_TRUE(off);
  EXPECT_TRUE(c.mute(mic->token(), true));
  c.set_clock(1.0, 10.0);
  c.forward(1.0);
  put_chunk(*mic, 0.25f, 0.0);
  c.forward(1.0);
  EXPECT_TRUE(l.take().empty()); // a mic turned off sends nothing, however loud
  EXPECT_TRUE(c.mute(mic->token(), false));
  put_chunk(*mic, 0.25f, 0.02);
  c.forward(1.0);
  EXPECT_FALSE(l.take().empty());
}

TEST(RoomMediaClient, ALinksMembersHaveVolumeAndMuteUnderItsState) {
  cvc::app app;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  cf::room_media_client c(app, out, link_opts("alice", "doc.relays.rl1"));
  c.set_clock(1.0, 10.0);
  c.on_frame(peer_mic("bob", 0.25f, 1.0, 1));
  c.drain();
  cvc::state::instance(app)("doc.relays.rl1.peer.bob.muted").value("1");
  c.mix(nullptr);
  std::vector<float> mixed(kChunk, 1.0f);
  out->mixer().pull(mixed.data(), mixed.size(), 20.0);
  float peak = 0.0f;
  for (float s : mixed)
    peak = (std::max)(peak, std::fabs(s));
  EXPECT_EQ(peak, 0.0f); // muted here
}

// The page's one clock (media_output::tick, ARIADNE_CALLS.md §3.2 CR2c): every client stepped
// off the frame registers on its output, so two links and the conference hear their peers between
// frames, and a link that stops is stepped no more.
TEST(MediaOutput, OneClockStepsTheConferenceAndEveryLink) {
  cvc::app app;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  EXPECT_EQ(out->ticks(), 0u);
  cf::room_media_client conference(app, out, opts("alice"));
  auto rl1 =
      std::make_unique<cf::room_media_client>(app, out, link_opts("alice", "doc.relays.rl1"));
  cf::room_media_client rl2(app, out, link_opts("alice", "doc.relays.rl2"));
  EXPECT_EQ(out->ticks(), 3u);
  conference.set_clock(1.0, 10.0);
  rl1->set_clock(1.0, 10.0);
  rl2.set_clock(1.0, 10.0);
  conference.on_frame(peer_mic("bob", 0.25f, 1.0, 1));
  rl1->on_frame(peer_mic("carol", 0.25f, 1.0, 1));
  rl2.on_frame(peer_mic("dave", 0.25f, 1.0, 1));
  out->tick(); // no frame ran: the clock alone takes each one's voices into the mix
  EXPECT_GT(out->mixer().buffered_s("bob"), 0.0);
  EXPECT_GT(out->mixer().buffered_s("doc.relays.rl1/carol"), 0.0);
  EXPECT_GT(out->mixer().buffered_s("doc.relays.rl2/dave"), 0.0);
  rl1->stop();
  EXPECT_EQ(out->ticks(), 2u);
  rl1.reset();
  rl2.on_frame(peer_mic("dave", 0.25f, 1.02, 2));
  const double before = out->mixer().buffered_s("doc.relays.rl2/dave");
  out->tick(); // the rest go on
  EXPECT_GT(out->mixer().buffered_s("doc.relays.rl2/dave"), before);
}

TEST(MediaOutput, NoStepRunsInsideTheHostsFrame) {
  cvc::app app;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  cf::room_media_client c(app, out, opts("alice"));
  c.set_clock(1.0, 10.0);
  c.on_frame(peer_mic("bob", 0.25f, 1.0, 1));
  out->set_in_frame(true); // a re-entry mid-frame (a page's JSPI await)
  out->tick();
  EXPECT_EQ(out->mixer().buffered_s("bob"), 0.0);
  out->set_in_frame(false);
  out->tick();
  EXPECT_GT(out->mixer().buffered_s("bob"), 0.0);
}

TEST(MediaOutput, AClientWithItsOwnAudioThreadsIsNotOnTheClock) {
  cvc::app app;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  cf::room_media_client c(app, out, opts("alice", /*threads=*/true));
  EXPECT_EQ(out->ticks(), 0u);
}

// A stream opened for fewer subscribers than it is sent on: the publish that finds it full is
// refused with the reason, and nothing is sent; one more expected_subscribers takes it.
TEST(RoomMediaClient, AStreamThatTakesNoMoreSubscribersIsRefused) {
  cvc::app app;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  auto mic = open_mic(app); // expected_subscribers 2
  ASSERT_TRUE(mic);
  const std::string token = mic->token();
  link l1, l2, l3;
  cf::room_media_client a(app, out, link_opts("alice", "doc.relays.rl1"));
  cf::room_media_client b(app, out, link_opts("alice", "doc.relays.rl2"));
  cf::room_media_client c(app, out, link_opts("alice", "doc.relays.rl3"));
  a.attach(l1.fn());
  b.attach(l2.fn());
  c.attach(l3.fn());
  std::string why;
  EXPECT_TRUE(a.publish("mic", token, &why));
  EXPECT_TRUE(b.publish("mic", token, &why));
  EXPECT_FALSE(c.publish("mic", token, &why));
  EXPECT_NE(why.find("takes no more subscribers"), std::string::npos) << why;
  EXPECT_NE(why.find("expected_subscribers"), std::string::npos) << why;
  EXPECT_EQ(get(app, "doc.relays.rl3.publish.mic"), "");
  for (auto *m : {&a, &b, &c})
    m->set_clock(1.0, 10.0);
  put_chunk(*mic, 0.25f, 0.0);
  out->tick();
  EXPECT_FALSE(l1.take().empty());
  EXPECT_FALSE(l2.take().empty());
  EXPECT_TRUE(l3.take().empty());
  EXPECT_TRUE(c.publish("camera", "streams.nothing.0")); // not open yet: bound when it opens
}

// A stream closed and opened again under its token (its channel may land at the old one's
// address): the capture run anew on it publishes the same token, and the client binds the new
// stream, on a link and in the conference alike, whether or not a frame came between.
TEST(RoomMediaClient, AStreamOpenedAgainUnderItsTokenIsBoundAfresh) {
  for (const bool link_mode : {false, true})
    for (const bool frame_between : {false, true}) {
      SCOPED_TRACE(std::string(link_mode ? "link" : "conference") +
                   (frame_between ? ", a frame between" : ", no frame between"));
      cvc::app app;
      link l;
      cf::room_media_client c(app, nullptr,
                              link_mode ? link_opts("alice", "doc.relays.rl1") : opts("alice"));
      c.attach(l.fn());
      c.set_clock(1.0, 10.0);
      auto mic = open_mic(app);
      ASSERT_TRUE(mic);
      const std::string token = mic->token();
      ASSERT_TRUE(c.publish("mic", token));
      put_chunk(*mic, 0.25f, 0.0);
      c.forward(1.0);
      ASSERT_FALSE(l.take().empty());
      mic.reset(); // closed,
      if (frame_between)
        c.forward(1.0);
      mic = open_mic(app); // and opened again: the same token
      ASSERT_TRUE(mic);
      ASSERT_EQ(mic->token(), token);
      std::string why;
      EXPECT_TRUE(c.publish("mic", token, &why)) << why; // the capture run anew on it
      put_chunk(*mic, 0.25f, 0.02);
      c.forward(1.0);
      EXPECT_FALSE(l.take().empty()) << "the reopened stream's chunks are sent";
      EXPECT_EQ(mic->channel().subscriber_count(), 1u);
    }
}

// A link that leaves gives its slot back, so one opened again on the same capture is taken.
TEST(RoomMediaClient, ALinkThatStopsGivesItsSubscriberSlotBack) {
  cvc::app app;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  auto mic = open_mic(app); // expected_subscribers 2
  ASSERT_TRUE(mic);
  const std::string token = mic->token();
  cf::room_media_client a(app, out, link_opts("alice", "doc.relays.rl1"));
  EXPECT_TRUE(a.publish("mic", token));
  for (int i = 2; i < 6; ++i) { // each link leaves before the next opens
    cf::room_media_client b(app, out, link_opts("alice", "doc.relays.rl" + std::to_string(i)));
    std::string why;
    EXPECT_TRUE(b.publish("mic", token, &why)) << i << ": " << why;
  }
  cf::room_media_client c(app, out, link_opts("alice", "doc.relays.rl9"));
  EXPECT_TRUE(c.publish("mic", token));
  EXPECT_TRUE(a.publish("mic", "")); // stops sending: its slot is back too
  cf::room_media_client d(app, out, link_opts("alice", "doc.relays.rl10"));
  EXPECT_TRUE(d.publish("mic", token));
}

TEST(MediaOutput, AnAppHasOneUnlessItsHostInstalledAnother) {
  cvc::app app;
  const std::shared_ptr<cf::media_output> made = cf::media_output::for_app(app);
  ASSERT_TRUE(made);
  EXPECT_EQ(cf::media_output::for_app(app), made);
  auto mine = std::make_shared<cf::media_output>(kRate, 1);
  cf::media_output::install(app, mine);
  EXPECT_EQ(cf::media_output::for_app(app), mine);
}

// audio.out (requires.h): an app has a device only where its host installed one.
TEST(MediaOutput, AnAppHasADeviceOnlyWhereItsHostInstalledOne) {
  cvc::app app;
  EXPECT_FALSE(cf::media_output::app_has_device(app));
  cf::media_output::for_app(app); // the device-less one (ari in a terminal)
  EXPECT_FALSE(cf::media_output::app_has_device(app));
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  cf::media_output::device d;
  d.open = [](cvc::voice_mixer &, double &, std::string &) { return true; };
  out->set_device(std::move(d));
  cf::media_output::install(app, out);
  EXPECT_TRUE(cf::media_output::app_has_device(app));
}

// A call's ring (audio_tone.h): its cadence is on and off, ramped, and nothing in its off part.
TEST(AudioTone, ItsCadenceIsOnThenSilent) {
  cf::tone_spec spec;
  spec.hz = {400.0};
  spec.amp = 0.5;
  spec.on_s = 0.1;
  spec.off_s = 0.2;
  const int rate = 8000;
  std::vector<float> s(static_cast<std::size_t>(rate) * 6 / 10); // two cycles
  cf::render_tone(spec, rate, 1, 0, s.size(), s.data());
  float on_peak = 0.0f, off_peak = 0.0f;
  for (std::size_t i = 0; i < s.size(); ++i) {
    const bool on = std::fmod(static_cast<double>(i) / rate, 0.3) < 0.1;
    float &peak = on ? on_peak : off_peak;
    peak = std::max(peak, std::fabs(s[i]));
  }
  EXPECT_NEAR(on_peak, 0.5f, 0.01f);
  EXPECT_LT(off_peak, 1e-6f) << "silent off (a rounding at its edge aside)";
  EXPECT_LT(std::fabs(s[0]), 0.01f) << "it ramps in";
  std::vector<float> two(4);
  cf::render_tone(spec, rate, 2, 100, 2, two.data());
  EXPECT_EQ(two[0], two[1]) << "every channel the same";
}

// The ring plays through the app's one output, topped up just ahead of now as it is called each
// frame, and stops at once; with no device it says so and plays nothing.
TEST(AudioTone, ItPlaysThroughTheMixerAndStops) {
  cvc::app app;
  std::string why;
  cf::tone_spec spec;
  EXPECT_FALSE(cf::feed_tone(app, "ring", spec, 10.0, why)) << "no device (ari)";
  EXPECT_EQ(why, "no audio output here");
  EXPECT_TRUE(cf::media_output::for_app(app)->mixer().peers().empty());

  cvc::app with;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  cf::media_output::device d;
  d.open = [](cvc::voice_mixer &, double &period, std::string &name) {
    period = 0.01;
    name = "fake";
    return true;
  };
  out->set_device(std::move(d));
  cf::media_output::install(with, out);
  ASSERT_TRUE(cf::feed_tone(with, "ring", spec, 10.0, why)) << why;
  EXPECT_NEAR(out->mixer().buffered_s("tone/ring"), 0.12, 0.001) << "just ahead of now";
  ASSERT_TRUE(cf::feed_tone(with, "ring", spec, 10.05, why));
  EXPECT_NEAR(out->mixer().buffered_s("tone/ring"), 0.17, 0.001)
      << "no one pulled: it grows by the time";
  EXPECT_TRUE(cf::feed_tone(with, "ring", spec, 10.05, why));
  EXPECT_NEAR(out->mixer().buffered_s("tone/ring"), 0.17, 0.001) << "the same time adds nothing";
  cf::stop_tone(with, "ring");
  EXPECT_TRUE(out->mixer().peers().empty()) << "it leaves the mix at once";
  cf::stop_tone(with, "ring"); // twice is nothing
}

// A document can't grow the app's tones, or the mixer, without bound: a KEY is at most 64 bytes,
// and at most 4 tones play at once; one already playing always tops up, and one stopped frees its
// place.
TEST(AudioTone, ItsKeysAreShortAndFewPlayAtOnce) {
  EXPECT_EQ(cf::tone_key_problem("call-ring"), "");
  EXPECT_EQ(cf::tone_key_problem(std::string(cf::kToneKeyMax, 'k')), "");
  EXPECT_EQ(cf::tone_key_problem(std::string(cf::kToneKeyMax + 1, 'k')), "KEY is at most 64 bytes");
  EXPECT_EQ(cf::tone_key_problem(""), "KEY is empty");

  cvc::app app;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  cf::media_output::device d;
  d.open = [](cvc::voice_mixer &, double &, std::string &) { return true; };
  out->set_device(std::move(d));
  cf::media_output::install(app, out);
  cf::tone_spec spec;
  std::string why;
  for (std::size_t i = 0; i < cf::kTonesMax; ++i)
    ASSERT_TRUE(cf::feed_tone(app, "t" + std::to_string(i), spec, 10.0, why)) << why;
  EXPECT_FALSE(cf::feed_tone(app, "one more", spec, 10.0, why));
  EXPECT_EQ(why, "too many tones playing");
  EXPECT_EQ(out->mixer().peers().size(), cf::kTonesMax) << "the fifth went nowhere";
  EXPECT_TRUE(cf::feed_tone(app, "t0", spec, 10.05, why)) << "one playing tops up";
  cf::stop_tone(app, "t0");
  EXPECT_TRUE(cf::feed_tone(app, "one more", spec, 10.1, why)) << "a stopped one frees its place";
}

// The cap is the app's tree setting ariadne.limits.audio_tones, which the host or the parent
// document sets: 1 to 64; 0, past 64 and unreadable keep the default, 4 (there is no "none").
TEST(AudioTone, TheCapIsTheAppsSetting) {
  cvc::app app;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  cf::media_output::device d;
  d.open = [](cvc::voice_mixer &, double &, std::string &) { return true; };
  out->set_device(std::move(d));
  cf::media_output::install(app, out);
  cf::tone_spec spec;
  std::string why;
  const auto playing = [&](const std::string &setting, std::size_t tries, double at) {
    for (std::size_t i = 0; i < 80; ++i)
      cf::stop_tone(app, "t" + std::to_string(i));
    app.root()("ariadne.limits.audio_tones").value(setting);
    std::size_t played = 0;
    for (std::size_t i = 0; i < tries; ++i)
      played += cf::feed_tone(app, "t" + std::to_string(i), spec, at, why) ? 1 : 0;
    return played;
  };
  EXPECT_EQ(playing("2", 6, 10.0), 2u);
  EXPECT_EQ(why, "too many tones playing");
  EXPECT_EQ(playing("8", 10, 20.0), 8u);
  EXPECT_EQ(playing("64", 70, 30.0), 64u) << "the most it takes";
  EXPECT_EQ(playing("65", 70, 40.0), cf::kTonesMax) << "past 64: the default";
  EXPECT_EQ(playing("0", 16, 50.0), cf::kTonesMax) << "0 is not no limit: the default";
  EXPECT_EQ(playing("many", 6, 60.0), cf::kTonesMax) << "unreadable: the default";
}

// The tones are the app's, and a document that closed leaves its own behind: a tone not fed for a
// second gives up its place (it ran dry long before), out of the registry and the mix.
TEST(AudioTone, AToneNotFedForASecondGivesUpItsPlace) {
  cvc::app app;
  auto out = std::make_shared<cf::media_output>(kRate, 1);
  cf::media_output::device d;
  d.open = [](cvc::voice_mixer &, double &, std::string &) { return true; };
  out->set_device(std::move(d));
  cf::media_output::install(app, out);
  cf::tone_spec spec;
  std::string why;
  for (std::size_t i = 0; i < cf::kTonesMax; ++i)
    ASSERT_TRUE(cf::feed_tone(app, "t" + std::to_string(i), spec, 10.0, why)) << why;
  EXPECT_FALSE(cf::feed_tone(app, "late", spec, 10.5, why)) << "all four fed within the second";
  ASSERT_TRUE(cf::feed_tone(app, "t0", spec, 11.0, why)) << why;
  ASSERT_TRUE(cf::feed_tone(app, "late", spec, 11.2, why)) << why;
  EXPECT_EQ(cf::tones_playing(app), 2u) << "t0, fed at 11.0, and the new one";
  std::vector<std::string> peers = out->mixer().peers();
  std::sort(peers.begin(), peers.end());
  EXPECT_EQ(peers, (std::vector<std::string>{"tone/late", "tone/t0"}))
      << "the three stale ones left the mix";

  // Reaped as any new tone starts, not only at the cap: a high cap holds no dead ones.
  cvc::app high;
  auto out8 = std::make_shared<cf::media_output>(kRate, 1);
  cf::media_output::device d8;
  d8.open = [](cvc::voice_mixer &, double &, std::string &) { return true; };
  out8->set_device(std::move(d8));
  cf::media_output::install(high, out8);
  high.root()("ariadne.limits.audio_tones").value("8");
  for (int i = 0; i < 4; ++i)
    ASSERT_TRUE(cf::feed_tone(high, "t" + std::to_string(i), spec, 10.0, why)) << why;
  ASSERT_TRUE(cf::feed_tone(high, "new", spec, 11.2, why)) << why;
  EXPECT_EQ(cf::tones_playing(high), 1u) << "the four fed at 10.0 gave up their places";
  EXPECT_EQ(out8->mixer().peers(), (std::vector<std::string>{"tone/new"}));
}

TEST(MediaOutput, OpensItsDeviceOnceAndClosesItBeforeItsMixer) {
  int opens = 0, closes = 0;
  {
    cf::media_output out(kRate, 1, "room_media_client_test");
    cf::media_output::device d;
    d.open = [&](cvc::voice_mixer &, double &period, std::string &name) {
      ++opens;
      period = 0.01;
      name = "fake";
      return true;
    };
    d.queued_s = [] { return 0.005; };
    d.close = [&] { ++closes; };
    out.set_device(std::move(d));
    EXPECT_FALSE(out.is_open());
    EXPECT_DOUBLE_EQ(out.queued_s(), 0.0);
    EXPECT_TRUE(out.open());
    EXPECT_TRUE(out.open());
    EXPECT_DOUBLE_EQ(out.period_s(), 0.01);
    EXPECT_DOUBLE_EQ(out.queued_s(), 0.005);
  }
  EXPECT_EQ(opens, 1);
  EXPECT_EQ(closes, 1);
}

TEST(MediaOutput, ADeviceThatWillNotOpenIsTriedAgain) {
  cf::media_output out(kRate, 1, "room_media_client_test");
  int tries = 0;
  cf::media_output::device d;
  d.open = [&](cvc::voice_mixer &, double &, std::string &) { return ++tries > 1; };
  out.set_device(std::move(d));
  EXPECT_FALSE(out.open());
  EXPECT_TRUE(out.open());
  EXPECT_EQ(tries, 2);
}

} // namespace
