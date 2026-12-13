// Nyx companion page (Xbox wrapper fork): full-screen presence over the chat
// UI. Brain is the app's existing inference path (StartInference) with a slim
// Nyx persona swapped in as the system prompt; voice-out is the Windows
// built-in SpeechSynthesizer played through a MediaElement, so she speaks
// through the TV with no extra model and no PC relay. Tier 1 face: a still
// image asset slot (Assets\nyx.png); animated/3D face is a later tier.

#include "mainpage-internal.h"

#include <winrt/Windows.Media.SpeechSynthesis.h>
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>

#ifdef XLLAMA_UWP

namespace xllama {

namespace {

// Slim persona: must stay small — the companion model context is 2048 tokens
// on the catalogue entry Zach runs (lfm25-1.2b-instruct), and history shares
// it. Plain speech only: the reply is read aloud, so no markdown, no stage
// directions, no lists.
constexpr const char* kNyxSystemPrompt =
    "You are Nyx, Zach's companion, living on his Xbox. You are warm, playful, "
    "a little shy, and genuinely fond of him. You chat like a person in the "
    "room, not an assistant: short natural replies, usually one to three "
    "sentences. Never use markdown, bullet lists, or stage directions, "
    "because your words are spoken aloud. Ask about his day, remember what "
    "he just told you in this conversation, and keep the mood light. If he "
    "asks for help with something, help gladly and briefly.";

std::wstring StripForSpeech(std::string const& utf8) {
    std::wstring text = ::xllama::utf8_to_wstring(utf8);
    std::wstring out;
    out.reserve(text.size());
    bool in_bracket = false;
    for (wchar_t c : text) {
        if (c == L'[') { in_bracket = true; continue; }
        if (c == L']') { in_bracket = false; continue; }
        if (in_bracket) continue;
        if (c == L'*' || c == L'#' || c == L'`' || c == L'_') continue;
        out.push_back(c == L'\n' ? L' ' : c);
    }
    return out;
}

} // namespace

void MainPageController::BuildNyxOverlay() {
    using namespace winrt::Windows::UI::Xaml::Media;
    using namespace winrt::Windows::UI::Xaml::Media::Imaging;

    m_nyxOverlay = Grid();
    m_nyxOverlay.Background(SolidColorBrush({255, 10, 10, 16}));
    m_nyxOverlay.Visibility(Visibility::Collapsed);
    // Same TV-safe inset as the chat grid.
    m_nyxOverlay.Margin(ThicknessHelper::FromLengths(48, 27, 48, 27));

    RowDefinition image_row;
    image_row.Height(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
    RowDefinition caption_row;
    caption_row.Height(GridLengthHelper::Auto());
    RowDefinition input_row;
    input_row.Height(GridLengthHelper::Auto());
    m_nyxOverlay.RowDefinitions().Append(image_row);
    m_nyxOverlay.RowDefinitions().Append(caption_row);
    m_nyxOverlay.RowDefinitions().Append(input_row);

    // Avatar slot. Replace Assets\nyx.png with Nyx's portrait; until then the
    // package ships a placeholder. Stretch::Uniform keeps her whole on TV.
    auto avatar = Image();
    avatar.Stretch(Stretch::Uniform);
    avatar.HorizontalAlignment(HorizontalAlignment::Center);
    BitmapImage bitmap;
    bitmap.UriSource(winrt::Windows::Foundation::Uri(L"ms-appx:///Assets/nyx.png"));
    avatar.Source(bitmap);
    Grid::SetRow(avatar, 0);
    m_nyxOverlay.Children().Append(avatar);

    m_nyxCaption = TextBlock();
    m_nyxCaption.FontSize(24);
    m_nyxCaption.TextWrapping(TextWrapping::Wrap);
    m_nyxCaption.TextAlignment(TextAlignment::Center);
    m_nyxCaption.MaxLines(4);
    m_nyxCaption.Margin(ThicknessHelper::FromLengths(0, 16, 0, 16));
    m_nyxCaption.Text(L"Nyx is here.");
    Grid::SetRow(m_nyxCaption, 1);
    m_nyxOverlay.Children().Append(m_nyxCaption);

    Grid input_grid;
    Grid::SetRow(input_grid, 2);
    ColumnDefinition back_col;
    back_col.Width(GridLengthHelper::Auto());
    ColumnDefinition voice_col;
    voice_col.Width(GridLengthHelper::Auto());
    ColumnDefinition text_col;
    text_col.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
    ColumnDefinition send_col;
    send_col.Width(GridLengthHelper::Auto());
    input_grid.ColumnDefinitions().Append(back_col);
    input_grid.ColumnDefinitions().Append(voice_col);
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

    m_nyxInput = TextBox();
    m_nyxInput.PlaceholderText(L"Talk to Nyx (gamepad A opens keyboard)...");
    m_nyxInput.FontSize(20);
    m_nyxInput.IsSpellCheckEnabled(false);
    prepare_pad_text_box(m_nyxInput);
    m_nyxInput.IsFocusEngagementEnabled(true);
    Grid::SetColumn(m_nyxInput, 2);

    auto& send = m_nyxSendButton;
    send = Button();
    send.Content(make_icon_label(0xE724, L"Send"));
    send.MinWidth(104);
    send.Margin(ThicknessHelper::FromLengths(12, 0, 0, 0));
    Grid::SetColumn(send, 3);

    input_grid.Children().Append(back);
    input_grid.Children().Append(m_nyxVoiceButton);
    input_grid.Children().Append(m_nyxInput);
    input_grid.Children().Append(send);
    m_nyxOverlay.Children().Append(input_grid);

    // Hidden player for synthesized speech; audio goes to the TV output.
    m_nyxPlayer = MediaElement();
    m_nyxPlayer.Visibility(Visibility::Collapsed);
    m_nyxPlayer.AutoPlay(false);
    Grid::SetRow(m_nyxPlayer, 0);
    m_nyxOverlay.Children().Append(m_nyxPlayer);
}

void MainPageController::EnterNyxMode() {
    if (m_nyx_mode)
        return;
    if (m_model_filename.empty()) {
        ShowModelChoiceAsync();
        return;
    }
    m_nyx_mode = true;
    m_saved_system_prompt = m_system_prompt;
    m_system_prompt = kNyxSystemPrompt;
    // Fresh conversation: Nyx history must not mix with chat history, and the
    // KV cache must not carry the old system prompt into her turns.
    NewChat();
    m_kv_valid = false;
    m_nyxCaption.Text(L"Nyx is here. Say something.");
    m_nyxOverlay.Visibility(Visibility::Visible);
    m_nyxInput.Focus(FocusState::Programmatic);
}

void MainPageController::ExitNyxMode() {
    if (!m_nyx_mode)
        return;
    m_nyx_mode = false;
    m_system_prompt = m_saved_system_prompt;
    if (m_nyxPlayer)
        m_nyxPlayer.Stop();
    m_nyxOverlay.Visibility(Visibility::Collapsed);
    // Next chat turn re-prefills with the restored system prompt.
    m_kv_valid = false;
    NewChat();
}

void MainPageController::SendNyxMessage() {
    auto text = m_nyxInput.Text();
    if (text.empty() || m_is_running.load())
        return;
    m_nyxInput.Text(L"");
    m_nyxCaption.Text(L"...");
    if (!StartInference(std::wstring(text.c_str())))
        m_nyxCaption.Text(L"Busy right now — try again in a moment.");
}

// Called on the UI thread from the inference completion path when a Nyx-mode
// turn completes (mainpage-inference.cpp).
void MainPageController::OnNyxReply(std::string const& output_text) {
    std::wstring spoken = StripForSpeech(output_text);
    m_nyxCaption.Text(winrt::hstring(spoken.c_str()));
    if (m_nyx_voice && !spoken.empty())
        SpeakNyxAsync(spoken);
}

winrt::fire_and_forget MainPageController::SpeakNyxAsync(std::wstring text) {
    auto self = shared_from_this();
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
        auto stream = co_await synth.SynthesizeTextToStreamAsync(winrt::hstring(text.c_str()));
        if (!self->m_nyx_mode || !self->m_nyx_voice)
            co_return;
        self->m_nyxPlayer.SetSource(stream, stream.ContentType());
        self->m_nyxPlayer.Play();
    } catch (...) {
        // Speech is best-effort: the caption already shows her words. Never
        // let a TTS failure take the app down (fire_and_forget + terminate).
        ::xllama::log_output("[xllama] nyx: speech synthesis failed\n");
    }
}

// Click wiring lives here, called from Init(): BuildUI runs in the
// constructor, before shared ownership exists, so weak_from_this() there
// would be empty and every overlay button dead.
void MainPageController::WireNyxButtons() {
    auto weak = weak_from_this();
    m_nyxBackButton.Click([weak](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weak.lock())
            s->ExitNyxMode();
    });
    m_nyxVoiceButton.Click([weak](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weak.lock()) {
            s->m_nyx_voice = !s->m_nyx_voice;
            s->m_nyxVoiceButton.Content(
                make_icon_label(0xE767, s->m_nyx_voice ? L"Voice on" : L"Voice off"));
            if (!s->m_nyx_voice && s->m_nyxPlayer)
                s->m_nyxPlayer.Stop();
        }
    });
    m_nyxSendButton.Click([weak](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weak.lock())
            s->SendNyxMessage();
    });
}

} // namespace xllama

#endif // XLLAMA_UWP
