// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT
//
// Nyx animation clips: the bundled starter set the companion renderer plays
// by name, plus operator-supplied .vrma/.glb files under LocalState\animations
// that the LAN API can list, upload, remove and serve (docs/api-endpoint.md,
// "Nyx animations"). WinRT-free and header-only so uwp/api-server.cpp and the
// Nyx page share one catalog: the page builds the brain prompt's animation
// list from the same entries the API returns.
#pragma once

#include "xllama/json_utils.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xllama {

// LocalState directory holding uploaded clips, beside models\ and trained\.
inline constexpr std::string_view kNyxAnimationsDir = "animations";

// Upload cap for POST /api/animations: a body larger than this is 413. It is
// also the largest local file GET /api/animations/file serves, so one clip
// always fits the same bound in both directions. Every other route keeps the
// 8 MiB framing cap (kHttpMaxBody, http_framing.h).
inline constexpr std::size_t kNyxAnimationMaxBytes = 32 * 1024 * 1024;

// The starter clips compiled into the app, in prompt order. The renderer
// plays these by name with no file behind them; a local file whose stem
// matches one shadows it in the catalog (see nyx_animations_catalog_json).
inline constexpr std::array<std::string_view, 12> kNyxBundledAnimations = {
    "idle", "wave", "celebrate", "shy-sway", "think", "pose",
    "slow-turn", "dance", "sit", "walk", "talk", "look-around",
};

inline bool nyx_animation_is_bundled(std::string_view name) {
    return std::find(kNyxBundledAnimations.begin(), kNyxBundledAnimations.end(), name) !=
           kNyxBundledAnimations.end();
}

// One catalog row. Bundled rows have an empty `file` and zero `bytes`: the
// clip is in the app, not on disk. Local rows carry the file name in
// LocalState\animations\ and its size; `name` is the file stem, the name the
// brain and the renderer use.
struct NyxAnimationEntry {
    std::string name;
    std::string file;
    std::uint64_t bytes = 0;
    std::string source; // "bundled" or "local"
};

// The stem of a validated animation file name: "wave.vrma" -> "wave".
inline std::string nyx_animation_stem(std::string_view file) {
    const std::size_t dot = file.rfind('.');
    return std::string(dot == std::string_view::npos ? file : file.substr(0, dot));
}

namespace detail {

inline char nyx_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline bool nyx_ends_with_ci(std::string_view s, std::string_view suffix) {
    if (s.size() < suffix.size())
        return false;
    const std::string_view tail = s.substr(s.size() - suffix.size());
    for (std::size_t i = 0; i < suffix.size(); ++i) {
        if (nyx_lower(tail[i]) != suffix[i])
            return false;
    }
    return true;
}

} // namespace detail

// A file name the animations routes accept, or nullopt. The name is a bare
// basename the caller spells in full: 1-128 characters of [A-Za-z0-9._-], no
// path separator, no "..", no leading dot, a non-empty stem, and a .vrma or
// .glb extension (any case; the name is kept as sent). Windows device names
// (CON, PRN, AUX, NUL, COM1-9, LPT1-9) are refused as stems: Win32 reserves
// them with any extension. Anything else is the caller's 400, so no accepted
// name can point outside LocalState\animations\.
inline std::optional<std::string> nyx_animation_filename(std::string_view raw) {
    if (raw.empty() || raw.size() > 128 || raw.front() == '.')
        return std::nullopt;
    if (raw.find("..") != std::string_view::npos)
        return std::nullopt;
    for (const char c : raw) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok)
            return std::nullopt;
    }
    if (!detail::nyx_ends_with_ci(raw, ".vrma") && !detail::nyx_ends_with_ci(raw, ".glb"))
        return std::nullopt;
    const std::string stem = nyx_animation_stem(raw);
    if (stem.empty() || stem.back() == '.')
        return std::nullopt;
    std::string upper;
    upper.reserve(stem.size());
    for (const char c : stem)
        upper.push_back((c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c);
    static constexpr std::string_view kReserved[] = {"CON", "PRN", "AUX", "NUL"};
    for (const std::string_view reserved : kReserved) {
        if (upper == reserved)
            return std::nullopt;
    }
    if (upper.size() == 4 && upper[3] >= '1' && upper[3] <= '9' &&
        (upper.compare(0, 3, "COM") == 0 || upper.compare(0, 3, "LPT") == 0))
        return std::nullopt;
    return std::string(raw);
}

// The `name` query parameter of an animations request, percent-decoded
// ("name=wave%2Evrma" -> "wave.vrma"), or nullopt when the query has no
// `name` or its percent-encoding is malformed. The first `name` wins. The
// result is untrusted: pass it through nyx_animation_filename before use.
inline std::optional<std::string> nyx_animation_query_name(std::string_view query) {
    while (!query.empty()) {
        const std::size_t amp = query.find('&');
        const std::string_view pair = query.substr(0, amp);
        query = amp == std::string_view::npos ? std::string_view{} : query.substr(amp + 1);
        const std::size_t eq = pair.find('=');
        if (eq == std::string_view::npos || pair.substr(0, eq) != "name")
            continue;
        const std::string_view value = pair.substr(eq + 1);
        std::string out;
        out.reserve(value.size());
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (value[i] != '%') {
                out.push_back(value[i] == '+' ? ' ' : value[i]);
                continue;
            }
            if (i + 2 >= value.size())
                return std::nullopt;
            const auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9')
                    return c - '0';
                if (c >= 'a' && c <= 'f')
                    return c - 'a' + 10;
                if (c >= 'A' && c <= 'F')
                    return c - 'A' + 10;
                return -1;
            };
            const int hi = hex(value[i + 1]);
            const int lo = hex(value[i + 2]);
            if (hi < 0 || lo < 0)
                return std::nullopt;
            out.push_back(static_cast<char>(hi * 16 + lo));
            i += 2;
        }
        return out;
    }
    return std::nullopt;
}

namespace detail {

inline std::string nyx_animation_entry_json(const NyxAnimationEntry& entry) {
    return "{\"name\":\"" + json_escape(entry.name) + "\",\"file\":\"" +
           json_escape(entry.file) + "\",\"bytes\":" + std::to_string(entry.bytes) +
           ",\"source\":\"" + json_escape(entry.source) + "\"}";
}

} // namespace detail

// The GET /api/animations body: the bundled clips in prompt order, then the
// local files sorted by file name. A local file whose stem matches a bundled
// clip shadows it — the bundled row is omitted and the local row stands in
// its place at the end — so every `name` appears once and the list is the
// set of names the brain may pick. `local` rows are taken as given; the
// caller fills them from LocalState\animations\ (source "local").
inline std::string nyx_animations_catalog_json(std::vector<NyxAnimationEntry> local) {
    std::sort(local.begin(), local.end(), [](const NyxAnimationEntry& a,
                                             const NyxAnimationEntry& b) {
        return a.file < b.file;
    });
    std::string out = "{\"animations\":[";
    bool first = true;
    const auto append = [&out, &first](const NyxAnimationEntry& entry) {
        if (!first)
            out += ',';
        first = false;
        out += detail::nyx_animation_entry_json(entry);
    };
    for (const std::string_view name : kNyxBundledAnimations) {
        const bool shadowed =
            std::any_of(local.begin(), local.end(),
                        [name](const NyxAnimationEntry& e) { return e.name == name; });
        if (!shadowed)
            append(NyxAnimationEntry{std::string(name), "", 0, "bundled"});
    }
    for (const NyxAnimationEntry& entry : local)
        append(entry);
    out += "]}";
    return out;
}

// The POST /api/animations and DELETE /api/animations success body. For a
// delete, `bytes` is the size the removed file had.
inline std::string nyx_animation_ok_json(const std::string& file, std::uint64_t bytes) {
    return "{\"ok\":true,\"name\":\"" + json_escape(nyx_animation_stem(file)) +
           "\",\"file\":\"" + json_escape(file) + "\",\"bytes\":" + std::to_string(bytes) +
           "}";
}

} // namespace xllama
