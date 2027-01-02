// Unit tests for cvc::text — UTF-8 codepoint iteration + display width (§17).
// Byte sequences are written with \x escapes so the test is independent of the
// source file's encoding.

#include <cvc/core/text.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

using namespace cvc;

namespace {
// Handy UTF-8 byte strings.
const std::string kCafe = "caf\xC3\xA9";                             // "café" (é = U+00E9)
const std::string kNihongo = "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E"; // "日本語"
const std::string kEuro = "\xE2\x82\xAC";                            // "€" (U+20AC)
const std::string kGrin = "\xF0\x9F\x98\x80";                        // "😀" (U+1F600)
const std::string kCombining = "e\xCC\x81";                          // "e" + U+0301 combining acute
} // namespace

TEST(CvcText, DecodeAscii) {
  std::size_t p = 0;
  EXPECT_EQ(text::decode("A", p), U'A');
  EXPECT_EQ(p, 1u);
}

TEST(CvcText, DecodeMultibyte) {
  std::size_t p = 0;
  EXPECT_EQ(text::decode(kEuro, p), 0x20ACu); // 3-byte
  EXPECT_EQ(p, 3u);
  p = 0;
  EXPECT_EQ(text::decode(kGrin, p), 0x1F600u); // 4-byte
  EXPECT_EQ(p, 4u);
}

TEST(CvcText, DecodeMalformedYieldsReplacementAndAdvancesOne) {
  // A lone continuation byte.
  std::string bad = "\x80";
  std::size_t p = 0;
  EXPECT_EQ(text::decode(bad, p), text::kReplacement);
  EXPECT_EQ(p, 1u);
  // A truncated 2-byte sequence at end of string.
  std::string trunc = "\xC3";
  p = 0;
  EXPECT_EQ(text::decode(trunc, p), text::kReplacement);
  EXPECT_EQ(p, 1u);
  // An overlong encoding of '/' (0x2F) must be rejected.
  std::string overlong = "\xC0\xAF";
  p = 0;
  EXPECT_EQ(text::decode(overlong, p), text::kReplacement);
  EXPECT_EQ(p, 1u);
}

TEST(CvcText, DecodeLoopTerminatesOnGarbage) {
  std::string garbage = "\xFF\xFE\x80\x80";
  std::size_t p = 0, iters = 0;
  while (p < garbage.size()) {
    text::decode(garbage, p);
    ASSERT_LT(++iters, 100u); // must terminate
  }
  EXPECT_EQ(p, garbage.size());
}

TEST(CvcText, EncodeRoundTrip) {
  for (char32_t cp : {U'A', char32_t(0x00E9), char32_t(0x20AC), char32_t(0x1F600)}) {
    std::string s;
    text::encode(cp, s);
    std::size_t p = 0;
    EXPECT_EQ(text::decode(s, p), cp);
    EXPECT_EQ(p, s.size());
  }
  // A surrogate encodes as U+FFFD, not a broken sequence.
  std::string s;
  text::encode(0xD800, s);
  std::size_t p = 0;
  EXPECT_EQ(text::decode(s, p), text::kReplacement);
}

TEST(CvcText, CodepointWidth) {
  EXPECT_EQ(text::codepoint_width(U'A'), 1);
  EXPECT_EQ(text::codepoint_width(0x00E9), 1);  // é
  EXPECT_EQ(text::codepoint_width(0x20AC), 1);  // €
  EXPECT_EQ(text::codepoint_width(0x65E5), 2);  // 日 (CJK)
  EXPECT_EQ(text::codepoint_width(0x1F600), 2); // 😀
  EXPECT_EQ(text::codepoint_width(0x0301), 0);  // combining acute
  EXPECT_EQ(text::codepoint_width(0x200B), 0);  // zero-width space
  EXPECT_EQ(text::codepoint_width(0x09), 0);    // tab (control)
}

TEST(CvcText, DisplayWidthAndCount) {
  EXPECT_EQ(text::display_width(kCafe), 4u); // c a f é
  EXPECT_EQ(text::codepoint_count(kCafe), 4u);
  EXPECT_EQ(kCafe.size(), 5u); // é is 2 bytes

  EXPECT_EQ(text::display_width(kNihongo), 6u); // 3 wide glyphs
  EXPECT_EQ(text::codepoint_count(kNihongo), 3u);

  EXPECT_EQ(text::display_width("a" + kGrin + "b"), 4u); // 1 + 2 + 1

  EXPECT_EQ(text::display_width(kCombining), 1u); // e + combining = one column
  EXPECT_EQ(text::codepoint_count(kCombining), 2u);
}

TEST(CvcText, IsValidUtf8) {
  EXPECT_TRUE(text::is_valid_utf8(kCafe));
  EXPECT_TRUE(text::is_valid_utf8(kNihongo));
  EXPECT_TRUE(text::is_valid_utf8(""));
  EXPECT_FALSE(text::is_valid_utf8("\x80"));        // lone continuation
  EXPECT_FALSE(text::is_valid_utf8("a\xFF"));       // invalid lead
  EXPECT_FALSE(text::is_valid_utf8("\xE6\x97"));    // truncated 3-byte
  EXPECT_TRUE(text::is_valid_utf8("\xEF\xBF\xBD")); // a genuine U+FFFD is valid
}

TEST(CvcText, CodepointBoundaries) {
  // kCafe = c a f <é:2 bytes>, size 5. next from 0 → 1; prev from 5 → 3 (start of é).
  EXPECT_EQ(text::next_codepoint(kCafe, 0), 1u);
  EXPECT_EQ(text::next_codepoint(kCafe, 3), 5u); // skips the whole é
  EXPECT_EQ(text::prev_codepoint(kCafe, 5), 3u); // back to start of é
  EXPECT_EQ(text::prev_codepoint(kCafe, 4), 3u); // mid-é snaps back to its start
  EXPECT_EQ(text::prev_codepoint(kCafe, 0), 0u);
  EXPECT_EQ(text::next_codepoint(kCafe, 5), 5u);
}

TEST(CvcText, TruncateToWidth) {
  EXPECT_EQ(text::truncate_to_width("hello", 10), "hello"); // fits
  EXPECT_EQ(text::truncate_to_width("hello", 3), "hel");
  EXPECT_EQ(text::truncate_to_width("hello", 4, "\xE2\x80\xA6"), "hel\xE2\x80\xA6"); // "hel…"
  // A wide glyph is never split: budget 3 for "日本語" (each width 2) fits only one.
  EXPECT_EQ(text::display_width(text::truncate_to_width(kNihongo, 3)), 2u);
  // Never emit a partial UTF-8 sequence.
  EXPECT_TRUE(text::is_valid_utf8(text::truncate_to_width(kNihongo, 3)));
}

TEST(CvcText, PadToWidth) {
  EXPECT_EQ(text::pad_to_width("hi", 5), "hi   ");
  EXPECT_EQ(text::pad_to_width("hello", 3), "hello"); // already wider
  // Padding accounts for display width, not bytes: kCafe is 5 bytes / 4 columns.
  EXPECT_EQ(text::display_width(text::pad_to_width(kCafe, 6)), 6u);
}

// ---- grapheme clusters (UAX #29) and their widths (docs/roadmap/ARIADNE_CANVAS.md 13.3, CV9) ----

namespace {
const std::string kAcute = "\xCC\x81";                                        // U+0301
const std::string kZwj = "\xE2\x80\x8D";                                      // U+200D
const std::string kMan = "\xF0\x9F\x91\xA8", kWoman = "\xF0\x9F\x91\xA9";     // U+1F468, U+1F469
const std::string kGirl = "\xF0\x9F\x91\xA7";                                 // U+1F467
const std::string kFamily = kMan + kZwj + kWoman + kZwj + kGirl;              // one emoji
const std::string kUs = "\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8";                   // a flag: U, S
const std::string kRiF = "\xF0\x9F\x87\xAB", kRiR = "\xF0\x9F\x87\xB7";       // F, R
const std::string kThumb = "\xF0\x9F\x91\x8D", kTone = "\xF0\x9F\x8F\xBD";    // U+1F44D, U+1F3FD
const std::string kHeart = "\xE2\x9D\xA4";                                    // U+2764
const std::string kVs16 = "\xEF\xB8\x8F", kVs15 = "\xEF\xB8\x8E";             // U+FE0F, U+FE0E
const std::string kKsha = "\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7\xE0\xA4\xBF"; // ka virama ssa i
const std::string kJamo = "\xE1\x84\x80\xE1\x85\xA1\xE1\x86\xA8";             // L V T: one syllable
const std::string kZwsp = "\xE2\x80\x8B";                                     // U+200B
const std::string kPrepend = "\xD8\x80";                                      // U+0600
const std::string kBad = "\xFF", kReplacement = "\xEF\xBF\xBD";               // U+FFFD

// `s` split into its clusters.
std::vector<std::string> clusters(const std::string &s) {
  std::vector<std::string> out;
  for (std::size_t a = 0; a < s.size();) {
    const std::size_t b = text::next_grapheme(s, a);
    EXPECT_GT(b, a);
    out.push_back(s.substr(a, b - a));
    a = b;
  }
  return out;
}
} // namespace

TEST(CvcText, GraphemeClustersAreWhatAReaderCallsACharacter) {
  // Each split as Perl's \X splits it (Unicode 17).
  using V = std::vector<std::string>;
  EXPECT_EQ(clusters("e" + kAcute + "x"), (V{"e" + kAcute, "x"}));
  EXPECT_EQ(clusters("a\r\nb"), (V{"a", "\r\n", "b"}));          // GB3
  EXPECT_EQ(clusters(kFamily), (V{kFamily}));                    // GB11
  EXPECT_EQ(clusters(kUs + kRiF + kRiR), (V{kUs, kRiF + kRiR})); // GB12, GB13: pairs
  EXPECT_EQ(clusters(kUs + kRiF), (V{kUs, kRiF}));               // an odd one alone
  EXPECT_EQ(clusters(kThumb + kTone), (V{kThumb + kTone}));      // a skin tone extends
  EXPECT_EQ(clusters(kJamo), (V{kJamo}));                        // GB6, GB8
  EXPECT_EQ(clusters("\xEA\xB0\x80\xE1\x86\xA8"), (V{"\xEA\xB0\x80\xE1\x86\xA8"})); // LV T
  EXPECT_EQ(clusters(kKsha), (V{kKsha}));                                           // GB9c, GB9a
  EXPECT_EQ(clusters(kPrepend + "1"), (V{kPrepend + "1"}));                         // GB9b
  EXPECT_EQ(clusters("1" + kVs16 + "\xE2\x83\xA3"), (V{"1" + kVs16 + "\xE2\x83\xA3"})); // keycap
  EXPECT_EQ(clusters("a" + kZwsp + "b"), (V{"a", kZwsp, "b"})); // a format char: alone
  // Malformed bytes are clusters of their own (U+FFFD's), and a loop over them ends.
  EXPECT_EQ(clusters("\xFF\x80z"), (V{"\xFF", "\x80", "z"}));
  // Back from the end: the start of the cluster before.
  const std::string s = kFamily + "x" + kUs;
  EXPECT_EQ(text::prev_grapheme(s, s.size()), kFamily.size() + 1);
  EXPECT_EQ(text::prev_grapheme(s, kFamily.size() + 1), kFamily.size());
  EXPECT_EQ(text::prev_grapheme(s, kFamily.size()), 0u);
  EXPECT_EQ(text::prev_grapheme(s, 3), 0u); // inside the family: its start
  EXPECT_EQ(text::prev_grapheme(s, 0), 0u);
  EXPECT_EQ(text::next_grapheme(s, s.size()), s.size());
}

TEST(CvcText, AClusterTakesTheCellsATerminalMovesPast) {
  EXPECT_EQ(text::grapheme_width("e" + kAcute), 1);
  EXPECT_EQ(text::grapheme_width(kNihongo.substr(0, 3)), 2);
  EXPECT_EQ(text::grapheme_width(kFamily), 2); // not 6: one emoji
  EXPECT_EQ(text::grapheme_width(kUs), 2);     // a flag
  EXPECT_EQ(text::grapheme_width(kRiF), 1);    // a lone regional indicator is a letter
  EXPECT_EQ(text::grapheme_width(kThumb + kTone), 2);
  EXPECT_EQ(text::grapheme_width(kTone), 2); // a skin tone alone: its swatch
  EXPECT_EQ(text::grapheme_width(kHeart), 1);
  EXPECT_EQ(text::grapheme_width(kHeart + kVs16), 2); // emoji presentation
  EXPECT_EQ(text::grapheme_width(kHeart + kVs15), 1); // text presentation
  EXPECT_EQ(text::grapheme_width("1" + kVs16 + "\xE2\x83\xA3"), 2);
  EXPECT_EQ(text::grapheme_width(kKsha), 3); // ka, ssa and the i's sign: unshaped, as a terminal
  EXPECT_EQ(text::grapheme_width(kJamo), 2); // the vowel and the final join the initial
  EXPECT_EQ(text::grapheme_width(kZwsp), 0);
  EXPECT_EQ(text::grapheme_width("\t"), 0);
  EXPECT_EQ(text::grapheme_width(""), 0);
  // The soft hyphen shows; the halfwidth kana sound mark moves the cursor (UAX #29 extends with
  // it, but a terminal does not).
  EXPECT_EQ(text::codepoint_width(0x00AD), 1);
  EXPECT_EQ(text::codepoint_width(0xFF9E), 1);
  EXPECT_EQ(text::codepoint_width(0x1F3FD), 2); // a skin tone alone is wide
  // A string's width is its clusters', and a cut never splits one.
  EXPECT_EQ(text::display_width(kFamily + "a"), 3u);
  EXPECT_EQ(text::truncate_to_width(kFamily + kFamily, 3), kFamily);
  EXPECT_EQ(text::truncate_to_width("e" + kAcute + "e" + kAcute, 1), "e" + kAcute);
}

TEST(CvcText, OnlyAMarkJoinsTheCellBefore) {
  EXPECT_TRUE(text::joins_previous(kAcute));
  EXPECT_TRUE(text::joins_previous(kZwj));
  EXPECT_TRUE(text::joins_previous("\xE0\xA4\xBF")); // a spacing vowel sign (U+093F)
  EXPECT_FALSE(text::joins_previous(kZwsp));
  EXPECT_FALSE(text::joins_previous("\xE2\x80\xAE")); // RIGHT-TO-LEFT OVERRIDE: a control
  EXPECT_FALSE(text::joins_previous("a"));
  EXPECT_FALSE(text::joins_previous(""));
}

TEST(CvcText, MalformedBytesBecomeReplacementCharacters) {
  EXPECT_EQ(text::to_valid_utf8(kCafe), kCafe);
  EXPECT_EQ(text::to_valid_utf8("a" + kBad + "b"), "a" + kReplacement + "b");
  EXPECT_EQ(text::to_valid_utf8("\xE6\x97"), "\xEF\xBF\xBD\xEF\xBF\xBD"); // a cut-off sequence
  EXPECT_EQ(text::to_valid_utf8("\xC0\x80"), "\xEF\xBF\xBD\xEF\xBF\xBD"); // an overlong NUL
  EXPECT_TRUE(text::is_valid_utf8(text::to_valid_utf8("\xED\xA0\x80 \xF4\x90\x80\x80")));
}

TEST(CvcText, ARendererWithNoShapingDropsTheIgnorableAndComposesMarks) {
  EXPECT_TRUE(text::default_ignorable(0x200D));  // ZWJ
  EXPECT_TRUE(text::default_ignorable(0xFE0F));  // the emoji selector
  EXPECT_TRUE(text::default_ignorable(0x00AD));  // the soft hyphen
  EXPECT_TRUE(text::default_ignorable(0xE0067)); // a tag (a flag of a subdivision)
  EXPECT_FALSE(text::default_ignorable(0x0301)); // an accent is drawn
  EXPECT_FALSE(text::default_ignorable(U'a'));
  EXPECT_EQ(text::compose(U'e', 0x0301), 0x00E9u);   // e and an acute: e acute
  EXPECT_EQ(text::compose(0x00EA, 0x0301), 0x1EBFu); // e circumflex and an acute
  EXPECT_EQ(text::compose(0x1E63, 0x0307), 0x1E69u); // s dot below and a dot above
  EXPECT_EQ(text::compose(U'e', 0x0323), 0x1EB9u);   // e and a dot below
  EXPECT_EQ(text::compose(0x0915, 0x093C), 0u);      // U+0958 is a composition exclusion
  EXPECT_EQ(text::compose(U'a', U'b'), 0u);
  EXPECT_EQ(text::compose(0x1100, 0x1161), 0u); // Hangul: by rule, not composed here
}

// for_each_drawable: the pieces such a renderer draws, given the glyphs its face has.
TEST(CvcText, ARendererWithNoShapingDrawsWhatItsFaceHas) {
  using Pieces = std::vector<std::pair<std::string, char32_t>>;
  const auto latin1 = [](char32_t cp) { return cp < 0x100; }; // a face with Latin-1's glyphs only
  const auto pieces = [](std::string_view t, auto has) {
    Pieces out;
    text::for_each_drawable(t, has, [&](std::string_view s, char32_t missing) {
      out.emplace_back(std::string(s), missing);
    });
    return out;
  };
  // e and a combining acute: the face has e acute, so that one is drawn in their place.
  EXPECT_EQ(pieces("cafe\xCC\x81!", latin1), (Pieces{{"caf", 0}, {"\xC3\xA9", 0}, {"!", 0}}));
  // A ZWJ is never drawn.
  const std::string zwj = "\xE2\x80\x8D";
  EXPECT_EQ(pieces("a" + zwj + "b", latin1), (Pieces{{"a", 0}, {"b", 0}}));
  // A character the face lacks is a box; a mark it lacks (e and a dot below make U+1EB9, which it
  // lacks too) is left out.
  EXPECT_EQ(pieces("x\xE6\x97\xA5y", latin1),
            (Pieces{{"x", 0}, {"\xE6\x97\xA5", 0x65E5}, {"y", 0}}));
  EXPECT_EQ(pieces("e\xCC\xA3", latin1), (Pieces{{"e", 0}}));
  // ASCII is drawn as it is: the face is not asked.
  EXPECT_EQ(pieces("abc", [](char32_t) { return false; }), (Pieces{{"abc", 0}}));
}
