// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT
// The LAN API's route table: which request line reaches which handler.
// WinRT-free so the host suite can test it; uwp/api-server.cpp switches on the
// result and holds no method or path literal of its own. The reference for each
// route is docs/api-endpoint.md.
#pragma once

#include <string_view>

namespace xllama {

enum class ApiRoute {
    NotFound,  // unknown path, or a known path with another method: 404
    Preflight, // OPTIONS on any path (CORS)
    Health,
    Models,
    Tags,
    OllamaVersion,
    OllamaShow,
    Catalog,
    Ps,
    Pull,
    Delete,
    ChatCompletions,
    OllamaChat,
    OllamaGenerate,
    OllamaEmbed,
    OllamaEmbeddings, // deprecated single-prompt adapter
    Embeddings,
    Preferences,
    TrainingStatus,
    ImagesGenerations,
    AudioTranscriptions,
    Rerank,
    Animations,        // GET /api/animations: bundled + LocalState clips
    AnimationsUpload,  // POST /api/animations?name=<file>: raw .vrma/.glb body
    AnimationsDelete,  // DELETE /api/animations?name=<file>: local clips only
    AnimationsFile,    // GET /api/animations/file?name=<file>: raw local bytes
    NyxStatus,         // GET /api/nyx/status: hot-update state (nyx_hot_update.h)
    NyxReload,         // POST /api/nyx/reload: touch nyx-reload.txt
    NyxPersona,        // GET /api/nyx/persona: stored persona text, or empty
    NyxPersonaPut,     // PUT /api/nyx/persona: replace it, then touch reload
    NyxUpdate,         // GET /api/nyx/update: stored update notice, or 404
    NyxUpdatePut,      // PUT /api/nyx/update: store a notice, then touch reload
    NyxRenderer,       // GET /api/nyx/renderer?name=<file>: override bytes, or 404
    NyxRendererPut,    // PUT /api/nyx/renderer?name=<file>: patch one renderer file
    NyxRendererDelete, // DELETE /api/nyx/renderer?name=<file>: back to baked file
    NyxPhoneUrl,       // GET /api/nyx/phone-url: phone-spot URL, or empty
    NyxPhoneUrlPut,    // PUT /api/nyx/phone-url: set it (https/http only)
    NyxVoicePut,       // PUT /api/nyx/voice?name=<file>: one Kokoro pack file
    NyxModel,          // GET /api/nyx/model: custom GLB state (nyx_model.h)
    NyxModelPut,       // PUT /api/nyx/model?name=<file.glb>: replace Roxy's model
    NyxModelDelete,    // DELETE /api/nyx/model: back to the baked model
    NyxModelUpload,    // GET /api/nyx/model/upload: PC upload page (progress)
    NyxModels,         // GET /api/nyx/models: avatar library (bundled + stored)
    NyxModelsPut,      // PUT /api/nyx/models?name=<file.glb>: store in library
    NyxModelsSelect,   // POST /api/nyx/models/select?name=<file.glb|bundled>
    NyxModelsDelete,   // DELETE /api/nyx/models?name=<file.glb>: drop stored
    NyxBrain,          // GET /api/nyx/brain: LFM2 brain state (nyx_brain.h)
    NyxBrainChunk,     // PUT /api/nyx/brain/chunk?offset=N: append one chunk
    NyxBrainLicense,   // PUT /api/nyx/brain/license: catalogue LICENSE file
    NyxBrainFinalize,  // POST /api/nyx/brain/finalize: verify + promote .part
    NyxBrainUpload,    // GET /api/nyx/brain/upload: PC upload page (chunked)
    NyxSay,            // POST /api/nyx/say: speak body text on the TV
    NyxLook,           // POST /api/nyx/look: store a vision frame (JPEG body)
};

struct ApiRouteEntry {
    std::string_view method;
    std::string_view path;
    ApiRoute route;
};

// Every method and path the server answers, apart from the OPTIONS preflight.
// `path` is HttpHead::path: the query string is already removed, and the match
// is exact (case-sensitive, no trailing slash).
inline constexpr ApiRouteEntry kApiRoutes[] = {
    {"GET", "/", ApiRoute::Health},
    {"GET", "/health", ApiRoute::Health},
    {"GET", "/v1/models", ApiRoute::Models},
    {"GET", "/api/tags", ApiRoute::Tags},
    {"GET", "/api/version", ApiRoute::OllamaVersion},
    {"POST", "/api/show", ApiRoute::OllamaShow},
    {"GET", "/api/catalog", ApiRoute::Catalog},
    {"GET", "/api/ps", ApiRoute::Ps},
    {"POST", "/api/pull", ApiRoute::Pull},
    {"DELETE", "/api/delete", ApiRoute::Delete},
    {"POST", "/v1/chat/completions", ApiRoute::ChatCompletions},
    {"POST", "/api/chat", ApiRoute::OllamaChat},
    {"POST", "/api/generate", ApiRoute::OllamaGenerate},
    {"POST", "/api/embed", ApiRoute::OllamaEmbed},
    {"POST", "/api/embeddings", ApiRoute::OllamaEmbeddings},
    {"POST", "/v1/embeddings", ApiRoute::Embeddings},
    {"POST", "/v1/preferences", ApiRoute::Preferences},
    {"GET", "/v1/training/status", ApiRoute::TrainingStatus},
    {"POST", "/v1/images/generations", ApiRoute::ImagesGenerations},
    {"POST", "/v1/audio/transcriptions", ApiRoute::AudioTranscriptions},
    {"POST", "/v1/rerank", ApiRoute::Rerank},
    {"GET", "/api/animations", ApiRoute::Animations},
    {"POST", "/api/animations", ApiRoute::AnimationsUpload},
    {"DELETE", "/api/animations", ApiRoute::AnimationsDelete},
    {"GET", "/api/animations/file", ApiRoute::AnimationsFile},
    {"GET", "/api/nyx/status", ApiRoute::NyxStatus},
    {"POST", "/api/nyx/reload", ApiRoute::NyxReload},
    {"GET", "/api/nyx/persona", ApiRoute::NyxPersona},
    {"PUT", "/api/nyx/persona", ApiRoute::NyxPersonaPut},
    {"GET", "/api/nyx/update", ApiRoute::NyxUpdate},
    {"PUT", "/api/nyx/update", ApiRoute::NyxUpdatePut},
    {"GET", "/api/nyx/renderer", ApiRoute::NyxRenderer},
    {"PUT", "/api/nyx/renderer", ApiRoute::NyxRendererPut},
    {"DELETE", "/api/nyx/renderer", ApiRoute::NyxRendererDelete},
    {"GET", "/api/nyx/phone-url", ApiRoute::NyxPhoneUrl},
    {"PUT", "/api/nyx/phone-url", ApiRoute::NyxPhoneUrlPut},
    {"PUT", "/api/nyx/voice", ApiRoute::NyxVoicePut},
    {"GET", "/api/nyx/model", ApiRoute::NyxModel},
    {"PUT", "/api/nyx/model", ApiRoute::NyxModelPut},
    {"DELETE", "/api/nyx/model", ApiRoute::NyxModelDelete},
    {"GET", "/api/nyx/model/upload", ApiRoute::NyxModelUpload},
    {"GET", "/api/nyx/models", ApiRoute::NyxModels},
    {"PUT", "/api/nyx/models", ApiRoute::NyxModelsPut},
    {"POST", "/api/nyx/models/select", ApiRoute::NyxModelsSelect},
    {"DELETE", "/api/nyx/models", ApiRoute::NyxModelsDelete},
    {"GET", "/api/nyx/brain", ApiRoute::NyxBrain},
    {"PUT", "/api/nyx/brain/chunk", ApiRoute::NyxBrainChunk},
    {"PUT", "/api/nyx/brain/license", ApiRoute::NyxBrainLicense},
    {"POST", "/api/nyx/brain/finalize", ApiRoute::NyxBrainFinalize},
    {"GET", "/api/nyx/brain/upload", ApiRoute::NyxBrainUpload},
    {"POST", "/api/nyx/say", ApiRoute::NyxSay},
    {"POST", "/api/nyx/look", ApiRoute::NyxLook},
};

constexpr ApiRoute resolve_api_route(std::string_view method, std::string_view path) {
    if (method == "OPTIONS")
        return ApiRoute::Preflight;
    for (const ApiRouteEntry& entry : kApiRoutes) {
        if (entry.method == method && entry.path == path)
            return entry.route;
    }
    return ApiRoute::NotFound;
}

// The three text routes share one handler, and so do the three embedding ones.
constexpr bool api_route_is_chat(ApiRoute route) {
    return route == ApiRoute::ChatCompletions || route == ApiRoute::OllamaChat ||
           route == ApiRoute::OllamaGenerate;
}

constexpr bool api_route_is_embedding(ApiRoute route) {
    return route == ApiRoute::OllamaEmbed || route == ApiRoute::OllamaEmbeddings ||
           route == ApiRoute::Embeddings;
}

} // namespace xllama
