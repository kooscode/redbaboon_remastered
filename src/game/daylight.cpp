// The light of a time of day and a weather (docs/design.md §5): the sun going down through golden hour, sunset and
// dusk into a moonlit night, as keyframes of the renderer's environment (sun, sky, fog, ambient, the baked light's
// tint) and of what the game tints itself (clouds, rim light); then the weather on top (an overcast deck, rain and
// mist grey, darken and close in the light). Pure functions of their arguments, so a mission's sky follows its
// progress and seed and nothing else.
#include "game/world.h"

namespace game {

namespace {

// One keyframe of the day. Elevations in degrees; the sun's colour is the key light's (the moon's at night).
struct Key {
    float time;
    float sunElevation;
    Vec3 sunColor;
    Vec3 ambient;
    Vec3 groundAmbient;
    Vec3 zenith;
    Vec3 mid;
    Vec3 horizon;
    Vec3 horizonSun;
    Vec3 sunDisc;
    Vec3 glow;
    float glowStrength;
    Vec3 unlitLight;
    Vec3 cloudLight;
    Vec3 rim;
    float fogStart;
    float fogEnd;
    float night;
};

// Late afternoon, golden hour (the renderer's defaults: the title screen), sunset, dusk, night, deep night. The night
// keeps a deep blue sky lighter toward the horizon and the moon, so planes stay silhouetted against it.
const Key KEYS[] = {
    {0.00f, 30.0f, {1.08f, 0.96f, 0.80f}, {0.32f, 0.37f, 0.47f}, {0.20f, 0.17f, 0.13f}, {0.17f, 0.29f, 0.47f},
     {0.40f, 0.50f, 0.64f}, {0.70f, 0.71f, 0.70f}, {0.88f, 0.78f, 0.60f}, {1.0f, 0.97f, 0.88f}, {1.0f, 0.78f, 0.50f},
     0.45f, {1.0f, 1.02f, 1.06f}, {1.04f, 1.02f, 1.0f}, {1.0f, 0.95f, 0.82f}, 200.0f, 6400.0f, 0.0f},
    {0.22f, 20.0f, {1.05f, 0.86f, 0.64f}, {0.30f, 0.35f, 0.45f}, {0.19f, 0.16f, 0.12f}, {0.165f, 0.275f, 0.427f},
     {0.380f, 0.471f, 0.596f}, {0.706f, 0.698f, 0.671f}, {0.937f, 0.749f, 0.502f}, {1.0f, 0.95f, 0.84f},
     {1.0f, 0.70f, 0.38f}, 0.6f, {1.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f}, {1.0f, 0.949f, 0.816f}, 200.0f, 6200.0f,
     0.0f},
    {0.42f, 5.0f, {1.0f, 0.58f, 0.32f}, {0.24f, 0.24f, 0.32f}, {0.15f, 0.11f, 0.08f}, {0.12f, 0.17f, 0.31f},
     {0.34f, 0.33f, 0.42f}, {0.56f, 0.44f, 0.42f}, {0.98f, 0.58f, 0.28f}, {1.0f, 0.62f, 0.34f}, {1.0f, 0.48f, 0.20f},
     0.85f, {0.80f, 0.66f, 0.56f}, {1.0f, 0.74f, 0.58f}, {1.0f, 0.72f, 0.48f}, 180.0f, 5800.0f, 0.15f},
    {0.58f, -3.0f, {0.42f, 0.30f, 0.34f}, {0.15f, 0.15f, 0.23f}, {0.07f, 0.06f, 0.07f}, {0.06f, 0.08f, 0.17f},
     {0.15f, 0.15f, 0.27f}, {0.26f, 0.22f, 0.30f}, {0.62f, 0.32f, 0.20f}, {0.0f, 0.0f, 0.0f}, {0.75f, 0.28f, 0.12f},
     0.55f, {0.45f, 0.40f, 0.50f}, {0.48f, 0.40f, 0.48f}, {0.75f, 0.62f, 0.75f}, 160.0f, 5400.0f, 0.65f},
    {0.76f, -10.0f, {0.34f, 0.40f, 0.55f}, {0.12f, 0.14f, 0.22f}, {0.05f, 0.055f, 0.075f}, {0.035f, 0.05f, 0.11f},
     {0.07f, 0.10f, 0.18f}, {0.13f, 0.16f, 0.24f}, {0.19f, 0.22f, 0.31f}, {0.0f, 0.0f, 0.0f}, {0.55f, 0.62f, 0.80f},
     0.35f, {0.34f, 0.37f, 0.50f}, {0.30f, 0.33f, 0.44f}, {0.55f, 0.66f, 0.95f}, 150.0f, 5200.0f, 1.0f},
    {1.00f, -15.0f, {0.40f, 0.46f, 0.60f}, {0.115f, 0.135f, 0.21f}, {0.045f, 0.05f, 0.07f}, {0.03f, 0.045f, 0.10f},
     {0.065f, 0.095f, 0.17f}, {0.12f, 0.15f, 0.23f}, {0.20f, 0.23f, 0.32f}, {0.0f, 0.0f, 0.0f}, {0.62f, 0.68f, 0.85f},
     0.4f, {0.32f, 0.35f, 0.48f}, {0.29f, 0.32f, 0.43f}, {0.60f, 0.72f, 1.0f}, 150.0f, 5200.0f, 1.0f},
};
constexpr int KEY_COUNT = sizeof(KEYS) / sizeof(KEYS[0]);

// Where the sun and the moon stand: the sun goes down in the south-west (the renderer's default sun, on the ground
// plane), the full moon rises opposite it in the north-east, over the pirates' tower where the zeppelin comes from.
constexpr Vec3 SUN_AZIMUTH = Vec3(-0.6428f, 0.0f, 0.7660f);
constexpr Vec3 MOON_AZIMUTH = Vec3(0.7071f, 0.0f, -0.7071f);
// The moon's elevation (degrees) from moonrise to deep night, and the times it covers.
constexpr float MOONRISE_TIME = 0.45f;
constexpr float MOON_HIGH_TIME = 1.0f;
constexpr float MOONRISE_ELEVATION = -4.0f;
constexpr float MOON_HIGH_ELEVATION = 30.0f;
// The light never comes from lower than this (planar shadows and the ground's relief need some height).
constexpr float LOWEST_LIGHT = 8.0f;
constexpr float LOWEST_MOONLIGHT = 14.0f;
// The light turns from the sun to the moon over these times (both are dim then).
constexpr float LIGHT_TURN_START = 0.50f;
constexpr float LIGHT_TURN_END = 0.72f;
// The sky's glow and warm horizon jump from the sun to the moon at this time, faded out around it.
constexpr float GLOW_SWAP = 0.66f;
constexpr float GLOW_SWAP_FADE = 0.07f;

float Smooth(float t)
{
    t = Clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

Vec3 Direction(const Vec3& azimuth, float elevationDegrees)
{
    float e = elevationDegrees * DEG;
    return azimuth * cosf(e) + Vec3(0.0f, sinf(e), 0.0f);
}

Vec3 Slerp(const Vec3& a, const Vec3& b, float t)
{
    return Normalize(Lerp(a, b, t));
}

float Luminance(const Vec3& c)
{
    return c.x * 0.3f + c.y * 0.59f + c.z * 0.11f;
}

// A colour toward its own grey by `amount`.
Vec3 Desaturate(const Vec3& c, float amount)
{
    float l = Luminance(c);
    return Lerp(c, Vec3(l, l, l * 1.04f), amount);
}

// The keyframes around a time and how far between them.
void Bracket(float time, const Key*& a, const Key*& b, float& t)
{
    time = Clamp(time, 0.0f, 1.0f);
    int i = 0;
    while (i + 2 < KEY_COUNT && time > KEYS[i + 1].time)
        i++;
    a = &KEYS[i];
    b = &KEYS[i + 1];
    t = Smooth((time - a->time) / (b->time - a->time));
}

} // namespace

WeatherMix WeatherOf(WeatherKind kind)
{
    WeatherMix w;
    switch (kind) {
    case WeatherKind::CLEAR:
        w.cover = 0.3f;
        break;
    case WeatherKind::SCATTERED:
        w.cover = 1.0f;
        break;
    case WeatherKind::BROKEN:
        w.cover = 1.0f;
        w.overcast = 0.4f;
        break;
    case WeatherKind::OVERCAST:
        w.cover = 1.0f;
        w.overcast = 0.85f;
        w.mist = 0.2f;
        break;
    case WeatherKind::RAIN:
        w.cover = 1.0f;
        w.overcast = 1.0f;
        w.rain = 0.75f;
        w.mist = 0.15f;
        break;
    case WeatherKind::STORM:
        w.cover = 1.0f;
        w.overcast = 1.0f;
        w.rain = 1.0f;
        w.storm = 1.0f;
        break;
    case WeatherKind::MIST:
        w.cover = 0.6f;
        w.overcast = 0.15f;
        w.mist = 1.0f;
        break;
    case WeatherKind::COUNT:
        break;
    }
    return w;
}

const char* WeatherName(WeatherKind kind)
{
    static const char* const NAMES[static_cast<int>(WeatherKind::COUNT)] = {"clear", "scattered", "broken",
                                                                           "overcast", "rain", "storm", "mist"};
    int i = static_cast<int>(kind);
    return i >= 0 && i < static_cast<int>(WeatherKind::COUNT) ? NAMES[i] : "?";
}

WeatherMix MixWeather(const WeatherMix& a, const WeatherMix& b, float t)
{
    WeatherMix w;
    w.cover = Lerp(a.cover, b.cover, t);
    w.overcast = Lerp(a.overcast, b.overcast, t);
    w.rain = Lerp(a.rain, b.rain, t);
    w.storm = Lerp(a.storm, b.storm, t);
    w.mist = Lerp(a.mist, b.mist, t);
    return w;
}

SkyLight DaylightAt(float timeOfDay, const WeatherMix& weather)
{
    const Key* a = nullptr;
    const Key* b = nullptr;
    float t = 0.0f;
    Bracket(timeOfDay, a, b, t);
    float time = Clamp(timeOfDay, 0.0f, 1.0f);

    SkyLight sky;
    render::Environment& e = sky.environment;
    e.sunColor = Lerp(a->sunColor, b->sunColor, t);
    e.ambient = Lerp(a->ambient, b->ambient, t);
    e.groundAmbient = Lerp(a->groundAmbient, b->groundAmbient, t);
    e.skyZenith = Lerp(a->zenith, b->zenith, t);
    e.skyMid = Lerp(a->mid, b->mid, t);
    e.skyHorizon = Lerp(a->horizon, b->horizon, t);
    e.skyHorizonSun = Lerp(a->horizonSun, b->horizonSun, t);
    e.sunDisc = Lerp(a->sunDisc, b->sunDisc, t);
    e.sunGlow = Lerp(a->glow, b->glow, t);
    e.sunGlowStrength = Lerp(a->glowStrength, b->glowStrength, t);
    e.unlitLight = Lerp(a->unlitLight, b->unlitLight, t);
    e.fogStart = Lerp(a->fogStart, b->fogStart, t);
    e.fogEnd = Lerp(a->fogEnd, b->fogEnd, t);
    sky.cloudLight = Lerp(a->cloudLight, b->cloudLight, t);
    sky.rimColor = Lerp(a->rim, b->rim, t);
    sky.night = Lerp(a->night, b->night, t);

    // The sun and the moon, and where the light comes from.
    float sunElevation = Lerp(a->sunElevation, b->sunElevation, t);
    Vec3 sunDisc = Direction(SUN_AZIMUTH, sunElevation);
    float moonRise = Clamp((time - MOONRISE_TIME) / (MOON_HIGH_TIME - MOONRISE_TIME), 0.0f, 1.0f);
    float moonElevation = Lerp(MOONRISE_ELEVATION, MOON_HIGH_ELEVATION, 1.0f - (1.0f - moonRise) * (1.0f - moonRise));
    e.moonDirection = Direction(MOON_AZIMUTH, moonElevation);
    Vec3 sunLight = Direction(SUN_AZIMUTH, fmaxf(sunElevation, LOWEST_LIGHT));
    Vec3 moonLight = Direction(MOON_AZIMUTH, fmaxf(moonElevation, LOWEST_MOONLIGHT));
    float turn = Smooth((time - LIGHT_TURN_START) / (LIGHT_TURN_END - LIGHT_TURN_START));
    e.sunDirection = Slerp(sunLight, moonLight, turn);
    e.sunDiscDirection = sunDisc;
    sky.sunDiscDirection = sunDisc;
    // The sun's disc sinks into the sea; the moon brightens as it climbs and the sky darkens.
    float discUp = Smooth((sunElevation + 1.5f) / 3.0f);
    e.sunDisc = e.sunDisc * discUp;
    float moonUp = Smooth((moonElevation + 1.0f) / 4.0f) * Smooth((time - 0.5f) / 0.25f);
    e.moonColor = Vec3(0.92f, 0.95f, 1.0f) * moonUp;
    e.stars = Smooth((time - 0.6f) / 0.3f);
    // The glow and the warm side of the horizon go from the set sun to the moon, faded out around the swap.
    float swap = Smooth(fabsf(time - GLOW_SWAP) / GLOW_SWAP_FADE);
    e.glowDirection = time < GLOW_SWAP ? sunDisc : e.moonDirection;
    e.sunGlowStrength *= swap;
    e.skyHorizonSun = Lerp(e.skyHorizon, e.skyHorizonSun, swap);
    // The sea's glitter and sparkles in the light's colour; the moon's path is silver and stronger than its light.
    Vec3 sunGlitter(e.sunColor.x * 0.9f, e.sunColor.y * 0.85f, e.sunColor.z * 0.75f);
    e.seaGlitter = Lerp(sunGlitter, Vec3(0.62f, 0.68f, 0.80f), Smooth((time - 0.6f) / 0.15f));
    e.glintColor = Lerp(e.sunDisc, Vec3(0.75f, 0.80f, 0.92f), Smooth((time - 0.6f) / 0.15f));
    sky.sunVisible = discUp;
    sky.hemisphere = Clamp(Luminance(e.ambient) / 0.345f, 0.22f, 1.1f);
    // Long low light: planar shadows thin out as the sun sinks and come back faint under the moon.
    sky.shadow = Lerp(1.0f, 0.35f, Smooth((time - 0.35f) / 0.25f));

    // The weather. An overcast deck greys and darkens the sky and hides the sun, the moon and the stars; the light
    // goes soft (less sun, the ambient takes over).
    float o = Clamp(weather.overcast, 0.0f, 1.0f);
    float r = Clamp(weather.rain, 0.0f, 1.0f);
    float m = Clamp(weather.mist, 0.0f, 1.0f);
    // At night the deck adds little darkness to the dark (it glows faintly with the light from below).
    float nightEase = 1.0f - 0.6f * sky.night;
    float dark = 1.0f - (0.3f * o + 0.15f * r) * nightEase;
    e.skyZenith = Desaturate(e.skyZenith, 0.7f * o * nightEase) * dark;
    e.skyMid = Desaturate(e.skyMid, 0.7f * o * nightEase) * dark;
    e.skyHorizon = Desaturate(e.skyHorizon, 0.6f * o * nightEase) * (1.0f - (0.2f * o + 0.12f * r) * nightEase);
    e.skyHorizonSun = Lerp(e.skyHorizonSun, e.skyHorizon, 0.8f * o);
    e.sunGlowStrength *= 1.0f - 0.85f * o;
    // The full moon still shows through the deck as a bright blur and lights the scene (the deck is thin at night).
    e.sunColor = e.sunColor * (1.0f - Lerp(0.7f, 0.4f, sky.night) * o - 0.1f * r);
    e.ambient = Desaturate(e.ambient, 0.4f * o) * (1.0f + 0.12f * o - 0.12f * r);
    e.unlitLight = Desaturate(e.unlitLight, 0.3f * o) * (1.0f - (0.25f * o + 0.12f * r) * nightEase);
    e.sunDisc = e.sunDisc * (1.0f - o);
    e.moonColor = e.moonColor * (1.0f - 0.55f * o);
    e.stars *= 1.0f - o;
    e.seaGlitter = e.seaGlitter * (1.0f - Lerp(0.85f, 0.45f, sky.night) * o);
    e.glintColor = e.glintColor * (1.0f - o);
    sky.cloudLight = Desaturate(sky.cloudLight, 0.5f * o) * (1.0f - (0.3f * o + 0.2f * r) * nightEase);
    sky.sunVisible *= 1.0f - o;
    sky.shadow *= 1.0f - 0.9f * o;
    // Mist: a pale low haze that closes in (thick near the ground and sea, thin above it); rain closes it in too.
    Vec3 mistColor = Desaturate(e.skyHorizon, 0.6f) * 1.08f;
    e.skyHorizon = Lerp(e.skyHorizon, mistColor, 0.5f * m);
    e.skyHorizonSun = Lerp(e.skyHorizonSun, mistColor, 0.35f * m);
    e.fogStart *= 1.0f - 0.6f * m - 0.3f * r;
    e.fogEnd *= 1.0f - 0.25f * o - 0.3f * r - 0.5f * m;
    e.hazeHeight = Lerp(1400.0f, 260.0f, m);
    e.hazeFloor = Lerp(0.4f, 0.14f, m);
    // Lamps and halos come on a little earlier under a dark sky.
    sky.night = Clamp(sky.night + 0.3f * o * Smooth(time / 0.4f), 0.0f, 1.0f);
    return sky;
}

} // namespace game
