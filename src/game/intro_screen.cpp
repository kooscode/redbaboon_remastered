// The Captain's portrait on the loading screen (docs/design.md §8): over the whole survey-map screen, faint, as if a
// television on the fritz were bleeding through the reel. The set tunes in through static, then holds the picture in
// spells broken by tearing, chroma bleed and drop-outs (content::TvSignalAt), so the portrait
// fades and glitches in and out while the world loads. Drawn in the overlay with a few dozen quads: the picture torn
// into bands (alpha-blended, its soft edges in its own alpha; in a bleed a red and a cyan copy pulled apart),
// snow and scanlines over the screen. The textures live only while the loading screen does.
#include "game/world.h"

namespace game {

namespace {

// The textures (made before the loading starts, released after it).
render::TextureId portrait = render::NO_TEXTURE;
render::TextureId snow = render::NO_TEXTURE;
render::TextureId scanlines = render::NO_TEXTURE;

// The picture's size as a share of the screen's height (it covers the screen from side to side at 16:9 and runs past
// its top and bottom a little), and the scanlines' period in overlay units.
constexpr float PICTURE_SCALE = 1.0f;
constexpr float SCANLINE_PERIOD = 3.0f;

// How strongly the picture, the snow, the scanlines and a black drop-out show over the map at full strength.
constexpr float PICTURE_LEVEL = 0.38f;
constexpr float SNOW_LEVEL = 0.22f;
constexpr float SCANLINE_LEVEL = 0.35f;
constexpr float BLACK_LEVEL = 0.25f;

// The snow's grain in overlay units.
constexpr float SNOW_GRAIN = 1.4f;

// The narrowest red-cyan bleed (overlay units) drawn as such; the picture's tint (white: its own colours), and how much a
// dark copy under it deepens its shadows, so the light paper does not wash the picture out.
constexpr float MIN_BLEED = 0.75f;

// A loose connection's tearing, independent of the flicker (so the picture sometimes tears, sometimes flickers,
// sometimes both): time is cut into short windows, some of which hold a tear burst of their own strength; in a burst
// some bands jump sideways. The widest tear is a share of the picture's width.
constexpr float TEAR_WINDOW_SECONDS = 0.14f;
constexpr float TEAR_BURST_CHANCE = 0.22f;
constexpr float TEAR_WIDTH = 0.09f;
constexpr uint32_t TEAR_BAND_ONE_IN = 3;
constexpr uint32_t PRINT_TINT = 0xFFFFFF;
constexpr float SHADOW_LEVEL = 0.45f;

// A cheap hash of the frame's seed and a band, 0..1.
float BandRandom(uint32_t seed, int band)
{
    uint32_t value = seed * 0x9E3779B1u + static_cast<uint32_t>(band) * 0x85EBCA77u;
    value ^= value >> 15;
    value *= 0x2C1B3C6Du;
    value ^= value >> 12;
    return static_cast<float>(value & 0xFFFF) / 65535.0f;
}

uint32_t WithAlpha(float alpha, uint32_t rgb)
{
    return (static_cast<uint32_t>(Clamp(alpha, 0.0f, 1.0f) * 255.0f) << 24) | (rgb & 0x00FFFFFF);
}

// One band of the picture: v0..v1 of the texture drawn at screen y, torn sideways by `shift`, in a
// bleed as a red and a cyan copy `chroma` apart (all in overlay units).
void DrawBand(float left, float y, float size, float height, float v0, float v1, float shift, float chroma,
              float alpha)
{
    if (chroma < MIN_BLEED) {
        render::DrawImage(portrait, left + shift, y, size, height, 0.0f, v0, 1.0f, v1,
                          WithAlpha(alpha * SHADOW_LEVEL, 0x000000), render::Blend::ALPHA);
        render::DrawImage(portrait, left + shift, y, size, height, 0.0f, v0, 1.0f, v1, WithAlpha(alpha, PRINT_TINT),
                          render::Blend::ALPHA);
        return;
    }
    render::DrawImage(portrait, left + shift - chroma, y, size, height, 0.0f, v0, 1.0f, v1,
                      WithAlpha(alpha * 0.6f, 0xFF5040), render::Blend::ALPHA);
    render::DrawImage(portrait, left + shift + chroma, y, size, height, 0.0f, v0, 1.0f, v1,
                      WithAlpha(alpha * 0.6f, 0x40D0FF), render::Blend::ALPHA);
}

void Release(render::TextureId& texture)
{
    render::DestroyTexture(texture);
    texture = render::NO_TEXTURE;
}

} // namespace

void CreateIntroArt()
{
    portrait = render::CreateTexture(content::MakePortraitTexture(), false, false, true);
    snow = render::CreateTexture(content::MakeStaticTexture(), false, true);
    scanlines = render::CreateTexture(content::MakeScanlineTexture(), false, true);
}

void ReleaseIntroArt()
{
    Release(portrait);
    Release(snow);
    Release(scanlines);
}

void DrawIntroPortrait(float time, float strength)
{
    if (portrait == render::NO_TEXTURE || strength <= 0.0f)
        return;
    float w = static_cast<float>(render::ScreenWidth());
    float h = static_cast<float>(render::ScreenHeight());
    float size = h * PICTURE_SCALE;
    float left = (w - size) * 0.5f;
    float top = (h - size) * 0.5f;
    content::TvFrame f = content::TvSignalAt(time);

    // The picture in torn bands.
    float alpha = f.picture * PICTURE_LEVEL * strength;
    if (alpha > 0.0f) {
        float band = 1.0f / content::TV_STRIPS;
        auto window = static_cast<uint32_t>(time / TEAR_WINDOW_SECONDS);
        float burst = BandRandom(window, 101) < TEAR_BURST_CHANCE ? 0.35f + 0.65f * BandRandom(window, 102) : 0.0f;
        for (int i = 0; i < content::TV_STRIPS; i++) {
            // No vertical roll: the picture only flickers, tears and bleeds (user, 2026-11-28).
            float v0 = static_cast<float>(i) * band;
            float v1 = v0 + band;
            if (v1 > 1.0f)
                continue;
            // A tear burst, on its own timing: some bands jump sideways.
            float tear = 0.0f;
            if (burst > 0.0f && static_cast<uint32_t>(BandRandom(f.seed, i) * 1000.0f) % TEAR_BAND_ONE_IN == 0)
                tear = (BandRandom(f.seed ^ 0xA5A5u, i) - 0.5f) * 2.0f * TEAR_WIDTH * burst;
            DrawBand(left, top + static_cast<float>(i) * band * size, size, band * size, v0, v1,
                     (f.shift[i] + tear) * size, f.chroma * size, alpha);
        }
    }


    // Snow over the screen, the grain texture at a new place every frame.
    if (f.noise > 0.0f) {
        float u = static_cast<float>(f.seed & 0xFF) / 256.0f;
        float v = static_cast<float>((f.seed >> 8) & 0xFF) / 256.0f;
        render::DrawImage(snow, 0.0f, 0.0f, w, h, u, v, u + w / (256.0f * SNOW_GRAIN), v + h / (256.0f * SNOW_GRAIN),
                          WithAlpha(f.noise * SNOW_LEVEL * strength, 0xFFFFFF), render::Blend::ALPHA);
    }
    if (f.black > 0.0f) {
        render::DrawRect(0.0f, 0.0f, w, h, WithAlpha(f.black * BLACK_LEVEL * strength, 0x000000));
    }

    // Faint scanlines over all of it.
    render::DrawImage(scanlines, 0.0f, 0.0f, w, h, 0.0f, 0.0f, w / 4.0f, h / SCANLINE_PERIOD,
                      WithAlpha(SCANLINE_LEVEL * strength, 0x000000), render::Blend::ALPHA);
}

} // namespace game
