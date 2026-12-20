// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT
// Nyx neural voice on the console: Kokoro-82M (af_heart, Zach's pick
// 2026-12-19) through the onnxruntime.dll the package already ships.
// The text frontend is include/xllama/nyx_voice.h (host-tested); this is
// the UWP half: load the optional pack from LocalState nyx-voice folder
// (PUT /api/nyx/voice pushes it over LAN), synthesize sentence by
// sentence on a worker thread, and queue 24 kHz WAV chunks into the
// existing MediaPlayer. Absent pack or any failure before the first
// chunk plays falls back to the caller's SpeechSynthesizer path; a
// failure after speech started just ends the utterance, so she never
// repeats herself in the robot voice. See docs/nyx-voice.md.
//
// voices-v1.0.bin layout, both accepted: a single voice
// (510 rows x 256 float32 = 522240 bytes, e.g. onnx-community
// voices/af_heart.bin) is used as-is; a multi-voice pack (the
// sherpa-onnx voices.bin is 54 such voices concatenated, 28200960
// bytes) is sliced at the af_heart index, 3, verified 2026-12-20 by
// exact byte match of af_heart.bin inside the sherpa pack. A 2- or
// 3-voice file is ambiguous and refused (system-voice fallback).
#pragma once

#ifdef XLLAMA_UWP

    #include <cstdint>
    #include <filesystem>
    #include <functional>
    #include <optional>
    #include <string>
    #include <winrt/Windows.Media.Playback.h>
    #include <winrt/Windows.UI.Core.h>

namespace xllama {

struct NyxKokoroCallbacks {
    // Playback started/stopped (UI thread). The mouth timer reads
    // nyx_kokoro_current_level() while speaking.
    std::function<void(bool)> set_speaking;
    // Queue drained after a fully spoken utterance (UI thread): the
    // caller clears speaking and resumes listening.
    std::function<void()> finished;
    // Nothing was spoken (pack unusable, synth failed, no speakable
    // tokens): the caller speaks the same text with SpeechSynthesizer.
    // The pack stamp is latched bad, so the retry's nyx_kokoro_speak
    // returns false at once instead of failing slowly again; pushing
    // changed pack files over LAN clears the latch.
    std::function<void()> fallback;
};

// Cheap presence check: all four pack files exist within their caps
// (nyx_voice.h). Does not load anything.
bool nyx_kokoro_pack_present(const std::filesystem::path& local_root);

// Warm the engine cache in the background (Nyx entry), so the first
// reply does not pay lexicon parse + session load. No-op when the pack
// is absent or latched bad.
void nyx_kokoro_preload(const std::filesystem::path& local_root);

// Start speaking utf8 text with af_heart. Returns false synchronously
// when the pack is absent/oversized/latched-bad (caller falls back
// immediately); true when a worker took the utterance, in which case
// exactly one of finished/fallback fires unless nyx_kokoro_stop() or a
// newer nyx_kokoro_speak supersedes it. UI thread only.
bool nyx_kokoro_speak(winrt::Windows::Media::Playback::MediaPlayer const& player,
                      winrt::Windows::UI::Core::CoreDispatcher const& dispatcher,
                      const std::filesystem::path& local_root, const std::string& utf8_text,
                      NyxKokoroCallbacks callbacks);

// The MediaPlayer's MediaEnded/MediaFailed: advance the chunk queue.
// True when a Kokoro utterance owns playback (the caller must not clear
// speaking or resume listening; finished/fallback will). False when the
// system voice owns the player and the caller's handler runs as before.
bool nyx_kokoro_on_media_ended();

// Barge-in / voice off / leaving Nyx mode: drop queued chunks and
// suppress finished/fallback. The caller pauses the player itself.
void nyx_kokoro_stop();

// Mouth level 0..1 from the playing chunk's PCM RMS in ~130 ms slices,
// or nullopt when Kokoro is not the voice playing (caller pulses).
std::optional<double> nyx_kokoro_current_level();

} // namespace xllama

#endif // XLLAMA_UWP
