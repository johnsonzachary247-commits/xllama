// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT
#include <doctest/doctest.h>

#include "xllama/api_route.h"
#include "xllama/nyx_brain.h"

#include <string>

TEST_CASE("nyx brain constants match the catalogue pin") {
    using namespace xllama;
    CHECK(kNyxBrainId == "lfm2-2.6b");
    CHECK(kNyxBrainBytes == 1563668704ULL);
    CHECK(kNyxBrainSha256.size() == 64);
    CHECK(kNyxBrainChunkMaxBytes == 8 * 1024 * 1024);
}

TEST_CASE("nyx brain chunk offset parsing") {
    using namespace xllama;
    CHECK(nyx_brain_query_offset("offset=0") == 0ULL);
    CHECK(nyx_brain_query_offset("offset=8388608") == 8388608ULL);
    CHECK(nyx_brain_query_offset("x=1&offset=42") == 42ULL);
    CHECK_FALSE(nyx_brain_query_offset(""));
    CHECK_FALSE(nyx_brain_query_offset("offset="));
    CHECK_FALSE(nyx_brain_query_offset("offset=-1"));
    CHECK_FALSE(nyx_brain_query_offset("offset=12x"));
    CHECK_FALSE(nyx_brain_query_offset("xoffset=12"));
    CHECK_FALSE(nyx_brain_query_offset("offset=99999999999"));
}

TEST_CASE("nyx brain status, page and routes") {
    using namespace xllama;
    const std::string json = nyx_brain_status_json(false, 0, 8388608);
    CHECK(json.find("\"installed\":false") != std::string::npos);
    CHECK(json.find("\"part_bytes\":8388608") != std::string::npos);
    CHECK(json.find("\"total_bytes\":1563668704") != std::string::npos);
    CHECK(nyx_brain_upload_page().find("/api/nyx/brain/chunk") != std::string::npos);
    CHECK(resolve_api_route("GET", "/api/nyx/brain") == ApiRoute::NyxBrain);
    CHECK(resolve_api_route("PUT", "/api/nyx/brain/chunk") == ApiRoute::NyxBrainChunk);
    CHECK(resolve_api_route("PUT", "/api/nyx/brain/license") == ApiRoute::NyxBrainLicense);
    CHECK(resolve_api_route("POST", "/api/nyx/brain/finalize") == ApiRoute::NyxBrainFinalize);
    CHECK(resolve_api_route("GET", "/api/nyx/brain/upload") == ApiRoute::NyxBrainUpload);
    CHECK(resolve_api_route("PUT", "/api/nyx/brain") == ApiRoute::NotFound);
}
