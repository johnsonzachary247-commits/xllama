// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT
//
// Nyx animation clips: the full bundled library in Assets/animations/
// (one animation-only GLB per clip, retargeted onto Roxy's skeleton by
// scripts/convert-nyx-animations.py; the generated table lives in
// nyx_animation_catalog.h and Assets/animations/catalog.json carries the
// same rows for the renderer), the original starter names, plus
// operator-supplied .vrma/.glb files under LocalState\animations that the
// LAN API can list, upload, remove and serve (docs/api-endpoint.md,
// "Nyx animations"). WinRT-free and header-only so uwp/api-server.cpp and
// the Nyx page share one catalog: the page builds the brain prompt's
// animation shortlist from the same entries the API returns.
#pragma once

#include "xllama/json_utils.h"
#include "xllama/nyx_animation_catalog.h"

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

// The original starter names, in prompt order. Eleven are bundled clips
// (repaired retargets of the same sources the model GLB used to bake);
// slow-turn is procedural in the renderer. A local file whose stem matches
// any bundled id shadows it in the catalog (see nyx_animations_catalog_json).
inline constexpr std::array<std::string_view, 12> kNyxStarterAnimations = {
    "idle",      "wave",  "celebrate", "shy-sway", "think", "pose",
    "slow-turn", "dance", "sit",       "walk",     "talk",  "look-around",
};

// Bundled clip count including procedural slow-turn.
inline constexpr std::size_t nyx_animations_bundled_count() {
    return kNyxBundledClips.size() + 1;
}

// The bundled row for `name`, or nullptr. kNyxBundledClips is sorted by id.
inline const NyxBundledClip* nyx_bundled_clip(std::string_view name) {
    const auto it = std::lower_bound(
        kNyxBundledClips.begin(), kNyxBundledClips.end(), name,
        [](const NyxBundledClip& clip, std::string_view value) { return clip.id < value; });
    return it != kNyxBundledClips.end() && it->id == name ? &*it : nullptr;
}

inline bool nyx_animation_is_bundled(std::string_view name) {
    return name == "slow-turn" || nyx_bundled_clip(name) != nullptr;
}

// Restraint level for the brain gate: 0 calm, 1 gesture, 2 big. Unknown
// names (local clips) are gestures, not big: the brain picked them by name
// from the prompt list, so they must not be gated almost-never like the old
// unknown-is-big rule did.
inline int nyx_animation_intensity(std::string_view name) {
    if (name == "slow-turn")
        return 1;
    const NyxBundledClip* clip = nyx_bundled_clip(name);
    return clip ? clip->intensity : 1;
}

inline bool nyx_animation_is_pose(std::string_view name) {
    const NyxBundledClip* clip = nyx_bundled_clip(name);
    return clip && clip->pose;
}

// Resolve a brain [ANIM:] tag: an exact bundled id or starter passes
// through; a category word resolves to one of its representative clips
// (rotated by `pick` so repeats vary). Static poses are never resolved
// from a generic category: only an explicit pose category (pose-standing,
// pose-sitting, pose-lying, sexy-pose) may land on a pose, and the caller
// still gates it as a big clip unless Zach asked. Empty when unknown.
inline std::string nyx_resolve_animation(std::string_view name, std::size_t pick) {
    if (nyx_animation_is_bundled(name))
        return std::string(name);
    const bool pose_category = name.rfind("pose", 0) == 0 || name == "sexy-pose";
    std::vector<std::string_view> reps;
    for (const NyxBundledClip& clip : kNyxBundledClips) {
        if (clip.category != name || !clip.rep)
            continue;
        if (clip.pose && !pose_category)
            continue;
        reps.push_back(clip.id);
    }
    if (reps.empty()) {
        // No representative flagged (small category): any clip in it.
        for (const NyxBundledClip& clip : kNyxBundledClips) {
            if (clip.category == name && (pose_category || !clip.pose))
                reps.push_back(clip.id);
        }
    }
    if (reps.empty())
        return {};
    return std::string(reps[pick % reps.size()]);
}

// The brain prompt's animation shortlist: starter names plus one category
// word per animation category. The full library is hundreds of clips; the
// prompt carries categories and the runtime resolves them, so a small
// companion model can actually use the whole set.
inline std::string nyx_animation_prompt_list() {
    std::string out;
    for (const std::string_view name : kNyxStarterAnimations) {
        if (!out.empty())
            out += ", ";
        out += name;
    }
    out += "; or one category word:";
    std::vector<std::string_view> categories;
    for (const NyxBundledClip& clip : kNyxBundledClips) {
        if (clip.pose)
            continue;
        if (std::find(categories.begin(), categories.end(), clip.category) == categories.end())
            categories.push_back(clip.category);
    }
    std::sort(categories.begin(), categories.end());
    for (const std::string_view category : categories) {
        out += ' ';
        out += category;
        out += ',';
    }
    if (!categories.empty())
        out.pop_back();
    out += " (a pose category like pose-standing or sexy-pose only when Zach "
           "explicitly asks for a pose)";
    return out;
}

// One catalog row. Bundled rows have an empty `file` and zero `bytes`: the
// clip is in the app, not on disk. Local rows carry the file name in
// LocalState\animations\ and its size; `name` is the file stem, the name the
// brain and the renderer use.
struct NyxAnimationEntry {
    std::string name;
    std::string file;
    std::uint64_t bytes = 0;
    std::string source;             // "bundled" or "local"
    std::string kind = "animation"; // "animation", "pose" or "procedural"
    std::string category = "local";
    bool loop = false;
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
    return "{\"name\":\"" + json_escape(entry.name) + "\",\"file\":\"" + json_escape(entry.file) +
           "\",\"bytes\":" + std::to_string(entry.bytes) + ",\"source\":\"" +
           json_escape(entry.source) + "\",\"kind\":\"" + json_escape(entry.kind) +
           "\",\"category\":\"" + json_escape(entry.category) +
           "\",\"loop\":" + (entry.loop ? "true" : "false") + "}";
}

} // namespace detail

// How many bundled ids the local rows shadow (status total arithmetic).
inline std::size_t nyx_animations_shadowed(const std::vector<NyxAnimationEntry>& local) {
    std::size_t shadowed = 0;
    for (const NyxAnimationEntry& entry : local) {
        if (nyx_animation_is_bundled(entry.name))
            ++shadowed;
    }
    return shadowed;
}

// The GET /api/animations body: starter clips first in prompt order, then
// the rest of the bundled library by id, then local files sorted by file
// name. A local file whose stem matches a bundled id shadows it — the
// bundled row is omitted and the local row stands at the end — so every
// `name` appears once and the list is the set of names the brain may pick.
// `local` rows are taken as given; the caller fills them from
// LocalState\animations\ (source "local").
inline std::string nyx_animations_catalog_json(std::vector<NyxAnimationEntry> local) {
    std::sort(
        local.begin(), local.end(),
        [](const NyxAnimationEntry& a, const NyxAnimationEntry& b) { return a.file < b.file; });
    std::string out = "{\"animations\":[";
    bool first = true;
    const auto append = [&out, &first](const NyxAnimationEntry& entry) {
        if (!first)
            out += ',';
        first = false;
        out += detail::nyx_animation_entry_json(entry);
    };
    const auto shadowed = [&local](std::string_view name) {
        return std::any_of(local.begin(), local.end(),
                           [name](const NyxAnimationEntry& e) { return e.name == name; });
    };
    const auto append_bundled = [&append, &shadowed](const NyxBundledClip& clip) {
        if (shadowed(clip.id))
            return;
        NyxAnimationEntry entry;
        entry.name = std::string(clip.id);
        entry.file = entry.name + ".glb";
        entry.bytes = clip.bytes;
        entry.source = "bundled";
        entry.kind = clip.pose ? "pose" : "animation";
        entry.category = std::string(clip.category);
        entry.loop = clip.loop;
        append(entry);
    };
    for (const std::string_view name : kNyxStarterAnimations) {
        if (name == "slow-turn") {
            if (!shadowed(name)) {
                NyxAnimationEntry entry;
                entry.name = "slow-turn";
                entry.source = "bundled";
                entry.kind = "procedural";
                entry.category = "gesture";
                append(entry);
            }
        } else if (const NyxBundledClip* clip = nyx_bundled_clip(name)) {
            append_bundled(*clip);
        }
    }
    for (const NyxBundledClip& clip : kNyxBundledClips) {
        if (!clip.starter)
            append_bundled(clip);
    }
    for (const NyxAnimationEntry& entry : local)
        append(entry);
    out += "]}";
    return out;
}

// The POST /api/animations and DELETE /api/animations success body. For a
// delete, `bytes` is the size the removed file had.
inline std::string nyx_animation_ok_json(const std::string& file, std::uint64_t bytes) {
    return "{\"ok\":true,\"name\":\"" + json_escape(nyx_animation_stem(file)) + "\",\"file\":\"" +
           json_escape(file) + "\",\"bytes\":" + std::to_string(bytes) + "}";
}

} // namespace xllama
