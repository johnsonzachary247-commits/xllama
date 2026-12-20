// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT
//
// Nyx hot updates over the LAN (docs/api-endpoint.md, "Nyx hot updates"):
// the LocalState files the /api/nyx/* routes read and write so clips, the
// persona notes and an update notice change while Nyx runs, with no new
// package and no restart. The Nyx page polls kNyxReloadFile and applies
// whatever changed when its content does; every mutating route rewrites it
// last. WinRT-free and header-only so the validation and the status shape
// are host-tested; uwp/api-server.cpp only moves the files.
#pragma once

#include "xllama/json_utils.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xllama {

// The hot-update files, directly in LocalState beside animations\.
inline constexpr std::string_view kNyxReloadFile = "nyx-reload.txt";
inline constexpr std::string_view kNyxPersonaFile = "nyx-persona.txt";
inline constexpr std::string_view kNyxUpdateFile = "nyx-update.json";

// Body caps for the two PUT routes: a larger body is 413. They are also the
// largest stored file the matching GET serves, so a file placed some other
// way cannot make a reply unbounded.
inline constexpr std::size_t kNyxPersonaMaxBytes = 16384;
inline constexpr std::size_t kNyxUpdateMaxBytes = 4096;

// Renderer patch route: the four files the 3D stage loads. A file stored in
// LocalState\nyx-renderer\ shadows the package-baked Assets file of the same
// name (the WebView's stream resolver checks the override first), so a
// renderer fix is a small LAN PUT, not a new package. Only these exact
// names are accepted — no other path can be written through the route —
// and each has its own cap, also the largest override the resolver serves.
inline constexpr std::string_view kNyxRendererDir = "nyx-renderer";
inline constexpr std::string_view kNyxRendererStateFile = "nyx-renderer-state.txt";
inline constexpr std::string_view kNyxRendererMarkerFile = "patch.txt";

struct NyxRendererFile {
    std::string_view name;
    std::size_t max_bytes;
};
inline constexpr std::array<NyxRendererFile, 4> kNyxRendererFiles = {{
    {"nyx3d.html", 512 * 1024},
    {"three.min.js", 2 * 1024 * 1024},
    {"GLTFLoader.js", 1024 * 1024},
    {"nyx-model.glb", 64 * 1024 * 1024},
}};

// The cap for one patchable renderer file, or nullopt for any other name.
inline std::optional<std::size_t> nyx_renderer_file_cap(std::string_view name) {
    for (const auto& file : kNyxRendererFiles)
        if (file.name == name)
            return file.max_bytes;
    return std::nullopt;
}

// The Nyx brain download (catalogue entry qwen3-4b-uncensored), at
// LocalState\models\<dir>\<file>. GET /api/nyx/status reports whether it is
// on the console; POST /api/pull fetches it hot, no reinstall.
inline constexpr std::string_view kNyxBrainModelDir = "qwen3-4b-uncensored";
inline constexpr std::string_view kNyxBrainModelFile = "Qwen3-4B-Uncensored-Q4_K_M.gguf";

// The content of kNyxReloadFile for one touch: the wall-clock time and a
// per-process counter, so two touches inside the same millisecond still
// differ and the page's poll (which compares content, not mtime) always
// sees the change. A restart resets the counter; the time still moves.
inline std::string nyx_reload_marker(std::int64_t unix_ms, std::uint64_t counter) {
    return std::to_string(unix_ms) + " " + std::to_string(counter) + "\n";
}

namespace detail {

// A cursor over one update-notice body. The body is capped at
// kNyxUpdateMaxBytes by the caller, so the copy json_read_string wants is
// small; nesting is capped so a body of "[[[[…" cannot recurse far.
struct NyxJsonCursor {
    std::string text;
    std::size_t pos = 0;

    void skip_ws() {
        while (pos < text.size() &&
               (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\n' || text[pos] == '\r'))
            ++pos;
    }

    bool take(char c) {
        skip_ws();
        if (pos < text.size() && text[pos] == c) {
            ++pos;
            return true;
        }
        return false;
    }

    // A JSON string at the cursor, decoded; raw control characters refuse.
    std::optional<std::string> read_string() {
        skip_ws();
        if (pos >= text.size() || text[pos] != '"')
            return std::nullopt;
        ++pos;
        const std::size_t start = pos;
        std::string out;
        if (!json_read_string(text, pos, out))
            return std::nullopt;
        for (std::size_t i = start; i + 1 < pos; ++i) {
            if (static_cast<unsigned char>(text[i]) < 0x20)
                return std::nullopt;
        }
        return out;
    }

    bool skip_literal(std::string_view literal) {
        if (text.compare(pos, literal.size(), literal) != 0)
            return false;
        pos += literal.size();
        return true;
    }

    bool skip_number() {
        const std::size_t start = pos;
        if (pos < text.size() && text[pos] == '-')
            ++pos;
        std::size_t digits = 0;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            ++pos;
            ++digits;
        }
        if (digits == 0)
            return false;
        if (pos < text.size() && text[pos] == '.') {
            ++pos;
            digits = 0;
            while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
                ++pos;
                ++digits;
            }
            if (digits == 0)
                return false;
        }
        if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
            ++pos;
            if (pos < text.size() && (text[pos] == '+' || text[pos] == '-'))
                ++pos;
            digits = 0;
            while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
                ++pos;
                ++digits;
            }
            if (digits == 0)
                return false;
        }
        return pos > start;
    }

    // Any JSON value at the cursor, checked for shape only.
    bool skip_value(int depth) {
        if (depth > 16)
            return false;
        skip_ws();
        if (pos >= text.size())
            return false;
        switch (text[pos]) {
        case '"':
            return read_string().has_value();
        case '{': {
            ++pos;
            if (take('}'))
                return true;
            for (;;) {
                if (!read_string() || !take(':') || !skip_value(depth + 1))
                    return false;
                if (take('}'))
                    return true;
                if (!take(','))
                    return false;
            }
        }
        case '[': {
            ++pos;
            if (take(']'))
                return true;
            for (;;) {
                if (!skip_value(depth + 1))
                    return false;
                if (take(']'))
                    return true;
                if (!take(','))
                    return false;
            }
        }
        case 't':
            return skip_literal("true");
        case 'f':
            return skip_literal("false");
        case 'n':
            return skip_literal("null");
        default:
            return skip_number();
        }
    }
};

} // namespace detail

// One update notice: the two fields PUT /api/nyx/update requires. Extra
// fields (notes, a date) are the operator's and ride along in the stored
// body, which is kept verbatim.
struct NyxUpdateNotice {
    std::string version;
    std::string url;
};

// The notice in `body`, or nullopt: the body must be one JSON object (and
// nothing after it) holding non-empty string `version` and `url` fields.
// This is a presence check, not a trust decision — the notice only tells
// the operator a staged package exists; the app installs nothing from it.
inline std::optional<NyxUpdateNotice> nyx_parse_update_notice(std::string_view body) {
    detail::NyxJsonCursor cursor{std::string(body), 0};
    if (!cursor.take('{'))
        return std::nullopt;
    NyxUpdateNotice notice;
    if (!cursor.take('}')) {
        for (;;) {
            const std::optional<std::string> key = cursor.read_string();
            if (!key || !cursor.take(':'))
                return std::nullopt;
            if (*key == "version" || *key == "url") {
                const std::optional<std::string> value = cursor.read_string();
                if (!value)
                    return std::nullopt;
                (*key == "version" ? notice.version : notice.url) = *value;
            } else if (!cursor.skip_value(1)) {
                return std::nullopt;
            }
            if (cursor.take('}'))
                break;
            if (!cursor.take(','))
                return std::nullopt;
        }
    }
    cursor.skip_ws();
    if (cursor.pos != cursor.text.size() || notice.version.empty() || notice.url.empty())
        return std::nullopt;
    return notice;
}

// What GET /api/nyx/status reports. `animations_total` is the catalog size:
// a local clip shadowing a bundled name counts once, so it can be less than
// bundled + local. `persona_present` and `update_present` mean a non-empty
// stored file; `update_version` is set only when the stored notice parses.
// `brain_qwen_present` means the brain GGUF is a non-empty regular file.
struct NyxHotStatus {
    std::size_t animations_bundled = 0;
    std::size_t animations_local = 0;
    std::size_t animations_total = 0;
    bool persona_present = false;
    bool update_present = false;
    std::string update_version;
    bool brain_qwen_present = false;
    // Renderer stage: last state the Nyx page recorded ("loading",
    // "ready:<clips>", "error:<detail>", "navigation-failed", empty when
    // Nyx mode was never entered) and the LocalState overrides in force.
    std::string renderer_state;
    std::vector<std::pair<std::string, std::uint64_t>> renderer_overrides;
};

inline std::string nyx_status_json(const NyxHotStatus& status) {
    std::string out =
        "{\"ok\":true,\"animations\":{\"bundled\":" + std::to_string(status.animations_bundled) +
        ",\"local\":" + std::to_string(status.animations_local) +
        ",\"total\":" + std::to_string(status.animations_total) +
        "},\"persona_present\":" + (status.persona_present ? "true" : "false") +
        ",\"update_notice\":{\"present\":" + (status.update_present ? "true" : "false");
    if (status.update_present && !status.update_version.empty())
        out += ",\"version\":\"" + json_escape(status.update_version) + "\"";
    out += "},\"brain_qwen_present\":";
    out += status.brain_qwen_present ? "true" : "false";
    out +=
        ",\"renderer\":{\"state\":\"" + json_escape(status.renderer_state) + "\",\"overrides\":[";
    bool first = true;
    for (const auto& [name, bytes] : status.renderer_overrides) {
        if (!first)
            out += ",";
        first = false;
        out += "{\"name\":\"" + json_escape(name) + "\",\"bytes\":" + std::to_string(bytes) + "}";
    }
    out += "]}}";
    return out;
}

// The PUT/DELETE /api/nyx/renderer success body.
inline std::string nyx_renderer_ok_json(std::string_view name, std::uint64_t bytes) {
    return "{\"ok\":true,\"name\":\"" + json_escape(std::string(name)) +
           "\",\"bytes\":" + std::to_string(bytes) + "}";
}

// The POST /api/nyx/reload success body; `marker` is the reload file's new
// content without its trailing newline, so a client can log what it wrote.
inline std::string nyx_reload_ok_json(std::string_view marker) {
    return "{\"ok\":true,\"marker\":\"" + json_escape(std::string(marker)) + "\"}";
}

// The PUT /api/nyx/persona success body.
inline std::string nyx_persona_ok_json(std::size_t bytes) {
    return "{\"ok\":true,\"bytes\":" + std::to_string(bytes) + "}";
}

// The PUT /api/nyx/update success body.
inline std::string nyx_update_ok_json(const std::string& version, std::size_t bytes) {
    return "{\"ok\":true,\"version\":\"" + json_escape(version) +
           "\",\"bytes\":" + std::to_string(bytes) + "}";
}

} // namespace xllama
