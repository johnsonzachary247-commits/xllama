// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT
#include <doctest/doctest.h>

#include "xllama/api_route.h"
#include "xllama/nyx_model.h"

#include <cstdint>
#include <string>

namespace {

// A minimal GLB: header + JSON chunk (+ optional padding to a declared
// length), enough for the structural validation.
std::string glb(const std::string& json, std::uint32_t version = 2, std::uint32_t declared = 0) {
    std::string body = "glTF";
    auto u32 = [&body](std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            body.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
    };
    u32(version);
    u32(declared ? declared : static_cast<std::uint32_t>(20 + json.size()));
    u32(static_cast<std::uint32_t>(json.size()));
    body += "JSON";
    body += json;
    return body;
}

const char* kSkinned = R"({"meshes":[{}],"skins":[{}],"nodes":[]})";

} // namespace

TEST_CASE("nyx custom model validation") {
    using namespace xllama;
    CHECK(nyx_custom_model_error(glb(kSkinned)).empty());
    CHECK(nyx_custom_model_error("").find("empty") != std::string::npos);
    CHECK(nyx_custom_model_error("not a glb at all........").find("magic") != std::string::npos);
    CHECK(nyx_custom_model_error(glb(kSkinned, 1)).find("2.0") != std::string::npos);
    CHECK(nyx_custom_model_error(glb(kSkinned, 2, 9999)).find("truncated") != std::string::npos);
    CHECK(nyx_custom_model_error(glb(R"({"nodes":[]})")).find("no meshes") != std::string::npos);
    CHECK(nyx_custom_model_error(glb(R"({"meshes":[{}]})")).find("no skin") != std::string::npos);
    std::string huge(kNyxCustomModelMaxBytes + 1, 'x');
    CHECK(nyx_custom_model_error(huge).find("64 MiB") != std::string::npos);
}

TEST_CASE("nyx custom model name and status") {
    using namespace xllama;
    CHECK(nyx_custom_model_name("Roxy RV1.glb") == "Roxy RV1.glb");
    CHECK(nyx_custom_model_name("C:\\Users\\zach\\Roxy.glb") == "Roxy.glb");
    CHECK(nyx_custom_model_name("../../etc/passwd") == "passwd");
    CHECK(nyx_custom_model_name("..hidden.glb") == "hidden.glb");
    CHECK(nyx_custom_model_name("<script>.glb") == "script.glb");
    const std::string json = nyx_custom_model_status_json(true, 123, "Roxy.glb");
    CHECK(json.find("\"custom\":true") != std::string::npos);
    CHECK(json.find("\"bytes\":123") != std::string::npos);
    CHECK(json.find("\"name\":\"Roxy.glb\"") != std::string::npos);
    CHECK(nyx_custom_model_upload_page().find("/api/nyx/model") != std::string::npos);
}

TEST_CASE("nyx custom model routes") {
    using namespace xllama;
    CHECK(resolve_api_route("GET", "/api/nyx/model") == ApiRoute::NyxModel);
    CHECK(resolve_api_route("PUT", "/api/nyx/model") == ApiRoute::NyxModelPut);
    CHECK(resolve_api_route("DELETE", "/api/nyx/model") == ApiRoute::NyxModelDelete);
    CHECK(resolve_api_route("GET", "/api/nyx/model/upload") == ApiRoute::NyxModelUpload);
    CHECK(resolve_api_route("POST", "/api/nyx/model") == ApiRoute::NotFound);
}
