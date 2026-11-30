// The options menu, from the title screen and the pause menu (docs/design.md §8): the difficulty (for the next
// mission), the resolution (the modes the console offers; a change restarts the game), the effects' quality, the flight
// stick's direction and the volumes.
// Compact: one panel that fits the title-safe area at 480p and 720p alike. Left and right change a line, B or BACK
// on the last line leaves (the settings are saved then).
#include "game/world.h"

#include "platform/platform.h"

#include <stdio.h>

#include <algorithm>

namespace game {

namespace {

constexpr uint32_t BONE = 0xFFE6DAC0;
constexpr uint32_t DUST = 0xFF9C8E76;
constexpr uint32_t OXBLOOD = 0xFFA4231C;
constexpr uint32_t BRASS = 0xFFB89A5A;
constexpr uint32_t PANEL = 0xD010100D;
constexpr float STICK_MOVE = 0.5f;

enum class Line {
    DIFFICULTY,
    RESOLUTION,
    REFLECTIONS,
    SHADOWS,
    CLOUDS,
    BLOOM,
    INVERT,
    MUSIC,
    VOLUME,
    DONE,
    COUNT,
};

constexpr const char* LINE_NAMES[static_cast<int>(Line::COUNT)] = {
    "DIFFICULTY", "RESOLUTION", "REFLECTIONS", "SHADOWS", "CLOUDS", "GLOW", "INVERT STICK", "MUSIC", "VOLUME", "DONE",
};
constexpr const char* MODE_NAMES[static_cast<int>(platform::VideoMode::COUNT)] = {"480P", "720P", "1080I"};
constexpr const char* QUALITY_NAMES[static_cast<int>(platform::Quality::COUNT)] = {"OFF", "LOW", "HIGH"};

// The settings in use, and the menu's state.
platform::Settings current;
struct Menu {
    platform::Settings editing;
    int selection = 0;
    float lastStickX = 0.0f;
    float lastStickY = 0.0f;
    bool confirmRestart = false; // the resolution changed: asking whether to restart now
};
Menu menu;

// The next mode the console offers after `mode`, in `direction`.
platform::VideoMode StepMode(platform::VideoMode mode, int direction)
{
    int count = static_cast<int>(platform::VideoMode::COUNT);
    int index = static_cast<int>(mode);
    for (int i = 0; i < count; i++) {
        index = (index + direction + count) % count;
        if (platform::VideoModeOffered(static_cast<platform::VideoMode>(index)))
            return static_cast<platform::VideoMode>(index);
    }
    return mode;
}

platform::Quality StepQuality(platform::Quality quality, int direction)
{
    int index = std::clamp(static_cast<int>(quality) + direction, 0, static_cast<int>(platform::Quality::COUNT) - 1);
    return static_cast<platform::Quality>(index);
}

platform::Difficulty StepDifficulty(platform::Difficulty difficulty, int direction)
{
    int last = static_cast<int>(platform::Difficulty::COUNT) - 1;
    return static_cast<platform::Difficulty>(std::clamp(static_cast<int>(difficulty) + direction, 0, last));
}

uint8_t StepVolume(uint8_t volume, int direction)
{
    return static_cast<uint8_t>(std::clamp(static_cast<int>(volume) + direction, 0, 10));
}

void Change(Line line, int direction)
{
    platform::Settings& s = menu.editing;
    switch (line) {
    case Line::DIFFICULTY:
        s.difficulty = StepDifficulty(s.difficulty, direction);
        break;
    case Line::RESOLUTION:
        s.video = StepMode(s.video, direction);
        break;
    case Line::REFLECTIONS:
        s.reflections = StepQuality(s.reflections, direction);
        break;
    case Line::SHADOWS:
        s.shadows = StepQuality(s.shadows, direction);
        break;
    case Line::CLOUDS:
        s.clouds = StepQuality(s.clouds, direction);
        break;
    case Line::BLOOM:
        s.bloom = !s.bloom;
        break;
    case Line::INVERT:
        s.invertY = !s.invertY;
        break;
    case Line::MUSIC:
        s.musicVolume = StepVolume(s.musicVolume, direction);
        break;
    case Line::VOLUME:
        s.effectsVolume = StepVolume(s.effectsVolume, direction);
        break;
    default:
        break;
    }
}

// The value shown on a line.
void ValueText(Line line, char* text, int size)
{
    const platform::Settings& s = menu.editing;
    switch (line) {
    case Line::DIFFICULTY:
        snprintf(text, size, "%s", TuningOf(s.difficulty).name);
        break;
    case Line::RESOLUTION:
        snprintf(text, size, "%s", MODE_NAMES[static_cast<int>(s.video)]);
        break;
    case Line::REFLECTIONS:
        snprintf(text, size, "%s", QUALITY_NAMES[static_cast<int>(s.reflections)]);
        break;
    case Line::SHADOWS:
        snprintf(text, size, "%s", QUALITY_NAMES[static_cast<int>(s.shadows)]);
        break;
    case Line::CLOUDS:
        snprintf(text, size, "%s", QUALITY_NAMES[static_cast<int>(s.clouds)]);
        break;
    case Line::BLOOM:
        snprintf(text, size, "%s", s.bloom ? "ON" : "OFF");
        break;
    case Line::INVERT:
        snprintf(text, size, "%s", s.invertY ? "ON" : "OFF");
        break;
    default:
        text[0] = '\0';
        break;
    }
}

// A volume as ten small blocks.
void DrawVolume(float x, float y, int volume, float scale)
{
    for (int i = 0; i < 10; i++) {
        uint32_t color = i < volume ? BONE : 0x60E6DAC0;
        render::DrawRect(x + i * 7.0f * scale, y, 5.0f * scale, 8.0f * scale, color);
    }
}

// A deco hairline pair with a diamond.
void Rule(float cx, float y, float width)
{
    render::DrawRect(cx - width * 0.5f, y, width, 1.0f, BRASS);
    render::DrawRect(cx - width * 0.5f, y + 3.0f, width, 1.0f, 0x80B89A5A);
    render::DrawImageRotated(render::NO_TEXTURE, cx, y + 2.0f, 6.0f, 6.0f, PI * 0.25f, 0.0f, 0.0f, 1.0f, 1.0f, BRASS,
                             render::Blend::ALPHA);
}

void ApplyAudio(const platform::Settings& s)
{
    audio::SetMusicVolume(s.musicVolume / 10.0f);
    audio::SetMasterVolume(s.effectsVolume / 10.0f);
}

// Moves from the stick or the d-pad: -1, 0 or 1, on the stick's edge only.
int Move(const input::State& pad, float value, float& last, input::Button minus, input::Button plus)
{
    int move = 0;
    if (pad.pressed[static_cast<int>(minus)] || (value < -STICK_MOVE && last >= -STICK_MOVE))
        move = -1;
    if (pad.pressed[static_cast<int>(plus)] || (value > STICK_MOVE && last <= STICK_MOVE))
        move = 1;
    last = value;
    return move;
}

bool Pressed(const input::State& pad, input::Button button)
{
    return pad.pressed[static_cast<int>(button)];
}

} // namespace

void ApplySettings(const platform::Settings& settings)
{
    current = settings;
    world.invertY = settings.invertY;
    render::ApplySettings(settings);
    ApplyAudio(settings);
}

const platform::Settings& CurrentSettings()
{
    return current;
}

void OpenOptions()
{
    menu = Menu();
    current.invertY = world.invertY;
    menu.editing = current;
}

OptionsResult UpdateOptions(const input::State& pad)
{
    if (menu.confirmRestart) {
        if (Pressed(pad, input::Button::A) || Pressed(pad, input::Button::START)) {
            audio::Play(audio::Sfx::MENU_SELECT, 0.8f);
            return OptionsResult::RESTART;
        }
        if (Pressed(pad, input::Button::B) || Pressed(pad, input::Button::BACK)) {
            // Keep everything but the resolution, which takes effect the next time the game starts.
            audio::Play(audio::Sfx::MENU_SELECT, 0.8f);
            return OptionsResult::CLOSED;
        }
        return OptionsResult::STAYING;
    }
    int count = static_cast<int>(Line::COUNT);
    int vertical = Move(pad, pad.leftY, menu.lastStickY, input::Button::DPAD_UP, input::Button::DPAD_DOWN);
    if (vertical != 0) {
        menu.selection = (menu.selection + vertical + count) % count;
        audio::Play(audio::Sfx::MENU_MOVE, 0.6f);
    }
    Line line = static_cast<Line>(menu.selection);
    int horizontal = Move(pad, pad.leftX, menu.lastStickX, input::Button::DPAD_LEFT, input::Button::DPAD_RIGHT);
    bool activate = Pressed(pad, input::Button::A) && line != Line::DONE;
    if (horizontal != 0 || activate) {
        Change(line, horizontal != 0 ? horizontal : 1);
        audio::Play(audio::Sfx::MENU_MOVE, 0.7f);
        // Effects and sound change at once, so the player sees and hears the choice.
        platform::Settings live = menu.editing;
        live.video = current.video;
        ApplySettings(live);
    }
    bool leave = Pressed(pad, input::Button::B) || Pressed(pad, input::Button::BACK) ||
                 (line == Line::DONE && (Pressed(pad, input::Button::A) || Pressed(pad, input::Button::START)));
    if (!leave)
        return OptionsResult::STAYING;
    audio::Play(audio::Sfx::MENU_SELECT, 0.8f);
    bool restart = menu.editing.video != render::CurrentVideoMode();
    platform::Settings saved = menu.editing;
    static_cast<void>(platform::SaveSettings(saved));
    saved.video = current.video;
    ApplySettings(saved);
    current.video = menu.editing.video;
    if (restart) {
        menu.confirmRestart = true;
        return OptionsResult::STAYING;
    }
    return OptionsResult::CLOSED;
}

void DrawOptions(float time)
{
    float w = static_cast<float>(render::ScreenWidth());
    float h = static_cast<float>(render::ScreenHeight());
    render::DrawRect(0.0f, 0.0f, w, h, 0x90000000);
    float panelW = 380.0f;
    float panelH = 352.0f;
    float px = (w - panelW) * 0.5f;
    float py = (h - panelH) * 0.5f;
    render::DrawRect(px, py, panelW, panelH, PANEL);
    render::DrawRect(px, py, panelW, 1.0f, BRASS);
    render::DrawRect(px, py + panelH - 1.0f, panelW, 1.0f, BRASS);
    HudTextCentered(w * 0.5f, py + 16.0f, 3, BONE, "OPTIONS");
    Rule(w * 0.5f, py + 46.0f, panelW - 80.0f);
    if (menu.confirmRestart) {
        HudTextCentered(w * 0.5f, py + 110.0f, 2, BONE, "RESTART NOW FOR");
        char text[48];
        snprintf(text, sizeof(text), "THE %s PICTURE?", MODE_NAMES[static_cast<int>(menu.editing.video)]);
        HudTextCentered(w * 0.5f, py + 136.0f, 2, BONE, text);
        HudTextCentered(w * 0.5f, py + 200.0f, 2, OXBLOOD, "A  RESTART     B  LATER");
        return;
    }
    float labelX = px + 34.0f;
    float valueX = px + panelW - 34.0f;
    for (int i = 0; i < static_cast<int>(Line::COUNT); i++) {
        Line line = static_cast<Line>(i);
        float y = py + 64.0f + i * 26.0f + (line == Line::DONE ? 8.0f : 0.0f);
        bool selected = i == menu.selection;
        uint32_t color = selected ? BONE : DUST;
        if (selected) {
            float pulse = 0.5f + 0.5f * sinf(time * 5.0f);
            render::DrawRect(px + 14.0f, y - 4.0f, panelW - 28.0f, 22.0f, PackARGB(0.45f, 0.08f, 0.06f, 0.35f + 0.15f * pulse));
            render::DrawImageRotated(render::NO_TEXTURE, px + 24.0f, y + 7.0f, 6.0f, 6.0f, PI * 0.25f, 0.0f, 0.0f, 1.0f,
                                     1.0f, OXBLOOD, render::Blend::ALPHA);
        }
        if (line == Line::DONE) {
            HudTextCentered(w * 0.5f, y, 2, color, LINE_NAMES[i]);
            continue;
        }
        HudText(labelX, y, 2, color, LINE_NAMES[i]);
        if (line == Line::MUSIC || line == Line::VOLUME) {
            int volume = line == Line::MUSIC ? menu.editing.musicVolume : menu.editing.effectsVolume;
            DrawVolume(valueX - 68.0f, y + 2.0f, volume, 1.0f);
            continue;
        }
        char value[16];
        ValueText(line, value, sizeof(value));
        float valueWidth = static_cast<float>(render::TextWidth(2.0f, value));
        HudText(valueX - valueWidth, y, 2, selected ? BONE : color, value);
        if (selected) {
            HudText(valueX - valueWidth - 18.0f, y, 2, BRASS, "<");
            HudText(valueX + 6.0f, y, 2, BRASS, ">");
        }
    }
    // In a mission (the pause menu) a new difficulty waits for the next one.
    if (!world.titleMode && menu.editing.difficulty != CurrentDifficulty())
        HudTextCentered(w * 0.5f, py + panelH - 20.0f, 1, DUST, "THE NEW DIFFICULTY: FROM THE NEXT MISSION");
}

} // namespace game
