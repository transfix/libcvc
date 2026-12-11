/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// ariadne_sandbox_buffers_test: buffers that a sandbox process and the shell hand each other in
// chunks (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d). A buffer is offered and named by a ref;
// the taker checks the ref's size first, pulls the chunks at its own pace, checks each against its
// digest, and a typed buffer as a whole against its codec's check. Most cases fetch the chunks
// straight from the other end; the last runs them across two pipe transports back to back.

#include <algorithm>
#include <atomic>
#include <boost/any.hpp>
#include <chrono>
#include <cvc/ariadne/sandbox_buffers.h>
#include <cvc/core/app.h>
#include <cvc/geometry/contours.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/image/image.h>
#include <cvc/state/state_blob_store.h>
#include <cvc/state/state_codec_registry.h>
#include <cvc/state/state_transport_pipe.h>
#include <cvc/state/state_volume_codec.h>
#include <cvc/volume/point_classes.h>
#include <cvc/volume/volume.h>
#include <deque>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ar = cvc::ariadne;
namespace se = cvc::state_exec;

namespace {

std::shared_ptr<const std::string> shared(std::string s) {
  return std::make_shared<const std::string>(std::move(s));
}

// `n` bytes no two of whose chunks are alike.
std::string pattern(std::size_t n) {
  std::string s(n, '\0');
  for (std::size_t i = 0; i < n; ++i)
    s[i] = static_cast<char>((i * 131u + i / 4099u) & 0xffu);
  return s;
}

std::string as_string(const std::vector<unsigned char> &b) {
  return std::string(b.begin(), b.end());
}

// Two ends whose chunks are fetched straight from each other. `asked` counts the chunks asked
// for; `tamper` may change a chunk on its way to the shell.
struct Ends {
  std::atomic<int> asked{0};
  std::function<void(std::vector<unsigned char> &)> tamper;
  std::unique_ptr<ar::SandboxBuffers> child, shell;

  explicit Ends(std::uint64_t offered_max = ar::kSandboxOfferedMax) {
    child = std::make_unique<ar::SandboxBuffers>(
        [this](const std::string &d, std::vector<unsigned char> &out) {
          ++asked;
          return shell->chunk(d, out);
        },
        offered_max);
    shell = std::make_unique<ar::SandboxBuffers>(
        [this](const std::string &d, std::vector<unsigned char> &out) {
          ++asked;
          if (!child->chunk(d, out))
            return false;
          if (tamper)
            tamper(out);
          return true;
        },
        offered_max);
  }
};

// What the child offered, pulled by the shell with the sandbox's caps: "" and `out`, or why not.
std::string pull(Ends &e, const ar::SandboxBufferRef &ref, std::string &out,
                 std::uint64_t max_bytes = std::uint64_t{1} << 40) {
  std::string why;
  return e.shell->pull(ref, max_bytes, cvc::sandbox_buffer_caps(), out, why) ? std::string() : why;
}

ar::SandboxBufferRef offer(ar::SandboxBuffers &b, const std::string &type, std::string bytes) {
  ar::SandboxBufferRef ref;
  std::string why;
  EXPECT_TRUE(b.offer(type, shared(std::move(bytes)), ref, why)) << why;
  return ref;
}

} // namespace

TEST(SandboxBuffers, ABufferCrossesInChunksAndArrivesTheSame) {
  const std::size_t sizes[] = {0,
                               1,
                               ar::kSandboxChunk - 1,
                               ar::kSandboxChunk,
                               ar::kSandboxChunk + 1,
                               ar::kSandboxChunk * 5 / 2};
  for (const std::size_t n : sizes) {
    SCOPED_TRACE(n);
    Ends e;
    const std::string bytes = pattern(n);
    const ar::SandboxBufferRef ref = offer(*e.child, ar::kSandboxBytes, bytes);
    const std::size_t chunks = (n + ar::kSandboxChunk - 1) / ar::kSandboxChunk;
    EXPECT_EQ(ref.chunks.size(), chunks);
    EXPECT_EQ(ref.size, n);
    EXPECT_EQ(e.child->offered_bytes(), n);

    // The ref crosses as a control message's map, and comes back as it went.
    ar::SandboxBufferRef back;
    std::string why;
    ASSERT_TRUE(ar::SandboxBufferRef::from_value(ref.to_value(), back, why)) << why;
    EXPECT_EQ(back.id, ref.id);
    EXPECT_EQ(back.type, ref.type);
    EXPECT_EQ(back.size, ref.size);
    EXPECT_EQ(back.chunks, ref.chunks);

    std::string got;
    EXPECT_EQ(pull(e, back, got), "");
    EXPECT_EQ(got, bytes);
    EXPECT_EQ(e.asked.load(), static_cast<int>(chunks));
    EXPECT_EQ(e.shell->stats().pulled, 1u);
    EXPECT_EQ(e.shell->stats().bytes_pulled, n);
    EXPECT_EQ(e.child->stats().chunks_sent, chunks);

    e.child->release(ref.id); // the shell has it
    EXPECT_EQ(e.child->offered_bytes(), 0u);
    EXPECT_EQ(e.child->offered_count(), 0u);
    std::vector<unsigned char> none;
    for (const std::string &d : ref.chunks)
      EXPECT_FALSE(e.child->chunk(d, none));
  }
}

TEST(SandboxBuffers, EachKindCrossesAndPassesItsCheck) {
  cvc::app app;
  cvc::state_codec_registry reg;
  cvc::register_volume_geometry_codecs(app, reg);

  cvc::dimension d;
  d.xdim = 70;
  d.ydim = 80;
  d.zdim = 90; // 504000 floats: two chunks
  cvc::volume vol(app, d, cvc::Float);
  cvc::geometry tri(app);
  tri.points() = {{{0, 0, 0}}, {{1, 0, 0}}, {{0, 1, 0}}};
  tri.tris().push_back({{0, 1, 2}});
  cvc::point_classes pcs;
  pcs.add("seeds", 1, 2, 3);
  cvc::contour_stack stack;
  stack.add(4, "a", {0, 0, 1, 0, 0, 1});
  const std::pair<std::string, boost::any> kinds[] = {
      {"cvc::volume", boost::any(vol)},
      {"cvc::geometry", boost::any(tri)},
      {"cvc::image",
       boost::any(cvc::image(4, 3, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8))},
      {"cvc::point_classes", boost::any(pcs)},
      {"cvc::contour_stack", boost::any(stack)},
      {"cvc::height_field", boost::any(cvc::height_field(2, 3, 0, 0, 1, 1))},
  };
  for (const auto &[type, v] : kinds) {
    SCOPED_TRACE(type);
    Ends e;
    const std::vector<unsigned char> b = reg.encode(type, v);
    const ar::SandboxBufferRef ref = offer(*e.child, type, as_string(b));
    std::string got;
    EXPECT_EQ(pull(e, ref, got), "");
    EXPECT_EQ(got, as_string(b));
    EXPECT_NO_THROW(reg.decode(type, std::vector<unsigned char>(got.begin(), got.end())));
  }
}

// The taker refuses a buffer past what it may take, and one of a type it has no check for, before
// it asks for a single chunk.
TEST(SandboxBuffers, TheSizeAndTypeAreRefusedBeforeAnyChunkIsAsked) {
  Ends e;
  const ar::SandboxBufferRef big = offer(*e.child, ar::kSandboxBytes, pattern(3u << 20));
  std::string got;
  EXPECT_EQ(pull(e, big, got, 2u << 20),
            "a buffer of 3145728 bytes, past the 2097152 bytes that may be taken");
  const ar::SandboxBufferRef odd = offer(*e.child, "cvc::state", "x");
  EXPECT_EQ(pull(e, odd, got), "a buffer of a type the shell does not take ('cvc::state')");
  EXPECT_EQ(e.asked.load(), 0);
  EXPECT_EQ(e.shell->stats().refused, 2u);
  EXPECT_EQ(got, "");
}

TEST(SandboxBuffers, AChunkThatIsNotWhatItsDigestNamesIsRefused) {
  {
    Ends e;
    const ar::SandboxBufferRef ref = offer(*e.child, ar::kSandboxBytes, pattern(3u << 20));
    int n = 0;
    e.tamper = [&n](std::vector<unsigned char> &c) {
      if (++n == 2)
        c[100] ^= 1;
    };
    std::string got;
    EXPECT_EQ(pull(e, ref, got), "chunk 2 of 3 does not match its digest");
    EXPECT_EQ(e.asked.load(), 2) << "it stops at the first bad chunk";
  }
  {
    Ends e;
    const ar::SandboxBufferRef ref = offer(*e.child, ar::kSandboxBytes, "four");
    e.tamper = [](std::vector<unsigned char> &c) { c.pop_back(); };
    std::string got;
    EXPECT_EQ(pull(e, ref, got), "chunk 1 of 1 is 3 bytes, not 4 bytes");
  }
  {
    Ends e;
    const ar::SandboxBufferRef ref = offer(*e.child, ar::kSandboxBytes, pattern(3u << 20));
    e.child->release(ref.id); // withdrawn before the shell took it
    std::string got;
    EXPECT_EQ(pull(e, ref, got), "chunk 1 of 3 did not come");
  }
}

// A typed buffer whose chunks are all as named is still checked whole before anything decodes it.
TEST(SandboxBuffers, ATypedBufferIsCheckedWholeByItsCodec) {
  cvc::app app;
  cvc::state_codec_registry reg;
  cvc::register_volume_geometry_codecs(app, reg);
  cvc::geometry bad(app);
  bad.points() = {{{0, 0, 0}}, {{1, 0, 0}}, {{0, 1, 0}}};
  bad.tris().push_back({{0, 1, 7}});
  Ends e;
  const ar::SandboxBufferRef ref =
      offer(*e.child, "cvc::geometry", as_string(reg.encode("cvc::geometry", boost::any(bad))));
  std::string got;
  EXPECT_EQ(pull(e, ref, got), "an index out of range (triangle 0 names vertex 7 of 3)");

  // Strict, as the sandbox's checks are: a byte after the body.
  cvc::point_classes pcs;
  pcs.add("a", 1, 1, 1);
  std::string extra = as_string(reg.encode("cvc::point_classes", boost::any(pcs))) + "!";
  const ar::SandboxBufferRef more = offer(*e.child, "cvc::point_classes", extra);
  EXPECT_EQ(pull(e, more, got), "1 bytes after its body");
}

TEST(SandboxBuffers, AMalformedRefIsRefused) {
  ar::SandboxBufferRef good;
  good.id = 3;
  good.type = "bytes";
  good.size = ar::kSandboxChunk + 1;
  good.chunks = {std::string(64, 'a'), std::string(64, 'b')};
  ar::SandboxBufferRef out;
  std::string why;
  ASSERT_TRUE(ar::SandboxBufferRef::from_value(good.to_value(), out, why)) << why;

  const auto refused = [&](const se::value_t &v) {
    ar::SandboxBufferRef r;
    std::string w;
    EXPECT_FALSE(ar::SandboxBufferRef::from_value(v, r, w));
    return w;
  };
  EXPECT_EQ(refused(se::value_t(std::string("bytes"))), "a buffer that is not named by a map");
  ar::SandboxBufferRef r = good;
  r.id = 0;
  EXPECT_EQ(refused(r.to_value()), "a malformed buffer (its id, type, size or chunks)");
  r = good;
  r.type = std::string(65, 't');
  EXPECT_EQ(refused(r.to_value()), "a malformed buffer (its id, type, size or chunks)");
  r = good;
  r.chunks.pop_back();
  EXPECT_EQ(refused(r.to_value()), "a buffer of 1048577 bytes named in 1 chunks, not 2");
  r = good;
  r.chunks[1] = std::string(64, 'B');
  EXPECT_EQ(refused(r.to_value()), "a buffer with a chunk digest that is not a sha256");
  r = good;
  r.chunks[0] = "abc";
  EXPECT_EQ(refused(r.to_value()), "a buffer with a chunk digest that is not a sha256");
  EXPECT_EQ(refused(se::make_dict({{"id", se::value_t(std::int64_t{1})},
                                   {"type", se::value_t(std::string("bytes"))},
                                   {"size", se::value_t(std::int64_t{-1})},
                                   {"chunks", se::make_list()}})),
            "a malformed buffer (its id, type, size or chunks)");
}

// 4.6: at most 64 MiB waits on offer, or less when the memory cap leaves less.
TEST(SandboxBuffers, WhatWaitsOnOfferIsBounded) {
  EXPECT_EQ(ar::kSandboxOfferedMax, std::uint64_t{64} << 20);
  ar::SandboxBuffers b(nullptr, 3u << 20);
  ar::SandboxBufferRef first, second;
  std::string why;
  ASSERT_TRUE(b.offer("bytes", shared(pattern(2u << 20)), first, why)) << why;
  EXPECT_FALSE(b.offer("bytes", shared(pattern(2u << 20)), second, why));
  EXPECT_EQ(why, "a buffer of 2097152 bytes with 2097152 bytes waiting for the other side already, "
                 "past the 3145728 bytes that may wait");
  b.release(first.id);
  EXPECT_TRUE(b.offer("bytes", shared(pattern(2u << 20)), second, why)) << why;
  b.release(second.id);

  b.set_offered_max(1u << 20); // the memory cap left less
  EXPECT_FALSE(b.offer("bytes", shared(pattern(2u << 20)), second, why));
  b.set_offered_max(std::uint64_t{1} << 40); // never past what it was made with
  EXPECT_FALSE(b.offer("bytes", shared(pattern(4u << 20)), second, why));
  EXPECT_TRUE(b.offer("bytes", shared(pattern(3u << 20)), second, why)) << why;
  EXPECT_FALSE(b.offer("", shared("x"), second, why));
}

// The same bytes offered twice share their chunks' digests, and each offer is released alone.
TEST(SandboxBuffers, TwoOffersOfTheSameBytesAreReleasedApart) {
  ar::SandboxBuffers b(nullptr);
  const ar::SandboxBufferRef one = offer(b, "bytes", pattern(1000));
  const ar::SandboxBufferRef two = offer(b, "bytes", pattern(1000));
  EXPECT_NE(one.id, two.id);
  EXPECT_EQ(one.chunks, two.chunks);
  std::vector<unsigned char> c;
  b.release(one.id);
  EXPECT_TRUE(b.chunk(two.chunks[0], c));
  EXPECT_EQ(c.size(), 1000u);
  b.release(two.id);
  EXPECT_FALSE(b.chunk(two.chunks[0], c));
}

// The process stopped: a pull ends at its next chunk, and what was on offer goes.
TEST(SandboxBuffers, StopEndsAPullAndDropsWhatWasOnOffer) {
  Ends e;
  const ar::SandboxBufferRef ref = offer(*e.child, ar::kSandboxBytes, pattern(3u << 20));
  e.tamper = [&e](std::vector<unsigned char> &) { e.shell->stop(); };
  std::string got;
  EXPECT_EQ(pull(e, ref, got), "it stopped");
  EXPECT_EQ(e.asked.load(), 1);
  EXPECT_TRUE(e.shell->stopped());
  EXPECT_EQ(pull(e, ref, got), "it stopped");

  e.child->stop();
  EXPECT_EQ(e.child->offered_count(), 0u);
  ar::SandboxBufferRef again;
  std::string why;
  EXPECT_FALSE(e.child->offer("bytes", shared("x"), again, why));
  EXPECT_EQ(why, "it stopped");
}

// Across two pipe transports back to back: each end answers the other's chunk requests from its
// buffers on offer, and no frame comes near the pipe's 4 MiB.
TEST(SandboxBuffers, BuffersCrossAPipeBothWays) {
  std::mutex mu;
  std::deque<std::string> to_shell, to_child;
  std::size_t largest = 0;
  const auto queue = [&](std::deque<std::string> &q) {
    return [&mu, &q, &largest](std::string f) {
      std::lock_guard<std::mutex> l(mu);
      largest = std::max(largest, f.size());
      q.push_back(std::move(f));
      return true;
    };
  };
  cvc::state_transport_pipe shell_end("shell", "c", queue(to_child));
  cvc::state_transport_pipe child_end("child", "c", queue(to_shell));
  const auto fetch_from = [](cvc::state_transport_pipe &t) {
    return [&t](const std::string &d, std::vector<unsigned char> &out) {
      return t.fetch_chunk(
          d, [&out](const std::string &, const std::vector<unsigned char> &b) { out = b; });
    };
  };
  ar::SandboxBuffers shell(fetch_from(shell_end)), child(fetch_from(child_end));
  shell_end.set_chunk_source([&shell](const std::string &d, std::vector<unsigned char> &out) {
    return shell.chunk(d, out);
  });
  child_end.set_chunk_source([&child](const std::string &d, std::vector<unsigned char> &out) {
    return child.chunk(d, out);
  });

  std::atomic<bool> stop{false};
  std::thread reader([&] { // the pipe's reader: a pull waits for answers this thread delivers
    while (!stop) {
      std::string f;
      bool for_child = false;
      {
        std::lock_guard<std::mutex> l(mu);
        if (!to_child.empty()) {
          f = std::move(to_child.front());
          to_child.pop_front();
          for_child = true;
        } else if (!to_shell.empty()) {
          f = std::move(to_shell.front());
          to_shell.pop_front();
        }
      }
      if (f.empty())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      else
        (for_child ? child_end : shell_end).feed(f.data(), f.size());
    }
  });
  cvc::state_pipe_hello hs, hc;
  hs.node_id = "shell";
  hs.cluster_id = hc.cluster_id = "c";
  hc.node_id = "child";
  shell_end.send_hello(hs);
  child_end.send_hello(hc);
  for (int i = 0; i < 2000 && !(shell_end.have_peer_hello() && child_end.have_peer_hello()); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));

  // What the child decoded, to the shell; a file's bytes, to the child.
  const std::string decoded = pattern(ar::kSandboxChunk * 5 / 2);
  const ar::SandboxBufferRef up = offer(child, ar::kSandboxBytes, decoded);
  std::string at_shell, why;
  EXPECT_TRUE(shell.pull(up, std::uint64_t{1} << 30, cvc::sandbox_buffer_caps(), at_shell, why))
      << why;
  const std::string file = pattern(ar::kSandboxChunk * 3 / 2 + 7);
  const ar::SandboxBufferRef down = offer(shell, ar::kSandboxBytes, file);
  std::string at_child;
  EXPECT_TRUE(child.pull(down, std::uint64_t{1} << 30, cvc::sandbox_buffer_caps(), at_child, why))
      << why;
  stop = true;
  reader.join();

  EXPECT_EQ(at_shell, decoded);
  EXPECT_EQ(at_child, file);
  EXPECT_EQ(child.stats().chunks_sent, 3u);
  EXPECT_EQ(shell.stats().chunks_sent, 2u);
  EXPECT_LT(largest, cvc::state_transport_pipe::kFrameMax / 2) << "a chunk is a quarter of a frame";
  EXPECT_EQ(shell_end.frames_unsent() + child_end.frames_unsent(), 0u);
}
