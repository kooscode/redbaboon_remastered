// The loading screen's portrait and its broken television (docs/design.md §8): the picture tools/portrait painted at
// build time (portrait_data.h, generated) rebuilt into a texture, the static and scanline textures, and the signal's
// misbehaviour over time (tuning in, clear spells, bursts of tearing, drop-outs, the picture rolling), which the game
// draws (game/intro_screen.cpp) and the preview simulates (tools/preview).
#include "content/content.h"

#include "content/fast_math.h"
#include "portrait_data.h"

namespace content {

namespace {

// --- Random numbers from a time slot or an index

uint32_t Mix(uint32_t a, uint32_t b)
{
    uint32_t h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u + (a << 6) + (a >> 2));
    h ^= h >> 15;
    h *= 0x85EBCA77u;
    h ^= h >> 13;
    h *= 0xC2B2AE3Du;
    return h ^ (h >> 16);
}

// 0..1 from two numbers.
float Random(uint32_t a, uint32_t b)
{
    return static_cast<float>(Mix(a, b) & 0xFFFFFF) / 16777215.0f;
}

uint8_t ToByte(float v)
{
    return static_cast<uint8_t>(Clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}

// --- The signal's spells

enum class Spell {
    TUNING,   // static, the picture coming through at the end
    CLEAR,    // the picture holds, a little noise and jitter
    BURST,    // tearing, chroma bleed, heavy static
    DROPOUT,  // the picture gone: snow or black
    ROLL,     // the vertical hold slips: the picture rolls through once
};

struct SpellAt {
    Spell spell;
    float start;
    float length;
    uint32_t index;
};

constexpr float TUNING_TIME = 1.3f;

// The spell playing at `seconds`, from a fixed sequence (the same every time the title starts).
SpellAt FindSpell(float seconds)
{
    SpellAt at = {Spell::TUNING, 0.0f, TUNING_TIME, 0};
    if (seconds < TUNING_TIME)
        return at;
    float start = TUNING_TIME;
    Spell previous = Spell::TUNING;
    for (uint32_t index = 1; index < 4000; index++) {
        float pick = Random(index, 11);
        float span = Random(index, 12);
        Spell spell = Spell::CLEAR;
        if (previous == Spell::CLEAR)
            spell = pick < 0.5f ? Spell::BURST : (pick < 0.75f ? Spell::DROPOUT : Spell::ROLL);
        else if (pick < 0.3f && previous != Spell::BURST)
            spell = Spell::BURST;
        float length = 0.0f;
        switch (spell) {
        case Spell::CLEAR:
            length = 1.0f + 1.6f * span;
            break;
        case Spell::BURST:
            length = 0.15f + 0.4f * span;
            break;
        case Spell::DROPOUT:
            length = 0.08f + 0.3f * span;
            break;
        case Spell::ROLL:
            length = 0.5f + 0.4f * span;
            break;
        case Spell::TUNING:
            break;
        }
        if (seconds < start + length)
            return {spell, start, length, index};
        start += length;
        previous = spell;
    }
    return {Spell::CLEAR, start, 1.0f, 0};
}

} // namespace

// --- The picture

ImageData MakePortraitTexture()
{
    ImageData image;
    image.width = PORTRAIT_SIZE;
    image.height = PORTRAIT_SIZE;
    image.pixels.resize(static_cast<size_t>(PORTRAIT_SIZE) * PORTRAIT_SIZE);
    int half = PORTRAIT_SIZE / 2;
    for (int y = 0; y < PORTRAIT_SIZE; y++) {
        for (int x = 0; x < PORTRAIT_SIZE; x++) {
            float luma = PORTRAIT_LUMA[y * PORTRAIT_SIZE + x] / 255.0f;
            int c = (y / 2) * half + x / 2;
            float blue = (PORTRAIT_BLUE_DIFFERENCE[c] - 128.0f) / 255.0f;
            float red = (PORTRAIT_RED_DIFFERENCE[c] - 128.0f) / 255.0f;
            float r = luma + 1.402f * red;
            float g = luma - 0.344f * blue - 0.714f * red;
            float b = luma + 1.772f * blue;
            uint32_t alpha = PORTRAIT_MATTE[c];
            image.pixels[static_cast<size_t>(y) * PORTRAIT_SIZE + x] =
                (alpha << 24) | (static_cast<uint32_t>(ToByte(r)) << 16) | (static_cast<uint32_t>(ToByte(g)) << 8) |
                ToByte(b);
        }
    }
    return image;
}

ImageData MakeStaticTexture()
{
    constexpr int SIZE = 256;
    ImageData image;
    image.width = SIZE;
    image.height = SIZE;
    image.pixels.resize(SIZE * SIZE);
    for (int y = 0; y < SIZE; y++) {
        // Some lines run brighter or darker, as the snow on a real set does.
        float line = 0.75f + 0.5f * Random(static_cast<uint32_t>(y), 3);
        for (int x = 0; x < SIZE; x++) {
            float grain = Random(static_cast<uint32_t>(y * SIZE + x), 7);
            float v = Clamp(grain * grain * 1.6f * line, 0.0f, 1.0f);
            uint32_t b = ToByte(v);
            image.pixels[y * SIZE + x] = 0xFF000000u | (b << 16) | (b << 8) | b;
        }
    }
    return image;
}

ImageData MakeScanlineTexture()
{
    constexpr float ROWS[4] = {0.0f, 0.15f, 0.55f, 0.15f};
    ImageData image;
    image.width = 4;
    image.height = 4;
    image.pixels.resize(16);
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++)
            image.pixels[y * 4 + x] = static_cast<uint32_t>(ToByte(ROWS[y])) << 24;
    }
    return image;
}

// --- The signal

TvFrame TvSignalAt(float seconds)
{
    TvFrame f = {};
    if (seconds < 0.0f)
        seconds = 0.0f;
    // The set's jitter changes 30 times a second, the snow every frame.
    uint32_t frame = static_cast<uint32_t>(seconds * 30.0f);
    f.seed = Mix(static_cast<uint32_t>(seconds * 60.0f), 99);
    SpellAt at = FindSpell(seconds);
    float progress = Clamp((seconds - at.start) / at.length, 0.0f, 1.0f);
    float flicker = Random(frame, 21);
    f.bar = seconds * 0.11f - Floor(seconds * 0.11f);
    switch (at.spell) {
    case Spell::TUNING: {
        float in = Clamp((progress - 0.6f) / 0.4f, 0.0f, 1.0f);
        f.picture = in * (0.4f + 0.4f * flicker);
        f.noise = 1.0f - 0.4f * in;
        f.chroma = 0.015f;
        for (int i = 0; i < TV_STRIPS; i++)
            f.shift[i] = (Random(frame * 64u + static_cast<uint32_t>(i), 5) - 0.5f) * 0.12f;
        break;
    }
    case Spell::CLEAR: {
        f.picture = 0.9f + 0.1f * flicker;
        f.noise = 0.1f + 0.06f * Random(frame, 22);
        f.chroma = 0.0012f;
        // Now and then one band of lines tears for a frame.
        bool tear = Random(frame, 23) < 0.06f;
        int band = static_cast<int>(Random(frame, 24) * TV_STRIPS);
        for (int i = 0; i < TV_STRIPS; i++) {
            float jitter = (Random(frame * 64u + static_cast<uint32_t>(i), 6) - 0.5f) * 0.004f;
            int distance = i - band;
            f.shift[i] = jitter + (tear && distance >= 0 && distance < 3 ? 0.05f * (3 - distance) / 3.0f : 0.0f);
        }
        break;
    }
    case Spell::BURST: {
        f.picture = 0.45f + 0.5f * flicker;
        f.noise = 0.35f + 0.3f * Random(frame, 25);
        f.chroma = 0.012f + 0.01f * Random(frame, 26);
        float phase = Random(frame, 27) * 6.28f;
        for (int i = 0; i < TV_STRIPS; i++) {
            float wave = 0.03f * FastSin(phase + static_cast<float>(i) * 0.45f);
            float tear = Random(frame * 64u + static_cast<uint32_t>(i), 8) < 0.15f ? 0.12f : 0.0f;
            f.shift[i] = wave + tear * (Random(frame * 64u + static_cast<uint32_t>(i), 9) - 0.3f);
        }
        break;
    }
    case Spell::DROPOUT: {
        bool black = Random(at.index, 13) < 0.4f;
        f.picture = 0.0f;
        f.noise = black ? 0.15f : 0.9f;
        f.black = black ? 0.85f : 0.0f;
        break;
    }
    case Spell::ROLL: {
        f.picture = 0.85f + 0.1f * flicker;
        f.noise = 0.2f;
        f.chroma = 0.006f;
        float eased = progress * progress * (3.0f - 2.0f * progress);
        f.roll = eased;
        for (int i = 0; i < TV_STRIPS; i++)
            f.shift[i] = (Random(frame * 64u + static_cast<uint32_t>(i), 10) - 0.5f) * 0.01f;
        break;
    }
    }
    return f;
}

} // namespace content
