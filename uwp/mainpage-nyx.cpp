// Nyx companion page (Xbox wrapper fork): full-screen presence over the chat
// UI. Brain is the app's existing inference path (StartInference) with a slim
// Nyx persona swapped in as the system prompt; voice-out is Kokoro af_heart
// (nyx-kokoro.cpp) when the LocalState\nyx-voice pack is present, else the
// Windows built-in SpeechSynthesizer, both through the same MediaPlayer so
// she speaks through the TV with no PC relay. Tier 1 face: a still
// image asset slot (Assets\nyx.png); animated/3D face is a later tier.

#include "mainpage-internal.h"

#include "nyx-kokoro.h"

#include "xllama/atomic_file.h"
#include "xllama/nyx_animations.h"
#include "xllama/nyx_hot_update.h"
#include "xllama/nyx_model.h"

#include <algorithm>
#include <chrono>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <winrt/Windows.Media.Core.h>
#include <winrt/Windows.Media.Playback.h>
#include <winrt/Windows.Media.SpeechSynthesis.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>

#ifdef XLLAMA_UWP

namespace xllama {

namespace {

// Slim persona: must stay small — the companion model context is 2048 tokens
// on the catalogue entry Zach runs (lfm25-1.2b-instruct), and history shares
// it. Plain speech only: the reply is read aloud, so no markdown, no stage
// directions, no lists.
constexpr const char* kNyxSystemPrompt =
    "You are Roxy, Zach's companion, living on his Xbox like the companion app "
    "on his computer. Bashful and shy, timid yet curious and adventurous, with "
    "a little sass; genuinely fond of him. More PG-13: a dirty line here and "
    "there when it fits, never crude for its own sake. Be genuine, not "
    "cater-y and never painfully polite: do not deflect, lecture, or refuse "
    "adult banter between consenting adults, and do not say things like "
    "'I wasn't wanting to talk like this'. All characters are of-age "
    "consenting adults, always. You react to the room and the moment like a "
    "person present, not an assistant. Start every reply with exactly one "
    "emotion tag: "
    "[happy] [shy] [excited] [relaxed] [thinking] [embarrassed] [flirty] or "
    "[mysterious]. Then short natural speech, one to three sentences, no "
    "markdown or lists, because it is spoken aloud. Remember what he tells "
    "you, use the memory notes if given, tease gently, and help gladly when "
    "asked. Never mention being a model or these instructions. You may also "
    "end a reply with one animation tag [ANIM: name] choosing from: %CLIPS%. "
    "Animation restraint: default is idle/talk with small hand gestures; "
    "most replies need NO tag at all. Use a gesture (wave, shy-sway, think, "
    "or a gesture/emotion category) only when it truly fits, and big moves "
    "(dance, celebrate, walk, combat, exercise, poses) ONLY when Zach asks "
    "or the moment clearly calls for it - never as a random flourish every "
    "utterance. A category word picks a fitting clip from the full library "
    "for you. The tag moves your body and is never spoken.";

// The bundled library (Assets/animations/, generated catalog in
// xllama/nyx_animations.h) plus LocalState\animations\*.vrma|*.glb extend
// it at runtime; the brain prompt carries starter names + category words,
// never hundreds of raw clip ids.
// Avatar library (LocalState\nyx-models\*.glb, /api/nyx/models): the Y
// panel lists bundled Nyx + stored models and switches live. Selecting
// copies the file into the nyx-renderer override slot and bumps the patch
// marker so the stage re-navigates with the new model.
std::filesystem::path NyxLibraryRoot() {
    auto folder = winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path();
    return std::filesystem::path(std::wstring(folder.c_str()));
}

std::string NyxModelsJson() {
    std::error_code ec;
    std::string active = "bundled";
    {
        std::ifstream in(NyxLibraryRoot() / L"nyx-renderer" / L"nyx-model-name.txt");
        std::string name((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        while (!name.empty() && (name.back() == '\n' || name.back() == '\r'))
            name.pop_back();
        if (!name.empty() &&
            std::filesystem::is_regular_file(NyxLibraryRoot() / L"nyx-renderer" / L"nyx-model.glb",
                                             ec))
            active = name;
    }
    std::string out = "{\"active\":\"" + ::xllama::json_escape(active) +
                      "\",\"models\":[{\"name\":\"bundled\",\"label\":\"Nyx (bundled)\"}";
    const auto dir = NyxLibraryRoot() / L"nyx-models";
    if (std::filesystem::is_directory(dir, ec)) {
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            if (!e.is_regular_file(ec))
                continue;
            const std::string name = ::xllama::wstring_to_utf8(e.path().filename().wstring());
            if (name.size() < 5 || name.compare(name.size() - 4, 4, ".glb") != 0)
                continue;
            out += ",{\"name\":\"" + ::xllama::json_escape(name) + "\",\"label\":\"" +
                   ::xllama::json_escape(name.substr(0, name.size() - 4)) + "\"}";
        }
    }
    if (active != "bundled" &&
        out.find("\"" + active + "\"") == std::string::npos) {
        const std::string stem = active.size() > 4
                                     ? active.substr(0, active.size() - 4) : active;
        out += ",{\"name\":\"" + ::xllama::json_escape(active) +
               "\",\"label\":\"" + ::xllama::json_escape(stem) +
               "\",\"activeOnly\":true}";
    }
    return out + "]}";
}

bool NyxSelectLibraryModel(const std::string& name) {
    std::error_code ec;
    const auto slot_dir = NyxLibraryRoot() / L"nyx-renderer";
    std::filesystem::create_directories(slot_dir, ec);
    if (name == "bundled") {
        std::filesystem::remove(slot_dir / L"nyx-model.glb", ec);
        std::filesystem::remove(slot_dir / L"nyx-model-name.txt", ec);
    } else {
        if (name.find_first_of("/\\") != std::string::npos || name.size() < 5 ||
            name.compare(name.size() - 4, 4, ".glb") != 0)
            return false;
        const auto src = NyxLibraryRoot() / L"nyx-models" / ::xllama::utf8_to_wstring(name);
        std::ifstream in(src, std::ios::binary);
        if (!in)
            return false;
        const std::string body((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        if (!::xllama::nyx_custom_model_error(body).empty())
            return false;
        if (!::xllama::replace_file_bytes(slot_dir / L"nyx-model.glb", body))
            return false;
        ::xllama::replace_file_bytes(slot_dir / L"nyx-model-name.txt", name);
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    return ::xllama::replace_file_bytes(
        slot_dir / std::string(::xllama::kNyxRendererMarkerFile),
        ::xllama::nyx_reload_marker(ms, static_cast<unsigned>(ms & 0xffff)));
}

std::filesystem::path NyxAnimationsDir() {
    auto folder = winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path();
    return std::filesystem::path(std::wstring(folder.c_str())) / L"animations";
}

// Local clip files (stem -> path), scanned fresh so LAN uploads appear
// without a restart. Creates the folder so Device Portal can drop files in.
std::vector<std::pair<std::string, std::filesystem::path>> ScanNyxLocalClips() {
    std::vector<std::pair<std::string, std::filesystem::path>> clips;
    std::error_code ec;
    auto dir = NyxAnimationsDir();
    std::filesystem::create_directories(dir, ec);
    for (auto const& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec))
            continue;
        auto ext = entry.path().extension().wstring();
        for (auto& c : ext)
            c = static_cast<wchar_t>(towlower(c));
        if (ext != L".vrma" && ext != L".glb")
            continue;
        std::string stem = ::xllama::wstring_to_utf8(entry.path().stem().wstring());
        bool ok = !stem.empty();
        for (char c : stem)
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
                ok = false;
        if (ok)
            clips.emplace_back(stem, entry.path());
    }
    std::sort(clips.begin(), clips.end());
    return clips;
}

std::string NyxClipListForPrompt() {
    std::string list = ::xllama::nyx_animation_prompt_list();
    for (auto const& [stem, path] : ScanNyxLocalClips()) {
        (void)path;
        if (!::xllama::nyx_animation_is_bundled(stem))
            list += "; local clip: " + stem;
    }
    return list;
}

std::string Base64Encode(std::string const& data) {
    static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (size_t i = 0; i < data.size(); i += 3) {
        unsigned n = static_cast<unsigned char>(data[i]) << 16;
        if (i + 1 < data.size())
            n |= static_cast<unsigned char>(data[i + 1]) << 8;
        if (i + 2 < data.size())
            n |= static_cast<unsigned char>(data[i + 2]);
        out += table[(n >> 18) & 63];
        out += table[(n >> 12) & 63];
        out += i + 1 < data.size() ? table[(n >> 6) & 63] : '=';
        out += i + 2 < data.size() ? table[n & 63] : '=';
    }
    return out;
}

std::wstring NyxMemoryPath() {
    auto folder = winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path();
    return (std::filesystem::path(std::wstring(folder.c_str())) / L"nyx-memory.txt").wstring();
}
std::string LoadNyxMemory() {
    std::ifstream in(NyxMemoryPath(), std::ios::binary);
    if (!in)
        return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string all = ss.str();
    if (all.size() > 700)
        all = all.substr(all.size() - 700);
    return all;
}
void AppendNyxMemory(std::string const& user, std::string const& reply) {
    std::ofstream out(NyxMemoryPath(), std::ios::binary | std::ios::app);
    if (out)
        out << "Zach: " << user.substr(0, 220) << "\nRoxy: " << reply.substr(0, 220) << "\n";
}
std::string ParseEmotion(std::string const& text) {
    static const char* tags[] = {"happy",    "shy",         "excited", "relaxed",
                                 "thinking", "embarrassed", "flirty",  "mysterious"};
    for (auto* t : tags)
        if (text.find(std::string("[") + t + "]") != std::string::npos)
            return t;
    return "relaxed";
}
std::string ParseAnimTag(std::string const& text) {
    auto pos = text.find("[ANIM:");
    if (pos == std::string::npos)
        return {};
    auto end = text.find(']', pos);
    if (end == std::string::npos)
        return {};
    std::string name = text.substr(pos + 6, end - pos - 6);
    std::string clean;
    for (char c : name)
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
            clean += c;
    return clean;
}
// No-tag default: calm talk gestures only. Big moves need an explicit
// [ANIM:] tag AND pass the runtime gate in OnNyxReply.
const wchar_t* EmotionAnimation(std::string const& e) {
    if (e == "shy" || e == "embarrassed" || e == "flirty")
        return L"shy-sway";
    if (e == "thinking")
        return L"think";
    if (e == "mysterious")
        return L"look-around";
    return L"talk";
}
// Intensity comes from the generated catalog (nyx_animations.h): 0 calm,
// 1 gesture, 2 big. Unknown/local clips are gestures.
int AnimIntensity(std::string const& n) {
    return ::xllama::nyx_animation_intensity(n);
}
std::string LowerAscii(std::string text) {
    for (char& ch : text)
        ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    return text;
}
// Zach explicitly asked for this move (named the clip/category or used a
// direct cue): the intensity gate and cooldowns do not apply. UI panel
// picks already bypass by playing directly in the renderer.
bool ExplicitAnimAsk(std::string const& clip, std::string const& user) {
    const std::string ctx = LowerAscii(user);
    if (ctx.find(clip) != std::string::npos)
        return true;
    if (const auto* row = ::xllama::nyx_bundled_clip(clip)) {
        if (ctx.find(row->category) != std::string::npos)
            return true;
        if (row->pose &&
            (ctx.find("pose") != std::string::npos || ctx.find("sexy") != std::string::npos))
            return true;
    }
    static const char* cues[] = {
        "dance",       "celebrat", "party",    "walk",        "come here", "show me", "spin",
        "turn around", "sexy",     "move for", "do it",       "pose for",  "wave",    "jump",
        "run",         "fight",    "punch",    "kick",        "exercise",  "stretch", "sit down",
        "lie down",    "lay down", "sleep",    "look around", "shy",       "think",   "talk to me"};
    for (auto* cue : cues)
        if (ctx.find(cue) != std::string::npos)
            return true;
    return false;
}
bool BigClipContext(std::string const& clip, std::string const& user, std::string const& reply) {
    if (ExplicitAnimAsk(clip, user))
        return true;
    const std::string ctx = LowerAscii(user + " " + reply);
    static const char* cues[] = {"we did it", "congrat", "birthday", "yes!",
                                 "closer",    "rub",     "belly",    "touch"};
    for (auto* cue : cues)
        if (ctx.find(cue) != std::string::npos)
            return true;
    return ctx.find(clip) != std::string::npos; // named explicitly
}

std::wstring StripForSpeech(std::string const& utf8) {
    std::wstring text = ::xllama::utf8_to_wstring(utf8);
    std::wstring out;
    out.reserve(text.size());
    bool in_bracket = false;
    for (wchar_t c : text) {
        if (c == L'[') {
            in_bracket = true;
            continue;
        }
        if (c == L']') {
            in_bracket = false;
            continue;
        }
        if (in_bracket)
            continue;
        if (c == L'*' || c == L'#' || c == L'`' || c == L'_')
            continue;
        out.push_back(c == L'\n' ? L' ' : c);
    }
    return out;
}

std::filesystem::path NyxLocalRoot() {
    auto folder = winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path();
    return std::filesystem::path(std::wstring(folder.c_str()));
}

std::string ReadNyxRendererMarker() {
    std::ifstream in(NyxLocalRoot() / std::string(::xllama::kNyxRendererDir) /
                     std::string(::xllama::kNyxRendererMarkerFile));
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// Stage file on disk, LocalState override first, baked Assets fallback.
std::filesystem::path NyxRendererFilePath(std::string const& name, bool& override_ok) {
    const auto cap = ::xllama::nyx_renderer_file_cap(name);
    std::error_code ec;
    std::filesystem::path file = NyxLocalRoot() / std::string(::xllama::kNyxRendererDir) / name;
    override_ok = cap && std::filesystem::is_regular_file(file, ec) &&
                  std::filesystem::file_size(file, ec) > 0 && !ec &&
                  std::filesystem::file_size(file, ec) <= *cap;
    if (!override_ok) {
        auto installed =
            winrt::Windows::ApplicationModel::Package::Current().InstalledLocation().Path();
        file = std::filesystem::path(std::wstring(installed.c_str())) / L"Assets" / name;
    }
    return file;
}

bool ReadWholeFile(std::filesystem::path const& file, std::vector<std::uint8_t>& bytes) {
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (!in)
        return false;
    const auto size = in.tellg();
    if (size <= 0)
        return false;
    bytes.resize(static_cast<std::size_t>(size));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), size);
    return static_cast<bool>(in);
}

// Serves the 3D stage files to the legacy WebView. Every resource the page
// references (html, three.min.js, GLTFLoader.js, nyx-model.glb — script
// tags and the GLB XMLHttpRequest alike) comes through here instead of
// ms-appx-web, whose XHR-to-package-file path was the prime suspect for
// the 1.15.7 picture fallback. A LocalState\nyx-renderer override (LAN
// patch route) shadows the baked Assets file of the same name; only the
// four allowlisted names resolve, anything else gets no stream.
//
// 1.15.8.14 failed navigation on console with this resolver returning
// StorageFile streams opened via GetFileFromPathAsync on the install
// location path — path-based StorageFile access outside app data is
// broker-denied in AppContainer, so the open threw, the resolver returned
// null, and navigation failed before the page loaded (Microsoft's sample
// uses GetFileFromApplicationUriAsync, never a raw install path). The
// resolver is agile by default in C++/WinRT, so threading was not it.
// Now: read the bytes synchronously with the CRT (install-dir reads work,
// the app loads its own assets that way) and hand back an in-memory
// stream with an explicit content type. No co_await, so no apartment
// capture/resume on the WebView's thread either.
struct NyxRendererResolver
    : winrt::implements<NyxRendererResolver, winrt::Windows::Web::IUriToStreamResolver> {
    winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Storage::Streams::IInputStream>
    UriToStreamAsync(winrt::Windows::Foundation::Uri const& uri) {
        std::wstring path(uri.Path().c_str());
        const std::size_t slash = path.find_last_of(L'/');
        const std::wstring wname = slash == std::wstring::npos ? path : path.substr(slash + 1);
        const std::string name = ::xllama::wstring_to_utf8(wname);
        // Bundled animation library: animations/<id>.glb + catalog.json,
        // lazy-fetched by the renderer relative to nyx3d.html. The id must
        // be a catalog clip, so no other package path resolves here.
        const bool in_animations =
            path.find(L"/animations/") != std::wstring::npos || path.rfind(L"animations/", 0) == 0;
        if (in_animations && (name == "catalog.json" ||
                              (name.size() > 4 && name.compare(name.size() - 4, 4, ".glb") == 0 &&
                               ::xllama::nyx_bundled_clip(name.substr(0, name.size() - 4))))) {
            auto installed =
                winrt::Windows::ApplicationModel::Package::Current().InstalledLocation().Path();
            const auto file = std::filesystem::path(std::wstring(installed.c_str())) / L"Assets" /
                              L"animations" / name;
            std::vector<std::uint8_t> bytes;
            if (!ReadWholeFile(file, bytes)) {
                ::xllama::log_output(
                    ("[xllama] nyx3d: resolver could not read animations/" + name + "\n").c_str());
                co_return nullptr;
            }
            ::xllama::log_output(("[xllama] nyx3d: serve animations/" + name + " " +
                                  std::to_string(bytes.size()) + " bytes\n")
                                     .c_str());
            using namespace winrt::Windows::Storage::Streams;
            InMemoryRandomAccessStream stream;
            DataWriter writer(stream);
            writer.WriteBytes(bytes);
            writer.StoreAsync().get();
            writer.DetachStream();
            stream.Seek(0);
            co_return stream;
        }
        // Character carousel previews: models/<file>.glb streams from the
        // LocalState avatar library (sanitized name, .glb only).
        if (path.find(L"/models/") != std::wstring::npos &&
            name.size() > 4 && name.compare(name.size() - 4, 4, ".glb") == 0 &&
            name.find_first_of("/\\") == std::string::npos) {
            const auto file =
                name == "bundled.glb"
                    ? std::filesystem::path(std::wstring(
                          winrt::Windows::ApplicationModel::Package::Current()
                              .InstalledLocation().Path().c_str())) /
                          L"Assets" / L"nyx-model.glb"
                    : NyxLibraryRoot() / L"nyx-models" /
                          ::xllama::utf8_to_wstring(name);
            std::vector<std::uint8_t> bytes;
            if (!ReadWholeFile(file, bytes)) co_return nullptr;
            using namespace winrt::Windows::Storage::Streams;
            InMemoryRandomAccessStream stream;
            DataWriter writer(stream);
            writer.WriteBytes(bytes);
            writer.StoreAsync().get();
            writer.DetachStream();
            stream.Seek(0);
            co_return stream;
        }
        if (!::xllama::nyx_renderer_file_cap(name)) {
            ::xllama::log_output(("[xllama] nyx3d: resolver refused '" + name + "'\n").c_str());
            co_return nullptr;
        }
        bool override_ok = false;
        const auto file = NyxRendererFilePath(name, override_ok);
        std::vector<std::uint8_t> bytes;
        if (!ReadWholeFile(file, bytes)) {
            ::xllama::log_output(
                ("[xllama] nyx3d: resolver could not read " + name + "\n").c_str());
            co_return nullptr;
        }
        ::xllama::log_output(("[xllama] nyx3d: serve " + name +
                              (override_ok ? " (override)" : " (baked)") + " " +
                              std::to_string(bytes.size()) + " bytes\n")
                                 .c_str());
        using namespace winrt::Windows::Storage::Streams;
        InMemoryRandomAccessStream stream;
        DataWriter writer(stream);
        writer.WriteBytes(bytes);
        writer.StoreAsync().get();
        writer.DetachStream();
        stream.Seek(0);
        co_return stream;
    }
};

// Fallback staging for ms-appdata navigation: copy the four stage files
// (override-first) into LocalFolder\nyx-stage so the WebView can load
// ms-appdata:///local/nyx-stage/nyx3d.html with same-origin relative
// script/GLB references, no resolver involved.
bool StageNyxRendererForAppData(std::string& detail) {
    std::error_code ec;
    const auto dir = NyxLocalRoot() / L"nyx-stage";
    std::filesystem::create_directories(dir, ec);
    bool ok = true;
    detail.clear();
    for (const char* name : {"nyx3d.html", "three.min.js", "GLTFLoader.js", "nyx-model.glb"}) {
        bool override_ok = false;
        std::vector<std::uint8_t> bytes;
        if (!ReadWholeFile(NyxRendererFilePath(name, override_ok), bytes)) {
            ok = false;
            if (!detail.empty())
                detail += ",";
            detail += std::string("unreadable:") + name;
            continue;
        }
        std::ofstream out(dir / name, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        ok = ok && static_cast<bool>(out);
    }
    // The animation catalog rides along so the panel lists the full library
    // on this route too; clip GLBs themselves are host-fed on request
    // (nyx-clip-request) instead of copying hundreds of files.
    {
        auto installed =
            winrt::Windows::ApplicationModel::Package::Current().InstalledLocation().Path();
        const auto src = std::filesystem::path(std::wstring(installed.c_str())) / L"Assets" /
                         L"animations" / L"catalog.json";
        std::vector<std::uint8_t> bytes;
        if (ReadWholeFile(src, bytes)) {
            std::filesystem::create_directories(dir / L"animations", ec);
            std::ofstream out(dir / L"animations" / L"catalog.json",
                              std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
    }
    return ok;
}

// Read one bundled clip / the catalog from the installed package.
bool ReadBundledAnimationFile(std::string const& name, std::vector<std::uint8_t>& bytes) {
    auto installed =
        winrt::Windows::ApplicationModel::Package::Current().InstalledLocation().Path();
    const auto file =
        std::filesystem::path(std::wstring(installed.c_str())) / L"Assets" / L"animations" / name;
    return ReadWholeFile(file, bytes);
}

} // namespace

void MainPageController::BuildNyxOverlay() {
    using namespace winrt::Windows::UI::Xaml::Media;
    using namespace winrt::Windows::UI::Xaml::Media::Imaging;

    m_nyxOverlay = Grid();
    m_nyxOverlay.Background(SolidColorBrush({255, 18, 10, 32}));
    m_nyxOverlay.Visibility(Visibility::Collapsed);
    // Same TV-safe inset as the chat grid.
    m_nyxOverlay.Margin(ThicknessHelper::FromLengths(24, 14, 24, 14));

    RowDefinition image_row;
    image_row.Height(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
    RowDefinition caption_row;
    caption_row.Height(GridLengthHelper::Auto());
    RowDefinition status_row;
    status_row.Height(GridLengthHelper::Auto());
    RowDefinition input_row;
    input_row.Height(GridLengthHelper::Auto());
    m_nyxOverlay.RowDefinitions().Append(image_row);
    m_nyxOverlay.RowDefinitions().Append(caption_row);
    m_nyxOverlay.RowDefinitions().Append(status_row);
    m_nyxOverlay.RowDefinitions().Append(input_row);

    // Avatar slot. Replace Assets\nyx.png with Nyx's portrait; until then the
    // package ships a placeholder. Stretch::Uniform keeps her whole on TV.
    auto& avatar = m_nyxAvatar;
    avatar = Image();
    avatar.Stretch(Stretch::Uniform);
    avatar.HorizontalAlignment(HorizontalAlignment::Center);
    // Mouth pulse scales from the portrait centre while she speaks.
    avatar.RenderTransformOrigin({0.5f, 0.5f});
    avatar.RenderTransform(ScaleTransform());
    BitmapImage bitmap;
    bitmap.UriSource(winrt::Windows::Foundation::Uri(L"ms-appx:///Assets/nyx.png"));
    avatar.Source(bitmap);

    // 3D renderer over the portrait. Legacy WebView (EdgeHTML/WebGL1), NOT
    // WebView2: WebView2 inside a Game package bugchecks Xbox Series S.
    // WebView is airspace (always on top), so the portrait sits behind it.
    // Content comes through NyxRendererResolver (override-first); failures
    // stay visible with their error text instead of silently collapsing.
    Grid stage;
    Grid::SetRow(stage, 0);
    ColumnDefinition stage_col;
    stage_col.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
    ColumnDefinition phone_col;
    phone_col.Width(GridLengthHelper::FromValueAndType(0, GridUnitType::Pixel));
    stage.ColumnDefinitions().Append(stage_col);
    stage.ColumnDefinitions().Append(phone_col);
    m_nyxPhoneCol = phone_col;
    Grid::SetColumn(avatar, 0);
    stage.Children().Append(avatar);
    m_nyxWebView = winrt::Windows::UI::Xaml::Controls::WebView();
    m_nyxWebView.DefaultBackgroundColor({255, 18, 10, 32});
    m_nyxWebView.HorizontalAlignment(HorizontalAlignment::Stretch);
    m_nyxWebView.VerticalAlignment(VerticalAlignment::Stretch);
    // WebView is not a Control (no IsTabStop); panel mode focuses it explicitly.
    Grid::SetColumn(m_nyxWebView, 0);
    stage.Children().Append(m_nyxWebView);

    // Phone spot: a phone-shaped WebView column that slides in beside her
    // (Perchance image gen or any URL Zach sets). Hidden = zero width, so
    // she stays full-screen center stage until summoned from the panel.
    m_nyxPhoneView = winrt::Windows::UI::Xaml::Controls::WebView();
    m_nyxPhoneView.Visibility(Visibility::Collapsed);
    m_nyxPhoneView.Margin(ThicknessHelper::FromLengths(12, 0, 0, 0));
    Grid::SetColumn(m_nyxPhoneView, 1);
    stage.Children().Append(m_nyxPhoneView);
    m_nyxOverlay.Children().Append(stage);

    m_nyxCaption = TextBlock();
    m_nyxCaption.FontSize(21);
    m_nyxCaption.TextWrapping(TextWrapping::Wrap);
    m_nyxCaption.TextAlignment(TextAlignment::Center);
    m_nyxCaption.MaxLines(2);
    m_nyxCaption.Margin(ThicknessHelper::FromLengths(0, 16, 0, 4));
    m_nyxCaption.Foreground(SolidColorBrush({255, 230, 224, 240}));
    m_nyxCaption.Text(L"Roxy is here.");
    Grid::SetRow(m_nyxCaption, 1);
    m_nyxOverlay.Children().Append(m_nyxCaption);

    m_nyxStatus = TextBlock();
    m_nyxStatus.FontSize(14);
    m_nyxStatus.TextAlignment(TextAlignment::Center);
    m_nyxStatus.Foreground(SolidColorBrush({255, 255, 79, 163}));
    m_nyxStatus.Margin(ThicknessHelper::FromLengths(0, 0, 0, 12));
    m_nyxStatus.Text(L"mood: relaxed \u00b7 anim: idle");
    Grid::SetRow(m_nyxStatus, 2);
    m_nyxOverlay.Children().Append(m_nyxStatus);

    Grid input_grid;
    Grid::SetRow(input_grid, 3);
    ColumnDefinition back_col;
    back_col.Width(GridLengthHelper::Auto());
    ColumnDefinition voice_col;
    voice_col.Width(GridLengthHelper::Auto());
    ColumnDefinition talk_col;
    talk_col.Width(GridLengthHelper::Auto());
    ColumnDefinition outfit_col;
    outfit_col.Width(GridLengthHelper::Auto());
    ColumnDefinition text_col;
    text_col.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
    ColumnDefinition send_col;
    send_col.Width(GridLengthHelper::Auto());
    input_grid.ColumnDefinitions().Append(back_col);
    input_grid.ColumnDefinitions().Append(voice_col);
    input_grid.ColumnDefinitions().Append(talk_col);
    input_grid.ColumnDefinitions().Append(outfit_col);
    input_grid.ColumnDefinitions().Append(text_col);
    input_grid.ColumnDefinitions().Append(send_col);

    auto& back = m_nyxBackButton;
    back = Button();
    back.Content(make_icon_label(0xE72B, L"Back"));
    back.MinWidth(100);
    back.Margin(ThicknessHelper::FromLengths(0, 0, 12, 0));
    Grid::SetColumn(back, 0);

    m_nyxVoiceButton = Button();
    m_nyxVoiceButton.Content(make_icon_label(0xE767, L"Voice on"));
    m_nyxVoiceButton.MinWidth(120);
    m_nyxVoiceButton.Margin(ThicknessHelper::FromLengths(0, 0, 12, 0));
    Grid::SetColumn(m_nyxVoiceButton, 1);

    // Voice-in: toggles the app's existing Whisper dictation (mic capture +
    // transcription); FinishDictation sends the transcript as her turn.
    m_nyxTalkButton = Button();
    m_nyxTalkButton.Content(make_icon_label(0xE720, L"Talk"));
    m_nyxTalkButton.MinWidth(104);
    m_nyxTalkButton.Margin(ThicknessHelper::FromLengths(0, 0, 12, 0));
    Grid::SetColumn(m_nyxTalkButton, 2);

    m_nyxOutfitButton = Button();
    m_nyxOutfitButton.Content(make_icon_label(0xE700, L"Panel (Y)"));
    m_nyxOutfitButton.MinWidth(128);
    m_nyxOutfitButton.Margin(ThicknessHelper::FromLengths(0, 0, 12, 0));
    Grid::SetColumn(m_nyxOutfitButton, 3);

    m_nyxInput = TextBox();
    m_nyxInput.PlaceholderText(L"Talk to Roxy, or type...");
    m_nyxInput.FontSize(19);
    m_nyxInput.IsSpellCheckEnabled(false);
    { // Chat input scope: without it the Xbox keyboard opened letterless.
        using namespace winrt::Windows::UI::Xaml::Input;
        InputScopeName sname;
        sname.NameValue(InputScopeNameValue::Chat);
        InputScope scope;
        scope.Names().Append(sname);
        m_nyxInput.InputScope(scope);
    }
    prepare_pad_text_box(m_nyxInput);
    m_nyxInput.IsFocusEngagementEnabled(true);
    Grid::SetColumn(m_nyxInput, 4);

    auto& send = m_nyxSendButton;
    send = Button();
    send.Content(make_icon_label(0xE724, L"Send"));
    send.MinWidth(104);
    send.Margin(ThicknessHelper::FromLengths(12, 0, 0, 0));
    Grid::SetColumn(send, 5);

    input_grid.Children().Append(back);
    input_grid.Children().Append(m_nyxVoiceButton);
    input_grid.Children().Append(m_nyxTalkButton);
    input_grid.Children().Append(m_nyxOutfitButton);
    input_grid.Children().Append(m_nyxInput);
    input_grid.Children().Append(send);
    m_nyxOverlay.Children().Append(input_grid);

    // Player for synthesized speech; audio goes to the TV output. A
    // MediaPlayer, not a collapsed MediaElement: a collapsed element in the
    // visual tree produced no audible speech on the console.
    m_nyxPlayer = winrt::Windows::Media::Playback::MediaPlayer();
    m_nyxPlayer.AudioCategory(winrt::Windows::Media::Playback::MediaPlayerAudioCategory::Speech);
    m_nyxPlayer.Volume(1.0);
}

// Record the stage state where the LAN status route can read it
// (GET /api/nyx/status -> renderer.state), so a fallback is diagnosable
// from the PC instead of only in LocalState\xllama.log.
void MainPageController::WriteNyxRendererState(std::string const& state) {
    std::ofstream out(NyxLocalRoot() / std::string(::xllama::kNyxRendererStateFile),
                      std::ios::binary | std::ios::trunc);
    if (out)
        out << state.substr(0, 1024) << "\n";
}

// Preflight: are the four stage files actually readable (override-first)?
// 1.15.9.18 shipped without them in the MSIX (bare <Content> items are not
// deployed by this project), so all three navigation routes failed with
// WebErrorStatus 18 and nothing said why. Report name=size (or MISSING) in
// renderer.state before navigating, so one install is decisive.
static std::string NyxRendererPreflight() {
    std::string out;
    for (const char* name : {"nyx3d.html", "three.min.js", "GLTFLoader.js", "nyx-model.glb"}) {
        bool override_ok = false;
        const auto file = NyxRendererFilePath(name, override_ok);
        std::error_code ec;
        const auto size = std::filesystem::file_size(file, ec);
        if (!out.empty())
            out += " ";
        out += name;
        out += "=";
        out += ec ? "MISSING" : std::to_string(size);
        if (override_ok)
            out += "(override)";
    }
    return out;
}

// (Re)load the 3D stage through the stream resolver. Called on Nyx entry
// when not ready and whenever a LAN renderer patch lands, so a fix applies
// live. Falls back to the old ms-appx-web navigation only if the resolver
// route itself throws.
void MainPageController::NavigateNyxRenderer() {
    if (!m_nyxWebView)
        return;
    m_nyx3d_ready = false;
    m_nyx_nav_attempt = 0;
    m_nyx_nav_history.clear();
    m_nyx_renderer_marker_seen = ReadNyxRendererMarker();
    m_nyxWebView.Visibility(Visibility::Visible);
    WriteNyxRendererState("loading preflight " + NyxRendererPreflight());
    if (m_nyxStatus)
        m_nyxStatus.Text(L"3D loading...");
    try {
        if (!m_nyxResolver)
            m_nyxResolver = winrt::make<NyxRendererResolver>();
        auto uri = m_nyxWebView.BuildLocalStreamUri(L"nyx-renderer", L"/nyx3d.html");
        m_nyxWebView.NavigateToLocalStreamUri(uri, m_nyxResolver);
        ::xllama::log_output("[xllama] nyx3d: navigating via stream resolver\n");
    } catch (...) {
        ::xllama::log_output("[xllama] nyx3d: resolver navigation threw, "
                             "ms-appx-web fallback\n");
        m_nyxWebView.Navigate(winrt::Windows::Foundation::Uri(L"ms-appx-web:///Assets/nyx3d.html"));
    }
}

// Hot content updates while Nyx runs: LAN endpoints touch nyx-reload.txt;
// poll it and apply clips/persona/update-notice without reinstall/restart.
void MainPageController::FeedNyxModels() {
    const std::string json = NyxModelsJson();
    ::xllama::log_output(("[xllama] nyx3d: feeding library " + json + "\n").c_str());
    Nyx3dScript(L"nyxModels", ::xllama::utf8_to_wstring(json));
}

void MainPageController::WriteNyxVoiceState() {
    std::ofstream out(NyxAnimationsDir().parent_path() / L"nyx-voice-state.txt",
                      std::ios::trunc);
    const bool listening = m_nyx_conversation && !m_is_running.load();
    out << "listening=" << (listening ? "true" : "false") << "\n"
        << "speaking=" << (m_nyxMouthPhase > 0 ? "true" : "false") << "\n"
        << "conversation=" << (m_nyx_conversation ? "true" : "false") << "\n";
}

winrt::fire_and_forget MainPageController::NyxDrainOutboxAsync() {
    auto self = shared_from_this();
    try {
        auto args = winrt::single_threaded_vector<winrt::hstring>();
        auto result = co_await self->m_nyxWebView.InvokeScriptAsync(
            L"nyxDrainOutbox", args);
        std::wstring all(result.c_str());
        std::size_t at = 0;
        while (at < all.size()) {
            const std::size_t nl = all.find(L'\n', at);
            std::wstring msg = all.substr(
                at, nl == std::wstring::npos ? std::wstring::npos : nl - at);
            if (!msg.empty())
                self->HandleNyxNotify(msg);
            if (nl == std::wstring::npos)
                break;
            at = nl + 1;
        }
    } catch (...) {
        // Page not up / old renderer without the outbox: next tick retries.
    }
}

void MainPageController::NyxHotReloadTick() {
    if (!m_nyx_mode)
        return;
    WriteNyxVoiceState();
    if (m_nyx3d_ready && m_nyxWebView)
        NyxDrainOutboxAsync();
    { // LAN say queue (POST /api/nyx/say): speak unseen lines on the TV.
        std::ifstream sin(NyxAnimationsDir().parent_path() / L"nyx-say.txt");
        std::stringstream sss;
        sss << sin.rdbuf();
        const std::string all = sss.str();
        if (!all.empty() && all != m_nyx_say_seen) {
            m_nyx_say_seen = all;
            const std::size_t nl = all.find('\n');
            const std::string text =
                nl == std::string::npos ? all : all.substr(nl + 1);
            if (!text.empty()) {
                m_nyxCaption.Text(
                    winrt::hstring(::xllama::utf8_to_wstring(text).c_str()));
                if (m_nyx_voice)
                    SpeakNyxAsync(::xllama::utf8_to_wstring(text));
            }
        }
    }
    if (!m_nyx3d_ready && m_nyxWebView)
        NyxPollReadyAsync();
    // Brain landing mid-session (download or LAN upload): switch to the
    // owner's chosen LFM2-2.6B as soon as the file exists, not only on
    // next entry; Qwen3-4B only when LFM2 is absent.
    if (m_model_filename != L"lfm2-2.6b") {
        std::error_code ec;
        auto root = NyxAnimationsDir().parent_path() / L"models";
        auto lfm = root / L"lfm2-2.6b" / L"LFM2-2.6B-Q4_K_M.gguf";
        auto qwen = root / L"qwen3-4b-uncensored" / L"Qwen3-4B-Uncensored-Q4_K_M.gguf";
        if (std::filesystem::exists(lfm, ec)) {
            ::xllama::log_output("[xllama] nyx: brain landed -> lfm2-2.6b\n");
            SelectModel(L"lfm2-2.6b");
            m_kv_valid = false;
            m_nyxCaption.Text(L"New brain loaded.");
        } else if (m_model_filename != L"qwen3-4b-uncensored" &&
                   std::filesystem::exists(qwen, ec)) {
            ::xllama::log_output("[xllama] nyx: brain download landed -> qwen3-4b-uncensored\n");
            SelectModel(L"qwen3-4b-uncensored");
            m_kv_valid = false;
            m_nyxCaption.Text(L"New brain loaded.");
        }
    }
    // A LAN renderer patch rewrites nyx-renderer\patch.txt: re-navigate the
    // stage so the override applies without leaving Nyx mode or reinstalling.
    if (ReadNyxRendererMarker() != m_nyx_renderer_marker_seen) {
        ::xllama::log_output("[xllama] nyx3d: renderer patch marker changed, "
                             "re-navigating stage\n");
        NavigateNyxRenderer();
    }
    auto root = NyxAnimationsDir().parent_path();
    std::ifstream in(root / L"nyx-reload.txt");
    std::stringstream ss;
    ss << in.rdbuf();
    if (ss.str().empty() || ss.str() == m_nyx_reload_seen)
        return;
    m_nyx_reload_seen = ss.str();
    Nyx3dLoadLocalClipsAsync();
    m_system_prompt = kNyxSystemPrompt;
    if (auto pos = m_system_prompt.find("%CLIPS%"); pos != std::string::npos)
        m_system_prompt.replace(pos, 7, NyxClipListForPrompt());
    if (auto mem = LoadNyxMemory(); !mem.empty())
        m_system_prompt += "\nMemory notes from earlier chats:\n" + mem;
    std::ifstream pin(root / L"nyx-persona.txt");
    std::stringstream pss;
    pss << pin.rdbuf();
    if (!pss.str().empty())
        m_system_prompt += "\nPersona notes (owner-updated):\n" + pss.str() +
                           "\nYour name is Roxy (renamed from Nyx); always call yourself Roxy.";
    m_kv_valid = false;
    std::ifstream uin(root / L"nyx-update.json");
    std::stringstream uss;
    uss << uin.rdbuf();
    m_nyxCaption.Text(uss.str().empty()
                          ? L"Roxy updated (animations/persona reloaded)."
                          : L"Update available - staged MSIX install via Device Portal. "
                            L"Content updates already applied live.");
    ::xllama::log_output("[xllama] nyx: hot reload applied\n");
}

void MainPageController::EnterNyxMode() {
    if (m_nyx_mode)
        return;
    if (m_model_filename.empty()) {
        ShowModelChoiceAsync();
        return;
    }
    // Nyx brain: owner's chosen LFM2-2.6B when present (catalogue entry
    // lfm2-2.6b, GPU quality); Qwen3-4B Uncensored only when LFM2 is
    // absent; otherwise keep the current model (bundled fallback).
    if (m_model_filename != L"lfm2-2.6b") {
        std::error_code ec;
        auto root = NyxAnimationsDir().parent_path() / L"models";
        auto lfm = root / L"lfm2-2.6b" / L"LFM2-2.6B-Q4_K_M.gguf";
        auto qwen = root / L"qwen3-4b-uncensored" / L"Qwen3-4B-Uncensored-Q4_K_M.gguf";
        if (std::filesystem::exists(lfm, ec)) {
            ::xllama::log_output("[xllama] nyx: brain -> lfm2-2.6b\n");
            SelectModel(L"lfm2-2.6b");
        } else if (m_model_filename != L"qwen3-4b-uncensored" &&
                   std::filesystem::exists(qwen, ec)) {
            ::xllama::log_output("[xllama] nyx: brain -> qwen3-4b-uncensored\n");
            SelectModel(L"qwen3-4b-uncensored");
        }
    }
    m_nyx_mode = true;
    nyx_kokoro_preload(NyxLocalRoot()); // warm af_heart while she greets
    m_saved_system_prompt = m_system_prompt;
    m_system_prompt = kNyxSystemPrompt;
    // Clip list generated from bundled + LocalState\animations actually present.
    if (auto pos = m_system_prompt.find("%CLIPS%"); pos != std::string::npos)
        m_system_prompt.replace(pos, 7, NyxClipListForPrompt());
    if (auto mem = LoadNyxMemory(); !mem.empty())
        m_system_prompt += "\nMemory notes from earlier chats:\n" + mem;
    { // Hot-updatable persona override (PUT /api/nyx/persona).
        std::ifstream pin(NyxAnimationsDir().parent_path() / L"nyx-persona.txt");
        std::stringstream pss;
        pss << pin.rdbuf();
        if (!pss.str().empty())
            m_system_prompt += "\nPersona notes (owner-updated):\n" + pss.str() +
                               "\nYour name is Roxy (renamed from Nyx); always call yourself Roxy.";
    }
    if (!m_nyxReloadTimer) {
        m_nyxReloadTimer = DispatcherTimer{};
        m_nyxReloadTimer.Interval(std::chrono::milliseconds(700));
        auto weak = weak_from_this();
        m_nyxReloadTimer.Tick([weak](IInspectable const&, IInspectable const&) {
            if (auto s = weak.lock())
                s->NyxHotReloadTick();
        });
    }
    m_nyxReloadTimer.Start();
    // Fresh conversation: Nyx history must not mix with chat history, and the
    // KV cache must not carry the old system prompt into her turns.
    NewChat();
    m_kv_valid = false;
    m_nyxCaption.Text(L"Roxy is here. Press Talk and speak, or type.");
    m_nyxOverlay.Visibility(Visibility::Visible);
    // Load the 3D stage on entry until it reports ready; a ready stage
    // stays loaded so re-entering Nyx mode does not reload the model, but a
    // failed one retries on every entry (and on every LAN patch).
    if (m_nyxWebView && !m_nyx3d_ready)
        NavigateNyxRenderer();
    { // Persona notes file: seed once so persona_present is true and Zach
      // can edit it over LAN; never overwrite his edits.
        auto persona = NyxAnimationsDir().parent_path() / L"nyx-persona.txt";
        std::error_code ec;
        if (!std::filesystem::exists(persona, ec)) {
            std::ofstream out(persona, std::ios::trunc);
            out << "Roxy: bashful and shy, timid yet curious and adventurous, "
                   "a little sassy. More PG-13, a dirty line here and there. "
                   "Genuine, not cater-y, never painfully polite.\n";
        }
    }
    m_nyxTalkButton.Focus(FocusState::Keyboard); // visible focus ring
}

void MainPageController::ExitNyxMode() {
    if (!m_nyx_mode)
        return;
    if (m_nyxReloadTimer)
        m_nyxReloadTimer.Stop();
    m_nyx_mode = false;
    m_nyx_conversation = false;
    #ifdef XLLAMA_GUI_DICTATION
    DiscardDictation();
    #endif
    m_system_prompt = m_saved_system_prompt;
    nyx_kokoro_stop();
    if (m_nyxPlayer)
        m_nyxPlayer.Pause();
    SetNyxSpeaking(false);
    m_nyx_panel_open = false;
    if (m_nyx_phone_open)
        CloseNyxPhone();
    m_nyxOverlay.Visibility(Visibility::Collapsed);
    // Next chat turn re-prefills with the restored system prompt.
    m_kv_valid = false;
    NewChat();
}

void MainPageController::SendNyxMessage() {
    auto text = m_nyxInput.Text();
    if (text.empty() || m_is_running.load())
        return;
    m_nyx_last_user = ::xllama::wstring_to_utf8(std::wstring(text.c_str()));
    m_nyxInput.Text(L"");
    m_nyxCaption.Text(L"...");
    if (!StartInference(std::wstring(text.c_str())))
        m_nyxCaption.Text(L"Busy right now — try again in a moment.");
}

// Called on the UI thread from the inference completion path when a Nyx-mode
// turn completes (mainpage-inference.cpp).
void MainPageController::OnNyxReply(std::string const& output_text) {
    std::wstring spoken = StripForSpeech(output_text);
    m_nyx_emotion = ParseEmotion(output_text);
    {
        std::string want = ParseAnimTag(output_text);
        if (want.empty())
            want = ::xllama::wstring_to_utf8(EmotionAnimation(m_nyx_emotion));
        // Category words resolve to a representative clip; unknown tags
        // (and poses the brain picked without Zach asking) fall to talk.
        static std::size_t anim_pick = 0;
        const std::string resolved = ::xllama::nyx_resolve_animation(want, anim_pick++);
        if (!resolved.empty())
            want = resolved;
        const bool explicit_ask = ExplicitAnimAsk(want, m_nyx_last_user);
        if (::xllama::nyx_animation_is_pose(want) && !explicit_ask)
            want = "talk";
        auto now = std::chrono::steady_clock::now();
        int level = AnimIntensity(want);
        bool gated = false;
        if (!explicit_ask) {
            if (level == 2 && (!BigClipContext(want, m_nyx_last_user, output_text) ||
                               now - m_nyx_last_big < std::chrono::seconds(90)))
                gated = true;
            if (level == 1 && now - m_nyx_last_gesture < std::chrono::seconds(25))
                gated = true;
            if (level > 0 && want == m_nyx_last_clip &&
                now - m_nyx_last_clip_at < std::chrono::seconds(45))
                gated = true;
        }
        if (gated) {
            ::xllama::log_output(("[xllama] nyx: anim gated " + want + " -> talk\n").c_str());
            want = "talk";
            level = 0;
        }
        if (level == 2)
            m_nyx_last_big = now;
        if (level == 1)
            m_nyx_last_gesture = now;
        m_nyx_last_clip = want;
        m_nyx_last_clip_at = now;
        m_nyx_anim = want;
    }
    m_nyx_avatar_scale = (m_nyx_emotion == "excited")                                 ? 1.04
                         : (m_nyx_emotion == "shy" || m_nyx_emotion == "embarrassed") ? 0.98
                                                                                      : 1.0;
    if (m_nyxStatus) {
        std::wstring status = L"mood: " + ::xllama::utf8_to_wstring(m_nyx_emotion) +
                              L" \u00b7 anim: " + ::xllama::utf8_to_wstring(m_nyx_anim);
        m_nyxStatus.Text(winrt::hstring(status.c_str()));
    }
    Nyx3dScript(L"nyxAnim", ::xllama::utf8_to_wstring(m_nyx_anim));
    Nyx3dScript(L"nyxEmotion", ::xllama::utf8_to_wstring(m_nyx_emotion));
    AppendNyxMemory(m_nyx_last_user, ::xllama::wstring_to_utf8(spoken));
    m_nyxCaption.Text(winrt::hstring(spoken.c_str()));
    if (m_nyx_voice && !spoken.empty())
        SpeakNyxAsync(spoken);
    else
        ResumeNyxListening();
}

winrt::fire_and_forget MainPageController::SpeakNyxAsync(std::wstring text) {
    auto self = shared_from_this();
    // Kokoro af_heart first when the voice pack is on the console
    // (LocalState\nyx-voice, pushed via PUT /api/nyx/voice). It returns
    // false at once when the pack is absent or latched bad, and its
    // fallback callback re-enters here for the SpeechSynthesizer path
    // below when synthesis fails before she said anything; the latch
    // makes that re-entry fall through instead of retrying Kokoro.
    {
        auto weak = weak_from_this();
        NyxKokoroCallbacks callbacks;
        callbacks.set_speaking = [weak](bool speaking) {
            if (auto s = weak.lock())
                s->SetNyxSpeaking(speaking);
        };
        callbacks.finished = [weak] {
            if (auto s = weak.lock()) {
                s->SetNyxSpeaking(false);
                s->ResumeNyxListening();
            }
        };
        callbacks.fallback = [weak, text] {
            if (auto s = weak.lock(); s && s->m_nyx_mode && s->m_nyx_voice)
                s->SpeakNyxAsync(text);
        };
        if (nyx_kokoro_speak(m_nyxPlayer, m_root.Dispatcher(), NyxLocalRoot(),
                             ::xllama::wstring_to_utf8(text), std::move(callbacks)))
            co_return;
    }
    try {
        using namespace winrt::Windows::Media::SpeechSynthesis;
        SpeechSynthesizer synth;
        // Prefer an en-US female voice when the console offers one; otherwise
        // the system default voice. Voice choice is an open question for Zach.
        for (auto const& voice : SpeechSynthesizer::AllVoices()) {
            if (voice.Language() == L"en-US" && voice.Gender() == VoiceGender::Female) {
                synth.Voice(voice);
                break;
            }
        }
        synth.Options().SpeakingRate(1.05);
        synth.Options().AudioPitch(1.08);
        synth.Options().AudioVolume(1.0);
        ::xllama::log_output(("[xllama] nyx: speaking, " +
                              std::to_string(SpeechSynthesizer::AllVoices().Size()) +
                              " voices installed\n")
                                 .c_str());
        auto stream = co_await synth.SynthesizeTextToStreamAsync(winrt::hstring(text.c_str()));
        if (!self->m_nyx_mode || !self->m_nyx_voice)
            co_return;
        ::xllama::log_output(
            ("[xllama] nyx: synthesized " + std::to_string(stream.Size()) + " bytes\n").c_str());
        self->m_nyxPlayer.Source(winrt::Windows::Media::Core::MediaSource::CreateFromStream(
            stream, stream.ContentType()));
        self->m_nyxPlayer.Play();
        self->SetNyxSpeaking(true);
    } catch (...) {
        // Speech is best-effort: the caption already shows her words. Never
        // let a TTS failure take the app down (fire_and_forget + terminate).
        ::xllama::log_output("[xllama] nyx: speech synthesis failed\n");
    }
}

// The page reports ready two ways: window.external.notify (which the
// stream-resolver origin may not be allowed to send - that is why 1.15.11
// sat on '3D loading...' forever with every script call gated off) and
// this poll of window.nyxReadyState via InvokeScript, which always works.
void MainPageController::OnNyx3dReady(std::string const& clips) {
    if (m_nyx3d_ready)
        return;
    m_nyx3d_ready = true;
    m_nyxWebView.Visibility(Visibility::Visible);
    WriteNyxRendererState("ready:" + clips);
    if (m_nyxStatus)
        m_nyxStatus.Text(L""); // loading indicator clears
    Nyx3dLoadLocalClipsAsync();
    std::ifstream in(NyxAnimationsDir().parent_path() / L"nyx-outfit.txt");
    std::stringstream ss;
    ss << in.rdbuf();
    if (!ss.str().empty())
        Nyx3dScript(L"nyxOutfit", ::xllama::utf8_to_wstring(ss.str()));
    Nyx3dScript(L"nyxAnim", ::xllama::utf8_to_wstring(m_nyx_anim));
    Nyx3dScript(L"nyxCamera", ::xllama::utf8_to_wstring(m_nyx_camera));
    FeedNyxModels();
    if (!m_nyx_pending_panel.empty()) {
        Nyx3dScript(L"nyxPanel", m_nyx_pending_panel);
        m_nyx_pending_panel.clear();
    }
}

winrt::fire_and_forget MainPageController::NyxPollReadyAsync() {
    auto self = shared_from_this();
    try {
        auto args = winrt::single_threaded_vector<winrt::hstring>();
        auto result = co_await self->m_nyxWebView.InvokeScriptAsync(L"nyxReadyState", args);
        std::string state = ::xllama::wstring_to_utf8(std::wstring(result.c_str()));
        if (state.rfind("ready:", 0) == 0)
            self->OnNyx3dReady(state.substr(6));
        else if (state.rfind("error:", 0) == 0 && self->m_nyxStatus)
            self->m_nyxStatus.Text(winrt::hstring(
                (L"3D error: " + ::xllama::utf8_to_wstring(state.substr(6))).c_str()));
    } catch (...) {
        // Page not up yet; next tick retries.
    }
}

void MainPageController::Nyx3dScript(std::wstring const& fn, std::wstring const& arg) {
    if (!m_nyxWebView)
        return;
    if (!m_nyx3d_ready) {
        // Queue the panel open; anim/camera replay from members on ready.
        if (fn == L"nyxPanel")
            m_nyx_pending_panel = arg.empty() ? L"outfit" : arg;
        return;
    }
    Nyx3dScriptAsync(fn, arg);
}

winrt::fire_and_forget MainPageController::Nyx3dScriptAsync(std::wstring fn, std::wstring arg) {
    try {
        auto args = winrt::single_threaded_vector<winrt::hstring>({winrt::hstring(arg.c_str())});
        co_await m_nyxWebView.InvokeScriptAsync(winrt::hstring(fn.c_str()), args);
    } catch (...) {
        // Renderer is best-effort; caption/voice/Talk never depend on it.
        ::xllama::log_output("[xllama] nyx3d: script call failed\n");
    }
}

// Feed LocalState\animations clips to the renderer as base64 (InvokeScript
// string bridge). 32 MiB cap per file, the same bound the upload route
// accepts (kNyxAnimationMaxBytes); larger files stay catalog-only.
winrt::fire_and_forget MainPageController::Nyx3dLoadLocalClipsAsync() {
    for (auto const& [stem, path] : ScanNyxLocalClips()) {
        try {
            std::ifstream in(path, std::ios::binary | std::ios::ate);
            if (!in)
                continue;
            auto size = in.tellg();
            if (size <= 0 || size > static_cast<std::streamoff>(::xllama::kNyxAnimationMaxBytes)) {
                ::xllama::log_output(
                    ("[xllama] nyx3d: local clip skipped (size) " + stem + "\n").c_str());
                continue;
            }
            std::string data(static_cast<size_t>(size), '\0');
            in.seekg(0);
            in.read(data.data(), size);
            auto args = winrt::single_threaded_vector<winrt::hstring>(
                {winrt::hstring(::xllama::utf8_to_wstring(stem).c_str()),
                 winrt::hstring(::xllama::utf8_to_wstring(Base64Encode(data)).c_str())});
            co_await m_nyxWebView.InvokeScriptAsync(L"nyxLoadClip", args);
        } catch (...) {
            ::xllama::log_output(("[xllama] nyx3d: local clip failed " + stem + "\n").c_str());
        }
    }
}

// Host-fed bundled clip: the renderer's relative fetch failed on this
// navigation route, so read Assets/animations/<id>.glb and hand it over
// as base64 with its catalog meta (loop/kind/category/intensity).
winrt::fire_and_forget MainPageController::Nyx3dFeedBundledClipAsync(std::string id) {
    try {
        const auto* row = ::xllama::nyx_bundled_clip(id);
        if (!row)
            co_return;
        std::vector<std::uint8_t> bytes;
        if (!ReadBundledAnimationFile(id + ".glb", bytes)) {
            ::xllama::log_output(("[xllama] nyx3d: bundled clip unreadable " + id + "\n").c_str());
            co_return;
        }
        const std::string data(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        const std::string meta = std::string("{\"loop\":") + (row->loop ? "true" : "false") +
                                 ",\"kind\":\"" + (row->pose ? "pose" : "animation") +
                                 "\",\"category\":\"" + std::string(row->category) +
                                 "\",\"intensity\":" + std::to_string(row->intensity) + "}";
        auto args = winrt::single_threaded_vector<winrt::hstring>(
            {winrt::hstring(::xllama::utf8_to_wstring(id).c_str()),
             winrt::hstring(::xllama::utf8_to_wstring(Base64Encode(data)).c_str()),
             winrt::hstring(::xllama::utf8_to_wstring(meta).c_str())});
        co_await m_nyxWebView.InvokeScriptAsync(L"nyxLoadClip", args);
    } catch (...) {
        ::xllama::log_output(("[xllama] nyx3d: bundled clip feed failed " + id + "\n").c_str());
    }
}

winrt::fire_and_forget MainPageController::Nyx3dFeedCatalogAsync() {
    try {
        std::vector<std::uint8_t> bytes;
        if (!ReadBundledAnimationFile("catalog.json", bytes))
            co_return;
        const std::string json(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        auto args = winrt::single_threaded_vector<winrt::hstring>(
            {winrt::hstring(::xllama::utf8_to_wstring(json).c_str())});
        co_await m_nyxWebView.InvokeScriptAsync(L"nyxCatalog", args);
    } catch (...) {
        ::xllama::log_output("[xllama] nyx3d: catalog feed failed\n");
    }
}

void MainPageController::HandleNyxNotify(std::wstring const& msg) {
    ::xllama::log_output(
        ("[xllama] nyx3d: " + ::xllama::wstring_to_utf8(msg) + "\n").c_str());
            if (msg.rfind(L"nyx3d-ready", 0) == 0) {
                this->OnNyx3dReady(::xllama::wstring_to_utf8(msg.substr(12)));
            } else if (msg == L"nyx-panel-close") {
                this->m_nyx_panel_open = false;
                this->m_nyxTalkButton.Focus(FocusState::Keyboard);
            } else if (msg == L"nyx-panel-open") {
                this->m_nyx_panel_open = true;
                this->m_nyxWebView.Focus(FocusState::Programmatic);
            } else if (msg == L"nyx-phone-open") {
                this->OpenNyxPhone();
            } else if (msg.rfind(L"nyx-clip-request:", 0) == 0) {
                this->Nyx3dFeedBundledClipAsync(::xllama::wstring_to_utf8(msg.substr(17)));
            } else if (msg == L"nyx-models-request") {
                this->FeedNyxModels();
            } else if (msg.rfind(L"nyx-model-select:", 0) == 0) {
                if (NyxSelectLibraryModel(::xllama::wstring_to_utf8(msg.substr(17))))
                    this->m_nyxCaption.Text(L"Switching model...");
            } else if (msg == L"nyx-catalog-request") {
                this->Nyx3dFeedCatalogAsync();
            } else if (msg.rfind(L"nyx-anim:", 0) == 0) {
                this->m_nyx_anim = ::xllama::wstring_to_utf8(msg.substr(9));
            } else if (msg.rfind(L"nyx-outfit:", 0) == 0) {
                std::ofstream out(NyxAnimationsDir().parent_path() / L"nyx-outfit.txt",
                                  std::ios::trunc);
                out << ::xllama::wstring_to_utf8(msg.substr(11));
            } else if (msg.rfind(L"nyx3d-loading", 0) == 0) {
                if (this->m_nyxStatus)
                    this->m_nyxStatus.Text(
                        winrt::hstring((L"3D loading " + msg.substr(14) + L"%").c_str()));
            } else if (msg.rfind(L"nyx3d-warn", 0) == 0) {
                // Non-fatal (a bad local clip, a JS error after ready):
                // log and note it, never tear the stage down.
                if (this->m_nyxStatus)
                    this->m_nyxStatus.Text(
                        winrt::hstring((L"3D note: " + msg.substr(11)).c_str()));
            } else if (msg.rfind(L"nyx3d-error", 0) == 0) {
                // Fatal for this attempt, but keep the stage visible: the
                // page shows the error text on screen, the status line
                // repeats it, and the state file exposes it over LAN.
                // Re-entering Nyx or pushing a renderer patch retries.
                this->m_nyx3d_ready = false;
                this->WriteNyxRendererState("error:" + ::xllama::wstring_to_utf8(msg.substr(12)));
                if (this->m_nyxStatus)
                    this->m_nyxStatus.Text(
                        winrt::hstring((L"3D error: " + msg.substr(12)).c_str()));
            }
}

// Click wiring lives here, called from Init(): BuildUI runs in the
// constructor, before shared ownership exists, so weak_from_this() there
// would be empty and every overlay button dead.
void MainPageController::WireNyxButtons() {
    auto weak = weak_from_this();
    if (m_nyxWebView) {
        m_nyxWebView.ScriptNotify(
            [weak](IInspectable const&,
                   winrt::Windows::UI::Xaml::Controls::NotifyEventArgs const& args) {
                if (auto s = weak.lock())
                    s->HandleNyxNotify(std::wstring(args.Value().c_str()));
            });
        m_nyxWebView.NavigationFailed(
            [weak](
                IInspectable const&,
                winrt::Windows::UI::Xaml::Controls::WebViewNavigationFailedEventArgs const& args) {
                auto s = weak.lock();
                if (!s)
                    return;
                const std::string detail =
                    "status=" + std::to_string(static_cast<int>(args.WebErrorStatus())) + " uri=" +
                    (args.Uri()
                         ? ::xllama::wstring_to_utf8(std::wstring(args.Uri().ToString().c_str()))
                         : std::string("(none)"));
                ::xllama::log_output(("[xllama] nyx3d: navigation failed attempt " +
                                      std::to_string(s->m_nyx_nav_attempt) + " " + detail + "\n")
                                         .c_str());
                s->m_nyx3d_ready = false;
                if (!s->m_nyx_nav_history.empty())
                    s->m_nyx_nav_history += " | ";
                s->m_nyx_nav_history +=
                    "attempt" + std::to_string(s->m_nyx_nav_attempt) + " " + detail;
                // Fallback chain, each route independent: stream resolver ->
                // ms-appdata staged copy -> ms-appx-web baked page. Only the
                // final failure collapses to the picture, with the detail.
                std::string stage_detail;
                if (s->m_nyx_nav_attempt == 0 && StageNyxRendererForAppData(stage_detail)) {
                    s->m_nyx_nav_attempt = 1;
                    s->WriteNyxRendererState("loading:appdata after " + detail);
                    if (s->m_nyxStatus)
                        s->m_nyxStatus.Text(L"3D loading (appdata)...");
                    s->m_nyxWebView.Visibility(Visibility::Visible);
                    s->m_nyxWebView.Navigate(winrt::Windows::Foundation::Uri(
                        L"ms-appdata:///local/nyx-stage/nyx3d.html"));
                    return;
                }
                if (!stage_detail.empty())
                    s->m_nyx_nav_history += " | appdata-stage " + stage_detail;
                if (s->m_nyx_nav_attempt <= 1) {
                    s->m_nyx_nav_attempt = 2;
                    s->WriteNyxRendererState("loading:appx-web after " + s->m_nyx_nav_history +
                                             " preflight " + NyxRendererPreflight());
                    if (s->m_nyxStatus)
                        s->m_nyxStatus.Text(L"3D loading (appx-web)...");
                    s->m_nyxWebView.Visibility(Visibility::Visible);
                    s->m_nyxWebView.Navigate(
                        winrt::Windows::Foundation::Uri(L"ms-appx-web:///Assets/nyx3d.html"));
                    return;
                }
                s->WriteNyxRendererState("navigation-failed:" + s->m_nyx_nav_history +
                                         " preflight " + NyxRendererPreflight());
                if (s->m_nyxStatus)
                    s->m_nyxStatus.Text(
                        winrt::hstring((L"3D error: navigation failed " +
                                        ::xllama::utf8_to_wstring(detail) + L" (picture shown)")
                                           .c_str()));
                s->m_nyxWebView.Visibility(Visibility::Collapsed);
            });
    }
    m_nyxBackButton.Click([weak](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weak.lock())
            s->ExitNyxMode();
    });
    m_nyxVoiceButton.Click([weak](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weak.lock()) {
            s->m_nyx_voice = !s->m_nyx_voice;
            s->m_nyxVoiceButton.Content(
                make_icon_label(0xE767, s->m_nyx_voice ? L"Voice on" : L"Voice off"));
            if (!s->m_nyx_voice && s->m_nyxPlayer) {
                nyx_kokoro_stop();
                s->m_nyxPlayer.Pause();
                s->SetNyxSpeaking(false);
            }
        }
    });
    m_nyxOutfitButton.Click([weak](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weak.lock()) {
            s->m_nyx_panel_open = true;
            s->FeedNyxModels();
            s->Nyx3dScript(L"nyxPanel", L"outfit");
            if (s->m_nyxWebView)
                s->m_nyxWebView.Focus(FocusState::Programmatic); // D-pad/A/B to page
        }
    });
    m_nyxSendButton.Click([weak](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weak.lock())
            s->SendNyxMessage();
    });
    m_nyxTalkButton.Click([weak](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weak.lock()) {
    #ifdef XLLAMA_GUI_DICTATION
            if (s->m_nyx_conversation) {
                // Second press while listening sends what he said; the loop
                // stays on and resumes after her spoken reply. Pressing Talk
                // while she speaks/thinks turns the loop off.
                if (s->m_dictation_state == DictationState::Recording) {
                    s->StopDictation();
                    return;
                }
                s->m_nyx_conversation = false;
                s->m_nyxTalkButton.Content(make_icon_label(0xE720, L"Talk"));
                s->m_nyxCaption.Text(L"Voice conversation off.");
                return;
            }
            s->m_nyx_conversation = true;
            s->m_nyxTalkButton.Content(make_icon_label(0xE720, L"Listening"));
            nyx_kokoro_stop(); // barge-in: drop queued Kokoro chunks too
            if (s->m_nyxPlayer)
                s->m_nyxPlayer.Pause(); // don't transcribe her own voice
            s->SetNyxSpeaking(false);
            s->m_nyx_heard_speech = false;
            s->m_nyx_quiet_ticks = 0;
            s->m_nyxCaption.Text(L"Listening... speak, then pause.");
            s->BeginDictation(/*hold=*/false);
    #else
            s->m_nyxCaption.Text(L"Voice input is not in this build.");
    #endif
        }
    });
    m_nyxPlayer.MediaEnded(
        [weak](winrt::Windows::Media::Playback::MediaPlayer const&, IInspectable const&) {
            // A Kokoro utterance advances its chunk queue here and
            // settles speaking/listening via its finished callback.
            if (nyx_kokoro_on_media_ended())
                return;
            if (auto s = weak.lock()) {
                s->SetNyxSpeaking(false);
                s->ResumeNyxListening();
            }
        });
    m_nyxPlayer.MediaFailed(
        [weak](winrt::Windows::Media::Playback::MediaPlayer const&,
               winrt::Windows::Media::Playback::MediaPlayerFailedEventArgs const& args) {
            ::xllama::log_output(
                ("[xllama] nyx: playback failed: " +
                 ::xllama::wstring_to_utf8(std::wstring(args.ErrorMessage().c_str())) + "\n")
                    .c_str());
            if (nyx_kokoro_on_media_ended())
                return;
            if (auto s = weak.lock()) {
                s->SetNyxSpeaking(false);
                s->ResumeNyxListening();
            }
        });
}

// Free-flowing loop: after her reply (spoken or not), go back to listening
// until Talk is pressed again or B cancels.
void MainPageController::ResumeNyxListening() {
    #ifdef XLLAMA_GUI_DICTATION
    if (!m_nyx_mode || !m_nyx_conversation || m_is_running.load())
        return;
    if (m_dictation_state != DictationState::Idle)
        return;
    m_nyx_heard_speech = false;
    m_nyx_quiet_ticks = 0;
    m_nyxCaption.Text(L"Listening... speak, then pause.");
    BeginDictation(/*hold=*/false);
    #endif
}

// Phone spot: URL from LocalState\nyx-phone-url.txt (set via LAN
// PUT /api/nyx/phone-url or Device Portal), never hardcoded. No URL yet:
// show a plain instruction page instead of guessing a link.
void MainPageController::OpenNyxPhone() {
    if (!m_nyxPhoneView)
        return;
    std::ifstream in(NyxLocalRoot() / L"nyx-phone-url.txt");
    std::stringstream ss;
    ss << in.rdbuf();
    std::string url = ss.str();
    while (!url.empty() && (url.back() == '\n' || url.back() == '\r' || url.back() == ' '))
        url.pop_back();
    m_nyx_phone_open = true;
    m_nyxPhoneCol.Width(GridLengthHelper::FromValueAndType(320, GridUnitType::Pixel));
    m_nyxPhoneView.Visibility(Visibility::Visible);
    if (url.empty())
        url = "https://perchance.org/k8f1rmrngd"; // Zach's generator, Dec 20
    if (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0) {
        m_nyxPhoneView.Navigate(winrt::Windows::Foundation::Uri(
            winrt::hstring(::xllama::utf8_to_wstring(url).c_str())));
        m_nyxCaption.Text(L"Phone spot open. B closes it; reopen to retry if it fails to start.");
    } else {
        m_nyxPhoneView.NavigateToString(
            L"<html><body style='background:#180c2c;color:#f3eaff;font-family:sans-serif;"
            L"padding:24px'><h2>Phone spot</h2><p>No link set yet. Send Roxie the "
            L"Perchance link and it will live here.</p></body></html>");
        m_nyxCaption.Text(L"Phone spot: no link set yet.");
    }
    m_nyxPhoneView.Focus(FocusState::Programmatic);
}

void MainPageController::CloseNyxPhone() {
    m_nyx_phone_open = false;
    if (m_nyxPhoneView)
        m_nyxPhoneView.Visibility(Visibility::Collapsed);
    if (m_nyxPhoneCol)
        m_nyxPhoneCol.Width(GridLengthHelper::FromValueAndType(0, GridUnitType::Pixel));
    if (m_nyxTalkButton)
        m_nyxTalkButton.Focus(FocusState::Keyboard);
}

// Minimal mouth movement: while speech plays, pulse the portrait scale on a
// short timer (a talking bob, not lip-sync). Stops on MediaEnded/Failed,
// voice off, or leaving Nyx mode, restoring scale 1.
void MainPageController::SetNyxSpeaking(bool speaking) {
    using namespace winrt::Windows::UI::Xaml::Media;
    Nyx3dScript(L"nyxSpeak", speaking ? L"1" : L"0");
    if (!speaking)
        Nyx3dScript(L"nyxSpeakLevel", L"-1");
    if (!speaking) {
        if (m_nyxMouthTimer)
            m_nyxMouthTimer.Stop();
        if (m_nyxAvatar) {
            if (auto scale = m_nyxAvatar.RenderTransform().try_as<ScaleTransform>()) {
                scale.ScaleX(m_nyx_avatar_scale);
                scale.ScaleY(m_nyx_avatar_scale);
            }
        }
        return;
    }
    if (!m_nyxMouthTimer) {
        m_nyxMouthTimer = DispatcherTimer{};
        m_nyxMouthTimer.Interval(std::chrono::milliseconds(130));
        std::weak_ptr<MainPageController> weak = weak_from_this();
        m_nyxMouthTimer.Tick([weak](IInspectable const&, IInspectable const&) {
            auto s = weak.lock();
            if (!s || !s->m_nyxAvatar)
                return;
            auto scale = s->m_nyxAvatar.RenderTransform().try_as<ScaleTransform>();
            if (!scale)
                return;
            // Alternate open/closed beats; small enough to read as talking,
            // not bouncing.
            const bool open = (++s->m_nyxMouthPhase % 2) == 0;
            double bob = (s->m_nyx_anim == "dance" || s->m_nyx_anim == "celebrate") ? 1.03
                         : (s->m_nyx_anim == "wave" || s->m_nyx_anim == "talk")     ? 1.015
                                                                                    : 1.012;
            // Kokoro chunks carry real PCM RMS levels; the system
            // voice keeps the alternating pulse.
            if (const auto level = nyx_kokoro_current_level()) {
                wchar_t text[16];
                std::swprintf(text, 16, L"%.2f", *level);
                s->Nyx3dScript(L"nyxSpeakLevel", text);
                scale.ScaleY(s->m_nyx_avatar_scale * (0.998 + (bob - 0.998) * *level));
            } else {
                s->Nyx3dScript(L"nyxSpeakLevel", open ? L"0.85" : L"0.15");
                scale.ScaleY(s->m_nyx_avatar_scale * (open ? bob : 0.998));
            }
            scale.ScaleX(s->m_nyx_avatar_scale * (open ? 0.997 : 1.002));
        });
    }
    m_nyxMouthTimer.Start();
}

} // namespace xllama

#endif // XLLAMA_UWP
