// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT

#include <doctest/doctest.h>

#include "xllama/api_route.h"
#include "xllama/http_framing.h"
#include "xllama/nyx_hot_update.h"

#include <set>
#include <string>
#include <utility>

using xllama::ApiRoute;
using xllama::resolve_api_route;

// The dispatcher in uwp/api-server.cpp falls through to 404 for NotFound, so a
// route resolved at compile time is the whole decision.
static_assert(resolve_api_route("POST", "/v1/chat/completions") == ApiRoute::ChatCompletions);
static_assert(resolve_api_route("GET", "/v1/chat/completions") == ApiRoute::NotFound);

TEST_CASE("api route: every documented method and path reaches its handler") {
    CHECK(resolve_api_route("GET", "/") == ApiRoute::Health);
    CHECK(resolve_api_route("GET", "/health") == ApiRoute::Health);
    CHECK(resolve_api_route("GET", "/v1/models") == ApiRoute::Models);
    CHECK(resolve_api_route("GET", "/api/tags") == ApiRoute::Tags);
    CHECK(resolve_api_route("GET", "/api/version") == ApiRoute::OllamaVersion);
    CHECK(resolve_api_route("POST", "/api/version") == ApiRoute::NotFound);
    CHECK(resolve_api_route("POST", "/api/show") == ApiRoute::OllamaShow);
    CHECK(resolve_api_route("GET", "/api/show") == ApiRoute::NotFound);
    CHECK(resolve_api_route("GET", "/api/catalog") == ApiRoute::Catalog);
    CHECK(resolve_api_route("GET", "/api/ps") == ApiRoute::Ps);
    CHECK(resolve_api_route("POST", "/api/pull") == ApiRoute::Pull);
    CHECK(resolve_api_route("DELETE", "/api/delete") == ApiRoute::Delete);
    CHECK(resolve_api_route("POST", "/api/delete") == ApiRoute::NotFound);
    CHECK(resolve_api_route("POST", "/v1/chat/completions") == ApiRoute::ChatCompletions);
    CHECK(resolve_api_route("POST", "/api/chat") == ApiRoute::OllamaChat);
    CHECK(resolve_api_route("POST", "/api/generate") == ApiRoute::OllamaGenerate);
    CHECK(resolve_api_route("POST", "/api/embed") == ApiRoute::OllamaEmbed);
    CHECK(resolve_api_route("POST", "/api/embeddings") == ApiRoute::OllamaEmbeddings);
    CHECK(resolve_api_route("POST", "/v1/embeddings") == ApiRoute::Embeddings);
    CHECK(resolve_api_route("POST", "/v1/preferences") == ApiRoute::Preferences);
    CHECK(resolve_api_route("GET", "/v1/training/status") == ApiRoute::TrainingStatus);
    CHECK(resolve_api_route("POST", "/v1/images/generations") == ApiRoute::ImagesGenerations);
    CHECK(resolve_api_route("POST", "/v1/audio/transcriptions") == ApiRoute::AudioTranscriptions);
    CHECK(resolve_api_route("GET", "/v1/audio/transcriptions") == ApiRoute::NotFound);
    CHECK(resolve_api_route("POST", "/v1/rerank") == ApiRoute::Rerank);
    CHECK(resolve_api_route("GET", "/v1/rerank") == ApiRoute::NotFound);
    CHECK(resolve_api_route("POST", "/rerank") == ApiRoute::NotFound);
    // One path, three methods: the Nyx animation catalog, upload and delete.
    CHECK(resolve_api_route("GET", "/api/animations") == ApiRoute::Animations);
    CHECK(resolve_api_route("POST", "/api/animations") == ApiRoute::AnimationsUpload);
    CHECK(resolve_api_route("DELETE", "/api/animations") == ApiRoute::AnimationsDelete);
    CHECK(resolve_api_route("PUT", "/api/animations") == ApiRoute::NotFound);
    CHECK(resolve_api_route("GET", "/api/animations/file") == ApiRoute::AnimationsFile);
    CHECK(resolve_api_route("POST", "/api/animations/file") == ApiRoute::NotFound);
    CHECK(resolve_api_route("DELETE", "/api/animations/file") == ApiRoute::NotFound);
    // The Nyx hot-update routes: two paths take GET and PUT, one takes POST.
    CHECK(resolve_api_route("GET", "/api/nyx/status") == ApiRoute::NyxStatus);
    CHECK(resolve_api_route("POST", "/api/nyx/status") == ApiRoute::NotFound);
    CHECK(resolve_api_route("POST", "/api/nyx/reload") == ApiRoute::NyxReload);
    CHECK(resolve_api_route("GET", "/api/nyx/reload") == ApiRoute::NotFound);
    CHECK(resolve_api_route("GET", "/api/nyx/persona") == ApiRoute::NyxPersona);
    CHECK(resolve_api_route("PUT", "/api/nyx/persona") == ApiRoute::NyxPersonaPut);
    CHECK(resolve_api_route("POST", "/api/nyx/persona") == ApiRoute::NotFound);
    CHECK(resolve_api_route("DELETE", "/api/nyx/persona") == ApiRoute::NotFound);
    CHECK(resolve_api_route("GET", "/api/nyx/update") == ApiRoute::NyxUpdate);
    CHECK(resolve_api_route("PUT", "/api/nyx/update") == ApiRoute::NyxUpdatePut);
    CHECK(resolve_api_route("POST", "/api/nyx/update") == ApiRoute::NotFound);
    CHECK(resolve_api_route("GET", "/api/nyx/renderer") == ApiRoute::NyxRenderer);
    CHECK(resolve_api_route("PUT", "/api/nyx/renderer") == ApiRoute::NyxRendererPut);
    CHECK(resolve_api_route("DELETE", "/api/nyx/renderer") == ApiRoute::NyxRendererDelete);
    CHECK(resolve_api_route("POST", "/api/nyx/renderer") == ApiRoute::NotFound);
    CHECK(resolve_api_route("GET", "/api/nyx/models") == ApiRoute::NyxModels);
    CHECK(resolve_api_route("PUT", "/api/nyx/models") == ApiRoute::NyxModelsPut);
    CHECK(resolve_api_route("POST", "/api/nyx/models/select") == ApiRoute::NyxModelsSelect);
    CHECK(resolve_api_route("DELETE", "/api/nyx/models") == ApiRoute::NyxModelsDelete);
    CHECK(resolve_api_route("GET", "/api/nyx") == ApiRoute::NotFound);
    CHECK(resolve_api_route("GET", "/api/nyx/status/") == ApiRoute::NotFound);
}

TEST_CASE("api route: OPTIONS is the preflight on any path") {
    CHECK(resolve_api_route("OPTIONS", "/v1/chat/completions") == ApiRoute::Preflight);
    CHECK(resolve_api_route("OPTIONS", "/no/such/path") == ApiRoute::Preflight);
    CHECK(resolve_api_route("OPTIONS", "") == ApiRoute::Preflight);
}

TEST_CASE("api route: a known path with another method is not served") {
    for (const xllama::ApiRouteEntry& entry : xllama::kApiRoutes) {
        CAPTURE(entry.path);
        for (const std::string_view other : {"GET", "POST", "DELETE", "HEAD", "PUT"}) {
            // /api/animations is served under three methods; a method the
            // table does not pair with the path is still a 404.
            const bool served = [&] {
                for (const xllama::ApiRouteEntry& e : xllama::kApiRoutes) {
                    if (e.method == other && e.path == entry.path)
                        return true;
                }
                return false;
            }();
            if (!served)
                CHECK(resolve_api_route(other, entry.path) == ApiRoute::NotFound);
        }
    }
}

TEST_CASE("api route: the match is exact") {
    CHECK(resolve_api_route("GET", "/v1/models/") == ApiRoute::NotFound);
    CHECK(resolve_api_route("GET", "/V1/models") == ApiRoute::NotFound);
    CHECK(resolve_api_route("get", "/v1/models") == ApiRoute::NotFound);
    CHECK(resolve_api_route("GET", "/v1/models?x=1") == ApiRoute::NotFound);
    CHECK(resolve_api_route("GET", "/v1") == ApiRoute::NotFound);
    CHECK(resolve_api_route("GET", "") == ApiRoute::NotFound);
    CHECK(resolve_api_route("POST", "/api/chat/") == ApiRoute::NotFound);
    CHECK(resolve_api_route("", "/health") == ApiRoute::NotFound);
}

TEST_CASE("api route: a query string is gone before the route is resolved") {
    const std::string req = "GET /api/ps?verbose=1 HTTP/1.1\r\nHost: xbox\r\n\r\n";
    const xllama::HttpHead head = xllama::parse_http_head(req);
    REQUIRE(head.status == 0);
    CHECK(resolve_api_route(head.method, head.path) == ApiRoute::Ps);
    CHECK(head.query == "verbose=1"); // kept for the routes that read it
}

TEST_CASE("api route: an animation upload carries its file name in the query") {
    const std::string req = "POST /api/animations?name=wave.vrma HTTP/1.1\r\nHost: xbox\r\n"
                            "Content-Length: 4\r\n\r\n....";
    const xllama::HttpHead head = xllama::parse_http_head(req);
    REQUIRE(head.status == 0);
    CHECK(resolve_api_route(head.method, head.path) == ApiRoute::AnimationsUpload);
    CHECK(head.query == "name=wave.vrma");
    CHECK(head.content_length == 4);
}

TEST_CASE("api route: the table names each method and path once") {
    std::set<std::pair<std::string, std::string>> seen;
    for (const xllama::ApiRouteEntry& entry : xllama::kApiRoutes) {
        CAPTURE(entry.path);
        CHECK(entry.route != ApiRoute::NotFound);
        CHECK(entry.route != ApiRoute::Preflight);
        CHECK(entry.method != "OPTIONS");
        CHECK(seen.emplace(std::string(entry.method), std::string(entry.path)).second);
    }
}

TEST_CASE("api route: the shared handlers take exactly their routes") {
    int chat = 0;
    int embedding = 0;
    for (const xllama::ApiRouteEntry& entry : xllama::kApiRoutes) {
        chat += xllama::api_route_is_chat(entry.route) ? 1 : 0;
        embedding += xllama::api_route_is_embedding(entry.route) ? 1 : 0;
        CHECK_FALSE((xllama::api_route_is_chat(entry.route) &&
                     xllama::api_route_is_embedding(entry.route)));
    }
    CHECK(chat == 3);
    CHECK(embedding == 3);
    CHECK_FALSE(xllama::api_route_is_chat(ApiRoute::NotFound));
    CHECK_FALSE(xllama::api_route_is_embedding(ApiRoute::Preflight));
}

TEST_CASE("nyx hot update: the caps and file names are the documented ones") {
    CHECK(xllama::kNyxReloadFile == "nyx-reload.txt");
    CHECK(xllama::kNyxPersonaFile == "nyx-persona.txt");
    CHECK(xllama::kNyxUpdateFile == "nyx-update.json");
    CHECK(xllama::kNyxPersonaMaxBytes == 16384);
    CHECK(xllama::kNyxUpdateMaxBytes == 4096);
    CHECK(xllama::kNyxBrainModelDir == "qwen3-4b-uncensored");
    CHECK(xllama::kNyxBrainModelFile == "Qwen3-4B-Uncensored-Q4_K_M.gguf");
    // Both PUT caps sit under the framing cap, so read_request's 8 MiB bound
    // never answers before the route's own 413.
    CHECK(xllama::kNyxPersonaMaxBytes < xllama::kHttpMaxBody);
    CHECK(xllama::kNyxUpdateMaxBytes < xllama::kHttpMaxBody);
}

TEST_CASE("nyx hot update: a reload marker differs on every touch") {
    CHECK(xllama::nyx_reload_marker(1735689600000, 1) == "1735689600000 1\n");
    // Same millisecond, next counter: the page compares content, so the two
    // touches must not spell the same marker.
    CHECK(xllama::nyx_reload_marker(1735689600000, 2) !=
          xllama::nyx_reload_marker(1735689600000, 1));
    CHECK(xllama::nyx_reload_ok_json("1735689600000 1") ==
          "{\"ok\":true,\"marker\":\"1735689600000 1\"}");
    CHECK(xllama::nyx_persona_ok_json(0) == "{\"ok\":true,\"bytes\":0}");
    CHECK(xllama::nyx_update_ok_json("1.16.0", 42) ==
          "{\"ok\":true,\"version\":\"1.16.0\",\"bytes\":42}");
}

TEST_CASE("nyx hot update: an update notice needs version and url strings") {
    const auto notice = xllama::nyx_parse_update_notice(
        "{\"version\":\"1.16.0\",\"url\":\"https://example.invalid/x.msix\"}");
    REQUIRE(notice);
    CHECK(notice->version == "1.16.0");
    CHECK(notice->url == "https://example.invalid/x.msix");

    // Extra fields of any shape ride along; the stored body is verbatim.
    const auto extra = xllama::nyx_parse_update_notice(
        " { \"url\" : \"u\", \"notes\" : [\"a\", {\"b\": 1.5e2}], \"version\" : \"2\","
        " \"staged\": true, \"when\": null } \n");
    REQUIRE(extra);
    CHECK(extra->version == "2");
    CHECK(extra->url == "u");

    // Escapes decode, so the status reply names the version as written.
    const auto escaped =
        xllama::nyx_parse_update_notice("{\"version\":\"1.16.0\\u0021\",\"url\":\"u\"}");
    REQUIRE(escaped);
    CHECK(escaped->version == "1.16.0!");

    for (const char* body :
         {"", "{}", "{\"version\":\"1\"}", "{\"url\":\"u\"}", "{\"version\":\"\",\"url\":\"u\"}",
          "{\"version\":\"1\",\"url\":\"\"}", "{\"version\":1,\"url\":\"u\"}",
          "{\"version\":\"1\",\"url\":null}", "{\"version\":\"1\",\"url\":\"u\"} trailing",
          "{\"version\":\"1\",\"url\":\"u\",}", "[{\"version\":\"1\",\"url\":\"u\"}]",
          "{\"version\":\"1\",\"url\":\"u\"", "not json"}) {
        CAPTURE(body);
        CHECK_FALSE(xllama::nyx_parse_update_notice(body));
    }

    // Nesting past the cap refuses instead of recursing on a hostile body.
    std::string deep = "{\"version\":\"1\",\"url\":\"u\",\"x\":";
    deep += std::string(64, '[');
    deep += std::string(64, ']');
    deep += "}";
    CHECK_FALSE(xllama::nyx_parse_update_notice(deep));
}

TEST_CASE("nyx hot update: the status body names every field") {
    xllama::NyxHotStatus status;
    status.animations_bundled = 12;
    CHECK(xllama::nyx_status_json(status) ==
          "{\"ok\":true,\"animations\":{\"bundled\":12,\"local\":0,\"total\":0},"
          "\"persona_present\":false,\"update_notice\":{\"present\":false},"
          "\"brain_qwen_present\":false,"
          "\"renderer\":{\"state\":\"\",\"overrides\":[]}}");

    status.animations_local = 3;
    status.animations_total = 14; // one local clip shadows a bundled name
    status.persona_present = true;
    status.update_present = true;
    status.update_version = "1.16.0";
    status.brain_qwen_present = true;
    status.renderer_state = "error:load boom";
    status.renderer_overrides = {{"nyx3d.html", 1234}};
    CHECK(xllama::nyx_status_json(status) ==
          "{\"ok\":true,\"animations\":{\"bundled\":12,\"local\":3,\"total\":14},"
          "\"persona_present\":true,"
          "\"update_notice\":{\"present\":true,\"version\":\"1.16.0\"},"
          "\"brain_qwen_present\":true,"
          "\"renderer\":{\"state\":\"error:load boom\","
          "\"overrides\":[{\"name\":\"nyx3d.html\",\"bytes\":1234}]}}");

    // A stored notice that does not parse is present without a version.
    status.update_version.clear();
    CHECK(xllama::nyx_status_json(status).find("\"update_notice\":{\"present\":true}") !=
          std::string::npos);
}

TEST_CASE("nyx renderer patch: only the four stage files, each capped") {
    CHECK(xllama::nyx_renderer_file_cap("nyx3d.html") == 512 * 1024);
    CHECK(xllama::nyx_renderer_file_cap("three.min.js") == 2 * 1024 * 1024);
    CHECK(xllama::nyx_renderer_file_cap("GLTFLoader.js") == 1024 * 1024);
    CHECK(xllama::nyx_renderer_file_cap("nyx-model.glb") == 32 * 1024 * 1024);
    for (const char* name : {"", "nyx.png", "../nyx3d.html", "Assets/nyx3d.html", "NYX3D.HTML",
                             "patch.txt", "nyx3d.html "}) {
        CAPTURE(name);
        CHECK_FALSE(xllama::nyx_renderer_file_cap(name));
    }
    CHECK(xllama::nyx_renderer_ok_json("nyx3d.html", 42) ==
          "{\"ok\":true,\"name\":\"nyx3d.html\",\"bytes\":42}");
}
