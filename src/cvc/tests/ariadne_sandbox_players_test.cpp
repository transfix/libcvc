/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// ariadne_sandbox_players_test — a sandboxed application's players, their media decoded in its own
// process and presented in the shell (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d-7b). A real
// ari-sandbox-test plays its scripted feed (src/ari-sandbox/main.cpp), so this needs no FFmpeg:
// the shell's feed opens a file there, takes its pictures and sound within its credit, seeks,
// gives it a new box, refuses what does not fit, fails when the process stops, and is refused by
// a process with no players.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cvc/ariadne/media_player.h>
#include <cvc/ariadne/sandbox_players.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_readers.h>
#include <cvc/core/app.h>
#include <cvc/core/process.h>
#include <gtest/gtest.h>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace ca = cvc::ariadne;
namespace am = cvc::ariadne::media;
using namespace std::chrono_literals;

namespace {

ca::SandboxOptions test_options() {
  ca::SandboxOptions o;
  o.binary = cvc::process::self_path().parent_path() / "ari-sandbox-test";
#if defined(_WIN32)
  o.binary += ".exe";
#endif
  return o;
}

bool contains(const std::string &s, const std::string &part) {
  return s.find(part) != std::string::npos;
}

am::FeedOptions box(int w, int h, bool video = true, bool audio = true) {
  am::FeedOptions o;
  o.video = video;
  o.audio = audio;
  o.box_w = w;
  o.box_h = h;
  return o;
}

// What a feed gave, stepped to its end (or for `seconds`).
struct Played {
  std::vector<am::FeedPicture> pictures;
  std::uint64_t frames = 0; // of sound
  double first_sound = -1.0;
  bool ended = false;
  std::string failure;
};

Played play(am::MediaFeed &f, double drop_before = 0.0, double seconds = 30.0) {
  Played out;
  const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  while (std::chrono::steady_clock::now() < end) {
    std::vector<am::FeedPicture> pictures;
    std::vector<am::FeedSound> sound;
    const bool more = f.step(pictures, sound, drop_before);
    for (am::FeedPicture &p : pictures)
      out.pictures.push_back(std::move(p));
    for (const am::FeedSound &s : sound) {
      if (out.first_sound < 0.0)
        out.first_sound = s.pts;
      out.frames += s.samples.size() / am::kFeedChannels;
    }
    if (!more) {
      out.ended = true;
      break;
    }
  }
  out.failure = f.failure();
  return out;
}

struct Players : ::testing::Test {
  std::unique_ptr<ca::SandboxLauncher> launcher;
  std::shared_ptr<ca::SandboxProcess> p;
  std::shared_ptr<ca::SandboxDecodeRoute> decodes;
  std::shared_ptr<ca::SandboxPlayerRoute> route;

  void SetUp() override {
    launcher = std::make_unique<ca::SandboxLauncher>(test_options());
    p = launcher->start("player");
    ASSERT_TRUE(p && p->wait(ca::SandboxState::running, 60.0)) << (p ? p->reason() : "");
    decodes = std::make_shared<ca::SandboxDecodeRoute>();
    decodes->set_process(p);
    route = std::make_shared<ca::SandboxPlayerRoute>(decodes);
    route->set_process(p);
  }
  void TearDown() override {
    if (HasFailure() && p) // what the process said, when a case failed
      for (const std::string &line : p->log())
        std::cerr << "ari-sandbox-test: " << line << "\n";
    route.reset();
    decodes.reset();
    p.reset();
    launcher.reset();
  }
  // A feed opened on `script`, or null with why.
  std::unique_ptr<am::MediaFeed> open(const std::string &script, const am::FeedOptions &o,
                                      am::FeedOpened &opened, std::string &why) {
    std::unique_ptr<am::MediaFeed> f = route->feed();
    if (!f->open(script, o, opened, why))
      return nullptr;
    return f;
  }
};

} // namespace

TEST_F(Players, ItsHelloNamesPlayers) {
  const std::vector<std::string> caps = p->hello().capabilities;
  EXPECT_NE(std::find(caps.begin(), caps.end(), ca::kSandboxPlayersCapability), caps.end());
}

// The process decodes, the shell takes the pictures and the sound in order: all of them, each fit
// to the box, with the sound's time.
TEST_F(Players, AFeedPlaysWhatTheProcessDecodes) {
  am::FeedOpened opened;
  std::string why;
  auto f = open("test-feed duration=2 fps=25", box(64, 36), opened, why);
  ASSERT_TRUE(f) << why;
  EXPECT_DOUBLE_EQ(opened.duration, 2.0);
  EXPECT_TRUE(opened.video);
  EXPECT_TRUE(opened.audio);
  const Played got = play(*f);
  EXPECT_TRUE(got.ended);
  EXPECT_EQ(got.failure, "");
  ASSERT_EQ(got.pictures.size(), 50u);
  for (std::size_t i = 0; i < got.pictures.size(); ++i) {
    const am::FeedPicture &pic = got.pictures[i];
    EXPECT_EQ(pic.image.width(), 64);
    EXPECT_EQ(pic.image.height(), 36);
    EXPECT_NEAR(pic.pts, static_cast<double>(i) / 25.0, 1e-9);
    EXPECT_EQ(pic.image.data()[0], static_cast<unsigned char>(i)) << "its frame, in order";
    EXPECT_EQ(pic.image.data()[3], 0xff);
  }
  EXPECT_EQ(got.frames, 2u * am::kFeedRate) << "2 s of sound";
  EXPECT_DOUBLE_EQ(got.first_sound, 0.0);
  const ca::SandboxPlayerStats s = route->stats();
  EXPECT_EQ(s.opened, 1u);
  EXPECT_EQ(s.pictures, 50u);
  EXPECT_EQ(s.refused, 0u);
  EXPECT_LE(s.most_pictures, static_cast<std::uint64_t>(ca::kSandboxPlayerPictures));
  EXPECT_LE(s.most_sound, ca::kSandboxPlayerSound);
}

// 4.6's caps: what the shell has not taken holds the process back, at 6 pictures; taking some lets
// more come.
TEST_F(Players, TheProcessSendsNoMoreThanItsCredit) {
  // What came, once the process has sent all its credit allows (a slow machine's process may take
  // a while), and a while longer, to see nothing more comes.
  const auto settled = [&](auto pred) {
    const auto end = std::chrono::steady_clock::now() + 30s;
    while (!pred() && std::chrono::steady_clock::now() < end)
      std::this_thread::sleep_for(5ms);
    const bool ok = pred();
    std::this_thread::sleep_for(300ms);
    return ok;
  };
  am::FeedOpened opened;
  std::string why;
  auto f = open("test-feed duration=4 fps=25", box(64, 36), opened, why);
  ASSERT_TRUE(f) << why;
  const std::uint64_t window = ca::kSandboxPlayerPictures;
  ASSERT_TRUE(settled([&] { return route->stats().pictures >= window; }));
  EXPECT_EQ(route->stats().pictures, window) << "its credit's 6, and no more";
  std::vector<am::FeedPicture> pictures;
  std::vector<am::FeedSound> sound;
  ASSERT_TRUE(f->step(pictures, sound, 0.0));
  EXPECT_EQ(pictures.size(), static_cast<std::size_t>(window));
  ASSERT_TRUE(settled([&] { return route->stats().pictures >= 2 * window; }));
  EXPECT_EQ(route->stats().pictures, 2 * window) << "6 more once the shell took 6, and no more";
  // Sound only: a second of it, then it waits.
  auto g = open("test-feed duration=4 fps=25 video=0", box(64, 36), opened, why);
  ASSERT_TRUE(g) << why;
  ASSERT_TRUE(settled([&] { return route->stats().most_sound >= ca::kSandboxPlayerSound; }));
  EXPECT_EQ(route->stats().most_sound, ca::kSandboxPlayerSound);
  EXPECT_EQ(route->stats().refused, 0u);
}

TEST_F(Players, ASeekDropsWhatCameBefore) {
  am::FeedOpened opened;
  std::string why;
  auto f = open("test-feed duration=2 fps=25", box(64, 36), opened, why);
  ASSERT_TRUE(f) << why;
  std::vector<am::FeedPicture> pictures;
  std::vector<am::FeedSound> sound;
  for (int i = 0; i < 5; ++i)
    f->step(pictures, sound, 0.0);
  f->seek(1.5);
  const Played got = play(*f, 1.5);
  EXPECT_TRUE(got.ended) << got.failure;
  ASSERT_FALSE(got.pictures.empty());
  for (const am::FeedPicture &pic : got.pictures)
    EXPECT_GE(pic.pts, 1.45) << "nothing from before the seek";
  EXPECT_NEAR(got.pictures.front().pts, 1.48, 1e-9);
  EXPECT_EQ(got.pictures.size(), 13u);
  EXPECT_NEAR(static_cast<double>(got.frames) / am::kFeedRate, 0.52, 1e-9);
  f->seek(0.0); // and again, from the start
  EXPECT_EQ(play(*f).pictures.size(), 50u);
}

TEST_F(Players, ANewBoxReachesTheProcess) {
  am::FeedOpened opened;
  std::string why;
  auto f = open("test-feed duration=2 fps=25", box(64, 36), opened, why);
  ASSERT_TRUE(f) << why;
  f->set_box(32, 18);
  const Played got = play(*f);
  ASSERT_FALSE(got.pictures.empty());
  for (const am::FeedPicture &pic : got.pictures)
    EXPECT_LE(pic.image.width(), 64);
  EXPECT_EQ(got.pictures.back().image.width(), 32);
  EXPECT_EQ(got.pictures.back().image.height(), 18);
  EXPECT_EQ(route->stats().refused, 0u) << "the old box's pictures on their way are taken";
}

// What the process's decoder says, the widget says.
TEST_F(Players, AnOpenThatFailsSaysWhy) {
  am::FeedOpened opened;
  std::string why;
  EXPECT_FALSE(open("test-feed fail=no decoder for VP9 here", box(64, 36), opened, why));
  EXPECT_EQ(why, "no decoder for VP9 here");
  EXPECT_FALSE(open("not media at all", box(64, 36), opened, why));
  EXPECT_EQ(why, "not a test feed");
  EXPECT_EQ(route->players(), 0u);
  EXPECT_TRUE(p->ping(10.0)) << "and it goes on";
}

// A picture larger than the box it was asked for is refused: that player fails, saying why; the
// process and its other players go on. It fails at play, though the picture may be refused before
// open() returns: the process sends it right after player.opened, which alone decides open().
TEST_F(Players, APictureLargerThanItsBoxFailsThatPlayerOnly) {
  am::FeedOpened opened;
  std::string why;
  auto bad = open("test-feed big=1", box(64, 36), opened, why);
  ASSERT_TRUE(bad) << why;
  auto good = open("test-feed duration=1", box(64, 36), opened, why);
  ASSERT_TRUE(good) << why;
  const Played b = play(*bad);
  EXPECT_TRUE(b.pictures.empty());
  EXPECT_TRUE(contains(b.failure, "its sandbox process sent a 128x72 picture for a box of 64x36"))
      << b.failure;
  EXPECT_EQ(route->stats().refused, 1u);
  const Played g = play(*good);
  EXPECT_EQ(g.failure, "");
  EXPECT_EQ(g.pictures.size(), 25u);
  EXPECT_EQ(p->state(), ca::SandboxState::running);
}

TEST_F(Players, ItsPlayersFailWhenItsProcessStops) {
  am::FeedOpened opened;
  std::string why;
  auto f = open("test-feed duration=2 crash_at=0.5", box(64, 36), opened, why);
  ASSERT_TRUE(f) << why;
  const Played got = play(*f);
  EXPECT_TRUE(got.ended);
  EXPECT_TRUE(contains(got.failure, "its sandbox process stopped")) << got.failure;
  EXPECT_LE(got.pictures.size(), 13u);
  // A feed asked of it now fails to open, saying so.
  auto g = route->feed();
  EXPECT_FALSE(g->open("test-feed", box(64, 36), opened, why));
  EXPECT_EQ(why, "its sandbox process is not running");
}

TEST_F(Players, ItsPlayersFailWhenTheShellLetsItsProcessGo) {
  am::FeedOpened opened;
  std::string why;
  auto f = open("test-feed duration=4", box(64, 36), opened, why);
  ASSERT_TRUE(f) << why;
  route->set_process(nullptr);
  const Played got = play(*f);
  EXPECT_EQ(got.failure, "its sandbox process stopped");
}

// A player that goes while the process's decoder waits: its step returns at once, and the process
// lets it go (its feed cancelled) and answers on.
TEST_F(Players, APlayerThatGoesWhileItsDecoderWaits) {
  am::FeedOpened opened;
  std::string why;
  auto f = open("test-feed hang=1", box(64, 36), opened, why);
  ASSERT_TRUE(f) << why;
  std::vector<am::FeedPicture> pictures;
  std::vector<am::FeedSound> sound;
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_TRUE(f->step(pictures, sound, 0.0)) << "nothing yet, but more to come";
  EXPECT_LT(std::chrono::steady_clock::now() - t0, 2s);
  f->cancel();
  EXPECT_FALSE(f->step(pictures, sound, 0.0)) << "cancelled";
  f.reset();
  EXPECT_EQ(route->players(), 0u);
  EXPECT_TRUE(p->ping(10.0));
  auto g = open("test-feed duration=1", box(64, 36), opened, why);
  ASSERT_TRUE(g) << why;
  EXPECT_EQ(play(*g).pictures.size(), 25u);
}

TEST_F(Players, AtMostSixteenPlayersAtOnce) {
  am::FeedOpened opened;
  std::string why;
  std::vector<std::unique_ptr<am::MediaFeed>> feeds;
  for (std::size_t i = 0; i < ca::kSandboxPlayersMax; ++i) {
    feeds.push_back(open("test-feed duration=1", box(16, 16), opened, why));
    ASSERT_TRUE(feeds.back()) << i << ": " << why;
  }
  EXPECT_FALSE(open("test-feed duration=1", box(16, 16), opened, why));
  EXPECT_EQ(why, "more than 16 players in its sandbox process");
  feeds.pop_back();
  EXPECT_TRUE(open("test-feed duration=1", box(16, 16), opened, why)) << why;
}

// Its players' threads write to its pipe at once, each picture far past what one write puts out;
// each frame still goes out whole, so the shell reads them all and its process goes on.
TEST_F(Players, PlayersAtOnceSendWholeFrames) {
  am::FeedOpened opened;
  std::string why;
  std::vector<std::unique_ptr<am::MediaFeed>> feeds;
  for (int i = 0; i < 8; ++i) {
    feeds.push_back(open("test-feed duration=1 fps=25", box(320, 180), opened, why));
    ASSERT_TRUE(feeds.back()) << i << ": " << why;
  }
  std::vector<Played> got(feeds.size());
  std::vector<std::thread> presenters;
  for (std::size_t i = 0; i < feeds.size(); ++i)
    presenters.emplace_back([&, i] { got[i] = play(*feeds[i]); });
  for (std::thread &t : presenters)
    t.join();
  for (std::size_t i = 0; i < got.size(); ++i) {
    EXPECT_EQ(got[i].failure, "") << i;
    EXPECT_EQ(got[i].pictures.size(), 25u) << i;
  }
  EXPECT_EQ(route->stats().refused, 0u) << route->stats().last_refusal;
  EXPECT_EQ(p->state(), ca::SandboxState::running) << p->reason();
}

// An audio: widget asks for no pictures, and none come.
TEST_F(Players, AnAudioWidgetsFeedHasNoPictures) {
  am::FeedOpened opened;
  std::string why;
  auto f = open("test-feed duration=1", box(0, 0, false, true), opened, why);
  ASSERT_TRUE(f) << why;
  EXPECT_FALSE(opened.video);
  const Played got = play(*f);
  EXPECT_TRUE(got.pictures.empty());
  EXPECT_EQ(got.frames, static_cast<std::uint64_t>(am::kFeedRate));
}

TEST_F(Players, MessagesForAPlayerItDoesNotHaveAreDroppedAndOnesThatNameNoneRefused) {
  namespace se = cvc::state_exec;
  std::string why;
  EXPECT_TRUE(route->take("player.end",
                          se::make_dict({{"k", se::value_t(std::string("player.end"))},
                                         {"id", se::value_t(std::int64_t{999})},
                                         {"epoch", se::value_t(std::int64_t{0})}}),
                          why));
  EXPECT_FALSE(route->take("player.end",
                           se::make_dict({{"k", se::value_t(std::string("player.end"))}}), why));
  EXPECT_EQ(why, "a player.end that names no player");
}

// No process, or one with no players (ari-sandbox: SH17-Q17's variant without FFmpeg), and the
// feed's open says so: the media is never decoded in the shell instead.
TEST(PlayersNoProcess, NoProcessOrOneWithNoPlayers) {
  am::FeedOpened opened;
  std::string why;
  auto decodes = std::make_shared<ca::SandboxDecodeRoute>();
  auto route = std::make_shared<ca::SandboxPlayerRoute>(decodes);
  EXPECT_FALSE(route->feed()->open("test-feed", box(64, 36), opened, why));
  EXPECT_EQ(why, "its sandbox process is not running");
  const am::FeedRoute gone = [&] {
    auto r = std::make_shared<ca::SandboxPlayerRoute>(decodes);
    return ca::SandboxPlayerRoute::route_of(r);
  }();
  EXPECT_FALSE(gone()->open("test-feed", box(64, 36), opened, why));
  EXPECT_EQ(why, "its sandbox process is not running");

  ca::SandboxLauncher launcher; // ari-sandbox, beside libcvc
  const auto plain = launcher.start("plain");
  ASSERT_TRUE(plain && plain->wait(ca::SandboxState::running, 60.0))
      << (plain ? plain->reason() : "");
  decodes->set_process(plain);
  route->set_process(plain);
  EXPECT_FALSE(route->feed()->open("test-feed", box(64, 36), opened, why));
  EXPECT_EQ(why, "its sandbox process plays no media (its Hello names no players)");
}

// make_player gives a widget's player the route of the innermost scope it is or is under, which the
// Runtime sets as a mount's process starts (SH17d-7b): a factory sees it in PlayerSource::feed.
TEST(PlayerRoutes, AWidgetsPlayerGetsItsScopesRoute) {
  cvc::app app;
  std::vector<std::pair<std::string, bool>> made; // scope, routed
  am::register_player_factory(app, [&](const am::PlayerSource &src) {
    made.emplace_back(src.scope, static_cast<bool>(src.feed));
    return std::unique_ptr<am::Player>();
  });
  int asked = 0;
  am::set_player_route(app, "ui.shell.includes.boxed", [&asked] {
    ++asked;
    return std::unique_ptr<am::MediaFeed>();
  });
  for (const std::string scope : {"ui.shell.includes.boxed", "ui.shell.includes.boxed.includes.x",
                                  "ui.shell.includes.boxedx", "ui.shell", ""}) {
    am::PlayerSource src;
    src.uri = "file://a.webm";
    src.scope = scope;
    am::make_player(app, src);
  }
  ASSERT_EQ(made.size(), 5u);
  EXPECT_TRUE(made[0].second) << "its own scope";
  EXPECT_TRUE(made[1].second) << "a document it mounts runs where it does";
  EXPECT_FALSE(made[2].second) << "another scope that only starts the same";
  EXPECT_FALSE(made[3].second);
  EXPECT_FALSE(made[4].second);
  EXPECT_TRUE(static_cast<bool>(am::player_route(app, "ui.shell.includes.boxed.a")));
  am::set_player_route(app, "ui.shell.includes.boxed", am::FeedRoute());
  EXPECT_FALSE(static_cast<bool>(am::player_route(app, "ui.shell.includes.boxed")))
      << "an empty route forgets it";
  EXPECT_EQ(asked, 0) << "make_player passes the route on; the factory makes the feed";
}
