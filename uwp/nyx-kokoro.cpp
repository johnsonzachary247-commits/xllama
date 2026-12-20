// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT
// Kokoro af_heart voice-out; contract and pack layout in nyx-kokoro.h.
// CPU execution provider first (the int8 graph's dynamic-quantize ops
// are CPU-shaped; host RTF ~0.5), DirectML only if CPU session creation
// itself fails. The engine (session + lexicon + voice slice) is cached
// across replies and keyed by the pack files' sizes/mtimes, so a LAN
// re-push of changed files reloads on the next reply with no restart,
// and a pack that failed to load/synthesize is latched bad for that
// stamp instead of failing slowly on every reply.

#include "pch.h"

#ifdef XLLAMA_UWP

    #include "nyx-kokoro.h"

// clang-format off
    #include <windows.h>
    #include <eh.h>
    #include <onnxruntime_cxx_api.h>
    #include <dml_provider_factory.h>
// clang-format on

    #include "xllama/nyx_voice.h"
    #include "xllama/platform.h"

    #include <algorithm>
    #include <chrono>
    #include <cmath>
    #include <cstdint>
    #include <cstdio>
    #include <cstring>
    #include <deque>
    #include <fstream>
    #include <memory>
    #include <mutex>
    #include <optional>
    #include <stdexcept>
    #include <string>
    #include <thread>
    #include <utility>
    #include <vector>
    #include <winrt/Windows.Media.Core.h>
    #include <winrt/Windows.Storage.Streams.h>

namespace xllama {
namespace {

using winrt::Windows::Media::Playback::MediaPlayer;
using winrt::Windows::UI::Core::CoreDispatcher;
using winrt::Windows::UI::Core::CoreDispatcherPriority;

constexpr std::size_t kVoiceFloats = kNyxVoiceMaxTokens * kNyxVoiceStyleDim; // 510 x 256
constexpr std::size_t kAfHeartIndexInPack = 3; // sherpa 54-voice order, byte-verified
constexpr std::size_t kTokensMaxBytes = 1024 * 1024;
constexpr std::size_t kLevelSliceSamples = 3120; // 130 ms at 24 kHz, the mouth timer's tick

struct PackFile {
    std::string_view name;
    std::size_t cap;
};
constexpr PackFile kPackFiles[] = {
    {kNyxVoiceModelFile, kNyxVoiceModelMaxBytes},
    {kNyxVoiceVoicesFile, kNyxVoiceVoicesMaxBytes},
    {kNyxVoiceLexiconFile, kNyxVoiceLexiconMaxBytes},
    {kNyxVoiceTokensFile, kTokensMaxBytes},
};

std::filesystem::path pack_dir(const std::filesystem::path& local_root) {
    return local_root / std::string(kNyxVoiceDir);
}

// Sizes + mtimes of the four files, or empty when any is absent,
// empty, or over its cap. This is both the presence check and the
// engine-cache / bad-pack latch key.
std::string pack_stamp(const std::filesystem::path& local_root) {
    std::string stamp;
    for (const PackFile& file : kPackFiles) {
        const std::filesystem::path path = pack_dir(local_root) / std::string(file.name);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec))
            return {};
        const std::uint64_t bytes = std::filesystem::file_size(path, ec);
        if (ec || bytes == 0 || bytes > file.cap)
            return {};
        const auto mtime = std::filesystem::last_write_time(path, ec);
        if (ec)
            return {};
        stamp += std::string(file.name) + ":" + std::to_string(bytes) + ":" +
                 std::to_string(mtime.time_since_epoch().count()) + ";";
    }
    return stamp;
}

bool read_pack_file(const std::filesystem::path& path, std::size_t cap, std::string& out) {
    std::error_code ec;
    const std::uint64_t bytes = std::filesystem::file_size(path, ec);
    if (ec || bytes == 0 || bytes > cap)
        return false;
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    out.assign(static_cast<std::size_t>(bytes), '\0');
    in.read(out.data(), static_cast<std::streamsize>(bytes));
    return in.gcount() == static_cast<std::streamsize>(bytes);
}

struct Engine {
    std::string stamp;
    NyxVoiceFrontend frontend;
    std::vector<float> voice; // af_heart only: kVoiceFloats
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> session;
    std::string ids_input; // "input_ids" (onnx-community) or "tokens" (sherpa)
};

std::mutex g_engine_mtx; // serializes load + synth; one utterance at a time
std::shared_ptr<Engine> g_engine;
std::string g_bad_stamp;

// Load (or reuse) the engine for `stamp`. Caller holds g_engine_mtx.
// Nullopt on any failure; the caller latches the stamp bad.
std::shared_ptr<Engine> load_engine(const std::filesystem::path& local_root,
                                    const std::string& stamp) {
    if (g_engine && g_engine->stamp == stamp)
        return g_engine;
    g_engine.reset();
    const std::filesystem::path dir = pack_dir(local_root);
    auto engine = std::make_shared<Engine>();
    engine->stamp = stamp;

    std::string lexicon, tokens, voices;
    if (!read_pack_file(dir / std::string(kNyxVoiceLexiconFile), kNyxVoiceLexiconMaxBytes,
                        lexicon) ||
        !read_pack_file(dir / std::string(kNyxVoiceTokensFile), kTokensMaxBytes, tokens) ||
        !read_pack_file(dir / std::string(kNyxVoiceVoicesFile), kNyxVoiceVoicesMaxBytes, voices)) {
        log_output("[xllama] nyx-voice: pack file unreadable, system voice fallback\n");
        return nullptr;
    }
    const std::size_t entries = engine->frontend.load_lexicon(lexicon);
    const std::size_t symbols = engine->frontend.load_tokens(tokens);
    if (!engine->frontend.ready() || entries < 1000) {
        // The raw sherpa lexicon ("word phones", no "||") lands here:
        // the pack lexicon must be in nyx_voice.h format.
        log_output("[xllama] nyx-voice: lexicon/tokens unusable (" + std::to_string(entries) +
                   " entries, " + std::to_string(symbols) +
                   " tokens), system voice fallback\n");
        return nullptr;
    }

    if (voices.size() % (kVoiceFloats * sizeof(float)) != 0) {
        log_output("[xllama] nyx-voice: voices file is not whole 510x256 voices (" +
                   std::to_string(voices.size()) + " bytes), system voice fallback\n");
        return nullptr;
    }
    const std::size_t voice_count = voices.size() / (kVoiceFloats * sizeof(float));
    std::size_t base_voice = 0;
    if (voice_count == 1) {
        base_voice = 0; // af_heart-only file
    } else if (voice_count > kAfHeartIndexInPack) {
        base_voice = kAfHeartIndexInPack; // sherpa multi-voice pack order
    } else {
        log_output("[xllama] nyx-voice: " + std::to_string(voice_count) +
                   "-voice pack is ambiguous for af_heart, system voice fallback\n");
        return nullptr;
    }
    engine->voice.resize(kVoiceFloats);
    std::memcpy(engine->voice.data(),
                voices.data() + base_voice * kVoiceFloats * sizeof(float),
                kVoiceFloats * sizeof(float));

    const std::wstring model_path =
        (dir / std::string(kNyxVoiceModelFile)).wstring();
    engine->env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "nyx-voice");
    const auto make_session = [&](bool dml) {
        Ort::SessionOptions options;
        // EXTENDED, not ALL: diffuse.cpp found ALL's layout transforms
        // crash session init on some exports; EXTENDED loads cleanly.
        options.SetGraphOptimizationLevel(ORT_ENABLE_EXTENDED);
        options.SetIntraOpNumThreads(4);
        options.SetInterOpNumThreads(1);
        if (dml) {
            options.SetExecutionMode(ORT_SEQUENTIAL);
            options.DisableMemPattern();
            Ort::ThrowOnError(
                OrtSessionOptionsAppendExecutionProvider_DML(options, /*device_id=*/0));
        }
        return std::make_unique<Ort::Session>(*engine->env, model_path.c_str(), options);
    };
    const char* ep = "cpu";
    try {
        engine->session = make_session(false);
    } catch (const std::exception& e) {
        log_output(std::string("[xllama] nyx-voice: CPU session failed (") + e.what() +
                   "), trying DirectML\n");
        engine->session = make_session(true); // throws -> caller latches
        ep = "dml";
    }

    Ort::AllocatorWithDefaultOptions alloc;
    bool have_style = false, have_speed = false;
    for (std::size_t i = 0; i < engine->session->GetInputCount(); ++i) {
        auto name = engine->session->GetInputNameAllocated(i, alloc);
        if (std::strcmp(name.get(), "input_ids") == 0 || std::strcmp(name.get(), "tokens") == 0)
            engine->ids_input = name.get();
        else if (std::strcmp(name.get(), "style") == 0)
            have_style = true;
        else if (std::strcmp(name.get(), "speed") == 0)
            have_speed = true;
    }
    if (engine->ids_input.empty() || !have_style || !have_speed) {
        log_output("[xllama] nyx-voice: model inputs are not input_ids/tokens+style+speed, "
                   "system voice fallback\n");
        return nullptr;
    }
    log_output("[xllama] nyx-voice: kokoro af_heart ready (" + std::string(ep) + ", " +
               std::to_string(entries) + " lexicon entries, " + std::to_string(voice_count) +
               "-voice pack)\n");
    g_engine = engine;
    return engine;
}

struct Chunk {
    std::vector<std::uint8_t> wav;
    std::vector<float> levels; // RMS mouth level per kLevelSliceSamples
};

void append_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
        out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFF));
}
void append_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}
void append_tag(std::vector<std::uint8_t>& out, const char* tag) {
    out.insert(out.end(), tag, tag + 4);
}

// 24 kHz mono float PCM -> 16-bit WAV bytes + per-130ms RMS levels.
Chunk pcm_to_chunk(const float* pcm, std::size_t samples) {
    Chunk chunk;
    chunk.wav.reserve(44 + samples * 2);
    append_tag(chunk.wav, "RIFF");
    append_u32(chunk.wav, static_cast<std::uint32_t>(36 + samples * 2));
    append_tag(chunk.wav, "WAVE");
    append_tag(chunk.wav, "fmt ");
    append_u32(chunk.wav, 16);
    append_u16(chunk.wav, 1); // PCM
    append_u16(chunk.wav, 1); // mono
    append_u32(chunk.wav, static_cast<std::uint32_t>(kNyxVoiceSampleRate));
    append_u32(chunk.wav, static_cast<std::uint32_t>(kNyxVoiceSampleRate * 2));
    append_u16(chunk.wav, 2);  // block align
    append_u16(chunk.wav, 16); // bits
    append_tag(chunk.wav, "data");
    append_u32(chunk.wav, static_cast<std::uint32_t>(samples * 2));
    const std::size_t fade = std::min<std::size_t>(samples / 2, 120); // 5 ms, anti-click
    for (std::size_t i = 0; i < samples; ++i) {
        float sample = std::max(-1.0f, std::min(1.0f, pcm[i]));
        if (i < fade)
            sample *= static_cast<float>(i) / static_cast<float>(fade);
        else if (i + fade >= samples)
            sample *= static_cast<float>(samples - i) / static_cast<float>(fade);
        append_u16(chunk.wav,
                   static_cast<std::uint16_t>(static_cast<std::int16_t>(sample * 32767.0f)));
    }
    for (std::size_t begin = 0; begin < samples; begin += kLevelSliceSamples) {
        const std::size_t end = std::min(samples, begin + kLevelSliceSamples);
        double squares = 0;
        for (std::size_t i = begin; i < end; ++i)
            squares += static_cast<double>(pcm[i]) * pcm[i];
        const double rms = std::sqrt(squares / static_cast<double>(end - begin));
        chunk.levels.push_back(static_cast<float>(std::min(1.0, rms * 6.0)));
    }
    return chunk;
}

// One sentence -> chunk. Nullopt with `speakable=false` for text with
// no tokens (skip it); nullopt with speakable=true is a real failure.
std::optional<Chunk> synthesize(Engine& engine, const std::string& sentence, bool& speakable) {
    std::size_t oov = 0;
    std::vector<std::int64_t> ids = engine.frontend.text_to_ids(sentence, &oov);
    speakable = ids.size() > 2;
    if (!speakable)
        return std::nullopt;
    if (oov > 0)
        log_output("[xllama] nyx-voice: " + std::to_string(oov) +
                   " out-of-lexicon word(s) spelled out\n");
    const std::size_t phonemes = ids.size() - 2; // strip the 0 pads
    float* style = engine.voice.data() + nyx_voice_style_offset(phonemes);
    float speed = 1.0f;
    Ort::MemoryInfo cpu_mem =
        Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeCPU);
    const std::int64_t ids_shape[] = {1, static_cast<std::int64_t>(ids.size())};
    const std::int64_t style_shape[] = {1, static_cast<std::int64_t>(kNyxVoiceStyleDim)};
    const std::int64_t speed_shape[] = {1};
    Ort::Value inputs[] = {
        Ort::Value::CreateTensor<std::int64_t>(cpu_mem, ids.data(), ids.size(), ids_shape, 2),
        Ort::Value::CreateTensor<float>(cpu_mem, style, kNyxVoiceStyleDim, style_shape, 2),
        Ort::Value::CreateTensor<float>(cpu_mem, &speed, 1, speed_shape, 1),
    };
    const char* input_names[] = {engine.ids_input.c_str(), "style", "speed"};
    Ort::AllocatorWithDefaultOptions alloc;
    auto output_name = engine.session->GetOutputNameAllocated(0, alloc);
    const char* output_names[] = {output_name.get()};
    auto outputs = engine.session->Run(Ort::RunOptions{nullptr}, input_names, inputs, 3,
                                       output_names, 1);
    auto info = outputs[0].GetTensorTypeAndShapeInfo();
    const std::size_t samples = info.GetElementCount();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || samples == 0 ||
        samples > static_cast<std::size_t>(kNyxVoiceSampleRate) * 30) {
        log_output("[xllama] nyx-voice: implausible waveform (" + std::to_string(samples) +
                   " samples)\n");
        return std::nullopt;
    }
    return pcm_to_chunk(outputs[0].GetTensorData<float>(), samples);
}

// ---- Playback queue -------------------------------------------------------
// One utterance owns the player at a time; `generation` supersedes it
// (new reply, barge-in stop). All fields under g_state_mtx; callbacks
// and player calls happen outside it, on the UI dispatcher.

struct State {
    std::mutex mtx;
    std::uint64_t generation = 0;
    bool active = false;
    bool playing = false;
    bool synth_done = false;
    bool failed = false;      // nothing enqueued and synthesis failed
    bool callback_sent = true;
    std::size_t chunks_enqueued = 0;
    std::deque<Chunk> queue;
    std::vector<float> current_levels;
    std::chrono::steady_clock::time_point current_started{};
    MediaPlayer player{nullptr};
    CoreDispatcher dispatcher{nullptr};
    NyxKokoroCallbacks callbacks;
};
State g_state;

void post_to_ui(CoreDispatcher const& dispatcher, std::function<void()> fn) {
    if (!dispatcher) {
        fn();
        return;
    }
    dispatcher.RunAsync(CoreDispatcherPriority::Normal, [fn = std::move(fn)] { fn(); });
}

// If the utterance is drained, fire finished/fallback exactly once.
void maybe_finish() {
    std::function<void()> callback;
    CoreDispatcher dispatcher{nullptr};
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        if (!g_state.active || !g_state.synth_done || g_state.playing ||
            !g_state.queue.empty() || g_state.callback_sent)
            return;
        g_state.callback_sent = true;
        g_state.active = false;
        g_state.current_levels.clear();
        callback = g_state.failed ? g_state.callbacks.fallback : g_state.callbacks.finished;
        dispatcher = g_state.dispatcher;
    }
    if (callback)
        post_to_ui(dispatcher, std::move(callback));
}

// UI thread: play the next queued chunk, or finish.
void play_next(std::uint64_t generation) {
    Chunk chunk;
    MediaPlayer player{nullptr};
    std::function<void(bool)> set_speaking;
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        if (!g_state.active || generation != g_state.generation || g_state.playing)
            return;
        if (g_state.queue.empty()) {
            // Synth still running; enqueue will re-post. If it already
            // finished, maybe_finish below settles the utterance.
        } else {
            chunk = std::move(g_state.queue.front());
            g_state.queue.pop_front();
            g_state.playing = true;
            g_state.current_levels = chunk.levels;
            g_state.current_started = std::chrono::steady_clock::now();
            player = g_state.player;
            set_speaking = g_state.callbacks.set_speaking;
        }
    }
    if (!player) {
        maybe_finish();
        return;
    }
    try {
        using namespace winrt::Windows::Storage::Streams;
        InMemoryRandomAccessStream stream;
        DataWriter writer(stream);
        writer.WriteBytes(chunk.wav);
        writer.StoreAsync().get();
        writer.DetachStream();
        stream.Seek(0);
        player.Source(winrt::Windows::Media::Core::MediaSource::CreateFromStream(
            stream, L"audio/wav"));
        player.Play();
        if (set_speaking)
            set_speaking(true);
    } catch (...) {
        log_output("[xllama] nyx-voice: chunk playback failed, advancing queue\n");
        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            if (generation == g_state.generation)
                g_state.playing = false;
        }
        play_next(generation);
    }
}

bool generation_current(std::uint64_t generation) {
    std::lock_guard<std::mutex> lock(g_state.mtx);
    return g_state.active && generation == g_state.generation;
}

void worker(std::uint64_t generation, std::filesystem::path local_root, std::string stamp,
            std::vector<std::string> sentences) {
    _set_se_translator([](unsigned int code, EXCEPTION_POINTERS*) {
        char buffer[48];
        std::snprintf(buffer, sizeof(buffer), "SEH 0x%08X", code);
        throw std::runtime_error(buffer);
    });
    bool failed = false;
    bool any_speakable = false;
    try {
        for (const std::string& sentence : sentences) {
            if (!generation_current(generation))
                return; // superseded or stopped; the new owner settles state
            std::optional<Chunk> chunk;
            {
                std::lock_guard<std::mutex> lock(g_engine_mtx);
                if (stamp == g_bad_stamp) {
                    failed = true;
                    break;
                }
                std::shared_ptr<Engine> engine = load_engine(local_root, stamp);
                if (!engine) {
                    g_bad_stamp = stamp;
                    failed = true;
                    break;
                }
                bool speakable = false;
                const auto started = std::chrono::steady_clock::now();
                chunk = synthesize(*engine, sentence, speakable);
                any_speakable = any_speakable || speakable;
                if (chunk) {
                    const double seconds =
                        static_cast<double>(chunk->levels.size()) * 0.13;
                    const double ms = std::chrono::duration<double, std::milli>(
                                          std::chrono::steady_clock::now() - started)
                                          .count();
                    log_output("[xllama] nyx-voice: chunk " + std::to_string(seconds) +
                               "s audio synthesized in " + std::to_string(ms) + " ms\n");
                } else if (speakable) {
                    failed = true;
                    break;
                }
            }
            if (!chunk)
                continue; // nothing speakable in this sentence
            bool kick = false;
            CoreDispatcher dispatcher{nullptr};
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                if (!g_state.active || generation != g_state.generation)
                    return;
                g_state.queue.push_back(std::move(*chunk));
                ++g_state.chunks_enqueued;
                kick = !g_state.playing && g_state.queue.size() == 1;
                dispatcher = g_state.dispatcher;
            }
            if (kick)
                post_to_ui(dispatcher, [generation] { play_next(generation); });
        }
    } catch (const std::exception& e) {
        log_output(std::string("[xllama] nyx-voice: synthesis failed: ") + e.what() + "\n");
        failed = true;
    } catch (...) {
        log_output("[xllama] nyx-voice: synthesis failed (unknown)\n");
        failed = true;
    }
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        if (!g_state.active || generation != g_state.generation)
            return;
        g_state.synth_done = true;
        // Fallback only when she said nothing at all; a mid-utterance
        // failure ends after the queued chunks instead of repeating
        // the whole reply in the system voice. Unspeakable text (no
        // tokens anywhere) also falls back, without latching the pack.
        g_state.failed = g_state.chunks_enqueued == 0 && (failed || !any_speakable);
        if (failed && g_state.chunks_enqueued == 0) {
            std::lock_guard<std::mutex> engine_lock(g_engine_mtx);
            g_bad_stamp = stamp;
        }
    }
    maybe_finish();
}

} // namespace

bool nyx_kokoro_pack_present(const std::filesystem::path& local_root) {
    return !pack_stamp(local_root).empty();
}

void nyx_kokoro_preload(const std::filesystem::path& local_root) {
    const std::string stamp = pack_stamp(local_root);
    if (stamp.empty())
        return;
    std::thread([local_root, stamp] {
        std::lock_guard<std::mutex> lock(g_engine_mtx);
        if (stamp != g_bad_stamp && !load_engine(local_root, stamp))
            g_bad_stamp = stamp;
    }).detach();
}

bool nyx_kokoro_speak(MediaPlayer const& player, CoreDispatcher const& dispatcher,
                      const std::filesystem::path& local_root, const std::string& utf8_text,
                      NyxKokoroCallbacks callbacks) {
    const std::string stamp = pack_stamp(local_root);
    if (stamp.empty() || !player)
        return false;
    {
        std::lock_guard<std::mutex> lock(g_engine_mtx);
        if (stamp == g_bad_stamp)
            return false;
    }
    std::vector<std::string> sentences = nyx_voice_split_sentences(utf8_text);
    if (sentences.empty())
        return false;
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        generation = ++g_state.generation;
        g_state.active = true;
        g_state.playing = false;
        g_state.synth_done = false;
        g_state.failed = false;
        g_state.callback_sent = false;
        g_state.chunks_enqueued = 0;
        g_state.queue.clear();
        g_state.current_levels.clear();
        g_state.player = player;
        g_state.dispatcher = dispatcher;
        g_state.callbacks = std::move(callbacks);
    }
    std::thread(worker, generation, local_root, stamp, std::move(sentences)).detach();
    return true;
}

bool nyx_kokoro_on_media_ended() {
    std::uint64_t generation = 0;
    CoreDispatcher dispatcher{nullptr};
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        if (!g_state.active)
            return false;
        g_state.playing = false;
        g_state.current_levels.clear();
        generation = g_state.generation;
        dispatcher = g_state.dispatcher;
    }
    post_to_ui(dispatcher, [generation] { play_next(generation); });
    return true;
}

void nyx_kokoro_stop() {
    std::lock_guard<std::mutex> lock(g_state.mtx);
    ++g_state.generation;
    g_state.active = false;
    g_state.playing = false;
    g_state.synth_done = true;
    g_state.callback_sent = true;
    g_state.queue.clear();
    g_state.current_levels.clear();
}

std::optional<double> nyx_kokoro_current_level() {
    std::lock_guard<std::mutex> lock(g_state.mtx);
    if (!g_state.active || !g_state.playing || g_state.current_levels.empty())
        return std::nullopt;
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                                         g_state.current_started)
                               .count();
    const std::size_t index = static_cast<std::size_t>(elapsed / 0.13);
    if (index >= g_state.current_levels.size())
        return static_cast<double>(g_state.current_levels.back());
    return static_cast<double>(g_state.current_levels[index]);
}

} // namespace xllama

#endif // XLLAMA_UWP
