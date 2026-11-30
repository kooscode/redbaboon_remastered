// The sound-effect bank and the engine loops: every effect is synthesised here at start-up from noise, oscillators,
// filters and formant voices (docs/design.md §6, creative brief §7).
#include "audio/sfx.h"

#include <atomic>
#include <math.h>

namespace audio {

// Rates the effects are rendered at: short bright sounds at the full SFX_RATE, voices a little lower, and long or
// low sounds (explosions, splashes, engines) at LOW_RATE, which halves their synthesis time and memory. The mixer
// resamples each sample from its own rate.
constexpr int VOICE_RATE = 22050;
constexpr int LOW_RATE = 16000;

// The rate the sound being built is rendered at (set by BuildSfxBank before each group).
static float renderRate = (float)SFX_RATE;

// Peak level each effect is normalised to; the mixer's per-effect gains set the balance.
constexpr float SFX_PEAK = 0.9f;

// The bank: variants per effect, the engine loops, the whine and the wind.
static Sample sfxBank[(int)Sfx::COUNT][MAX_SFX_VARIANTS];
static int sfxVariants[(int)Sfx::COUNT];
static Sample engineLoops[(int)EngineType::COUNT][2];
static Sample whineLoop;
static Sample windLoop;

// Frames in `seconds` at the bank rate.
static int Frames(float seconds)
{
    return (int)(seconds * renderRate);
}

// Seconds at frame i.
static float Time(int i)
{
    return (float)i / renderRate;
}

// Stores one rendered variant of an effect.
static void AddVariant(Sfx sfx, const std::vector<float>& buffer)
{
    int index = (int)sfx;
    sfxBank[index][sfxVariants[index]] = MakeSample(buffer, (uint32_t)renderRate, SFX_PEAK);
    ++sfxVariants[index];
}

// --- Common layers

// Sparse random clicks and tiny bursts of grit (debris, crackle, gravel). density: events per second at the start,
// falling linearly to 0 at `seconds`. Each grain is wide-band noise (a bandpass of Q 0.5 around a centre between loHz
// and hiHz): no grain has a pitch, so a patter of them never plinks.
static std::vector<float> Crackle(float seconds, float density, float loHz, float hiHz, uint32_t seed)
{
    std::vector<float> out(Frames(seconds), 0.0f);
    Rng rng(seed);
    float t = 0.0f;
    while (t < seconds) {
        float rate = density * (1.0f - t / seconds) + 1.0f;
        t += -logf(1.0f - rng.Float() * 0.999f) / rate;
        if (t >= seconds)
            break;
        float hz = rng.Range(loHz, hiHz);
        float len = rng.Range(0.004f, 0.018f);
        float gain = rng.Range(0.3f, 1.0f) * (1.0f - 0.7f * t / seconds);
        std::vector<float> grain = NoiseBurst(len, hz, 0.5f, 0.0005f, len * 0.3f, rng.Next(), renderRate);
        MixInto(out, grain, Frames(t), gain);
    }
    out.resize(Frames(seconds));
    return out;
}

// Noise through a one-pole lowpass at `hz`, shaped by attack and decay (no resonance: nothing rings).
static std::vector<float> DullNoise(float seconds, float hz, float attack, float tau, uint32_t seed)
{
    std::vector<float> out(Frames(seconds));
    Rng rng(seed);
    OnePole low;
    low.SetCutoff(hz, renderRate);
    OnePole low2;
    low2.SetCutoff(hz, renderRate);
    EnvelopeAD env(attack, tau, renderRate);
    for (float& v : out)
        v = low2.Lowpass(low.Lowpass(rng.Bipolar())) * env.Next();
    return out;
}

// Brown noise (integrated white noise with a leak), lowpassed at `hz`.
static std::vector<float> Rumble(float seconds, float hz, uint32_t seed)
{
    std::vector<float> out(Frames(seconds));
    Rng rng(seed);
    float brown = 0.0f;
    Biquad lp;
    lp.SetLowpass(hz, 0.7f, renderRate);
    for (size_t i = 0; i < out.size(); ++i) {
        brown = brown * 0.995f + rng.Bipolar() * 0.1f;
        out[i] = lp.Process(brown);
    }
    return out;
}

// Soft-saturates a buffer with the given drive and scales it back.
static void Saturate(std::vector<float>& buffer, float drive)
{
    for (float& v : buffer)
        v = SoftClip(v * drive) / drive;
}

// Normalises a buffer to peak 1.
static void Normalise(std::vector<float>& buffer)
{
    float peak = 0.0f;
    for (float v : buffer) {
        if (fabsf(v) > peak)
            peak = fabsf(v);
    }
    if (peak < 1e-9f)
        return;
    for (float& v : buffer)
        v /= peak;
}

// --- Formants

// Formant frequencies (Hz) of the vowels the voices use, for an adult human tract.
enum Vowel {
    VOWEL_I,     // "ee"
    VOWEL_E,     // "eh"
    VOWEL_AE,    // "a" in cat
    VOWEL_A,     // "ah"
    VOWEL_O,     // "aw"
    VOWEL_U,     // "oo"
    VOWEL_UH,    // "uh"
    VOWEL_COUNT
};

static const float VOWEL_FORMANTS[VOWEL_COUNT][3] = {
    {270.0f, 2290.0f, 3010.0f},
    {530.0f, 1840.0f, 2480.0f},
    {660.0f, 1720.0f, 2410.0f},
    {730.0f, 1090.0f, 2440.0f},
    {570.0f, 840.0f, 2410.0f},
    {300.0f, 870.0f, 2240.0f},
    {640.0f, 1190.0f, 2390.0f},
};

// --- The apes' calls (Red the baboon, the gorilla pirates)

// One segment of an ape's call: a voiced sound whose pitch moves from pitchStart through pitchPeak (at peakAt of the
// way) to pitchEnd, through formants that glide from one vowel to another in a tract `tract` times a man's size
// (below 1: bigger, lower formants), with the effort of the call (brighter and more driven when high), roughness
// (jitter, shimmer and period doubling, the rasp of a strained throat), breath and a roar's turbulence.
struct CallSegment {
    float start;            // seconds into the call
    float duration;
    float pitchStart;
    float pitchPeak;
    float pitchEnd;
    float peakAt;
    Vowel vowelStart;
    Vowel vowelEnd;
    float tract;
    float effort;           // 0..1
    float rough;            // 0..1
    float breath;           // 0..1
    float gain;
};

// Four formants (the fourth fixed above the third) with their levels and bandwidths for a relaxed tract.
constexpr float CALL_FORMANT_GAINS[4] = {1.0f, 0.75f, 0.35f, 0.18f};
constexpr float CALL_BANDWIDTHS[4] = {110.0f, 140.0f, 200.0f, 260.0f};

// Renders one segment. The glottal source is a sawtooth whose periods vary in length and strength with the roughness
// and alternate in strength (a subharmonic growl); its tilt opens with the effort; turbulent noise rides on it. The
// formants widen with the effort (an open, shouting mouth) and the whole is driven into a soft clip.
static std::vector<float> RenderCallSegment(const CallSegment& s, uint32_t seed)
{
    int frames = Frames(s.duration);
    std::vector<float> out(frames, 0.0f);
    Rng rng(seed);
    SawOsc saw;
    Biquad formants[4];
    OnePole tilt;
    tilt.SetCutoff(220.0f + 900.0f * s.effort, renderRate);
    OnePole roarBody;
    roarBody.SetCutoff(600.0f, renderRate);
    float jitter = 0.0f;
    float shimmer = 1.0f;
    float lastPhase = 0.0f;
    int periods = 0;
    float drift = 0.0f;
    float driftTarget = 0.0f;
    for (int i = 0; i < frames; ++i) {
        float t = Time(i);
        float k = t / s.duration;
        if ((i & 31) == 0) {
            for (int f = 0; f < 4; ++f) {
                float hz;
                if (f < 3)
                    hz = Lerp(VOWEL_FORMANTS[s.vowelStart][f], VOWEL_FORMANTS[s.vowelEnd][f], k) * s.tract;
                else
                    hz = 3300.0f * s.tract;
                float width = CALL_BANDWIDTHS[f] * (1.0f + 0.4f * s.effort + 0.3f * s.rough);
                formants[f].SetBandpass(hz, hz / width, renderRate);
            }
            if ((i & 1023) == 0)
                driftTarget = rng.Bipolar() * 0.04f * s.rough;
        }
        drift += (driftTarget - drift) * 0.001f;
        float pitch = k < s.peakAt ? Lerp(s.pitchStart, s.pitchPeak, k / s.peakAt)
                                   : Lerp(s.pitchPeak, s.pitchEnd, (k - s.peakAt) / (1.0f - s.peakAt));
        pitch *= 1.0f + jitter + drift;
        saw.Next(pitch / renderRate);

        // A new glottal period: its length and strength vary, and every other one is weaker (period doubling).
        if (saw.phase < lastPhase) {
            ++periods;
            jitter = rng.Bipolar() * 0.07f * s.rough;
            shimmer = 1.0f - rng.Float() * 0.45f * s.rough;
            if ((periods & 1) != 0)
                shimmer *= 1.0f - 0.55f * s.rough;
        }
        lastPhase = saw.phase;
        float pulse = tilt.Lowpass(2.0f * saw.phase - 1.0f) * shimmer;
        float turbulence = rng.Bipolar();
        float source = pulse + turbulence * s.breath * 0.12f * (0.5f + fabsf(pulse)) +
                       roarBody.Lowpass(turbulence) * s.rough * s.effort * 0.5f;
        float voiced = 0.0f;
        for (int f = 0; f < 4; ++f)
            voiced += formants[f].Process(source) * CALL_FORMANT_GAINS[f];
        float attack = t < 0.025f ? t / 0.025f : 1.0f;
        float tail = s.duration - t < 0.07f ? (s.duration - t) / 0.07f : 1.0f;
        out[i] = voiced * attack * tail;
    }
    return out;
}

// Renders a call: its segments, each normalised and placed at its start with its gain, with a low chest resonance
// under it (a big animal's body), the whole saturated a little.
static std::vector<float> RenderCall(const CallSegment* segments, int count, float chest, uint32_t seed)
{
    std::vector<float> out;
    for (int i = 0; i < count; ++i) {
        std::vector<float> part = RenderCallSegment(segments[i], seed + (uint32_t)i * 977u);
        Normalise(part);
        Saturate(part, 1.0f + 1.5f * segments[i].effort);
        MixInto(out, part, Frames(segments[i].start), segments[i].gain);
    }
    if (chest > 0.0f) {
        Biquad body;
        body.SetBandpass(180.0f, 1.2f, renderRate);
        std::vector<float> resonance(out.size());
        for (size_t i = 0; i < out.size(); ++i)
            resonance[i] = body.Process(out[i]);
        Normalise(resonance);
        MixInto(out, resonance, 0, chest);
    }
    // A big throat carries little above a few kHz: the gorillas' calls are darker than Red's.
    Biquad rumbleCut;
    rumbleCut.SetHighpass(70.0f, 0.7f, renderRate);
    Biquad top;
    top.SetLowpass(segments[0].tract < 0.8f ? 2400.0f : 3800.0f, 0.7f, renderRate);
    for (float& v : out)
        v = top.Process(rumbleCut.Process(v));
    Saturate(out, 1.4f);
    FadeEdges(out, 16, Frames(0.03f));
    return out;
}

// A gorilla's chest beat: cupped hands on a chest and its air sacs, a hollow, resonant "pok" with a low thump,
// `count` of them speeding up.
static std::vector<float> ChestBeats(int count, float startRate, float endRate, uint32_t seed)
{
    Rng rng(seed);
    std::vector<float> out;
    float t = 0.0f;
    constexpr float RATIOS[2] = {1.0f, 1.62f};
    constexpr float GAINS[2] = {1.0f, 0.4f};
    constexpr float TAUS[2] = {0.045f, 0.025f};
    for (int b = 0; b < count; ++b) {
        float k = count > 1 ? (float)b / (float)(count - 1) : 0.0f;
        float hz = rng.Range(300.0f, 360.0f);
        std::vector<float> beat = Modes(0.14f, hz, RATIOS, GAINS, TAUS, 2, renderRate);
        MixInto(beat, Thump(0.14f, 140.0f, 90.0f, 0.02f, 0.001f, 0.035f, renderRate), 0, 0.9f);
        MixInto(beat, NoiseBurst(0.03f, 800.0f, 1.0f, 0.0005f, 0.008f, rng.Next(), renderRate), 0, 0.6f);
        MixInto(out, beat, Frames(t), 0.6f + 0.4f * k * rng.Range(0.8f, 1.0f));
        t += 1.0f / (startRate + (endRate - startRate) * k);
    }
    return out;
}

// Tract sizes: Red (a big male baboon, a little smaller than a man's), the gorillas (far bigger).
constexpr float BABOON_TRACT = 0.9f;
constexpr float GORILLA_TRACT = 0.66f;

// Red's defiant or grim calls: the "wahoo" bark (a rising "wa" into a falling "hoo"), a double threat bark, a series
// of hard grunts, and a short roar.
static void BuildBaboonBarks()
{
    const CallSegment wahoo[] = {
        {0.00f, 0.20f, 300.0f, 430.0f, 410.0f, 0.7f, VOWEL_A, VOWEL_A, BABOON_TRACT, 0.9f, 0.55f, 0.25f, 1.0f},
        {0.17f, 0.34f, 420.0f, 360.0f, 240.0f, 0.2f, VOWEL_O, VOWEL_U, BABOON_TRACT, 0.7f, 0.5f, 0.3f, 0.85f},
    };
    const CallSegment threat[] = {
        {0.00f, 0.16f, 260.0f, 330.0f, 280.0f, 0.4f, VOWEL_A, VOWEL_UH, BABOON_TRACT, 0.85f, 0.7f, 0.35f, 1.0f},
        {0.22f, 0.18f, 250.0f, 320.0f, 240.0f, 0.4f, VOWEL_A, VOWEL_UH, BABOON_TRACT, 0.9f, 0.75f, 0.35f, 1.0f},
    };
    const CallSegment grunts[] = {
        {0.00f, 0.11f, 150.0f, 165.0f, 135.0f, 0.3f, VOWEL_UH, VOWEL_UH, BABOON_TRACT, 0.6f, 0.8f, 0.5f, 0.8f},
        {0.16f, 0.11f, 155.0f, 170.0f, 135.0f, 0.3f, VOWEL_UH, VOWEL_UH, BABOON_TRACT, 0.65f, 0.8f, 0.5f, 0.9f},
        {0.32f, 0.16f, 165.0f, 190.0f, 140.0f, 0.3f, VOWEL_A, VOWEL_UH, BABOON_TRACT, 0.8f, 0.85f, 0.45f, 1.0f},
    };
    const CallSegment roar[] = {
        {0.00f, 0.55f, 220.0f, 330.0f, 200.0f, 0.35f, VOWEL_O, VOWEL_A, BABOON_TRACT, 0.95f, 0.85f, 0.4f, 1.0f},
    };
    AddVariant(Sfx::MONKEY_CHEER, RenderCall(wahoo, 2, 0.3f, 11));
    AddVariant(Sfx::MONKEY_CHEER, RenderCall(threat, 2, 0.3f, 12));
    AddVariant(Sfx::MONKEY_CHEER, RenderCall(grunts, 3, 0.4f, 13));
    AddVariant(Sfx::MONKEY_CHEER, RenderCall(roar, 1, 0.35f, 14));
}

// Red hit: a harsh, pained bark through bared teeth, a grunt knocked out of him, a snarl, a strained cry.
static void BuildBaboonPain()
{
    const CallSegment bark[] = {
        {0.00f, 0.24f, 360.0f, 420.0f, 290.0f, 0.25f, VOWEL_AE, VOWEL_UH, BABOON_TRACT, 0.95f, 0.8f, 0.4f, 1.0f},
    };
    const CallSegment grunt[] = {
        {0.00f, 0.15f, 190.0f, 175.0f, 140.0f, 0.2f, VOWEL_UH, VOWEL_UH, BABOON_TRACT, 0.7f, 0.9f, 0.6f, 1.0f},
        {0.14f, 0.20f, 150.0f, 140.0f, 120.0f, 0.3f, VOWEL_UH, VOWEL_UH, BABOON_TRACT, 0.3f, 0.6f, 0.9f, 0.35f},
    };
    const CallSegment snarl[] = {
        {0.00f, 0.40f, 210.0f, 260.0f, 190.0f, 0.4f, VOWEL_E, VOWEL_UH, BABOON_TRACT, 0.8f, 1.0f, 0.8f, 1.0f},
    };
    const CallSegment cry[] = {
        {0.00f, 0.42f, 380.0f, 470.0f, 330.0f, 0.3f, VOWEL_A, VOWEL_O, BABOON_TRACT, 1.0f, 0.85f, 0.4f, 1.0f},
    };
    AddVariant(Sfx::MONKEY_HURT, RenderCall(bark, 1, 0.25f, 21));
    AddVariant(Sfx::MONKEY_HURT, RenderCall(grunt, 2, 0.4f, 22));
    AddVariant(Sfx::MONKEY_HURT, RenderCall(snarl, 1, 0.3f, 23));
    AddVariant(Sfx::MONKEY_HURT, RenderCall(cry, 1, 0.25f, 24));
}

// Red going down: a raw, rasping scream that breaks and falls, and an alarm "wahoo" torn into a scream.
static void BuildBaboonDown()
{
    const CallSegment scream[] = {
        {0.00f, 0.95f, 420.0f, 560.0f, 330.0f, 0.3f, VOWEL_AE, VOWEL_A, BABOON_TRACT, 1.0f, 1.0f, 0.45f, 1.0f},
        {0.85f, 0.45f, 300.0f, 260.0f, 180.0f, 0.2f, VOWEL_A, VOWEL_UH, BABOON_TRACT, 0.6f, 0.9f, 0.7f, 0.5f},
    };
    const CallSegment alarm[] = {
        {0.00f, 0.22f, 320.0f, 470.0f, 450.0f, 0.7f, VOWEL_A, VOWEL_A, BABOON_TRACT, 1.0f, 0.75f, 0.3f, 1.0f},
        {0.19f, 0.80f, 470.0f, 520.0f, 260.0f, 0.25f, VOWEL_A, VOWEL_O, BABOON_TRACT, 1.0f, 1.0f, 0.45f, 1.0f},
    };
    AddVariant(Sfx::BABOON_DOWN, RenderCall(scream, 2, 0.3f, 41));
    AddVariant(Sfx::BABOON_DOWN, RenderCall(alarm, 2, 0.3f, 42));
}

// The pirates' war cries: a hoot series climbing into a roar over speeding chest beats, chest beats then a roar, a
// deep roar alone, and a rumbling growl that bursts into a bark.
static void BuildGorillaWarCries()
{
    std::vector<CallSegment> hoots;
    for (int h = 0; h < 6; ++h) {
        float k = (float)h / 5.0f;
        float start = 0.32f * k * (2.0f - k) * 2.5f;
        float pitch = 150.0f + 70.0f * k;
        hoots.push_back({start, 0.16f, pitch * 0.9f, pitch, pitch * 0.85f, 0.4f, VOWEL_U, VOWEL_O, GORILLA_TRACT,
                         0.35f + 0.4f * k, 0.45f, 0.35f, 0.55f + 0.35f * k});
    }
    hoots.push_back({1.30f, 0.75f, 160.0f, 230.0f, 120.0f, 0.3f, VOWEL_O, VOWEL_A, GORILLA_TRACT, 1.0f, 1.0f, 0.4f,
                     1.0f});
    std::vector<float> hootSeries = RenderCall(hoots.data(), (int)hoots.size(), 0.6f, 31);
    MixInto(hootSeries, ChestBeats(10, 7.0f, 11.0f, 131), Frames(0.75f), 0.55f);
    AddVariant(Sfx::ENEMY_TAUNT, hootSeries);

    const CallSegment beatsRoar[] = {
        {0.95f, 0.85f, 140.0f, 210.0f, 110.0f, 0.3f, VOWEL_A, VOWEL_A, GORILLA_TRACT, 1.0f, 1.0f, 0.45f, 1.0f},
    };
    std::vector<float> beats = ChestBeats(9, 8.0f, 12.0f, 132);
    MixInto(beats, RenderCall(beatsRoar, 1, 0.7f, 32), 0, 1.0f);
    AddVariant(Sfx::ENEMY_TAUNT, beats);

    const CallSegment roar[] = {
        {0.00f, 0.90f, 120.0f, 190.0f, 95.0f, 0.35f, VOWEL_O, VOWEL_A, GORILLA_TRACT, 1.0f, 1.0f, 0.45f, 1.0f},
    };
    AddVariant(Sfx::ENEMY_TAUNT, RenderCall(roar, 1, 0.7f, 33));

    const CallSegment growlBark[] = {
        {0.00f, 0.60f, 85.0f, 95.0f, 80.0f, 0.5f, VOWEL_UH, VOWEL_UH, GORILLA_TRACT, 0.45f, 1.0f, 0.5f, 0.7f},
        {0.62f, 0.30f, 150.0f, 185.0f, 120.0f, 0.3f, VOWEL_A, VOWEL_UH, GORILLA_TRACT, 1.0f, 0.95f, 0.4f, 1.0f},
    };
    AddVariant(Sfx::ENEMY_TAUNT, RenderCall(growlBark, 2, 0.7f, 34));
}

// A pirate hit: a hard grunt knocked out of a big chest, two grunts, a short angry bark, a snort and a grunt.
static void BuildGorillaPain()
{
    const CallSegment grunt[] = {
        {0.00f, 0.20f, 115.0f, 125.0f, 95.0f, 0.2f, VOWEL_UH, VOWEL_UH, GORILLA_TRACT, 0.8f, 0.9f, 0.55f, 1.0f},
    };
    const CallSegment grunts[] = {
        {0.00f, 0.14f, 120.0f, 128.0f, 100.0f, 0.2f, VOWEL_UH, VOWEL_UH, GORILLA_TRACT, 0.7f, 0.9f, 0.55f, 0.9f},
        {0.20f, 0.18f, 110.0f, 120.0f, 90.0f, 0.2f, VOWEL_O, VOWEL_UH, GORILLA_TRACT, 0.75f, 0.9f, 0.55f, 1.0f},
    };
    const CallSegment bark[] = {
        {0.00f, 0.30f, 160.0f, 200.0f, 125.0f, 0.3f, VOWEL_A, VOWEL_UH, GORILLA_TRACT, 1.0f, 0.95f, 0.4f, 1.0f},
    };
    const CallSegment snort[] = {
        {0.00f, 0.10f, 90.0f, 90.0f, 90.0f, 0.5f, VOWEL_U, VOWEL_U, GORILLA_TRACT, 0.2f, 0.4f, 1.0f, 0.6f},
        {0.14f, 0.22f, 125.0f, 135.0f, 100.0f, 0.2f, VOWEL_UH, VOWEL_UH, GORILLA_TRACT, 0.8f, 0.95f, 0.5f, 1.0f},
    };
    AddVariant(Sfx::GORILLA_HURT, RenderCall(grunt, 1, 0.7f, 51));
    AddVariant(Sfx::GORILLA_HURT, RenderCall(grunts, 2, 0.7f, 52));
    AddVariant(Sfx::GORILLA_HURT, RenderCall(bark, 1, 0.6f, 53));
    AddVariant(Sfx::GORILLA_HURT, RenderCall(snort, 2, 0.7f, 54));
}

// A pirate going down: a roar of rage climbing into a scream and breaking, a roar that falls away, a scream-roar.
static void BuildGorillaDown()
{
    const CallSegment rage[] = {
        {0.00f, 0.70f, 140.0f, 260.0f, 240.0f, 0.75f, VOWEL_O, VOWEL_A, GORILLA_TRACT, 1.0f, 1.0f, 0.45f, 1.0f},
        {0.62f, 0.55f, 250.0f, 210.0f, 120.0f, 0.2f, VOWEL_A, VOWEL_UH, GORILLA_TRACT, 0.9f, 1.0f, 0.5f, 0.8f},
    };
    const CallSegment falling[] = {
        {0.00f, 1.10f, 200.0f, 230.0f, 85.0f, 0.15f, VOWEL_A, VOWEL_UH, GORILLA_TRACT, 1.0f, 1.0f, 0.5f, 1.0f},
    };
    const CallSegment screamRoar[] = {
        {0.00f, 0.35f, 170.0f, 210.0f, 200.0f, 0.6f, VOWEL_A, VOWEL_AE, GORILLA_TRACT, 1.0f, 0.9f, 0.4f, 0.9f},
        {0.30f, 0.65f, 230.0f, 280.0f, 130.0f, 0.3f, VOWEL_AE, VOWEL_A, GORILLA_TRACT, 1.0f, 1.0f, 0.45f, 1.0f},
    };
    AddVariant(Sfx::GORILLA_DOWN, RenderCall(rage, 2, 0.7f, 61));
    AddVariant(Sfx::GORILLA_DOWN, RenderCall(falling, 1, 0.7f, 62));
    AddVariant(Sfx::GORILLA_DOWN, RenderCall(screamRoar, 2, 0.7f, 63));
}

// --- Weapons and impacts

// Banana gun, the most-heard sound of the game: a heavy machine gun's report. The muzzle blast is a dense burst of
// low noise whose lowpass closes within 40 ms, over a deep body thump and a sub kick; the round's crack and a click
// sit on top, and a mechanical tail (the bolt slamming back and home, the belt rattling) runs together into a
// rattle when the guns fire continuously. Not too bright, so 14 shots a second for minutes do not tire the ear; the
// reverb carries the report.
static std::vector<float> GunShot(int variant)
{
    Rng rng(100u + (uint32_t)variant * 31u);
    float thumpHz = 84.0f + 8.0f * (float)variant;
    std::vector<float> out = Thump(0.24f, thumpHz * 2.0f, thumpHz * 0.8f, 0.02f, 0.0006f, 0.05f, renderRate);
    for (float& v : out)
        v *= 0.6f;
    MixInto(out, Thump(0.22f, 75.0f, 42.0f, 0.03f, 0.001f, 0.06f, renderRate), 0, 0.7f);

    // The blast: noise through a lowpass closing from 2.5 kHz to 250 Hz.
    std::vector<float> blast(Frames(0.12f));
    Svf closing;
    EnvelopeAD blastEnv(0.0004f, 0.03f, renderRate);
    for (size_t i = 0; i < blast.size(); ++i) {
        if ((i & 7) == 0)
            closing.Set(250.0f + 2250.0f * Decay(Time((int)i), 0.012f), 0.8f, renderRate);
        closing.Process(rng.Bipolar());
        blast[i] = closing.low * blastEnv.Next();
    }
    MixInto(out, blast, 0, 2.6f);
    float crackHz = 2600.0f + 200.0f * (float)variant;
    MixInto(out, NoiseBurst(0.03f, crackHz, 0.6f, 0.0001f, 0.005f, rng.Next(), renderRate), 0, 2.4f);
    MixInto(out, NoiseBurst(0.01f, 5500.0f, 0.9f, 0.0001f, 0.0012f, rng.Next(), renderRate), 0, 0.4f);

    // Mechanical tail: the bolt slamming back and home (dull, short knocks of noise, no ring), and the belt
    // rattling (wide-band grit).
    std::vector<float> bolt = DullNoise(0.04f, 900.0f + 100.0f * (float)variant, 0.0005f, 0.006f, rng.Next());
    MixInto(out, bolt, Frames(rng.Range(0.028f, 0.034f)), 0.35f);
    MixInto(out, bolt, Frames(rng.Range(0.055f, 0.065f)), 0.2f);
    for (int r = 0; r < 3; ++r) {
        std::vector<float> rattle = NoiseBurst(0.015f, rng.Range(1600.0f, 2600.0f), 0.5f, 0.0005f, 0.004f,
                                               rng.Next(), renderRate);
        MixInto(out, rattle, Frames(0.045f + 0.025f * (float)r + rng.Range(0.0f, 0.008f)), 0.2f - 0.05f * (float)r);
    }
    Saturate(out, 2.8f);
    out.resize(Frames(0.2f));
    FadeEdges(out, 4, Frames(0.03f));
    return out;
}

// Banana rocket: the igniter's crack and a low bang, then the motor's roar (a deep rumble, a rough turbulent band
// and its crackle) that darkens and fades as the rocket races away.
static std::vector<float> RocketLaunch(int variant)
{
    float seconds = 1.6f;
    int frames = Frames(seconds);
    std::vector<float> out(frames, 0.0f);
    Rng rng(200u + (uint32_t)variant);
    Svf roar;
    Biquad rumble;
    rumble.SetLowpass(250.0f, 0.7f, renderRate);
    float brown = 0.0f;
    float turbulence = 1.0f;
    float turbulenceTarget = 1.0f;
    float crackle = 0.0f;
    float bright = 1.0f + 0.12f * (float)variant;
    EnvelopeAD env(0.05f, 0.75f, renderRate);
    for (int i = 0; i < frames; ++i) {
        float t = Time(i);
        if ((i & 15) == 0)
            roar.Set(600.0f + 3500.0f * bright * Decay(t, 0.9f), 0.9f, renderRate);
        if (i % 160 == 0)
            turbulenceTarget = rng.Range(0.55f, 1.0f);
        turbulence += (turbulenceTarget - turbulence) * 0.02f;
        float noise = rng.Bipolar();
        brown = brown * 0.98f + noise * 0.15f;
        roar.Process(noise);

        // Crackle: sparse sharp pops of the burning propellant, each a click that rings out in a few samples.
        if (rng.Float() < 0.012f)
            crackle = rng.Range(0.5f, 1.0f);
        float pop = crackle;
        crackle *= -0.55f;
        float level = env.Next();
        out[i] = ((roar.low + roar.band * 0.5f) * turbulence + rumble.Process(brown) * 1.4f + pop * 0.35f) * level;
    }
    MixInto(out, NoiseBurst(0.05f, 2400.0f, 0.6f, 0.0003f, 0.01f, rng.Next(), renderRate), 0, 2.0f);
    MixInto(out, NoiseBurst(0.1f, 5000.0f, 0.8f, 0.002f, 0.03f, rng.Next(), renderRate), 0, 0.6f);
    MixInto(out, Thump(0.35f, 130.0f, 45.0f, 0.07f, 0.002f, 0.09f, renderRate), 0, 1.2f);
    Saturate(out, 1.5f);
    FadeEdges(out, 8, Frames(0.2f));
    return out;
}

// Number of bullet-hit variants: the last two are ricochets.
constexpr int HIT_VARIANTS = 8;
constexpr int HIT_RICOCHETS = 2;

// A bullet hitting a plane: a short, hard, broadband transient with no pitched partials, all noise. The snap of the
// strike (white noise with a randomly tilted top, a few milliseconds), the tear of the skin (noise broken into a
// ragged rip through a wide band), the dull thwack of the round going through fabric, wood or thin aluminium, and a
// brief gritty rattle of fragments; over in about 100 ms. Every variant draws its own spectrum. The last two also
// glance off: a short, dry, noisy zip.
static std::vector<float> BulletHit(int variant)
{
    bool ricochet = variant >= HIT_VARIANTS - HIT_RICOCHETS;
    Rng rng(300u + (uint32_t)variant * 17u);
    float seconds = ricochet ? 0.16f : 0.12f;
    std::vector<float> out(Frames(seconds), 0.0f);

    // The snap: white noise, its top tilted by a lowpass between 3 and 9 kHz.
    std::vector<float> snap(Frames(0.012f));
    OnePole tilt;
    tilt.SetCutoff(rng.Range(3000.0f, 9000.0f), renderRate);
    float snapTau = rng.Range(0.0015f, 0.0035f);
    for (size_t i = 0; i < snap.size(); ++i) {
        float white = rng.Bipolar();
        snap[i] = (white * 0.5f + tilt.Lowpass(white)) * Decay(Time((int)i), snapTau);
    }
    MixInto(out, snap, 0, rng.Range(1.6f, 2.2f));

    // The tear: noise gated into a ragged rip through a wide band (Q 0.5) centred somewhere in 1-3 kHz.
    std::vector<float> tear(Frames(rng.Range(0.03f, 0.06f)));
    Biquad band;
    band.SetBandpass(rng.Range(1000.0f, 3000.0f), 0.5f, renderRate);
    float gate = 1.0f;
    int gateFrames = Frames(rng.Range(0.002f, 0.005f));
    float tearTau = rng.Range(0.012f, 0.025f);
    for (size_t i = 0; i < tear.size(); ++i) {
        if ((int)i % gateFrames == 0)
            gate = rng.Float() < 0.65f ? rng.Range(0.5f, 1.0f) : 0.1f;
        tear[i] = band.Process(rng.Bipolar()) * gate * AttackDecay(Time((int)i), 0.001f, tearTau);
    }
    MixInto(out, tear, Frames(rng.Range(0.001f, 0.004f)), rng.Range(0.9f, 1.4f));

    // The thwack: dull low noise, the round punching through.
    MixInto(out, DullNoise(0.06f, rng.Range(250.0f, 600.0f), 0.001f, rng.Range(0.012f, 0.022f), rng.Next()), 0,
            rng.Range(1.6f, 2.4f));

    // Fragments: a brief gritty rattle.
    MixInto(out, Crackle(0.06f, rng.Range(250.0f, 450.0f), 1500.0f, 6000.0f, rng.Next()), Frames(0.008f),
            rng.Range(0.2f, 0.35f));

    if (ricochet) {
        // The zip: wide-band noise whose centre falls from 3.5 kHz to 1.2 kHz in 60 ms, dry and short.
        std::vector<float> zip(Frames(0.07f));
        Svf sweep;
        for (size_t i = 0; i < zip.size(); ++i) {
            float k = (float)i / (float)zip.size();
            if ((i & 7) == 0)
                sweep.Set(3500.0f - 2300.0f * k, 0.6f, renderRate);
            sweep.Process(rng.Bipolar());
            zip[i] = sweep.band * AttackDecay(Time((int)i), 0.004f, 0.02f);
        }
        MixInto(out, zip, Frames(0.015f), 1.0f);
    }
    Saturate(out, 1.8f);
    out.resize(Frames(seconds));
    FadeEdges(out, 2, Frames(0.02f));
    return out;
}

// The player's plane being hit: a round tearing through (a bullet hit) and a crunch of bent metal, over a low
// thump felt through the airframe.
static std::vector<float> Crunch(int variant)
{
    float seconds = 0.25f;
    Rng rng(400u + (uint32_t)variant);
    std::vector<float> out = Thump(seconds, 110.0f, 50.0f, 0.03f, 0.001f, 0.04f, renderRate);
    MixInto(out, DullNoise(0.15f, 160.0f, 0.001f, 0.04f, rng.Next()), 0, 1.5f);
    std::vector<float> grit(Frames(seconds));
    Biquad bp;
    bp.SetBandpass(1400.0f + 300.0f * (float)variant, 0.9f, renderRate);
    float gate = 0.0f;
    for (size_t i = 0; i < grit.size(); ++i) {
        if ((i % 180) == 0)
            gate = rng.Float() < 0.6f ? rng.Range(0.3f, 1.0f) : 0.05f;
        grit[i] = bp.Process(rng.Bipolar()) * gate * AttackDecay(Time((int)i), 0.002f, 0.05f);
    }
    MixInto(out, grit, 0, 1.6f);
    MixInto(out, BulletHit(variant), 0, 0.8f);
    MixInto(out, Crackle(0.2f, 60.0f, 3000.0f, 7000.0f, rng.Next()), Frames(0.03f), 0.3f);
    out.resize(Frames(seconds));
    Saturate(out, 1.6f);
    FadeEdges(out, 4, Frames(0.05f));
    return out;
}

// --- Explosions and water

// One blast, in layers: the shock's crack (2-6 kHz) and a second snap, a deep boom falling below boomHz, a roaring
// body whose lowpass closes over the decay, a long rolling tail (low rumble swelling and fading like echoes off land
// and cloud), and debris: dirt and gravel raining down and a few heavy chunks landing.
static std::vector<float> Blast(float seconds, float boomHz, float size, uint32_t seed)
{
    Rng rng(seed);
    std::vector<float> out = Thump(seconds, boomHz * 2.2f, boomHz * 0.7f, 0.15f, 0.002f, 0.5f * size, renderRate);
    for (float& v : out)
        v *= 1.2f;

    MixInto(out, NoiseBurst(0.015f, 3500.0f, 0.4f, 0.0001f, 0.003f, rng.Next(), renderRate), 0, 3.0f);
    MixInto(out, NoiseBurst(0.12f, 2600.0f, 0.6f, 0.0002f, 0.022f, rng.Next(), renderRate), 0, 2.4f);
    MixInto(out, NoiseBurst(0.07f, 1800.0f, 0.8f, 0.0002f, 0.012f, rng.Next(), renderRate), Frames(0.03f), 1.2f);

    // Roaring body: brown noise whose lowpass closes from 2.5 kHz to 120 Hz.
    std::vector<float> body(Frames(seconds));
    Rng noise(rng.Next());
    Svf lp;
    float brown = 0.0f;
    EnvelopeAD bodyEnv(0.005f, 0.5f * size, renderRate);
    for (size_t i = 0; i < body.size(); ++i) {
        if ((i & 31) == 0)
            lp.Set(120.0f + 2400.0f * Decay(Time((int)i), 0.22f * size), 0.8f, renderRate);
        brown = brown * 0.98f + noise.Bipolar() * 0.2f;
        lp.Process(brown + noise.Bipolar() * 0.15f);
        body[i] = lp.low * bodyEnv.Next();
    }
    MixInto(out, body, 0, 1.3f);

    // The rolling tail.
    std::vector<float> tail = Rumble(seconds, 140.0f, rng.Next());
    float swell = 1.0f;
    float swellTarget = 1.0f;
    EnvelopeAD tailEnv(0.2f, 1.2f * size, renderRate);
    int swellFrames = Frames(0.12f);
    for (size_t i = 0; i < tail.size(); ++i) {
        if ((int)i % swellFrames == 0)
            swellTarget = rng.Range(0.4f, 1.0f);
        swell += (swellTarget - swell) * 0.002f;
        tail[i] *= swell * tailEnv.Next();
    }
    Normalise(tail);
    MixInto(out, tail, 0, 0.55f);

    // Debris: dirt and gravel raining down (grit), and heavy chunks landing (dull thuds of low noise, no ring).
    MixInto(out, Crackle(seconds * 0.8f, 70.0f, 800.0f, 4000.0f, rng.Next()), Frames(0.12f), 0.25f);
    for (int k = 0; k < 5; ++k) {
        int at = Frames(rng.Range(0.3f, 1.6f) * size);
        MixInto(out, DullNoise(0.12f, rng.Range(150.0f, 350.0f), 0.001f, 0.03f, rng.Next()), at,
                rng.Range(0.2f, 0.45f));
    }
    out.resize(Frames(seconds));
    return out;
}

// Plays a buffer back `ratio` times faster (below 1: slower, lower and longer), with linear interpolation.
static std::vector<float> Resample(const std::vector<float>& source, float ratio)
{
    std::vector<float> out((size_t)((float)(source.size() - 1) / ratio));
    for (size_t i = 0; i < out.size(); ++i) {
        float at = (float)i * ratio;
        size_t whole = (size_t)at;
        float f = at - (float)whole;
        out[i] = source[whole] + (source[whole + 1] - source[whole]) * f;
    }
    return out;
}

// The one blast every explosion is made from (rendered once, then played at different speeds: lower and longer
// for the big ones), which keeps the bank's start-up time down.
static std::vector<float> baseBlast;

static const std::vector<float>& BaseBlast()
{
    if (baseBlast.empty()) {
        baseBlast = Blast(3.5f, 48.0f, 1.3f, 500);
        FadeEdges(baseBlast, 0, Frames(1.2f));
    }
    return baseBlast;
}

// A plane exploding: the base blast at its own speed, a sub-bass punch (a 55 Hz drop to 24 Hz you feel more than
// hear), and debris falling for two seconds: metal bits and a few heavy pieces.
static std::vector<float> Explosion(int variant)
{
    constexpr float SPEEDS[3] = {1.05f, 0.94f, 1.16f};
    std::vector<float> out = Resample(BaseBlast(), SPEEDS[variant]);
    out.resize(Frames(3.0f));
    MixInto(out, Thump(1.2f, 55.0f, 24.0f, 0.25f, 0.003f, 0.4f, renderRate), 0, 0.9f);
    Rng rng(560u + (uint32_t)variant);
    MixInto(out, Crackle(2.0f, 35.0f, 700.0f, 3500.0f, rng.Next()), Frames(0.6f), 0.18f);
    for (int k = 0; k < 4; ++k) {
        int at = Frames(rng.Range(0.7f, 2.4f));
        MixInto(out, Thump(0.15f, 140.0f, 70.0f, 0.02f, 0.001f, 0.04f, renderRate), at, rng.Range(0.08f, 0.18f));
    }
    out.resize(Frames(3.0f));
    Saturate(out, 2.0f);
    RemoveDc(out, renderRate);
    FadeEdges(out, 4, Frames(0.3f));
    return out;
}

// The zeppelin going up: three blasts, a long rumble, the hull groaning and debris raining down.
static std::vector<float> BigExplosion()
{
    float seconds = 6.0f;
    std::vector<float> out = Resample(BaseBlast(), 0.75f);
    out.resize(Frames(seconds), 0.0f);
    MixInto(out, Resample(BaseBlast(), 0.88f), Frames(0.42f), 0.8f);
    MixInto(out, Resample(BaseBlast(), 0.8f), Frames(1.15f), 0.9f);

    std::vector<float> rumble = Rumble(seconds, 140.0f, 603);
    Rng wobble(604);
    float am = 1.0f;
    for (size_t i = 0; i < rumble.size(); ++i) {
        float t = Time((int)i);
        if ((i % 2400) == 0)
            am = wobble.Range(0.6f, 1.0f);
        rumble[i] *= AttackDecay(t, 0.3f, 2.4f) * am;
    }
    Normalise(rumble);
    MixInto(out, rumble, 0, 0.9f);

    // The hull groaning: a slow sawtooth through a resonant bandpass, falling in pitch.
    std::vector<float> groan(Frames(2.8f));
    SawOsc saw;
    Biquad bp;
    bp.SetBandpass(320.0f, 3.0f, renderRate);
    for (size_t i = 0; i < groan.size(); ++i) {
        float t = Time((int)i);
        float hz = 62.0f - 22.0f * t / 2.8f + 3.0f * Sine(t * 1.7f);
        groan[i] = bp.Process(saw.Next(hz / renderRate)) * Sine(0.5f * t / 2.8f);
    }
    MixInto(out, groan, Frames(1.6f), 0.35f);
    MixInto(out, Crackle(3.5f, 60.0f, 700.0f, 4500.0f, 605), Frames(1.4f), 0.2f);
    Saturate(out, 1.4f);
    RemoveDc(out, renderRate);
    FadeEdges(out, 4, Frames(0.8f));
    return out;
}

// A huge splash: a body of water thrown up and falling back (a falling bandpass over seconds), then rain.
static std::vector<float> BigSplash(uint32_t seed)
{
    float seconds = 4.5f;
    Rng rng(seed);
    std::vector<float> out = Thump(1.0f, 160.0f, 45.0f, 0.3f, 0.01f, 0.35f, renderRate);
    std::vector<float> body(Frames(seconds));
    Svf bp;
    EnvelopeAD env(0.08f, 1.1f, renderRate);
    for (size_t i = 0; i < body.size(); ++i) {
        float t = Time((int)i);
        if ((i & 31) == 0)
            bp.Set(250.0f + 1600.0f * Decay(t, 0.9f), 0.7f, renderRate);
        bp.Process(rng.Bipolar());
        body[i] = (bp.band + bp.low * 0.6f) * env.Next();
    }
    MixInto(out, body, 0, 1.4f);
    MixInto(out, Crackle(3.5f, 260.0f, 1200.0f, 6000.0f, rng.Next()), Frames(0.6f), 0.35f);
    FadeEdges(out, 0, Frames(1.5f));
    return out;
}

// The zeppelin's end: three big blasts 0.6 s apart, the hull hitting the sea, metal creaking and groaning as it
// folds, and a 30-60 Hz rumble that carries on for seconds. The loudest sound of the game.
static std::vector<float> ZeppelinDeath()
{
    float seconds = 8.0f;
    std::vector<float> out(Frames(seconds), 0.0f);
    for (int b = 0; b < 3; ++b) {
        std::vector<float> blast = Resample(BaseBlast(), 0.72f + 0.05f * (float)b);
        MixInto(out, blast, Frames(0.6f * (float)b), b == 1 ? 0.85f : 1.0f);
    }
    MixInto(out, BigSplash(910), Frames(0.15f), 1.1f);

    // The rumble: brown noise kept between 30 and 60 Hz, swelling and fading over the whole sound.
    std::vector<float> rumble = Rumble(seconds, 60.0f, 920);
    Biquad cut;
    cut.SetHighpass(30.0f, 0.7f, renderRate);
    Rng wobble(921);
    float am = 1.0f;
    float amTarget = 1.0f;
    EnvelopeAD swell(0.4f, 2.6f, renderRate);
    for (size_t i = 0; i < rumble.size(); ++i) {
        if ((i % 3200) == 0)
            amTarget = wobble.Range(0.55f, 1.0f);
        am += (amTarget - am) * 0.0005f;
        rumble[i] = cut.Process(rumble[i]) * swell.Next() * am;
    }
    Normalise(rumble);
    MixInto(out, rumble, 0, 1.1f);

    // Creaking metal: noise through a narrow bandpass falling from 400 to 200 Hz, in irregular strains.
    std::vector<float> creak(Frames(4.0f));
    Svf strain;
    Rng metal(930);
    float gate = 0.0f;
    float gateTarget = 0.0f;
    for (size_t i = 0; i < creak.size(); ++i) {
        float k = (float)i / (float)creak.size();
        if ((i & 31) == 0)
            strain.Set(400.0f - 200.0f * k + 25.0f * Sine(k * 9.0f), 14.0f, renderRate);
        if ((i % 1600) == 0)
            gateTarget = metal.Float() < 0.55f ? metal.Range(0.4f, 1.0f) : 0.0f;
        gate += (gateTarget - gate) * 0.004f;
        strain.Process(metal.Bipolar());
        creak[i] = strain.band * gate * Sine(0.5f * k);
    }
    Normalise(creak);
    MixInto(out, creak, Frames(1.4f), 0.45f);
    Saturate(out, 1.6f);
    RemoveDc(out, renderRate);
    FadeEdges(out, 4, Frames(1.5f));
    return out;
}

static std::vector<float> Splash(int variant)
{
    float seconds = 1.4f;
    Rng rng(700u + (uint32_t)variant);
    std::vector<float> out = Thump(seconds, 420.0f, 110.0f, 0.07f, 0.002f, 0.07f, renderRate);
    for (float& v : out)
        v *= 0.7f;
    std::vector<float> body(Frames(seconds));
    Svf bp;
    Biquad spray;
    spray.SetHighpass(4000.0f, 0.7f, renderRate);
    for (size_t i = 0; i < body.size(); ++i) {
        float t = Time((int)i);
        if ((i & 31) == 0)
            bp.Set(600.0f + 2400.0f * Decay(t, 0.25f), 0.9f, renderRate);
        float n = rng.Bipolar();
        bp.Process(n);
        body[i] = bp.band * AttackDecay(t, 0.012f, 0.32f) * 1.3f +
                  spray.Process(n) * AttackDecay(t, 0.005f, 0.2f) * 0.5f;
    }
    MixInto(out, body, 0, 1.0f);

    // The water falling back: a patter of tiny bursts.
    MixInto(out, Crackle(1.1f, 140.0f, 700.0f, 3200.0f, rng.Next()), Frames(0.1f), 0.35f);
    FadeEdges(out, 4, Frames(0.2f));
    return out;
}

// --- Chimes, swooshes and interface

// A heavy bronze bell at `hz` (a ship's bell): the hum an octave below, the minor-third tierce and the quint that
// give a big bell its dark sound.
static std::vector<float> ShipBell(float hz, float seconds)
{
    constexpr float RATIOS[7] = {0.5f, 1.0f, 1.19f, 1.5f, 2.0f, 2.5f, 3.0f};
    constexpr float GAINS[7] = {0.4f, 1.0f, 0.5f, 0.3f, 0.6f, 0.2f, 0.15f};
    constexpr float TAUS[7] = {1.2f, 0.8f, 0.6f, 0.5f, 0.45f, 0.3f, 0.25f};
    std::vector<float> out = Modes(seconds, hz, RATIOS, GAINS, TAUS, 7, renderRate);
    MixInto(out, NoiseBurst(0.01f, hz * 4.0f, 1.0f, 0.0002f, 0.002f, (uint32_t)hz, renderRate), 0, 0.5f);
    return out;
}

// Pickup: the latch of an ammunition box snapping shut, a belt dropped into the tray, and the cocking lever drawn
// back and slammed home.
static std::vector<float> PickupClank()
{
    std::vector<float> out = Thump(0.12f, 220.0f, 95.0f, 0.02f, 0.001f, 0.025f, renderRate);
    for (float& v : out)
        v *= 0.8f;
    MixInto(out, NoiseBurst(0.01f, 3500.0f, 0.8f, 0.0002f, 0.002f, 601, renderRate), 0, 1.2f);
    MixInto(out, DullNoise(0.08f, 700.0f, 0.0005f, 0.015f, 604), 0, 0.6f);
    MixInto(out, Crackle(0.25f, 220.0f, 1500.0f, 4500.0f, 602), Frames(0.08f), 0.35f);
    MixInto(out, DullNoise(0.1f, 500.0f, 0.0005f, 0.02f, 605), Frames(0.34f), 0.7f);
    MixInto(out, Thump(0.12f, 180.0f, 80.0f, 0.02f, 0.001f, 0.03f, renderRate), Frames(0.34f), 0.7f);
    MixInto(out, NoiseBurst(0.015f, 2600.0f, 0.8f, 0.0002f, 0.003f, 603, renderRate), Frames(0.34f), 1.0f);
    FadeEdges(out, 4, Frames(0.1f));
    return out;
}

// Stunt ring: the rush of the plane through it and one deep toll of a bronze bell (D3), two bells a hair apart so
// it beats slowly.
static std::vector<float> RingToll()
{
    std::vector<float> out = ShipBell(NoteHz(50.0f), 1.6f);
    MixInto(out, ShipBell(NoteHz(50.0f) * 1.004f, 1.6f), 0, 0.5f);
    MixInto(out, Thump(0.12f, 200.0f, 110.0f, 0.03f, 0.001f, 0.03f, renderRate), 0, 0.4f);
    Biquad dark;
    dark.SetLowpass(2200.0f, 0.6f, renderRate);
    for (float& v : out)
        v = dark.Process(v);
    FadeEdges(out, 4, Frames(0.3f));
    return out;
}

static std::vector<float> Swoosh(int variant)
{
    float seconds = 1.1f + 0.2f * (float)variant;
    int frames = Frames(seconds);
    std::vector<float> out(frames);
    Rng rng(800u + (uint32_t)variant);
    Svf bp;
    for (int i = 0; i < frames; ++i) {
        float k = (float)i / (float)frames;
        if ((i & 15) == 0) {
            float peak = variant == 0 ? 0.4f : 0.55f;
            float shape = k < peak ? k / peak : 1.0f - (k - peak) / (1.0f - peak);
            bp.Set(260.0f + 1700.0f * shape * shape, 1.6f, renderRate);
        }
        bp.Process(rng.Bipolar());
        float env = Sine(0.5f * k);
        out[i] = (bp.band + bp.low * 0.3f) * env * env;
    }
    return out;
}

// Warning: two equal blasts of a cockpit alarm, a harsh, gritty clatter: noise through a wide band, chopped by the
// buzzer's armature into rough bursts at an uneven 50-70 a second, so it rasps rather than sings a note.
static std::vector<float> WarningBeep()
{
    std::vector<float> out(Frames(0.42f), 0.0f);
    Rng rng(1500);
    Biquad band;
    band.SetBandpass(1100.0f, 0.6f, renderRate);
    OnePole body;
    body.SetCutoff(400.0f, renderRate);
    int chop = 0;
    float gate = 0.0f;
    for (size_t i = 0; i < out.size(); ++i) {
        float t = Time((int)i);
        bool first = t < 0.13f;
        bool second = t >= 0.2f && t < 0.33f;
        if (--chop <= 0) {
            chop = Frames(rng.Range(1.0f / 70.0f, 1.0f / 50.0f));
            gate = 1.0f;
        }
        gate *= 0.995f;
        float noise = rng.Bipolar();
        float v = SoftClip((band.Process(noise) * 1.5f + body.Lowpass(noise) * 1.2f) * gate * 2.0f);
        float local = first ? t : t - 0.2f;
        float edge = local < 0.005f ? local / 0.005f : (0.13f - local < 0.005f ? (0.13f - local) / 0.005f : 1.0f);
        out[i] = (first || second) ? v * edge : 0.0f;
    }
    return out;
}

// One heavy typewriter key: the sharp click, the type bar's knock and the thunk of the carriage body.
static std::vector<float> TypewriterKey(float pitch, uint32_t seed)
{
    std::vector<float> out = Thump(0.08f, 260.0f * pitch, 150.0f * pitch, 0.01f, 0.0005f, 0.012f, renderRate);
    for (float& v : out)
        v *= 0.9f;
    MixInto(out, NoiseBurst(0.006f, 5000.0f, 0.8f, 0.0001f, 0.0012f, seed, renderRate), 0, 1.5f);
    MixInto(out, NoiseBurst(0.004f, 4000.0f, 0.8f, 0.0001f, 0.0008f, seed + 1u, renderRate), Frames(0.012f), 0.4f);
    MixInto(out, DullNoise(0.04f, 1200.0f * pitch, 0.0003f, 0.006f, seed + 2u), 0, 0.5f);
    return out;
}

static std::vector<float> MenuMove()
{
    std::vector<float> out = TypewriterKey(1.0f, 1601);
    out.resize(Frames(0.12f));
    FadeEdges(out, 4, Frames(0.03f));
    return out;
}

// Select: a key's clack, then a heavy lever thunking home and its latch catching.
static std::vector<float> MenuSelect()
{
    std::vector<float> out = TypewriterKey(0.9f, 1611);
    int lever = Frames(0.06f);
    MixInto(out, Thump(0.2f, 230.0f, 110.0f, 0.03f, 0.001f, 0.05f, renderRate), lever, 1.2f);
    MixInto(out, DullNoise(0.12f, 500.0f, 0.0005f, 0.03f, 1614), lever, 0.7f);
    MixInto(out, NoiseBurst(0.03f, 1500.0f, 0.5f, 0.0005f, 0.008f, 1612, renderRate), lever, 0.8f);
    MixInto(out, NoiseBurst(0.006f, 3800.0f, 0.8f, 0.0001f, 0.0015f, 1613, renderRate), Frames(0.14f), 0.6f);
    out.resize(Frames(0.4f));
    FadeEdges(out, 4, Frames(0.08f));
    return out;
}

static std::vector<float> OverheatHiss()
{
    float seconds = 1.7f;
    Rng rng(900);
    std::vector<float> out(Frames(seconds));
    Biquad hp;
    hp.SetHighpass(2500.0f, 0.7f, renderRate);
    Biquad bp;
    bp.SetBandpass(5500.0f, 1.2f, renderRate);
    for (size_t i = 0; i < out.size(); ++i) {
        float t = Time((int)i);
        float n = rng.Bipolar();
        float flutter = 0.8f + 0.2f * Sine(t * 23.0f);
        float env = t < 0.04f ? t / 0.04f : (t < 0.9f ? 1.0f : Decay(t - 0.9f, 0.25f));
        out[i] = (hp.Process(n) * 0.5f + bp.Process(n)) * env * flutter;
    }
    std::vector<float> clank = DullNoise(0.3f, 400.0f, 0.0005f, 0.06f, 902);
    MixInto(clank, Thump(0.2f, 180.0f, 90.0f, 0.03f, 0.001f, 0.05f, renderRate), 0, 0.6f);
    MixInto(clank, NoiseBurst(0.01f, 3000.0f, 0.7f, 0.0002f, 0.002f, 901, renderRate), 0, 1.5f);
    MixInto(out, clank, 0, 1.6f);
    FadeEdges(out, 4, Frames(0.1f));
    return out;
}

static std::vector<float> GlassCrack(int variant)
{
    Rng rng(1000u + (uint32_t)variant);
    std::vector<float> out = NoiseBurst(0.02f, 3500.0f, 0.5f, 0.0002f, 0.003f, rng.Next(), renderRate);
    for (float& v : out)
        v *= 2.0f;
    MixInto(out, Crackle(0.22f, 220.0f, 3000.0f, 9000.0f, rng.Next()), Frames(0.005f), 0.8f);
    // The thick canopy's dull knock as it splits (noise, no ring).
    MixInto(out, DullNoise(0.08f, 700.0f + 100.0f * (float)variant, 0.0005f, 0.015f, rng.Next()), 0, 0.6f);
    FadeEdges(out, 4, Frames(0.08f));
    return out;
}

// An engine on fire coughing: irregular backfire pops.
static std::vector<float> Sputter(int variant)
{
    Rng rng(1100u + (uint32_t)variant);
    std::vector<float> out(Frames(0.9f), 0.0f);
    float t = 0.0f;
    int pops = 4 + variant;
    for (int p = 0; p < pops; ++p) {
        bool bang = p == pops - 1 && variant != 1;
        std::vector<float> pop = Thump(0.2f, 120.0f, 60.0f, 0.03f, 0.001f, bang ? 0.06f : 0.035f, renderRate);
        MixInto(pop, NoiseBurst(0.1f, 800.0f, 1.0f, 0.001f, bang ? 0.03f : 0.015f, rng.Next(), renderRate), 0, 1.4f);
        MixInto(out, pop, Frames(t), bang ? 1.0f : rng.Range(0.4f, 0.75f));
        t += rng.Range(0.06f, 0.17f);
    }
    Saturate(out, 1.6f);
    FadeEdges(out, 4, Frames(0.1f));
    return out;
}

// Radio message start: the key's click and a burst of static through the radio's narrow band, with a second crackle
// of static (variant 0) or the key bouncing and the set's hum (variant 1).
static std::vector<float> RadioBlip(int variant)
{
    uint32_t seed = 1200u + (uint32_t)variant * 7u;
    std::vector<float> out(Frames(0.26f), 0.0f);
    MixInto(out, NoiseBurst(0.01f, 2500.0f, 1.0f, 0.0002f, 0.002f, seed, renderRate), 0, 1.5f);
    MixInto(out, Crackle(0.2f, 400.0f, 1500.0f, 4000.0f, seed + 1u), Frames(0.01f), 0.6f);
    MixInto(out, NoiseBurst(0.22f, 2000.0f, 0.7f, 0.01f, 0.12f, seed + 2u, renderRate), Frames(0.01f), 0.5f);
    if (variant == 0) {
        MixInto(out, Crackle(0.12f, 600.0f, 1200.0f, 3500.0f, seed + 4u), Frames(0.08f), 0.5f);
    } else {
        MixInto(out, NoiseBurst(0.008f, 2500.0f, 1.0f, 0.0002f, 0.002f, seed + 3u, renderRate), Frames(0.12f), 0.8f);
        PulseOsc hum;
        for (size_t i = (size_t)Frames(0.02f); i < out.size(); ++i)
            out[i] += hum.Next(120.0f / renderRate, 0.5f) * 0.08f;
    }
    Biquad hp;
    hp.SetHighpass(350.0f, 0.7f, renderRate);
    Biquad lp;
    lp.SetLowpass(3000.0f, 0.7f, renderRate);
    for (float& v : out)
        v = lp.Process(hp.Process(v));
    Saturate(out, 2.0f);
    FadeEdges(out, 4, Frames(0.02f));
    return out;
}

// Kill sting: no notes at all, a dark, heavy hit: a big drum's low thump falling from 110 to 42 Hz, the air it
// pushes, a dull crack on top and a short rumble under it; the second variant hits a little harder and longer. 0.8 s.
static std::vector<float> KillSting(int variant)
{
    float size = variant == 0 ? 1.0f : 1.25f;
    Rng rng(1700u + (uint32_t)variant);
    std::vector<float> out = Thump(0.8f, 110.0f, 42.0f, 0.08f, 0.002f, 0.22f * size, renderRate);
    MixInto(out, DullNoise(0.6f, 220.0f, 0.002f, 0.12f * size, rng.Next()), 0, 1.6f);
    MixInto(out, DullNoise(0.05f, 1400.0f, 0.0005f, 0.008f, rng.Next()), 0, 0.8f);
    std::vector<float> rumble = Rumble(0.8f, 90.0f, rng.Next());
    Normalise(rumble);
    for (size_t i = 0; i < rumble.size(); ++i)
        rumble[i] *= AttackDecay(Time((int)i), 0.03f, 0.25f * size);
    MixInto(out, rumble, 0, 0.6f);
    Saturate(out, 1.8f);
    out.resize(Frames(0.8f));
    FadeEdges(out, 4, Frames(0.15f));
    return out;
}

// --- Engine loops

// Crossfade length of the engine loops (frames).
static int EngineCrossfade()
{
    return (int)renderRate / 10;
}

// A radial engine's sound: how many cylinders fire per cycle (two revolutions), how fast at the loop's own rate,
// and how it runs.
struct RadialSpec {
    int cylinders;
    float firingHz;         // power strokes per second
    float rough;            // 0 smooth .. 1 lumpy: uneven cylinders, timing scatter, misfires
    float grit;             // valve-train clatter and backfire pops
    float open;             // 0 idle .. 1 full throttle: brighter, more propeller and exhaust roar
    float weight;           // low-end body
};

// The pirates' worn 9-cylinder radials (45 Hz firing) and the hero's twin-row 14-cylinder (70 Hz), at idle and at
// full throttle. One cycle is 0.2 s for both.
constexpr RadialSpec PIRATE_IDLE = {9, 45.0f, 1.0f, 1.0f, 0.0f, 1.0f};
constexpr RadialSpec PIRATE_FULL = {9, 45.0f, 0.55f, 0.8f, 1.0f, 1.0f};
constexpr RadialSpec PLAYER_IDLE = {14, 70.0f, 0.18f, 0.15f, 0.0f, 1.3f};
constexpr RadialSpec PLAYER_FULL = {14, 70.0f, 0.06f, 0.1f, 1.0f, 1.3f};

// Cycles in an engine loop (1.8 s).
constexpr int RADIAL_CYCLES_PER_LOOP = 9;

// Frames of one firing cycle (a whole number at LOW_RATE for both specs).
static int RadialCycle(const RadialSpec& spec)
{
    return (int)renderRate * spec.cylinders / (int)spec.firingHz;
}

// A radial engine loop: each power stroke a damped exhaust thump with a bang of noise, through the exhaust stack's
// resonance; valve clatter, backfires, the propeller's blade-pass pulsing and an exhaust rumble that lumps once per
// revolution. Every periodic part repeats a whole number of times in the loop.
static std::vector<float> RadialEngine(const RadialSpec& spec, uint32_t seed)
{
    int cycle = RadialCycle(spec);
    int loop = cycle * RADIAL_CYCLES_PER_LOOP;
    int frames = loop + EngineCrossfade();
    std::vector<float> out(frames, 0.0f);
    Rng rng(seed);

    // Fixed per-cylinder character: strength and timing offset.
    constexpr int MAX_CYLINDERS = 14;
    float cylinderGain[MAX_CYLINDERS];
    float cylinderShift[MAX_CYLINDERS];
    for (int c = 0; c < spec.cylinders; ++c) {
        cylinderGain[c] = 1.0f + rng.Bipolar() * (0.08f + 0.35f * spec.rough);
        cylinderShift[c] = rng.Bipolar() * (0.01f + 0.07f * spec.rough);
    }

    // The power stroke: the stack's thump, a short bark and the cylinder's low body.
    float firing = (float)cycle / (float)spec.cylinders;
    int pulses = (frames + cycle) * spec.cylinders / cycle + spec.cylinders;
    std::vector<float> pulse(Frames(0.06f));
    float pipeHz = 190.0f - 60.0f * spec.rough + 40.0f * spec.open;
    for (size_t i = 0; i < pulse.size(); ++i) {
        float t = Time((int)i);
        pulse[i] = Sine(t * pipeHz) * AttackDecay(t, 0.0008f, 0.009f + 0.005f * spec.rough) +
                   0.5f * Sine(t * 540.0f) * AttackDecay(t, 0.0005f, 0.004f) +
                   0.6f * spec.weight * Sine(t * 70.0f) * AttackDecay(t, 0.002f, 0.014f);
    }
    std::vector<float> clatter = NoiseBurst(0.004f, 3200.0f, 2.0f, 0.0002f, 0.001f, rng.Next(), renderRate);
    std::vector<float> backfire = Thump(0.08f, 160.0f, 70.0f, 0.02f, 0.001f, 0.02f, renderRate);
    MixInto(backfire, NoiseBurst(0.05f, 900.0f, 1.0f, 0.0005f, 0.012f, rng.Next(), renderRate), 0, 1.5f);
    float bang = 0.5f + 0.4f * spec.rough + 0.3f * spec.open;
    for (int p = 0; p < pulses; ++p) {
        int c = p % spec.cylinders;
        float misfire = rng.Float() < 0.05f * spec.rough ? 0.3f : 1.0f;
        int start = (int)(((float)p + cylinderShift[c]) * firing);
        float gain = cylinderGain[c] * misfire * rng.Range(0.9f, 1.1f);
        for (size_t i = 0; i < pulse.size() && start + (int)i < frames; ++i) {
            if (start + (int)i >= 0)
                out[start + i] += pulse[i] * gain;
        }
        for (int i = 0; i < Frames(0.012f) && start + i < frames; ++i) {
            if (start + i >= 0)
                out[start + i] += rng.Bipolar() * gain * Decay(Time(i), 0.0035f) * bang;
        }
        int valve = start + (int)(firing * 0.5f);
        if (spec.grit > 0.0f && valve >= 0 && valve + (int)clatter.size() < frames)
            MixInto(out, clatter, valve, spec.grit * 0.25f * rng.Range(0.6f, 1.0f));
        if (rng.Float() < 0.03f * spec.grit * (1.0f - 0.7f * spec.open) && start >= 0 &&
            start + (int)backfire.size() < frames)
            MixInto(out, backfire, start, rng.Range(0.5f, 0.9f));
    }
    Biquad exhaust;
    exhaust.SetBandpass(420.0f + 300.0f * spec.open, 1.4f, renderRate);
    for (float& v : out)
        v = v * 0.6f + exhaust.Process(v) * 0.8f;

    // Propeller: band noise pulsing at the blade-pass rate (three blades, two revolutions a cycle).
    Biquad prop;
    prop.SetBandpass(700.0f, 0.6f, renderRate);
    for (int i = 0; i < frames; ++i) {
        float blade = 0.5f + 0.5f * Sine((float)i * 6.0f / (float)cycle);
        out[i] += prop.Process(rng.Bipolar()) * blade * blade * (0.15f + 0.4f * spec.open);
    }

    // Exhaust rumble, heavier for a heavier engine, lumping once per revolution; then the tone colour.
    std::vector<float> rumble = Rumble((float)frames / renderRate + 0.01f, 160.0f, rng.Next());
    Biquad lp;
    lp.SetLowpass(1000.0f + 2200.0f * spec.open, 0.8f, renderRate);
    for (int i = 0; i < frames; ++i) {
        float lump = 0.55f + 0.45f * Sine((float)i * 2.0f / (float)cycle);
        out[i] = lp.Process(out[i] + rumble[i] * 0.8f * spec.weight * lump);
    }
    Saturate(out, 1.3f + 0.8f * spec.grit);
    RemoveDc(out, renderRate);
    MakeLoop(out, EngineCrossfade(), EngineCrossfade() + loop, EngineCrossfade());
    return out;
}

// The zeppelin's fall, a 4 s loop. fall 0: a roaring, crackling fire, metal groaning and the engines coughing out;
// fall 1: the fire with a deep rushing wind howling through the frame, the engines gone.
static std::vector<float> ZeppelinFall(float fall, uint32_t seed)
{
    int loop = (int)renderRate * 4;
    int frames = loop + EngineCrossfade();
    float seconds = (float)frames / renderRate;
    Rng rng(seed);

    // The fire: a low roar with a slow flicker, and crackle.
    std::vector<float> out = Rumble(seconds, 420.0f, rng.Next());
    out.resize(frames, 0.0f);
    Normalise(out);
    for (size_t i = 0; i < out.size(); ++i)
        out[i] *= 0.45f + 0.15f * Sine(Time((int)i) * 1.25f) + 0.1f * Sine(Time((int)i) * 3.75f);
    std::vector<float> crackle = Crackle(seconds, 160.0f, 400.0f, 3500.0f, rng.Next());
    MixInto(out, crackle, 0, 0.5f);

    // Metal groans: slow sawtooths through a resonant bandpass, falling in pitch.
    for (int g = 0; g < 2; ++g) {
        float length = 1.4f;
        std::vector<float> groan(Frames(length));
        SawOsc saw;
        Biquad bp;
        bp.SetBandpass(260.0f + 90.0f * (float)g, 4.0f, renderRate);
        float base = rng.Range(48.0f, 70.0f);
        for (size_t i = 0; i < groan.size(); ++i) {
            float t = Time((int)i);
            float hz = base * (1.0f - 0.25f * t / length) + 2.0f * Sine(t * 2.3f);
            groan[i] = bp.Process(saw.Next(hz / renderRate)) * Sine(0.5f * t / length);
        }
        MixInto(out, groan, Frames(0.3f + 2.0f * (float)g), 0.6f * (1.0f - 0.5f * fall));
    }

    // The dying engines: irregular backfires, only while the fall begins.
    if (fall < 0.5f) {
        float t = 0.2f;
        while (t < seconds - 0.3f) {
            std::vector<float> pop = Thump(0.15f, 110.0f, 55.0f, 0.03f, 0.001f, 0.04f, renderRate);
            MixInto(pop, NoiseBurst(0.08f, 700.0f, 1.0f, 0.001f, 0.015f, rng.Next(), renderRate), 0, 1.2f);
            MixInto(out, pop, Frames(t), rng.Range(0.3f, 0.7f));
            t += rng.Range(0.25f, 0.9f);
        }
    }

    // The fall: rushing air, and a deep howl of wind through the frame (its pitch rises with the playback rate as
    // the fall speeds up). Every modulation has a whole number of cycles in the loop.
    if (fall > 0.5f) {
        Svf rush;
        rush.Set(900.0f, 1.2f, renderRate);
        Svf howl;
        howl.Set(320.0f, 2.2f, renderRate);
        for (size_t i = 0; i < out.size(); ++i) {
            float t = Time((int)i);
            float noise = rng.Bipolar();
            rush.Process(noise);
            howl.Process(noise);
            out[i] += rush.band * 0.5f + howl.band * 0.6f * (0.7f + 0.3f * Sine(t * 0.75f));
        }
    }
    RemoveDc(out, renderRate);
    MakeLoop(out, EngineCrossfade(), EngineCrossfade() + loop, EngineCrossfade());
    return out;
}

// Supercharger: the blower's roar, not a whistle: noise in a band around 70 % of WHINE_BASE_HZ with a weak,
// rough impeller tone at 45 % and its octave, a gear-mesh flutter at 64 Hz, all whole cycles in the 0.5 s loop.
static std::vector<float> Whine()
{
    int loop = (int)renderRate / 2;
    int fade = (int)renderRate / 20;
    int frames = loop + fade;
    std::vector<float> out(frames);
    Rng rng(1300);
    Biquad roar;
    roar.SetBandpass(WHINE_BASE_HZ * 0.7f, 1.4f, renderRate);
    Biquad grit;
    grit.SetBandpass(WHINE_BASE_HZ * 1.6f, 1.0f, renderRate);
    for (int i = 0; i < frames; ++i) {
        float t = Time(i);
        float flutter = 1.0f + 0.3f * Sine(t * 64.0f);
        float tone = Sine(t * WHINE_BASE_HZ * 0.45f) + Sine(t * WHINE_BASE_HZ * 0.9f) * 0.3f;
        float noise = rng.Bipolar();
        out[i] = tone * 0.22f * flutter + roar.Process(noise) * 0.9f * flutter + grit.Process(noise) * 0.35f;
    }
    MakeLoop(out, fade, fade + loop, fade);
    return out;
}

// Rushing air: broadband noise with a slow swell, 1.5 s.
static std::vector<float> Wind()
{
    int loop = (int)renderRate * 3 / 2;
    int fade = (int)renderRate / 5;
    int frames = loop + fade;
    std::vector<float> out(frames);
    Rng rng(1400);
    Biquad hp;
    hp.SetHighpass(250.0f, 0.7f, renderRate);
    Biquad lp;
    lp.SetLowpass(3200.0f, 0.6f, renderRate);
    for (int i = 0; i < frames; ++i)
        out[i] = lp.Process(hp.Process(rng.Bipolar()));
    MakeLoop(out, fade, fade + loop, fade);
    return out;
}

// --- Weather

// Thunder, heard with the flash: the crack of the stroke (a ripping burst of broadband noise and a few aftershocks,
// darkened by a lowpass), then the roll: a deep rumble swelling and falling in several surges as sound arrives from
// farther along the bolt, dying away over seconds, with the deepest part felt more than heard. Only unfiltered or
// gently lowpassed noise: no resonant filter, nothing that rings or pings.
static std::vector<float> Thunder(int variant)
{
    float seconds = 7.0f;
    Rng rng(1600u + (uint32_t)variant);
    std::vector<float> out(Frames(seconds), 0.0f);
    // The crack and its aftershocks: noise bursts with an instant attack, each a little duller than the last.
    float at = 0.0f;
    for (int c = 0; c < 4; ++c) {
        std::vector<float> crack(Frames(0.35f));
        Biquad dull;
        dull.SetLowpass(c == 0 ? 3800.0f : 1800.0f - 300.0f * (float)c, 0.6f, renderRate);
        float tau = c == 0 ? 0.07f : rng.Range(0.04f, 0.09f);
        for (size_t i = 0; i < crack.size(); ++i)
            crack[i] = dull.Process(rng.Bipolar()) * AttackDecay(Time((int)i), 0.002f, tau);
        MixInto(out, crack, Frames(at), c == 0 ? 1.0f : rng.Range(0.35f, 0.6f));
        at += rng.Range(0.05f, 0.16f);
    }
    // The roll: brown noise in the low hundreds of hertz under three to six surges.
    std::vector<float> roll = Rumble(seconds, 160.0f, rng.Next());
    Normalise(roll);
    int surges = 3 + variant + static_cast<int>(rng.Float() * 2.0f);
    float starts[6];
    float sizes[6];
    for (int k = 0; k < surges; ++k) {
        starts[k] = 0.08f + rng.Range(0.0f, 3.4f) * (float)k / (float)surges;
        sizes[k] = rng.Range(0.6f, 1.0f) * (1.0f - 0.1f * (float)k);
    }
    for (size_t i = 0; i < roll.size(); ++i) {
        float t = Time((int)i);
        float level = 0.0f;
        for (int k = 0; k < surges; ++k) {
            if (t >= starts[k])
                level += sizes[k] * AttackDecay(t - starts[k], 0.15f, 1.0f);
        }
        roll[i] *= level * Decay(t, 3.5f);
    }
    MixInto(out, roll, 0, 1.1f);
    std::vector<float> low = Rumble(seconds, 60.0f, rng.Next());
    Normalise(low);
    for (size_t i = 0; i < low.size(); ++i)
        low[i] *= AttackDecay(Time((int)i), 0.25f, 2.2f);
    MixInto(out, low, 0, 0.9f);
    Saturate(out, 1.4f);
    RemoveDc(out, renderRate);
    FadeEdges(out, 4, Frames(1.2f));
    return out;
}

// One raindrop hitting the airframe: a few milliseconds of noise with an instant attack and a quick decay, through
// a gentle one-pole highpass and lowpass at `low` and `high` hertz (never a resonant filter: a drop must tick, not
// ping). Added into `out` at `at` with `gain`.
static void DropGrain(std::vector<float>& out, int at, float seconds, float low, float high, float gain, Rng& rng)
{
    int frames = Frames(seconds);
    float hp = 1.0f - expf(-2.0f * PI * low / renderRate);
    float lp = 1.0f - expf(-2.0f * PI * high / renderRate);
    float slow = 0.0f;
    float smooth = 0.0f;
    for (int i = 0; i < frames && at + i < (int)out.size(); ++i) {
        float n = rng.Bipolar();
        slow += hp * (n - slow);
        smooth += lp * ((n - slow) - smooth);
        out[at + i] += smooth * gain * Decay(Time(i), seconds * 0.3f);
    }
}

// Rain heard from the cockpit, a 4 s loop in layers: a dense wash (noise between about 300 Hz and 5 kHz whose level
// and brightness swell and ebb as gusts pass), countless drops ticking on the airframe and canopy (noise grains of
// varied length, colour and level, randomly timed), now and then a heavier splat or a run of drops, and a low
// roar of rain on the sea and jungle below. heavy 0 is a light, sparse patter; 1 a downpour. All noise, nothing
// tonal; every modulation has a whole number of cycles in the loop.
static std::vector<float> RainLoop(float heavy, uint32_t seed)
{
    int loop = (int)renderRate * 4;
    int frames = loop + EngineCrossfade();
    float seconds = (float)frames / renderRate;
    float loopSeconds = (float)loop / renderRate;
    Rng rng(seed);
    std::vector<float> out(frames, 0.0f);
    // The wash, with gusts: level and lowpass sweep with two slow cycles per loop and a slower one.
    Biquad high;
    high.SetHighpass(300.0f, 0.6f, renderRate);
    float tone = 0.0f;
    float smooth = 0.0f;
    float phase = rng.Range(0.0f, 1.0f);
    for (int i = 0; i < frames; ++i) {
        float t = Time(i) / loopSeconds;
        float gust = 0.6f + 0.25f * Sine(t * 2.0f + phase) + 0.15f * Sine(t * 1.0f + phase * 2.0f);
        float cutoff = (1600.0f + 2600.0f * gust) * (0.8f + 0.3f * heavy);
        if ((i & 15) == 0)
            tone = 1.0f - expf(-2.0f * PI * cutoff / renderRate);
        smooth += tone * (high.Process(rng.Bipolar()) - smooth);
        out[i] = smooth * gust * (0.25f + 0.35f * heavy);
    }
    // The drops on the airframe: light rain a few hundred a second, a downpour over a thousand.
    float rate = 250.0f + 1100.0f * heavy;
    float t = 0.0f;
    while (t < seconds) {
        t += -logf(1.0f - rng.Float() * 0.999f) / rate;
        float length = rng.Range(0.002f, 0.009f);
        float low = rng.Range(400.0f, 2500.0f);
        float gain = rng.Range(0.05f, 0.4f) * (rng.Float() < 0.1f ? 2.2f : 1.0f);
        DropGrain(out, Frames(t), length, low, low * rng.Range(2.5f, 5.0f), gain, rng);
    }
    // Heavier splats and short runs of drops.
    t = rng.Range(0.0f, 0.5f);
    while (t < seconds) {
        int run = 1 + static_cast<int>(rng.Float() * 4.0f);
        for (int k = 0; k < run; ++k)
            DropGrain(out, Frames(t + k * rng.Range(0.01f, 0.04f)), rng.Range(0.015f, 0.04f), 150.0f,
                      rng.Range(1200.0f, 3000.0f), rng.Range(0.3f, 0.7f), rng);
        t += rng.Range(0.15f, 0.6f) / (0.4f + heavy);
    }
    // The roar of rain falling on the sea and the jungle below.
    std::vector<float> roar = Rumble(seconds, 220.0f + 200.0f * heavy, rng.Next());
    Normalise(roar);
    for (int i = 0; i < frames; ++i)
        out[i] += roar[i] * (0.08f + 0.3f * heavy) * (0.8f + 0.2f * Sine(Time(i) / loopSeconds * 3.0f));
    out.resize(frames);
    RemoveDc(out, renderRate);
    MakeLoop(out, EngineCrossfade(), EngineCrossfade() + loop, EngineCrossfade());
    return out;
}

// --- Bank

// Engine loops are normalised lower than effects: several play at once.
constexpr float ENGINE_PEAK = 0.7f;

// The hero's twin-row radial has sharper peaks for its loudness than the others: it is normalised higher.
constexpr float PLAYER_ENGINE_PEAK = 0.85f;

static Sample MakeEngineSample(const std::vector<float>& buffer, float peak = ENGINE_PEAK)
{
    return MakeSample(buffer, (uint32_t)renderRate, peak, EngineCrossfade(), (uint32_t)buffer.size());
}

// Which parts are built, as the mixer and the game thread see them: the menu sounds, then everything.
static std::atomic<bool> menuReady{false};
static std::atomic<bool> bankReady{false};

void BuildMenuSounds()
{
    if (menuReady.load(std::memory_order_acquire))
        return;
    renderRate = (float)SFX_RATE;
    AddVariant(Sfx::MENU_MOVE, MenuMove());
    AddVariant(Sfx::MENU_SELECT, MenuSelect());
    menuReady.store(true, std::memory_order_release);
}

void BuildSfxBank()
{
    BuildMenuSounds();
    if (bankReady.load(std::memory_order_acquire))
        return;

    // Short, bright sounds at the full rate.
    renderRate = (float)SFX_RATE;
    for (int v = 0; v < 4; ++v)
        AddVariant(Sfx::GUN, GunShot(v));
    for (int v = 0; v < HIT_VARIANTS; ++v)
        AddVariant(Sfx::HIT, BulletHit(v));
    AddVariant(Sfx::PICKUP, PickupClank());
    AddVariant(Sfx::RING, RingToll());
    AddVariant(Sfx::WARNING, WarningBeep());
    AddVariant(Sfx::OVERHEAT, OverheatHiss());
    for (int v = 0; v < 2; ++v)
        AddVariant(Sfx::GLASS_CRACK, GlassCrack(v));
    for (int v = 0; v < 2; ++v)
        AddVariant(Sfx::RADIO_BLIP, RadioBlip(v));
    for (int v = 0; v < 3; ++v)
        AddVariant(Sfx::CRUNCH, Crunch(v));

    // Voices and the low-brass kill sting.
    renderRate = (float)VOICE_RATE;
    BuildBaboonBarks();
    BuildBaboonPain();
    BuildBaboonDown();
    BuildGorillaWarCries();
    BuildGorillaPain();
    BuildGorillaDown();
    for (int v = 0; v < 2; ++v)
        AddVariant(Sfx::KILL_STING, KillSting(v));
    for (int v = 0; v < 3; ++v)
        AddVariant(Sfx::SPUTTER, Sputter(v));

    // Long and low sounds, and the engine loops.
    renderRate = (float)LOW_RATE;
    for (int v = 0; v < 2; ++v)
        AddVariant(Sfx::ROCKET, RocketLaunch(v));
    for (int v = 0; v < 3; ++v)
        AddVariant(Sfx::EXPLOSION, Explosion(v));
    AddVariant(Sfx::BIG_EXPLOSION, BigExplosion());
    for (int v = 0; v < 2; ++v)
        AddVariant(Sfx::SPLASH, Splash(v));
    for (int v = 0; v < 2; ++v)
        AddVariant(Sfx::STUNT, Swoosh(v));
    AddVariant(Sfx::ZEPPELIN_DEATH, ZeppelinDeath());
    for (int v = 0; v < 2; ++v)
        AddVariant(Sfx::THUNDER, Thunder(v));
    engineLoops[(int)EngineType::PIRATE][(int)EngineLayer::LOW] = MakeEngineSample(RadialEngine(PIRATE_IDLE, 1500));
    engineLoops[(int)EngineType::PIRATE][(int)EngineLayer::HIGH] = MakeEngineSample(RadialEngine(PIRATE_FULL, 1501));
    engineLoops[(int)EngineType::PLAYER][(int)EngineLayer::LOW] = MakeEngineSample(RadialEngine(PLAYER_IDLE, 1502),
                                                                                   PLAYER_ENGINE_PEAK);
    engineLoops[(int)EngineType::PLAYER][(int)EngineLayer::HIGH] = MakeEngineSample(RadialEngine(PLAYER_FULL, 1503),
                                                                                    PLAYER_ENGINE_PEAK);
    engineLoops[(int)EngineType::ZEPPELIN_FALL][(int)EngineLayer::LOW] = MakeEngineSample(ZeppelinFall(0.0f, 1504));
    engineLoops[(int)EngineType::ZEPPELIN_FALL][(int)EngineLayer::HIGH] = MakeEngineSample(ZeppelinFall(1.0f, 1505));
    engineLoops[(int)EngineType::RAIN][(int)EngineLayer::LOW] = MakeEngineSample(RainLoop(0.0f, 1506));
    engineLoops[(int)EngineType::RAIN][(int)EngineLayer::HIGH] = MakeEngineSample(RainLoop(1.0f, 1507));
    std::vector<float> whine = Whine();
    whineLoop = MakeSample(whine, LOW_RATE, ENGINE_PEAK, LOW_RATE / 20, (uint32_t)whine.size());
    std::vector<float> wind = Wind();
    windLoop = MakeSample(wind, LOW_RATE, ENGINE_PEAK, LOW_RATE / 5, (uint32_t)wind.size());
    bankReady.store(true, std::memory_order_release);
}

bool SfxReady(Sfx sfx)
{
    if (sfx == Sfx::MENU_MOVE || sfx == Sfx::MENU_SELECT)
        return menuReady.load(std::memory_order_acquire);
    return bankReady.load(std::memory_order_acquire);
}

bool EnginesReady()
{
    return bankReady.load(std::memory_order_acquire);
}

int SfxVariantCount(Sfx sfx)
{
    return sfxVariants[(int)sfx];
}

const Sample& SfxVariant(Sfx sfx, int variant)
{
    return sfxBank[(int)sfx][variant];
}

const Sample& EngineLoop(EngineType type, EngineLayer layer)
{
    return engineLoops[(int)type][(int)layer];
}

const Sample& WhineLoop()
{
    return whineLoop;
}

const Sample& WindLoop()
{
    return windLoop;
}

uint32_t SfxBankBytes()
{
    uint32_t bytes = 0;
    for (int s = 0; s < (int)Sfx::COUNT; ++s) {
        for (int v = 0; v < sfxVariants[s]; ++v)
            bytes += SampleBytes(sfxBank[s][v]);
    }
    for (int t = 0; t < (int)EngineType::COUNT; ++t) {
        for (int l = 0; l < 2; ++l)
            bytes += SampleBytes(engineLoops[t][l]);
    }
    return bytes + SampleBytes(whineLoop) + SampleBytes(windLoop);
}

} // namespace audio
