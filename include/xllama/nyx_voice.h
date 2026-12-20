// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT
//
// Nyx neural voice (Kokoro-82M) text frontend: the WinRT-free, host-tested
// half of the realistic-voice module. The console half (not yet wired) runs
// the Kokoro ONNX graph through the onnxruntime.dll the package already
// ships, with model files downloaded into LocalState\nyx-voice\ like the
// optional brain; Windows SpeechSynthesizer stays the fallback when the
// voice model is absent or fails. See docs/nyx-voice.md.
//
// No espeak-ng and no Python: grapheme-to-phoneme is a lexicon lookup
// (sherpa-onnx lexicon-en-us.txt format, "word || h ə lˈ o ʊ"), the same
// frontend sherpa-onnx v2 uses for Kokoro. Words missing from the lexicon
// are spelled out letter by letter when the lexicon knows the letters, and
// counted as out-of-vocabulary either way so the caller can log them.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace xllama {

// The downloadable voice pack, directly in LocalState\nyx-voice\. Sizes are
// the int8 Kokoro-82M v1.0 export; caps leave headroom for fp16 (163 MB)
// without accepting arbitrary files.
inline constexpr std::string_view kNyxVoiceDir = "nyx-voice";
inline constexpr std::string_view kNyxVoiceModelFile = "kokoro-v1.0.int8.onnx";
inline constexpr std::string_view kNyxVoiceVoicesFile = "voices-v1.0.bin";
inline constexpr std::string_view kNyxVoiceLexiconFile = "lexicon-en-us.txt";
inline constexpr std::string_view kNyxVoiceTokensFile = "tokens.txt";
inline constexpr std::size_t kNyxVoiceModelMaxBytes = 200u * 1024 * 1024;
inline constexpr std::size_t kNyxVoiceVoicesMaxBytes = 64u * 1024 * 1024;
inline constexpr std::size_t kNyxVoiceLexiconMaxBytes = 16u * 1024 * 1024;

// Zach's pick from the sample voices (2026-12-19): Heart is Nyx's voice.
// The side-panel picker can override it; this is the default it starts from.
inline constexpr std::string_view kNyxVoiceDefaultPreset = "af_heart";

// Kokoro graph contract: input_ids (int64, 0-padded both ends, <= 510),
// style (float32 [1,256], one row per phoneme count), speed (float32 [1]);
// output is 24 kHz mono float32 PCM.
inline constexpr std::size_t kNyxVoiceMaxTokens = 510;
inline constexpr std::size_t kNyxVoiceStyleDim = 256;
inline constexpr int kNyxVoiceSampleRate = 24000;

// Row of the voice pack for a phoneme count: n phonemes use row n - 1,
// clamped to the pack's 510 rows. Returns the float offset into one voice.
inline std::size_t nyx_voice_style_offset(std::size_t phoneme_count) {
    const std::size_t row =
        phoneme_count == 0 ? 0 : std::min(phoneme_count, kNyxVoiceMaxTokens) - 1;
    return row * kNyxVoiceStyleDim;
}

namespace detail {

inline std::string nyx_voice_lower(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return out;
}

// Decode one UTF-8 codepoint; returns its byte length (1 on invalid input,
// with cp set to the raw byte so callers simply miss the token lookup).
inline std::size_t nyx_voice_decode(std::string_view text, char32_t& cp) {
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
    if (text.empty()) {
        cp = 0;
        return 0;
    }
    if (byte(0) < 0x80) {
        cp = byte(0);
        return 1;
    }
    int extra = 0;
    char32_t value = 0;
    if ((byte(0) & 0xE0) == 0xC0) {
        extra = 1;
        value = byte(0) & 0x1F;
    } else if ((byte(0) & 0xF0) == 0xE0) {
        extra = 2;
        value = byte(0) & 0x0F;
    } else if ((byte(0) & 0xF8) == 0xF0) {
        extra = 3;
        value = byte(0) & 0x07;
    } else {
        cp = byte(0);
        return 1;
    }
    if (text.size() < static_cast<std::size_t>(extra) + 1) {
        cp = byte(0);
        return 1;
    }
    for (int i = 1; i <= extra; ++i) {
        if ((byte(static_cast<std::size_t>(i)) & 0xC0) != 0x80) {
            cp = byte(0);
            return 1;
        }
        value = (value << 6) | (byte(static_cast<std::size_t>(i)) & 0x3F);
    }
    cp = value;
    return static_cast<std::size_t>(extra) + 1;
}

inline std::string_view nyx_voice_trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r'))
        text.remove_suffix(1);
    return text;
}

// Small number words so "room 101" and "3.5" survive the lexicon; anything
// larger falls back to digit spelling by the caller.
inline void nyx_voice_number_words(long value, std::vector<std::string>& words) {
    static constexpr std::string_view kOnes[] = {
        "zero",     "one",     "two",     "three",     "four",     "five",    "six",
        "seven",    "eight",   "nine",    "ten",       "eleven",   "twelve",  "thirteen",
        "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
    static constexpr std::string_view kTens[] = {"",      "",      "twenty",  "thirty", "forty",
                                                 "fifty", "sixty", "seventy", "eighty", "ninety"};
    if (value < 0) {
        words.emplace_back("minus");
        value = -value;
    }
    if (value >= 1000) {
        nyx_voice_number_words(value / 1000, words);
        words.emplace_back("thousand");
        value %= 1000;
        if (value == 0)
            return;
    }
    if (value >= 100) {
        words.emplace_back(kOnes[value / 100]);
        words.emplace_back("hundred");
        value %= 100;
        if (value == 0)
            return;
    }
    if (value >= 20) {
        words.emplace_back(kTens[value / 10]);
        value %= 10;
        if (value == 0)
            return;
    }
    words.emplace_back(kOnes[value]);
}

} // namespace detail

// Split reply text into speakable chunks so synthesis of the first chunk
// starts while later chunks are still queued: sentence boundaries first,
// then a soft length cap at a word boundary. Empty input yields no chunks.
inline std::vector<std::string> nyx_voice_split_sentences(std::string_view text,
                                                          std::size_t max_chars = 180) {
    std::vector<std::string> chunks;
    std::string current;
    const auto flush = [&]() {
        const std::string_view trimmed = detail::nyx_voice_trim(current);
        if (!trimmed.empty())
            chunks.emplace_back(trimmed);
        current.clear();
    };
    std::size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        current.push_back(c);
        ++i;
        const bool sentence_end = (c == '.' || c == '!' || c == '?' || c == '\n') &&
                                  (i >= text.size() || text[i] == ' ' || text[i] == '\n' ||
                                   text[i] == '"' || text[i] == '\'');
        // A lone '.' inside a number or abbreviation-ish token is not a
        // boundary; the lookahead above already excludes "3.5" and "e.g.x".
        if (sentence_end)
            flush();
        else if (current.size() >= max_chars && c == ' ')
            flush();
    }
    flush();
    return chunks;
}

// Lexicon + token vocabulary for one voice pack. Load both files' contents;
// text_to_ids then maps a sentence to Kokoro input_ids (0-padded).
struct NyxVoiceFrontend {
    // word (lowercase) -> phoneme string (UTF-8, no separators)
    std::unordered_map<std::string, std::string> lexicon;
    // phoneme codepoint -> token id
    std::unordered_map<char32_t, std::int64_t> tokens;

    // sherpa-onnx lexicon format: "word || phone phone ..." per line,
    // '#' comments. Multi-word entries keep their space in the key and are
    // simply never hit by single-word lookup. Returns entries loaded.
    std::size_t load_lexicon(std::string_view contents) {
        std::size_t loaded = 0;
        std::size_t pos = 0;
        while (pos < contents.size()) {
            const std::size_t eol = contents.find('\n', pos);
            const std::string_view line = detail::nyx_voice_trim(contents.substr(
                pos, eol == std::string_view::npos ? std::string_view::npos : eol - pos));
            pos = eol == std::string_view::npos ? contents.size() : eol + 1;
            if (line.empty() || line.front() == '#')
                continue;
            const std::size_t sep = line.find("||");
            if (sep == std::string_view::npos)
                continue;
            const std::string word =
                detail::nyx_voice_lower(detail::nyx_voice_trim(line.substr(0, sep)));
            std::string phones;
            for (const char c : line.substr(sep + 2))
                if (c != ' ' && c != '\t')
                    phones.push_back(c);
            if (!word.empty() && !phones.empty()) {
                lexicon[word] = phones;
                ++loaded;
            }
        }
        return loaded;
    }

    // sherpa-onnx tokens format: "<symbol> <id>" per line. The space
    // phoneme is written as a literal space field by some exports and as
    // "<space>" by others; accept both.
    std::size_t load_tokens(std::string_view contents) {
        std::size_t loaded = 0;
        std::size_t pos = 0;
        while (pos < contents.size()) {
            const std::size_t eol = contents.find('\n', pos);
            std::string_view line = contents.substr(
                pos, eol == std::string_view::npos ? std::string_view::npos : eol - pos);
            pos = eol == std::string_view::npos ? contents.size() : eol + 1;
            if (!line.empty() && line.back() == '\r')
                line.remove_suffix(1);
            if (line.empty() || line.front() == '#')
                continue;
            const std::size_t space = line.rfind(' ');
            if (space == std::string_view::npos)
                continue;
            std::int64_t id = 0;
            bool numeric = space + 1 < line.size();
            for (std::size_t i = space + 1; i < line.size() && numeric; ++i) {
                if (line[i] < '0' || line[i] > '9')
                    numeric = false;
                else
                    id = id * 10 + (line[i] - '0');
            }
            if (!numeric)
                continue;
            const std::string_view symbol = line.substr(0, space);
            char32_t cp = 0;
            if (symbol == "<space>" || symbol.empty())
                cp = U' ';
            else
                detail::nyx_voice_decode(symbol, cp);
            tokens[cp] = id;
            ++loaded;
        }
        return loaded;
    }

    bool ready() const {
        return !lexicon.empty() && !tokens.empty();
    }

    // One sentence -> padded input_ids. Punctuation the vocabulary knows
    // (.,!?;:) is kept for prosody; unknown words are spelled by letter
    // name when possible and counted in *oov when given. An empty result
    // means nothing speakable: the caller falls back to the system voice.
    std::vector<std::int64_t> text_to_ids(std::string_view text, std::size_t* oov = nullptr) const {
        std::vector<std::int64_t> ids;
        const auto push_phonemes = [&](std::string_view phones) {
            std::size_t i = 0;
            while (i < phones.size()) {
                char32_t cp = 0;
                i += detail::nyx_voice_decode(phones.substr(i), cp);
                const auto it = tokens.find(cp);
                if (it != tokens.end())
                    ids.push_back(it->second);
            }
        };
        const auto push_space = [&]() {
            const auto it = tokens.find(U' ');
            if (it != tokens.end() && !ids.empty())
                ids.push_back(it->second);
        };
        const auto speak_word = [&](const std::string& word) {
            const auto it = lexicon.find(word);
            if (it != lexicon.end()) {
                push_phonemes(it->second);
                return;
            }
            if (oov)
                ++*oov;
            // Spell it out ("xllama" -> ex el el ay em ay) rather than
            // dropping the word the way a bare lexicon frontend does.
            bool first = true;
            for (const char c : word) {
                const auto letter = lexicon.find(std::string(1, c));
                if (letter == lexicon.end())
                    continue;
                if (!first)
                    push_space();
                push_phonemes(letter->second);
                first = false;
            }
        };

        std::size_t i = 0;
        bool need_space = false;
        while (i < text.size()) {
            const char c = text[i];
            const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
            const bool digit = c >= '0' && c <= '9';
            if (alpha || digit) {
                std::size_t j = i;
                while (j < text.size()) {
                    const char d = text[j];
                    const bool word_char = (d >= 'a' && d <= 'z') || (d >= 'A' && d <= 'Z') ||
                                           (d >= '0' && d <= '9') || d == '\'';
                    if (!word_char)
                        break;
                    ++j;
                }
                std::string word = detail::nyx_voice_lower(text.substr(i, j - i));
                while (!word.empty() && word.back() == '\'')
                    word.pop_back();
                i = j;
                if (word.empty())
                    continue;
                if (need_space)
                    push_space();
                need_space = true;
                const bool all_digits = std::all_of(word.begin(), word.end(),
                                                    [](char d) { return d >= '0' && d <= '9'; });
                if (all_digits && word.size() <= 6) {
                    std::vector<std::string> words;
                    detail::nyx_voice_number_words(std::stol(word), words);
                    bool first = true;
                    for (const std::string& w : words) {
                        if (!first)
                            push_space();
                        speak_word(w);
                        first = false;
                    }
                } else {
                    // Possessives/contractions the lexicon lacks: try the
                    // stem, then a bare s/z tail, before spelling.
                    if (lexicon.find(word) == lexicon.end() && word.size() > 2 &&
                        word.compare(word.size() - 2, 2, "'s") == 0) {
                        speak_word(word.substr(0, word.size() - 2));
                        push_phonemes("s");
                    } else {
                        speak_word(word);
                    }
                }
            } else {
                if (c == '.' || c == ',' || c == '!' || c == '?' || c == ';' || c == ':') {
                    const auto it = tokens.find(static_cast<char32_t>(c));
                    if (it != tokens.end())
                        ids.push_back(it->second);
                    need_space = true;
                }
                ++i;
            }
            if (ids.size() >= kNyxVoiceMaxTokens - 2)
                break;
        }
        if (ids.empty())
            return ids;
        if (ids.size() > kNyxVoiceMaxTokens - 2)
            ids.resize(kNyxVoiceMaxTokens - 2);
        std::vector<std::int64_t> padded;
        padded.reserve(ids.size() + 2);
        padded.push_back(0);
        padded.insert(padded.end(), ids.begin(), ids.end());
        padded.push_back(0);
        return padded;
    }
};

} // namespace xllama
