// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT

#include <doctest/doctest.h>

#include "xllama/nyx_animations.h"

#include <string>
#include <vector>

using xllama::nyx_animation_filename;
using xllama::nyx_animation_intensity;
using xllama::nyx_animation_is_bundled;
using xllama::nyx_animation_is_pose;
using xllama::nyx_animation_ok_json;
using xllama::nyx_animation_prompt_list;
using xllama::nyx_animation_query_name;
using xllama::nyx_animation_stem;
using xllama::nyx_animations_bundled_count;
using xllama::nyx_animations_catalog_json;
using xllama::nyx_bundled_clip;
using xllama::nyx_resolve_animation;
using xllama::NyxAnimationEntry;

TEST_CASE("nyx animations: starters, bundled library, categories") {
    REQUIRE(xllama::kNyxStarterAnimations.size() == 12);
    CHECK(xllama::kNyxStarterAnimations.front() == "idle");
    CHECK(xllama::kNyxStarterAnimations.back() == "look-around");
    for (const std::string_view name : xllama::kNyxStarterAnimations)
        CHECK(nyx_animation_is_bundled(name));
    CHECK_FALSE(nyx_animation_is_bundled("backflip-not-a-clip"));
    CHECK_FALSE(nyx_animation_is_bundled("wave.vrma")); // a file, not a clip name
    CHECK_FALSE(nyx_animation_is_bundled(""));
    // The generated table is the full library, sorted by id, starters in it.
    CHECK(nyx_animations_bundled_count() == xllama::kNyxBundledClips.size() + 1);
    CHECK(xllama::kNyxBundledClips.size() > 100);
    for (std::size_t i = 1; i < xllama::kNyxBundledClips.size(); ++i)
        CHECK(xllama::kNyxBundledClips[i - 1].id < xllama::kNyxBundledClips[i].id);
    const auto* idle = nyx_bundled_clip("idle");
    REQUIRE(idle != nullptr);
    CHECK(idle->starter);
    CHECK(idle->loop);
    CHECK_FALSE(idle->pose);
    CHECK(nyx_bundled_clip("slow-turn") == nullptr); // procedural, no file
    // Intensity: calm starters 0, big 2, unknown/local is a gesture.
    CHECK(nyx_animation_intensity("idle") == 0);
    CHECK(nyx_animation_intensity("talk") == 0);
    CHECK(nyx_animation_intensity("wave") == 1);
    CHECK(nyx_animation_intensity("dance") == 2);
    CHECK(nyx_animation_intensity("some-local-clip") == 1);
    // Category resolution lands on a real animation clip, never a pose
    // unless a pose category was named.
    const std::string dance = nyx_resolve_animation("dance", 0);
    REQUIRE(nyx_bundled_clip(dance) != nullptr);
    CHECK(nyx_bundled_clip(dance)->category == "dance");
    CHECK_FALSE(nyx_animation_is_pose(dance));
    CHECK(nyx_resolve_animation("idle", 3) == "idle");
    CHECK(nyx_resolve_animation("slow-turn", 0) == "slow-turn");
    CHECK(nyx_resolve_animation("no-such-thing", 0).empty());
    const std::string pose = nyx_resolve_animation("sexy-pose", 0);
    if (!pose.empty())
        CHECK(nyx_animation_is_pose(pose));
    // Prompt shortlist: starters + category words, not hundreds of ids.
    const std::string prompt = nyx_animation_prompt_list();
    CHECK(prompt.find("idle") != std::string::npos);
    CHECK(prompt.find("category word") != std::string::npos);
    CHECK(prompt.find("dance") != std::string::npos);
    CHECK(prompt.size() < 1200);
}

TEST_CASE("nyx animations: a file name the routes accept") {
    CHECK(nyx_animation_filename("wave.vrma").value_or("") == "wave.vrma");
    CHECK(nyx_animation_filename("back-flip_2.glb").value_or("") == "back-flip_2.glb");
    CHECK(nyx_animation_filename("A9.VRMA").value_or("") == "A9.VRMA"); // case kept as sent
    CHECK(nyx_animation_filename("a.b.c.glb").value_or("") == "a.b.c.glb");
    CHECK(nyx_animation_stem("a.b.c.glb") == "a.b.c");
    CHECK(nyx_animation_stem("wave.vrma") == "wave");
}

TEST_CASE("nyx animations: a file name that cannot escape the folder") {
    for (const char* bad : {"",
                            "wave",       // no extension
                            "wave.txt",   // not a clip
                            "wave.vrma ", // trailing space
                            " wave.vrma",
                            ".vrma",        // no stem
                            ".hidden.vrma", // leading dot
                            "..vrma",
                            "../wave.vrma", // traversal
                            "..\\wave.vrma",
                            "sub/wave.vrma", // not a basename
                            "sub\\wave.vrma",
                            "/wave.vrma",
                            "wave..vrma",    // ".." anywhere
                            "wave vrma.glb", // outside the charset
                            "wave%2evrma",
                            "wav\xc3\xa9.vrma", // not ASCII
                            "con.vrma",         // Windows device names
                            "COM1.glb",
                            "lpt9.vrma"}) {
        CAPTURE(bad);
        CHECK_FALSE(nyx_animation_filename(bad).has_value());
    }
    CHECK_FALSE(nyx_animation_filename(std::string(124, 'a') + ".vrma").has_value());
    CHECK(nyx_animation_filename(std::string(123, 'a') + ".vrma").has_value());
}

TEST_CASE("nyx animations: the name query parameter") {
    CHECK(nyx_animation_query_name("name=wave.vrma").value_or("") == "wave.vrma");
    CHECK(nyx_animation_query_name("x=1&name=dance.glb&y=2").value_or("") == "dance.glb");
    CHECK(nyx_animation_query_name("name=wave%2Evrma").value_or("") == "wave.vrma");
    CHECK(nyx_animation_query_name("name=%2e%2e%2fwave.vrma").value_or("") == "../wave.vrma");
    CHECK(nyx_animation_query_name("name=a+b.vrma").value_or("") == "a b.vrma");
    CHECK(nyx_animation_query_name("name=first.vrma&name=second.vrma").value_or("") ==
          "first.vrma");
    CHECK_FALSE(nyx_animation_query_name("").has_value());
    CHECK_FALSE(nyx_animation_query_name("file=wave.vrma").has_value());
    CHECK_FALSE(nyx_animation_query_name("name").has_value());
    CHECK_FALSE(nyx_animation_query_name("name=wave%2").has_value());
    CHECK_FALSE(nyx_animation_query_name("name=wave%zz.vrma").has_value());
    // Decoded is not trusted: the filename rule still refuses the traversal.
    const auto decoded = nyx_animation_query_name("name=%2e%2e%2fwave.vrma");
    REQUIRE(decoded.has_value());
    CHECK_FALSE(nyx_animation_filename(*decoded).has_value());
}

TEST_CASE("nyx animations: the catalog with no local files is the bundled set") {
    const std::string json = nyx_animations_catalog_json({});
    CHECK(json.rfind("{\"animations\":[{\"name\":\"idle\",\"file\":\"idle.glb\"", 0) == 0);
    CHECK(json.find("\"name\":\"look-around\"") != std::string::npos);
    CHECK(json.find("\"name\":\"slow-turn\"") != std::string::npos);
    CHECK(json.find("\"kind\":\"procedural\"") != std::string::npos);
    CHECK(json.find("\"source\":\"local\"") == std::string::npos);
    // Starters first in prompt order, then the library by id.
    CHECK(json.find("\"name\":\"idle\"") < json.find("\"name\":\"wave\""));
    CHECK(json.find("\"name\":\"wave\"") < json.find("\"name\":\"celebrate\""));
}

TEST_CASE("nyx animations: local files merge in, sorted, shadowing bundled") {
    const std::vector<NyxAnimationEntry> local = {
        {"backflip", "backflip.vrma", 1234, "local"},
        {"wave", "wave.vrma", 5678, "local"}, // shadows the bundled wave
        {"bow", "bow.glb", 90, "local"},
    };
    const std::string json = nyx_animations_catalog_json(local);
    // The bundled wave row is gone; the local one stands, once.
    CHECK(json.find("\"name\":\"wave\",\"file\":\"wave.glb\"") == std::string::npos);
    CHECK(json.find("\"name\":\"wave\",\"file\":\"wave.vrma\",\"bytes\":5678,"
                    "\"source\":\"local\"") != std::string::npos);
    CHECK(xllama::nyx_animations_shadowed(local) == 1);
    // Bundled rows first, local rows sort by file name at the end.
    CHECK(json.find("\"file\":\"backflip.vrma\"") < json.find("\"file\":\"bow.glb\""));
    CHECK(json.find("\"name\":\"idle\"") < json.find("\"file\":\"backflip.vrma\""));
}

TEST_CASE("nyx animations: the upload and delete success body") {
    CHECK(nyx_animation_ok_json("backflip.vrma", 1234) ==
          "{\"ok\":true,\"name\":\"backflip\",\"file\":\"backflip.vrma\",\"bytes\":1234}");
}
