// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT

#include <doctest/doctest.h>

#include "xllama/nyx_voice.h"

#include <string>
#include <vector>

using xllama::nyx_voice_split_sentences;
using xllama::nyx_voice_style_offset;
using xllama::NyxVoiceFrontend;

namespace {

// A miniature lexicon/tokens pair in the sherpa-onnx formats, enough to
// exercise lookup, punctuation, numbers, possessives and spelling.
NyxVoiceFrontend make_frontend() {
    NyxVoiceFrontend frontend;
    frontend.load_lexicon("# comment line\n"
                          "hello || h ə lˈ o ʊ\n"
                          "nyx || nˈ ɪ k s\n"
                          "zach || zˈ æ k\n"
                          "room || ɹˈ u m\n"
                          "one || wˈ ʌ n\n"
                          "hundred || hˈ ʌ n d ɹ ə d\n"
                          "point || pˈ ɔ ɪ n t\n"
                          "five || fˈ a ɪ v\n"
                          "x || ˈ ɛ k s\n"
                          "l || ˈ ɛ l\n"
                          "a || ə\n"
                          "m || ˈ ɛ m\n");
    frontend.load_tokens("; 1\n"
                         ": 2\n"
                         ", 3\n"
                         ". 4\n"
                         "! 5\n"
                         "? 6\n"
                         "<space> 16\n"
                         "h 50\n"
                         "ə 83\n"
                         "l 54\n"
                         "ˈ 156\n"
                         "o 57\n"
                         "ʊ 135\n"
                         "n 56\n"
                         "ɪ 102\n"
                         "k 53\n"
                         "s 43\n"
                         "z 1350\n"
                         "æ 81\n"
                         "ɹ 123\n"
                         "u 61\n"
                         "m 58\n"
                         "w 65\n"
                         "ʌ 138\n"
                         "d 46\n"
                         "p 55\n"
                         "ɔ 98\n"
                         "t 62\n"
                         "f 48\n"
                         "a 43\n"
                         "ɛ 86\n");
    return frontend;
}

} // namespace

TEST_CASE("nyx voice: sentence chunks for streaming synthesis") {
    CHECK(nyx_voice_split_sentences("").empty());
    CHECK(nyx_voice_split_sentences("   ").empty());
    const auto chunks =
        nyx_voice_split_sentences("Hey Zach, it's Nyx. What do you want to do tonight?");
    REQUIRE(chunks.size() == 2);
    CHECK(chunks[0] == "Hey Zach, it's Nyx.");
    CHECK(chunks[1] == "What do you want to do tonight?");
    // Decimals do not split.
    CHECK(nyx_voice_split_sentences("It is 3.5 degrees. Really!").size() == 2);
    // Long unpunctuated text splits at a word boundary under the cap.
    std::string long_text;
    for (int i = 0; i < 60; ++i)
        long_text += "word ";
    const auto capped = nyx_voice_split_sentences(long_text, 50);
    REQUIRE(capped.size() > 1);
    for (const std::string& chunk : capped)
        CHECK(chunk.size() <= 55);
}

TEST_CASE("nyx voice: lexicon lookup, punctuation and padding") {
    const NyxVoiceFrontend frontend = make_frontend();
    REQUIRE(frontend.ready());
    std::size_t oov = 0;
    const auto ids = frontend.text_to_ids("Hello, Nyx!", &oov);
    CHECK(oov == 0);
    REQUIRE(ids.size() > 4);
    CHECK(ids.front() == 0);
    CHECK(ids.back() == 0);
    // hello = h ə l ˈ o ʊ, then comma, space, nyx = n ˈ ɪ k s, then !
    CHECK(ids == std::vector<std::int64_t>{0, 50, 83, 54, 156, 57, 135, 3, 16, 56, 156, 102, 53, 43,
                                           5, 0});
}

TEST_CASE("nyx voice: numbers and possessives") {
    const NyxVoiceFrontend frontend = make_frontend();
    std::size_t oov = 0;
    const auto room = frontend.text_to_ids("room 100", &oov);
    CHECK(oov == 0);
    CHECK(room.size() > 10); // room + one + hundred, padded
    const auto possessive = frontend.text_to_ids("Nyx's", &oov);
    CHECK(oov == 0);
    REQUIRE(possessive.size() == 8); // pad + n ˈ ɪ k s + s + pad
    CHECK(possessive[6] == 43);
}

TEST_CASE("nyx voice: unknown words are spelled, not dropped") {
    const NyxVoiceFrontend frontend = make_frontend();
    std::size_t oov = 0;
    const auto ids = frontend.text_to_ids("xllama", &oov);
    CHECK(oov == 1);
    // x l l a m a by letter name, spaces between letters, padded.
    CHECK(ids.size() > 12);
    CHECK(frontend.text_to_ids("...").size() == 5); // punctuation only, padded
    CHECK(frontend.text_to_ids("").empty());
}

TEST_CASE("nyx voice: style row follows phoneme count") {
    CHECK(nyx_voice_style_offset(0) == 0);
    CHECK(nyx_voice_style_offset(1) == 0);
    CHECK(nyx_voice_style_offset(2) == xllama::kNyxVoiceStyleDim);
    CHECK(nyx_voice_style_offset(10000) ==
          (xllama::kNyxVoiceMaxTokens - 1) * xllama::kNyxVoiceStyleDim);
}
