// Menus and full screens (docs/design.md §8, creative brief §6): loading, the title (logo over the island fly-by,
// PRESS START pulsing), the briefing, the pause menu with a banana cursor, the results with an ink-stamped rank, the
// defeat screen and the attract demo's banner. Short text: a title, then a list or one line.
#include "game/world.h"

#include <stdio.h>
#include <string.h>

namespace game {

constexpr uint32_t CREAM = 0xFFE6DAC0;     // bone
constexpr uint32_t BRASS = 0xFFB89A5A;     // tarnished brass
constexpr uint32_t CRIMSON = 0xFFA4231C;   // oxblood
constexpr uint32_t PANEL = 0xC010100D;    // 75 % ink: the scene stays faintly visible behind panels
constexpr uint32_t DIM = 0x801A1410;
constexpr float SAFE_X = 32.0f;            // the title-safe margins
constexpr float SAFE_Y = 24.0f;
constexpr int RESULTS_ROWS = 7;
constexpr float RESULTS_FIRST_ROW = 0.5f;   // seconds before the first row counts up
constexpr float RESULTS_ROW_GAP = 0.25f;
constexpr float RESULTS_COUNT_TIME = 0.4f;  // each value rolls up from 0 over this long
constexpr float RESULTS_TICK = 0.05f;       // a tick sound this often while a value rolls
constexpr float RESULTS_STAMP_TIME = 0.15f; // the rank stamp's slam

// --- Helpers

static float Width()
{
    return static_cast<float>(render::ScreenWidth());
}

static float Height()
{
    return static_cast<float>(render::ScreenHeight());
}

// A dark panel with brass rules top and bottom.
static void Panel(float x, float y, float w, float h)
{
    render::DrawRect(x, y, w, h, PANEL);
    render::DrawRect(x, y, w, 2.0f, BRASS);
    render::DrawRect(x, y + h - 2.0f, w, 2.0f, BRASS);
}

// Draws a rectangle of content's HUD atlas.
static void DrawAtlas(const content::AtlasRect& r, float x, float y, float w, float h, uint32_t color)
{
    constexpr float INV = 1.0f / 256.0f;
    render::DrawImage(assets.hud, x, y, w, h, r.x * INV, r.y * INV, (r.x + r.w) * INV, (r.y + r.h) * INV, color,
                      render::Blend::ALPHA);
}

// The menu cursor: an oxblood diamond that breathes.
static void Cursor(float x, float y, float time)
{
    float size = 8.0f + sinf(time * 5.0f) * 1.0f;
    render::DrawImageRotated(render::NO_TEXTURE, x + 16.0f, y + 8.0f, size, size, PI * 0.25f, 0.0f, 0.0f, 1.0f, 1.0f,
                             CRIMSON, render::Blend::ALPHA);
}

// The shade behind the title: dark at the top of the screen, clear by a third of the way down.
static render::TextureId titleShade = render::NO_TEXTURE;

void CreateMenuArt()
{
    constexpr int SIZE = 128;
    ImageData shade;
    shade.width = 4;
    shade.height = SIZE;
    shade.pixels.resize(4 * SIZE);
    for (int y = 0; y < SIZE; y++) {
        float t = 1.0f - static_cast<float>(y) / (SIZE - 1);
        float a = t * t * 0.8f;
        for (int x = 0; x < 4; x++)
            shade.pixels[y * 4 + x] = PackARGB(0.02f, 0.015f, 0.01f, a);
    }
    titleShade = render::CreateTexture(shade, false, false);
}

// Text with extra space between the letters (deco titling), centred on cx.
static void SpacedText(float cx, float y, float scale, float spacing, uint32_t color, const char* text)
{
    int length = static_cast<int>(strlen(text));
    float advance = 7.0f * scale + spacing;
    float width = length * advance - spacing - scale;
    float x = cx - width * 0.5f;
    char glyph[2] = {0, 0};
    for (int i = 0; i < length; i++) {
        glyph[0] = text[i];
        render::DrawTextShadow(x, y, scale, color, glyph, 0xFF000000);
        x += advance;
    }
}

// A deco rule: two hairlines with a diamond in the middle.
static void Rule(float cx, float y, float width, uint32_t color)
{
    render::DrawRect(cx - width * 0.5f, y, width, 1.0f, color);
    render::DrawRect(cx - width * 0.5f, y + 3.0f, width, 1.0f, (color & 0x00FFFFFF) | 0x80000000);
    render::DrawImageRotated(render::NO_TEXTURE, cx, y + 2.0f, 7.0f, 7.0f, PI * 0.25f, 0.0f, 0.0f, 1.0f, 1.0f, color,
                             render::Blend::ALPHA);
}

static void Menu(const char* const* items, int count, int selection, float top, float time)
{
    float cx = Width() * 0.5f;
    for (int i = 0; i < count; i++) {
        float y = top + i * 32.0f;
        uint32_t color = i == selection ? CREAM : 0xFFA89A80;
        HudTextCentered(cx, y, 2, color, items[i]);
        if (i == selection)
            Cursor(cx - render::TextWidth(2.0f, items[i]) * 0.5f - 34.0f, y, time);
    }
}

static void Logo(float y, float alpha)
{
    float w = 512.0f;
    float h = 128.0f;
    uint32_t a = static_cast<uint32_t>(Clamp(alpha, 0.0f, 1.0f) * 255.0f);
    render::DrawImage(assets.title, (Width() - w) * 0.5f, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, (a << 24) | 0x00FFFFFF,
                      render::Blend::ALPHA);
}

// --- Screens

void DrawTitleScreen(float time, const char* version)
{
    float w = Width();
    float h = Height();
    float alpha = Clamp(time * 0.8f, 0.0f, 1.0f);
    uint32_t fade = static_cast<uint32_t>(alpha * 255.0f) << 24;
    render::DrawImage(titleShade, 0.0f, 0.0f, w, h * 0.45f, 0.0f, 0.0f, 1.0f, 1.0f, fade | 0x00FFFFFF,
                      render::Blend::ALPHA);
    // Letterbox bars, as the serial's opening shot.
    render::DrawRect(0.0f, 0.0f, w, 22.0f, fade | 0x00000000);
    render::DrawRect(0.0f, h - 22.0f, w, 22.0f, fade | 0x00000000);
    float cx = w * 0.5f;
    float top = h * 0.1f;
    SpacedText(cx, top, 1.3f, 3.0f, fade | (BRASS & 0x00FFFFFF), "A SERIAL OF THE SKIES");
    Rule(cx, top + 18.0f, 300.0f, fade | (BRASS & 0x00FFFFFF));
    float scale = 6.0f;
    const char* title = "RED BABOON";
    float x = cx - render::TextWidth(scale, title) * 0.5f;
    render::DrawTextShadow(x, top + 30.0f, scale, fade | (CREAM & 0x00FFFFFF), title, 0xFF000000);
    SpacedText(cx, top + 88.0f, 1.6f, 6.0f, fade | (CRIMSON & 0x00FFFFFF), "REMASTERED");
    Rule(cx, top + 108.0f, 300.0f, fade | (BRASS & 0x00FFFFFF));
    // PRESS START breathes slowly.
    float pulse = 0.55f + 0.45f * sinf(time * 2.0f * PI * 0.5f);
    uint32_t a = static_cast<uint32_t>(pulse * alpha * 255.0f);
    HudTextCentered(cx, h * 0.74f, 2, (a << 24) | (CREAM & 0x00FFFFFF), "PRESS START");
    // The bottom line, inside the title-safe area: options, leaving, and the version.
    uint32_t corner = static_cast<uint32_t>(alpha * 0.85f * 255.0f) << 24;
    float y = h - SAFE_Y - 30.0f;
    constexpr float SMALL = 1.5f;
    render::DrawTextShadow(SAFE_X, y, SMALL, corner | (CREAM & 0x00FFFFFF), "Y  OPTIONS     BACK  QUIT", 0xFF000000);
    char text[24];
    snprintf(text, sizeof(text), "V%s", version);
    render::DrawTextShadow(w - SAFE_X - static_cast<float>(render::TextWidth(SMALL, text)), y, SMALL,
                           corner | (BRASS & 0x00FFFFFF), text, 0xFF000000);
}

// A button prompt centred on cx: words, the button glyph, words ("PRESS (A) TO FLY"), gently pulsing.
static void Prompt(float cx, float y, int scale, const char* before, char button, const char* after, float time)
{
    float pulse = 0.5f + 0.5f * sinf(time * 2.0f * PI * 0.8f);
    float glyph = 10.0f * scale + 4.0f + pulse * 3.0f;
    float gap = 4.0f * scale;
    float beforeWidth = static_cast<float>(render::TextWidth(static_cast<float>(scale), before));
    float afterWidth = static_cast<float>(render::TextWidth(static_cast<float>(scale), after));
    float total = beforeWidth + gap + glyph + gap + afterWidth;
    float x = cx - total * 0.5f;
    uint32_t color = PackARGB(1.0f, 0.96f - 0.1f * pulse, 0.76f - 0.25f * pulse);
    HudText(x, y, scale, color, before);
    DrawButtonGlyph(button, x + beforeWidth + gap + glyph * 0.5f, y + 4.0f * scale, glyph);
    HudText(x + beforeWidth + gap * 2.0f + glyph, y, scale, color, after);
}

void DrawBriefing(float time)
{
    float w = Width();
    float h = Height();
    render::DrawRect(0.0f, 0.0f, w, h, 0xB81A1410);
    HudTextCentered(w * 0.5f, 22.0f, 3, BRASS, "RAID ON ISLA PLATANO");
    HudTextCentered(w * 0.5f, 52.0f, 1, CREAM, "DOWN THE PIRATES - SINK THE ZEPPELIN");
    char difficulty[32];
    snprintf(difficulty, sizeof(difficulty), "DIFFICULTY  %s", Tuning().name);
    HudTextCentered(w * 0.5f, 68.0f, 1, BRASS, difficulty);
    DrawControls(86.0f, h - 86.0f - 76.0f);
    if (time > 0.3f)
        Prompt(w * 0.5f, h - 58.0f, 3, "PRESS", 'A', "TO FLY", time);
}

void DrawControlsScreen(float time)
{
    float w = Width();
    float h = Height();
    render::DrawRect(0.0f, 0.0f, w, h, 0xD81A1410);
    HudTextCentered(w * 0.5f, 26.0f, 3, BRASS, "CONTROLS");
    DrawControls(64.0f, h - 64.0f - 64.0f);
    Prompt(w * 0.5f, h - 50.0f, 2, "", 'B', "BACK", time);
}

void DrawPauseMenu(int selection)
{
    static const char* const ITEMS[PAUSE_ITEMS] = {"RESUME", "OPTIONS", "CONTROLS", "RESTART", "QUIT"};
    float w = Width();
    float h = Height();
    render::DrawRect(0.0f, 0.0f, w, h, DIM);
    Panel(w * 0.5f - 160.0f, h * 0.22f, 320.0f, 240.0f);
    HudTextCentered(w * 0.5f, h * 0.22f + 18.0f, 3, BRASS, "PAUSED");
    Menu(ITEMS, PAUSE_ITEMS, selection, h * 0.22f + 64.0f, world.time);
}

// Seconds after the results appear at which a row starts counting up.
static float RowStart(int row)
{
    return RESULTS_FIRST_ROW + row * RESULTS_ROW_GAP;
}

static float StampStart()
{
    return RowStart(RESULTS_ROWS) + 0.3f;
}

// A value counting up from 0 over RESULTS_COUNT_TIME seconds, starting at `start`.
static int CountUp(int value, float time, float start)
{
    float t = Clamp((time - start) / RESULTS_COUNT_TIME, 0.0f, 1.0f);
    return static_cast<int>(value * t + 0.5f);
}

void UpdateResults(float time, float dt)
{
    // A tick for every step of the count-up, and a thud when the rank stamp lands.
    float before = time - dt;
    for (int row = 0; row < RESULTS_ROWS; row++) {
        float start = RowStart(row);
        if (time < start || before > start + RESULTS_COUNT_TIME)
            continue;
        if (static_cast<int>((time - start) / RESULTS_TICK) != static_cast<int>((before - start) / RESULTS_TICK) ||
            before < start)
            audio::Play(audio::Sfx::MENU_MOVE, 0.5f, 0.0f, 1.0f + row * 0.05f);
    }
    float stamp = StampStart() + RESULTS_STAMP_TIME;
    if (before < stamp && time >= stamp) {
        audio::Play(audio::Sfx::EXPLOSION, 0.8f, 0.0f, 0.6f);
        audio::Play(audio::Sfx::MONKEY_CHEER, 0.8f);
    }
}

void DrawResults(const Results& results, float time)
{
    float w = Width();
    float h = Height();
    // The stamp's landing shakes the panel for a moment.
    float sinceStamp = time - StampStart() - RESULTS_STAMP_TIME;
    float shake = sinceStamp > 0.0f && sinceStamp < 0.25f ? (1.0f - sinceStamp / 0.25f) * 4.0f : 0.0f;
    float sx = shake * sinf(time * 90.0f);
    float sy = shake * cosf(time * 70.0f);
    float panelW = 400.0f;
    float px = (w - panelW) * 0.5f + sx;
    float py = 40.0f + sy;
    Panel(px, py, panelW, h - 80.0f);
    HudTextCentered(w * 0.5f + sx, py + 14.0f, 3, BRASS, "MISSION COMPLETE");
    // The harbour's last word, and the difficulty it was flown at.
    HudTextCentered(w * 0.5f + sx, py + 64.0f, 1, CREAM, "\"THE ISLAND IS OURS AGAIN.\"");
    char difficulty[32];
    snprintf(difficulty, sizeof(difficulty), "DIFFICULTY  %s", TuningOf(results.difficulty).name);
    HudTextCentered(w * 0.5f + sx, py + 80.0f, 1, BRASS, difficulty);

    int accuracy = results.shotsFired > 0 ? results.shotsHit * 100 / results.shotsFired : 0;
    int seconds = static_cast<int>(results.time);
    char rows[RESULTS_ROWS][48];
    snprintf(rows[0], sizeof(rows[0]), "KILLS      %d", CountUp(results.kills, time, RowStart(0)));
    int rings = CountUp(results.rings, time, RowStart(1));
    snprintf(rows[1], sizeof(rows[1]), "RINGS      %d/%d", rings, results.ringCount);
    snprintf(rows[2], sizeof(rows[2]), "STUNTS     %d", CountUp(results.stunts, time, RowStart(2)));
    snprintf(rows[3], sizeof(rows[3]), "ACCURACY   %d%%", CountUp(accuracy, time, RowStart(3)));
    int counted = CountUp(seconds, time, RowStart(4));
    snprintf(rows[4], sizeof(rows[4]), "TIME       %d:%02d", counted / 60, counted % 60);
    snprintf(rows[5], sizeof(rows[5]), "BONUS      %d", CountUp(results.timeBonus, time, RowStart(5)));
    snprintf(rows[6], sizeof(rows[6]), "SCORE      %d", CountUp(results.score, time, RowStart(6)));
    for (int i = 0; i < RESULTS_ROWS; i++) {
        if (time < RowStart(i))
            break;
        HudText(px + 48.0f, py + 104.0f + i * 24.0f, 2, i == RESULTS_ROWS - 1 ? 0xFFFFD23F : CREAM, rows[i]);
    }

    // The rank stamp slams down: from 1.6 times its size to full over 0.15 s (integer text scales 6, 5, 4).
    float stampTime = time - StampStart();
    if (stampTime < 0.0f)
        return;
    float t = Clamp(stampTime / RESULTS_STAMP_TIME, 0.0f, 1.0f);
    int scale = t < 0.34f ? 6 : (t < 0.67f ? 5 : 4);
    const char* rank = RankName(results.rank);
    float tw = static_cast<float>(render::TextWidth(static_cast<float>(scale), rank));
    float cx = w * 0.5f + sx;
    float y = py + 104.0f + RESULTS_ROWS * 24.0f + 24.0f;
    float pad = 10.0f;
    DrawAtlas(content::HUD_STAMP_FRAME, cx - tw * 0.5f - pad * 2.0f, y - pad * 1.5f, tw + pad * 4.0f,
              8.0f * scale + pad * 3.0f, 0xFFFFFFFF);
    HudTextCentered(cx, y, scale, CRIMSON, rank);
    if (stampTime > 1.0f && fmodf(time, 1.0f) < 0.7f)
        Prompt(w * 0.5f, py + h - 80.0f - 30.0f, 2, "", 'A', "CONTINUE", time);
}

void DrawDefeat(const Results& results, int selection, float time)
{
    static const char* const ITEMS[DEFEAT_ITEMS] = {"RETRY", "QUIT"};
    float w = Width();
    float h = Height();
    render::DrawRect(0.0f, 0.0f, w, h, DIM);
    Panel(w * 0.5f - 180.0f, h * 0.25f, 360.0f, 220.0f);
    HudTextCentered(w * 0.5f, h * 0.25f + 20.0f, 3, CRIMSON, "SHOT DOWN!");
    char line[48];
    snprintf(line, sizeof(line), "SCORE %d", results.score);
    HudTextCentered(w * 0.5f, h * 0.25f + 64.0f, 2, CREAM, line);
    snprintf(line, sizeof(line), "DIFFICULTY  %s", TuningOf(results.difficulty).name);
    HudTextCentered(w * 0.5f, h * 0.25f + 90.0f, 1, BRASS, line);
    Menu(ITEMS, DEFEAT_ITEMS, selection, h * 0.25f + 120.0f, time);
}

void DrawDemoBanner(float time)
{
    if (fmodf(time, 1.6f) < 1.1f)
        HudTextCentered(Width() * 0.5f, Height() - 48.0f, 2, CREAM, "DEMO - PRESS START");
}

} // namespace game

namespace game {

void DrawDebugReadout(float frameMs)
{
    render::FrameStats stats = render::LastFrameStats();
    char line[96];
    snprintf(line, sizeof(line), "%d.%d MS  SUBMIT %d.%d  SWAP %d.%d\n%d DRAWS  %dK TRIS", static_cast<int>(frameMs),
             static_cast<int>(frameMs * 10.0f) % 10, static_cast<int>(stats.submitMs),
             static_cast<int>(stats.submitMs * 10.0f) % 10, static_cast<int>(stats.gpuWaitMs),
             static_cast<int>(stats.gpuWaitMs * 10.0f) % 10, stats.drawCalls, stats.triangles / 1000);
    render::DrawRect(SAFE_X - 4.0f, Height() - SAFE_Y - 34.0f, 230.0f, 30.0f, 0xA0000000);
    render::DrawText(SAFE_X, Height() - SAFE_Y - 30.0f, 1.2f, 0xFFE6DAC0, line);
}

} // namespace game
