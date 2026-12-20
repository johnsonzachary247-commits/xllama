# Nyx neural voice (Kokoro-82M)

Design and status for replacing Nyx's robotic Windows `SpeechSynthesizer`
voice with a local neural voice on the console. The text frontend is in
`include/xllama/nyx_voice.h` (host-tested); the console inference half is
not wired yet, so the system voice is still what speaks.

## Choice

Kokoro-82M v1.0 (Apache-2.0, StyleTTS2-derived, 24 kHz) is the pick over
Piper/VITS and KittenTTS: it is the only small local model whose prosody
reads as a natural young female voice rather than a good synthetic one
(`af_heart`, `af_bella`, `af_sky`, `af_jessica` were the candidate presets;
Zach picked **`af_heart`** from samples on 2026-12-19, so Heart is the
default voice, `kNyxVoiceDefaultPreset`, with the picker as override).
Piper medium voices synthesize roughly five times faster but keep a flat,
buzzy ceiling; KittenTTS nano is tiny (about 24 MB) with noticeably weaker
intonation. Console `SpeechSynthesizer` voices are only the
Microsoft-signed voices installed on the system, so there is no neural
voice to unlock there. Cloud TTS was ruled out for the default path: Nyx
is all-local, and a key/credits dependency plus network latency does not
fit push-to-talk conversation.

Measured on a 4-vCPU host with the int8 ONNX export, one three-sentence
reply (about 5.7 s of audio) synthesized in 2.6–4.9 s depending on voice
(RTF about 0.5–0.7); Piper medium took about 0.6 s for the same text.
Sentence-chunked synthesis therefore matters: the first sentence is the
time-to-first-audio, the rest synthesizes while she speaks. Series S CPU
and DirectML numbers are unmeasured until the console half exists.

## Files (optional download, never bundled)

No model ships in the MSIX. The voice pack downloads into
`LocalState\nyx-voice\`, like the optional Qwen brain, and absence or any
failure falls back to `SpeechSynthesizer`:

| File                   | Size    | Notes                                   |
| ---------------------- | ------- | --------------------------------------- |
| `kokoro-v1.0.int8.onnx` | ~92 MB  | int8 export; fp16 is ~163 MB            |
| `voices-v1.0.bin`       | ~28 MB  | 54 voice packs; one voice is ~0.5 MB    |
| `lexicon-en-us.txt`     | ~6 MB   | word → phonemes, sherpa-onnx format     |
| `tokens.txt`            | <1 MB   | phoneme → token id                      |

Trimming `voices-v1.0.bin` to the female en-US voices Zach picks is an
easy later saving; the full pack keeps the voice picker open.

## Frontend (landed)

`nyx_voice.h` is WinRT-free and host-tested (`tests/test_nyx_voice.cpp`):

- `nyx_voice_split_sentences` chunks a reply for streaming synthesis.
- `NyxVoiceFrontend` parses the lexicon and token files and maps a
  sentence to Kokoro `input_ids` (0-padded, capped at 510). This is the
  lexicon frontend sherpa-onnx v2 uses for Kokoro, so there is no
  espeak-ng (GPL) and no Python in the package. Unknown words are spelled
  by letter name instead of dropped, and counted for logging.
- `nyx_voice_style_offset` picks the voice-pack style row for a phoneme
  count (row n − 1, 256 floats).

## Console half (next, after 1.15.8 compiles)

1. Load the pack from `LocalState\nyx-voice\` when present (size caps in
   `nyx_voice.h`); catalogue-style download entry with pinned hashes, the
   same route as the optional brain.
2. Run the graph through the `onnxruntime.dll` already in the package
   (CPU first; DirectML only if the int8 graph partitions cleanly —
   measure, do not assume). Inputs: `input_ids`, `style`, `speed`;
   output 24 kHz float32 PCM.
3. Synthesize sentence by sentence on a worker thread, queue PCM into the
   existing `MediaPlayer` path (or an `AudioGraph` frame input node),
   keep `SetNyxSpeaking` mouth/animation hooks driven by playback, and
   keep Talk barge-in pausing playback before transcription.
4. Voice picker in the Nyx side panel over the en-US female presets,
   persisted like the outfit toggles; system voice remains the fallback
   and the "off" state.
5. Console validation: time-to-first-audio per sentence, resident memory
   alongside the 1.2B brain and Whisper, and Talk round-trip with the
   Qwen3-4B brain before calling it shipped.
