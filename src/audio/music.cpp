// Music: a dark war score synthesised at start-up and compiled into note lists for the mixer's sequencer
// (docs/design.md §6). The orchestra is low and heavy: bowed cellos and basses, short spiccato strings for the
// ostinatos, low horns, trombones and tuba as one low-brass section, a low male choir, a sub drone, and a battery
// of war percussion (big taiko-like drums, smaller high drums, frame drums, log drums, war toms, a deep field snare,
// sub booms, a struck iron plate, a tam-tam, noise risers and distorted brass blasts). Harmony is minor and modal
// (D minor with Phrygian E-flat, tritone moves to A-flat), with pedal drones under clusters; no high melodies, no
// whistling tones. The combat and boss tracks are written in three layers that the mixer fades in with the fight's
// intensity (audio::SetCombatIntensity). All music is original.
//
// Notation of a part: tokens separated by spaces; '|' marks bars and is ignored.
//   c5:2     note C5 for 2 eighths (durations are in eighth notes; decimals allowed, 0.667 = a triplet eighth)
//   f#4:1    sharp, bb4:1 flat (B-flat), b4:1 B natural
//   r:4      rest
//   T-12     transposes the following notes by -12 semitones
// Suffixes after the duration: '.' staccato, '>' accent, '~' legato (tied to the next note), '_' rings out (a
// RING_OUT fade after the note, for the last chord of a one-shot track).
// Chord layers voice the chord symbols, one character per eighth: x stab, X accent, L long (each '-' holds it an
// eighth more), . rest; a long chord that ends a track that plays once rings out the same way.
// Ostinato patterns play chord tones in the bass, one character per sixteenth: 0-3 the chord's root, third, fifth
// and seventh, 8 the root an octave up, '-' holds the note a sixteenth more, '.' rest, '>' accents the next note.
// In both kinds of pattern '|' separates bars and a bar ending in "*N" is played N times.
#include "audio/music.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <string>

namespace audio {

// The rate instruments are rendered at, as a float.
constexpr float RATE = (float)MUSIC_RATE;

// Peak level instrument samples are normalised to.
constexpr float NOTE_PEAK = 0.9f;

// Frames in `seconds` at the instrument rate.
static int Frames(float seconds)
{
    return (int)(seconds * RATE);
}

// Seconds at frame i.
static float Time(int i)
{
    return (float)i / RATE;
}

// --- Instruments

enum Instrument {
    CELLOS,          // cellos and basses, slow bow: pads and long lines
    SPICCATO,        // the same section, short bow: the ostinatos
    HORNS,           // low horns, dark and covered
    LOW_BRASS,       // trombones and tuba
    CHOIR,           // a low male choir on "oh"
    DRONE,           // a sub drone: many detuned bows on the lowest strings
    INSTRUMENT_COUNT
};

// How an instrument sits in the mix and which notes it is rendered at.
struct InstrumentStyle {
    float gain;
    float pan;              // -1 left .. 1 right
    float release;          // seconds of fade at note-off
    int lowestRoot;         // MIDI note of the lowest multisample
    int rootStep;           // semitones between multisamples
    int rootCount;
};

static const InstrumentStyle INSTRUMENT_STYLES[INSTRUMENT_COUNT] = {
    {0.26f, -0.25f, 0.55f, 31, 7, 6},     // CELLOS: G1 .. C#4
    {0.42f, 0.20f, 0.06f, 26, 7, 5},      // SPICCATO: D1 .. F#3
    {0.28f, -0.35f, 0.35f, 41, 7, 5},     // HORNS: F2 .. A4
    {0.46f, 0.30f, 0.25f, 26, 7, 5},      // LOW_BRASS: D1 .. F#3
    {0.36f, 0.05f, 0.90f, 38, 7, 4},      // CHOIR: D2 .. B3
    {0.18f, 0.00f, 1.20f, 24, 12, 3},     // DRONE: C1 .. C3
};

// The multisamples of an instrument and the frequency each was rendered at.
struct MultiSample {
    std::vector<Sample> samples;
    std::vector<float> hz;
    std::vector<int> roots;
};

static MultiSample instruments[INSTRUMENT_COUNT];

// Crossfade at the loop point of a sustained note (seconds).
constexpr float LOOP_CROSSFADE = 0.12f;

// Turns a rendered sustained note into a sample that loops from loopStart to the end.
static Sample MakeSustainSample(std::vector<float>& buffer, float loopStart, float loopSeconds)
{
    int start = Frames(loopStart);
    int end = start + Frames(loopSeconds);
    MakeLoop(buffer, start, end, Frames(LOOP_CROSSFADE), true);
    return MakeSample(buffer, MUSIC_RATE, NOTE_PEAK, (uint32_t)start, (uint32_t)end);
}

// Most players in one section.
constexpr int MAX_PLAYERS = 6;

// Evens out the slow swell and fade of a few detuned players beating against each other: after frame `from`, the
// level (RMS over ~40 ms) is pulled `strength` (0..1) of the way to its average over the rest of the note. The
// level of a periodic note is periodic, so its loop stays seamless.
static void SteadyLevel(std::vector<float>& buffer, int from, float strength)
{
    constexpr int STEP = 16;
    int frames = (int)buffer.size();
    std::vector<float> level((size_t)(frames / STEP + 1));
    float coef = 1.0f - FastExp(-1.0f / (0.04f * RATE));
    float power = 0.0f;
    for (int i = 0; i < frames; ++i) {
        power += (buffer[i] * buffer[i] - power) * coef;
        if (i % STEP == 0)
            level[i / STEP] = FastSqrt(power) + 1e-6f;
    }
    double sum = 0.0;
    int count = 0;
    for (int i = from; i < frames; i += STEP) {
        sum += level[i / STEP];
        ++count;
    }
    if (count == 0)
        return;
    float average = (float)(sum / (double)count);
    for (float& l : level)
        l = average / l - 1.0f;
    int ramp = Frames(0.05f);
    for (int i = from; i < frames; ++i) {
        float pull = strength * fminf(1.0f, (float)(i - from) / (float)ramp);
        buffer[i] *= 1.0f + pull * level[i / STEP];
    }
}

// Players of a section in unison: sawtooths a few cents apart, each a whole number of cycles per loop so the loop
// is seamless (0, +1, -2, +3, -4, +5 steps, which beat less than an even spread), with a delayed vibrato out of step
// between them that also repeats a whole number of times per loop.
class Ensemble {
public:
    Ensemble(float midi, int players, float detuneCents, float loopSeconds)
        : count(players)
    {
        float cycles = roundf(NoteHz(midi) * loopSeconds);
        pitch = cycles / loopSeconds;
        float centsPerCycle = 1731.0f / cycles;
        float spread = roundf(detuneCents / centsPerCycle);
        constexpr float OFFSETS[MAX_PLAYERS] = {0.0f, 1.0f, -2.0f, 3.0f, -4.0f, 5.0f};
        for (int p = 0; p < count; ++p) {
            playerHz[p] = (cycles + OFFSETS[p] * spread) / loopSeconds;
            float golden = 0.618034f * (float)p;
            saws[p].phase = spread > 0.0f ? golden - Floor(golden) : 0.07f * (float)p;
            vibratoSin[p] = Sine(0.29f * (float)p);
            vibratoCos[p] = Sine(0.29f * (float)p + 0.25f);
        }
        vibratoHz = roundf(5.0f * loopSeconds) / loopSeconds;
        detuned = spread > 0.0f;
    }

    // The note's pitch (Hz), exactly periodic over the loop.
    float Pitch() const
    {
        return pitch;
    }

    bool Detuned() const
    {
        return detuned;
    }

    // Sets the pitch bend (a factor, for scoops) and the vibrato depth (a fraction) at time t; cheap enough to call
    // every 16 frames.
    void Steer(float t, float bend, float vibrato)
    {
        float s = Sine(t * vibratoHz);
        float c = Sine(t * vibratoHz + 0.25f);
        for (int p = 0; p < count; ++p)
            increments[p] = playerHz[p] * bend * (1.0f + vibrato * (s * vibratoCos[p] + c * vibratoSin[p])) / RATE;
        fundamentalIncrement = pitch * bend * (1.0f + vibrato * s) / RATE;
    }

    // The players' average, and the fundamental's phase in cycles (for a sine in phase with the sawtooths).
    float Next()
    {
        float sum = 0.0f;
        for (int p = 0; p < count; ++p)
            sum += saws[p].Next(increments[p]);
        fundamental += fundamentalIncrement;
        return sum / (float)count;
    }

    float FundamentalPhase() const
    {
        return fundamental;
    }

private:
    int count;
    float pitch = 0.0f;
    float vibratoHz = 5.0f;
    bool detuned = false;
    SawOsc saws[MAX_PLAYERS];
    float playerHz[MAX_PLAYERS] = {};
    float vibratoSin[MAX_PLAYERS] = {};
    float vibratoCos[MAX_PLAYERS] = {};
    float increments[MAX_PLAYERS] = {};
    float fundamental = 0.0f;
    float fundamentalIncrement = 0.0f;
};

// How a section of bowed or blown players is synthesised (SectionNote): a lowpass that opens with the attack (the
// brass "blat", the bow's bite), a pitch scoop, a level overshoot at the attack, delayed vibrato, breath or bow
// noise, a pure fundamental for weight, and saturation for the brass edge.
struct SectionTone {
    int players;
    float detuneCents;      // spread between neighbouring players
    float loopStart;        // seconds of attack before the loop
    float loopSeconds;
    float attack;           // seconds to full level
    float bite;             // extra level at the end of the attack, falling over swellTime
    float scoop;            // the pitch starts this fraction flat and rises over scoopTime
    float scoopTime;
    float cutoff;           // lowpass cutoff in multiples of the pitch once the note has settled
    float cutoffAttack;     // extra multiples at the attack, falling over swellTime
    float swellTime;
    float cutoffMax;        // Hz
    float resonance;        // filter q
    float drive;            // soft saturation: the brass edge grows with it
    float vibrato;          // depth as a fraction of the pitch, after vibratoDelay
    float vibratoDelay;
    float noise;            // breath or bow noise at the attack
    float noiseHz;
    float sine;             // a pure fundamental added for roundness
};

static const SectionTone CELLOS_TONE = {
    5, 12.0f, 0.6f, 1.4f, 0.35f, 0.0f, 0.0f, 0.05f, 12.0f, 2.0f, 0.3f, 3500.0f, 0.6f, 1.4f, 0.0030f, 0.35f,
    0.12f, 1800.0f, 0.1f,
};
static const SectionTone SPICCATO_TONE = {
    4, 10.0f, 0.25f, 0.8f, 0.018f, 0.5f, 0.0f, 0.05f, 9.0f, 12.0f, 0.05f, 3500.0f, 0.7f, 2.2f, 0.0f, 0.0f,
    0.8f, 1500.0f, 0.1f,
};
static const SectionTone HORNS_TONE = {
    4, 9.0f, 0.3f, 1.0f, 0.08f, 0.25f, 0.012f, 0.07f, 4.0f, 4.0f, 0.12f, 2800.0f, 0.7f, 2.4f, 0.0012f, 0.35f,
    0.10f, 900.0f, 0.3f,
};
static const SectionTone LOW_BRASS_TONE = {
    3, 8.0f, 0.3f, 1.2f, 0.05f, 0.45f, 0.015f, 0.06f, 5.0f, 7.0f, 0.10f, 3200.0f, 0.9f, 3.2f, 0.0f, 0.0f,
    0.20f, 1000.0f, 0.3f,
};
static const SectionTone DRONE_TONE = {
    6, 16.0f, 1.0f, 2.0f, 0.9f, 0.0f, 0.0f, 0.05f, 5.0f, 0.0f, 0.5f, 1100.0f, 0.8f, 1.5f, 0.0f, 0.0f,
    0.05f, 500.0f, 0.3f,
};

// One sustained note of a section (see SectionTone), looping after tone.loopStart.
static Sample SectionNote(const SectionTone& tone, float midi, uint32_t seed, float& hz)
{
    Ensemble players(midi, tone.players, tone.detuneCents, tone.loopSeconds);
    hz = players.Pitch();
    int frames = Frames(tone.loopStart + tone.loopSeconds);
    std::vector<float> out(frames);
    Svf filter;
    Biquad noiseBand;
    noiseBand.SetBandpass(tone.noiseHz, 1.2f, RATE);
    Rng rng(seed);
    int attackFrames = Frames(tone.attack) > 0 ? Frames(tone.attack) : 1;
    float swellFall = FastExp(-1.0f / (tone.swellTime * RATE));
    float noiseFall = FastExp(-1.0f / (0.05f * RATE));
    float noiseFloor = tone.noise * 0.12f;
    float noiseLevel = tone.noise;
    float swell = 0.0f;
    for (int i = 0; i < frames; ++i) {
        bool attacking = i < attackFrames;
        float rise = attacking ? (float)i / (float)attackFrames : 1.0f;
        if (attacking)
            swell = rise;
        else
            swell *= swellFall;

        // Pitch (scoop, vibrato) and the filter move slowly: they are set every 16 frames.
        if ((i & 15) == 0) {
            float t = Time(i);
            float scoop = t < tone.scoopTime ? 1.0f - tone.scoop * (1.0f - t / tone.scoopTime) : 1.0f;
            float depth = t < tone.vibratoDelay ? 0.0f : tone.vibrato * fminf(1.0f, (t - tone.vibratoDelay) / 0.3f);
            players.Steer(t, scoop, depth);
            filter.Set(fminf(hz * (tone.cutoff + tone.cutoffAttack * swell), tone.cutoffMax), tone.resonance, RATE);
        }
        float sum = players.Next();

        // The added fundamental is in phase with the sawtooths' (a rising sawtooth's fundamental is -sin).
        filter.Process(sum - tone.sine * Sine(players.FundamentalPhase()));
        float shape = rise * rise * (3.0f - 2.0f * rise);
        float level = shape * (1.0f + (attacking ? 0.0f : tone.bite * swell));
        float noise = noiseBand.Process(rng.Bipolar()) * noiseLevel;
        noiseLevel = noiseFloor + (noiseLevel - noiseFloor) * noiseFall;
        out[i] = (SoftClip((filter.low + 0.25f * filter.band) * tone.drive) + noise) * level;
    }
    if (players.Detuned())
        SteadyLevel(out, Frames(tone.attack + 0.1f), 0.75f);
    return MakeSustainSample(out, tone.loopStart, tone.loopSeconds);
}

// The choir's vowel: an "oh" of a big male chest, three formants (Hz, bandwidth Hz, level).
constexpr int CHOIR_FORMANTS = 3;
constexpr float CHOIR_FORMANT_HZ[CHOIR_FORMANTS] = {420.0f, 760.0f, 2450.0f};
constexpr float CHOIR_FORMANT_WIDTH[CHOIR_FORMANTS] = {70.0f, 90.0f, 160.0f};
constexpr float CHOIR_FORMANT_GAIN[CHOIR_FORMANTS] = {1.0f, 0.55f, 0.12f};

// Choir loop: attack before the loop, the loop itself.
constexpr float CHOIR_LOOP_START = 0.7f;
constexpr float CHOIR_LOOP_SECONDS = 1.6f;

// A low male choir on "oh": six singers a few cents apart with a slow, wide vibrato, through the vowel's formants,
// with breath in the same formants and a soft swell at the start.
static Sample ChoirNote(float midi, uint32_t seed, float& hz)
{
    Ensemble singers(midi, 6, 14.0f, CHOIR_LOOP_SECONDS);
    hz = singers.Pitch();
    int frames = Frames(CHOIR_LOOP_START + CHOIR_LOOP_SECONDS);
    std::vector<float> out(frames);
    Biquad formants[CHOIR_FORMANTS];
    for (int f = 0; f < CHOIR_FORMANTS; ++f)
        formants[f].SetBandpass(CHOIR_FORMANT_HZ[f], CHOIR_FORMANT_HZ[f] / CHOIR_FORMANT_WIDTH[f], RATE);
    OnePole tilt;
    tilt.SetCutoff(900.0f, RATE);
    Rng rng(seed);
    int attackFrames = Frames(0.45f);
    for (int i = 0; i < frames; ++i) {
        if ((i & 15) == 0) {
            float t = Time(i);
            float depth = 0.0045f * fminf(1.0f, t / 0.6f);
            singers.Steer(t, 1.0f, depth);
        }
        float source = tilt.Lowpass(singers.Next()) + 0.08f * rng.Bipolar();
        float voiced = 0.0f;
        for (int f = 0; f < CHOIR_FORMANTS; ++f)
            voiced += formants[f].Process(source) * CHOIR_FORMANT_GAIN[f];
        float rise = i < attackFrames ? (float)i / (float)attackFrames : 1.0f;
        out[i] = voiced * rise * rise * (3.0f - 2.0f * rise);
    }
    if (singers.Detuned())
        SteadyLevel(out, attackFrames, 0.7f);
    return MakeSustainSample(out, CHOIR_LOOP_START, CHOIR_LOOP_SECONDS);
}

static Sample RenderNote(Instrument instrument, int root, float& hz)
{
    uint32_t seed = (uint32_t)root * 13u + (uint32_t)instrument * 101u + 1u;
    switch (instrument) {
    case CELLOS:
        return SectionNote(CELLOS_TONE, (float)root, seed, hz);
    case SPICCATO:
        return SectionNote(SPICCATO_TONE, (float)root, seed, hz);
    case HORNS:
        return SectionNote(HORNS_TONE, (float)root, seed, hz);
    case LOW_BRASS:
        return SectionNote(LOW_BRASS_TONE, (float)root, seed, hz);
    case CHOIR:
        return ChoirNote((float)root, seed, hz);
    default:
        return SectionNote(DRONE_TONE, (float)root, seed, hz);
    }
}

static void BuildInstrument(Instrument instrument)
{
    const InstrumentStyle& style = INSTRUMENT_STYLES[instrument];
    MultiSample& multi = instruments[instrument];
    for (int r = 0; r < style.rootCount; ++r) {
        int root = style.lowestRoot + r * style.rootStep;
        float hz = 0.0f;
        multi.samples.push_back(RenderNote(instrument, root, hz));
        multi.hz.push_back(hz);
        multi.roots.push_back(root);
    }
}

// --- Percussion

enum Drum {
    TAIKO,          // the big drum: a deep, long body
    TAIKO_HIGH,     // a smaller drum of the same family, for the runs
    FRAME_DRUM,     // a large hand frame drum
    LOG_DRUM,       // a hollow log struck with a mallet (pitched)
    TOM,            // a war tom
    SNARE,          // a deep field drum, snares loose
    BOOM,           // a sub hit: the drop of a huge drum under everything
    IRON,           // a struck iron plate, low and inharmonic
    TAM_TAM,
    RISER,          // a swelling, rising rush of noise into the next bar
    BRAAM,          // a low brass blast, distorted, swelling and dying (pitched)
    DRUM_COUNT
};

// How a drum sits in the mix: level, pan, the fade when the next hit on its player cuts it, how many players take
// turns (so a run's hits ring into each other), and for a pitched one the note it is rendered at.
struct DrumStyle {
    float gain;
    float pan;
    float release;
    int players;
    float rootMidi;         // 0: unpitched
};

static const DrumStyle DRUM_STYLES[DRUM_COUNT] = {
    {0.95f, 0.00f, 0.15f, 2, 0.0f},       // TAIKO
    {1.15f, 0.30f, 0.10f, 1, 0.0f},       // TAIKO_HIGH
    {1.10f, -0.35f, 0.08f, 1, 0.0f},      // FRAME_DRUM
    {1.20f, 0.40f, 0.06f, 1, 57.0f},      // LOG_DRUM: rendered at A3
    {1.20f, -0.20f, 0.10f, 1, 0.0f},      // TOM
    {0.90f, 0.15f, 0.06f, 1, 0.0f},       // SNARE
    {0.70f, 0.00f, 0.40f, 1, 0.0f},       // BOOM
    {0.38f, -0.40f, 0.60f, 1, 0.0f},      // IRON
    {0.45f, 0.30f, 0.80f, 1, 0.0f},       // TAM_TAM
    {0.42f, 0.00f, 0.10f, 1, 0.0f},       // RISER
    {0.80f, 0.00f, 0.50f, 1, 38.0f},      // BRAAM: rendered at D2
};

// Length of the riser sample: it is started so that it ends on the next downbeat.
constexpr float RISER_SECONDS = 2.6f;

static Sample drums[DRUM_COUNT];

// Saturates a buffer (drive > 1 pushes it into the soft clip) and scales it back to its old peak.
static void Drive(std::vector<float>& buffer, float drive)
{
    float before = 0.0f;
    for (float v : buffer)
        before = fmaxf(before, fabsf(v));
    if (before <= 0.0f)
        return;
    float after = 0.0f;
    for (float& v : buffer) {
        v = SoftClip(v / before * drive);
        after = fmaxf(after, fabsf(v));
    }
    for (float& v : buffer)
        v *= before / after;
}

// Noise through a lowpass, shaped by attack and decay: the air a big drum pushes.
static std::vector<float> LowNoise(float seconds, float hz, float attack, float tau, uint32_t seed)
{
    std::vector<float> out(Frames(seconds));
    Rng rng(seed);
    Biquad low;
    low.SetLowpass(hz, 0.7f, RATE);
    Biquad low2;
    low2.SetLowpass(hz, 0.7f, RATE);
    EnvelopeAD env(attack, tau, RATE);
    for (float& v : out)
        v = low2.Process(low.Process(rng.Bipolar())) * env.Next();
    return out;
}

// A big barrel drum: a deep head whose pitch drops as the strike settles, the shell's ring, the air it pushes, the
// stick's blunt hit, a sub thump, driven a little so it sounds hit hard.
static std::vector<float> BarrelDrum(float hz, float seconds, float tau, uint32_t seed)
{
    const float ratios[5] = {1.0f, 1.52f, 1.98f, 2.47f, 2.95f};
    const float gains[5] = {1.0f, 0.45f, 0.35f, 0.18f, 0.12f};
    const float taus[5] = {tau, tau * 0.5f, tau * 0.33f, tau * 0.25f, tau * 0.2f};
    std::vector<float> out = Membrane(seconds, hz, ratios, gains, taus, 5, 0.10f, 0.05f, RATE);
    MixInto(out, Thump(0.5f, hz * 1.8f, hz * 0.85f, 0.06f, 0.001f, tau * 0.35f, RATE), 0, 0.9f);
    MixInto(out, LowNoise(0.4f, hz * 4.0f, 0.001f, 0.06f, seed), 0, 1.4f);
    MixInto(out, NoiseBurst(0.05f, hz * 9.0f, 1.1f, 0.0005f, 0.012f, seed + 1u, RATE), 0, 0.7f);
    MixInto(out, NoiseBurst(seconds, hz * 4.2f, 5.0f, 0.003f, tau * 0.4f, seed + 2u, RATE), 0, 0.5f);
    // The body a small speaker plays: a punch falling from six to three and a half times the head's pitch, the skin's
    // slap around 900 Hz and the stick's crack, so the drum drives the music even where its sub is lost.
    MixInto(out, Thump(0.3f, hz * 6.0f, hz * 3.5f, 0.03f, 0.001f, 0.07f, RATE), 0, 1.6f);
    MixInto(out, NoiseBurst(0.06f, 900.0f, 0.8f, 0.0005f, 0.018f, seed + 3u, RATE), 0, 1.6f);
    MixInto(out, NoiseBurst(0.012f, 2600.0f, 0.7f, 0.0002f, 0.003f, seed + 4u, RATE), 0, 0.7f);
    Drive(out, 2.4f);
    FadeEdges(out, 8, Frames(0.15f));
    return out;
}

static std::vector<float> FrameDrum(uint32_t seed)
{
    const float ratios[3] = {1.0f, 1.59f, 2.3f};
    const float gains[3] = {1.0f, 0.4f, 0.2f};
    const float taus[3] = {0.20f, 0.09f, 0.05f};
    std::vector<float> out = Membrane(0.6f, 105.0f, ratios, gains, taus, 3, 0.06f, 0.03f, RATE);
    MixInto(out, NoiseBurst(0.03f, 1600.0f, 0.9f, 0.0004f, 0.008f, seed, RATE), 0, 0.9f);
    MixInto(out, LowNoise(0.2f, 400.0f, 0.001f, 0.03f, seed + 1u), 0, 0.8f);
    FadeEdges(out, 8, Frames(0.08f));
    return out;
}

// A slit log drum: the wood's few modes, quickly damped, and the mallet's knock.
static std::vector<float> LogDrum(uint32_t seed)
{
    float hz = NoteHz(DRUM_STYLES[LOG_DRUM].rootMidi);
    const float ratios[3] = {1.0f, 2.02f, 3.4f};
    const float gains[3] = {1.0f, 0.3f, 0.12f};
    const float taus[3] = {0.16f, 0.05f, 0.025f};
    std::vector<float> out = Modes(0.5f, hz, ratios, gains, taus, 3, RATE);
    MixInto(out, NoiseBurst(0.02f, 900.0f, 1.2f, 0.0003f, 0.004f, seed, RATE), 0, 0.6f);
    MixInto(out, Thump(0.08f, hz * 0.7f, hz * 0.5f, 0.02f, 0.001f, 0.02f, RATE), 0, 0.4f);
    FadeEdges(out, 8, Frames(0.06f));
    return out;
}

static std::vector<float> WarTom(uint32_t seed)
{
    const float ratios[3] = {1.0f, 1.59f, 2.14f};
    const float gains[3] = {1.0f, 0.35f, 0.2f};
    const float taus[3] = {0.35f, 0.15f, 0.08f};
    std::vector<float> out = Membrane(0.8f, 82.0f, ratios, gains, taus, 3, 0.16f, 0.05f, RATE);
    MixInto(out, NoiseBurst(0.05f, 500.0f, 0.8f, 0.0005f, 0.018f, seed, RATE), 0, 1.3f);
    MixInto(out, NoiseBurst(0.02f, 1400.0f, 1.0f, 0.0003f, 0.006f, seed + 1u, RATE), 0, 0.5f);
    Drive(out, 1.4f);
    FadeEdges(out, 8, Frames(0.1f));
    return out;
}

// A deep field drum with slack snares: the shell's modes and a dark, short buzz.
static std::vector<float> FieldSnare(uint32_t seed)
{
    const float ratios[4] = {1.0f, 1.59f, 2.14f, 2.92f};
    const float gains[4] = {1.0f, 0.6f, 0.4f, 0.25f};
    const float taus[4] = {0.09f, 0.06f, 0.05f, 0.04f};
    std::vector<float> out = Membrane(0.45f, 150.0f, ratios, gains, taus, 4, 0.05f, 0.03f, RATE);
    std::vector<float> wires(Frames(0.45f));
    Rng noise(seed);
    Biquad high;
    high.SetHighpass(900.0f, 0.7f, RATE);
    Biquad band;
    band.SetBandpass(2200.0f, 0.5f, RATE);
    EnvelopeAD env(0.001f, 0.10f, RATE);
    for (float& v : wires)
        v = band.Process(high.Process(noise.Bipolar())) * env.Next();
    MixInto(out, wires, 0, 1.6f);
    FadeEdges(out, 8, Frames(0.08f));
    return out;
}

// The sub hit: a sine falling from 70 Hz to 27 Hz over half a second, its body of low air and a dull crack.
static std::vector<float> SubBoom(uint32_t seed)
{
    std::vector<float> out = Thump(3.0f, 70.0f, 27.0f, 0.5f, 0.002f, 0.9f, RATE);
    MixInto(out, LowNoise(2.5f, 180.0f, 0.002f, 0.5f, seed), 0, 1.6f);
    MixInto(out, NoiseBurst(0.05f, 1200.0f, 0.8f, 0.0005f, 0.01f, seed + 1u, RATE), 0, 0.25f);
    Drive(out, 1.8f);
    FadeEdges(out, 8, Frames(0.5f));
    return out;
}

// A struck iron plate: low inharmonic modes, the top ones damped fast so nothing rings high, under a lowpass.
static std::vector<float> IronPlate(uint32_t seed)
{
    const float ratios[7] = {1.0f, 1.41f, 2.17f, 2.93f, 3.61f, 4.4f, 5.3f};
    const float gains[7] = {1.0f, 0.8f, 0.65f, 0.45f, 0.3f, 0.2f, 0.12f};
    const float taus[7] = {2.4f, 1.9f, 1.3f, 0.8f, 0.5f, 0.3f, 0.2f};
    std::vector<float> out = Modes(3.0f, 98.0f, ratios, gains, taus, 7, RATE);
    MixInto(out, NoiseBurst(0.06f, 700.0f, 0.8f, 0.0005f, 0.02f, seed, RATE), 0, 1.0f);
    MixInto(out, Thump(0.3f, 120.0f, 60.0f, 0.05f, 0.001f, 0.08f, RATE), 0, 0.6f);
    Biquad low;
    low.SetLowpass(1800.0f, 0.6f, RATE);
    for (float& v : out)
        v = low.Process(v);
    FadeEdges(out, 8, Frames(0.6f));
    return out;
}

// Tam-tam: many low inharmonic modes and a dark shimmer that blooms after the stroke.
static std::vector<float> TamTam()
{
    const float ratios[10] = {1.0f, 1.47f, 1.92f, 2.41f, 2.77f, 3.31f, 3.9f, 4.62f, 5.4f, 6.3f};
    const float gains[10] = {1.0f, 0.8f, 0.7f, 0.6f, 0.55f, 0.5f, 0.4f, 0.35f, 0.3f, 0.25f};
    const float taus[10] = {2.6f, 2.3f, 2.0f, 1.8f, 1.5f, 1.3f, 1.1f, 0.9f, 0.8f, 0.7f};
    std::vector<float> out = Modes(3.2f, 52.0f, ratios, gains, taus, 10, RATE);
    MixInto(out, NoiseBurst(3.2f, 700.0f, 0.8f, 0.5f, 1.1f, 10, RATE), 0, 3.0f);
    MixInto(out, NoiseBurst(3.2f, 1700.0f, 1.2f, 0.7f, 0.9f, 12, RATE), 0, 1.0f);
    MixInto(out, Thump(0.2f, 90.0f, 50.0f, 0.05f, 0.002f, 0.06f, RATE), 0, 0.6f);
    FadeEdges(out, 8, Frames(0.7f));
    return out;
}

// A riser: noise through a bandpass sweeping up from 150 Hz to 2.2 kHz, swelling, over a low rumble that rises
// with it; it is cut short at the end (the downbeat's hit takes over).
static std::vector<float> Riser(uint32_t seed)
{
    int frames = Frames(RISER_SECONDS);
    std::vector<float> out(frames);
    Rng rng(seed);
    Svf band;
    Svf low;
    for (int i = 0; i < frames; ++i) {
        float k = (float)i / (float)frames;
        if ((i & 15) == 0) {
            band.Set(150.0f * FastExp(k * 2.68f), 1.6f, RATE);
            low.Set(60.0f + 140.0f * k, 0.9f, RATE);
        }
        float white = rng.Bipolar();
        band.Process(white);
        low.Process(white);
        float swell = k * k * k;
        out[i] = (band.band * 0.9f + low.low * 1.8f) * swell;
    }
    FadeEdges(out, 64, Frames(0.03f));
    return out;
}

// A braam: three groups of detuned sawtooths (the root, an octave and a fifth up) as massed low brass, a lowpass
// that tears open over half a second and closes again, driven hard, a sub sine under it, swelling and dying away.
static std::vector<float> Braam(uint32_t seed)
{
    float root = DRUM_STYLES[BRAAM].rootMidi;
    constexpr int GROUPS = 3;
    const float intervals[GROUPS] = {0.0f, 12.0f, 19.0f};
    const float levels[GROUPS] = {1.0f, 0.7f, 0.45f};
    int frames = Frames(3.6f);
    std::vector<float> out(frames);
    SawOsc saws[GROUPS][4];
    float increments[GROUPS][4];
    Rng rng(seed);
    for (int g = 0; g < GROUPS; ++g) {
        for (int p = 0; p < 4; ++p) {
            float cents = (float)p * 9.0f - 13.5f;
            increments[g][p] = NoteHz(root + intervals[g] + cents / 100.0f) / RATE;
            saws[g][p].phase = rng.Float();
        }
    }
    float subPhase = 0.0f;
    float subIncrement = NoteHz(root - 12.0f) / RATE;
    Svf filter;
    for (int i = 0; i < frames; ++i) {
        float t = Time(i);
        if ((i & 15) == 0) {
            float open = t < 0.5f ? t / 0.5f : FastExp(-(t - 0.5f) / 0.9f);
            filter.Set(180.0f + 1500.0f * open, 1.1f, RATE);
        }
        float sum = 0.0f;
        for (int g = 0; g < GROUPS; ++g) {
            for (int p = 0; p < 4; ++p)
                sum += saws[g][p].Next(increments[g][p]) * levels[g] * 0.25f;
        }
        filter.Process(sum);
        subPhase += subIncrement;
        float swell = t < 0.18f ? t / 0.18f : FastExp(-(t - 0.18f) / 1.3f);
        out[i] = (SoftClip(filter.low * 3.5f) + 0.6f * Sine(subPhase)) * swell;
    }
    FadeEdges(out, 16, Frames(0.4f));
    return out;
}

// A drum's sample, cut where its tail has fallen 50 dB below its peak (the reverb carries it on from there, and a
// voice that has ended costs the mixer nothing).
static Sample DrumSample(std::vector<float> buffer)
{
    float peak = 0.0f;
    for (float v : buffer)
        peak = fmaxf(peak, fabsf(v));
    size_t end = buffer.size();
    while (end > 1 && fabsf(buffer[end - 1]) < peak * 0.003f)
        --end;
    buffer.resize(end);
    FadeEdges(buffer, 0, Frames(0.03f));
    return MakeSample(buffer, MUSIC_RATE, NOTE_PEAK);
}

static void BuildDrums()
{
    drums[TAIKO] = DrumSample(BarrelDrum(48.0f, 2.2f, 0.85f, 1));
    drums[TAIKO_HIGH] = DrumSample(BarrelDrum(96.0f, 1.2f, 0.4f, 2));
    drums[FRAME_DRUM] = DrumSample(FrameDrum(3));
    drums[LOG_DRUM] = DrumSample(LogDrum(4));
    drums[TOM] = DrumSample(WarTom(5));
    drums[SNARE] = DrumSample(FieldSnare(6));
    drums[BOOM] = DrumSample(SubBoom(7));
    drums[IRON] = DrumSample(IronPlate(8));
    drums[TAM_TAM] = DrumSample(TamTam());
    drums[RISER] = MakeSample(Riser(9), MUSIC_RATE, NOTE_PEAK);
    drums[BRAAM] = DrumSample(Braam(10));
}

// --- Chords

// A chord: root pitch class and intervals above it.
struct Chord {
    int root = 0;
    int count = 0;
    int tones[5] = {};
};

// A chord over a span of the song, in eighths.
struct ChordSpan {
    float start;
    float end;
    Chord chord;
};

struct ChordQuality {
    const char* name;
    int count;
    int tones[5];
};

static const ChordQuality CHORD_QUALITIES[] = {
    {"", 3, {0, 4, 7}},
    {"5", 2, {0, 7}},
    {"sus4", 3, {0, 5, 7}},
    {"6", 4, {0, 4, 7, 9}},
    {"7", 4, {0, 4, 7, 10}},
    {"maj7", 4, {0, 4, 7, 11}},
    {"m", 3, {0, 3, 7}},
    {"m6", 4, {0, 3, 7, 9}},
    {"m7", 4, {0, 3, 7, 10}},
    {"mM7", 4, {0, 3, 7, 11}},
    {"m7b5", 4, {0, 3, 6, 10}},
    {"dim", 4, {0, 3, 6, 9}},
    {"aug", 3, {0, 4, 8}},
    {"b2", 3, {0, 1, 7}},
    {"mb2", 4, {0, 1, 3, 7}},
};

// Pitch class of a note letter (either case), or -1.
static int LetterPitch(char c)
{
    constexpr int PITCHES[7] = {9, 11, 0, 2, 4, 5, 7};
    if (c >= 'a' && c <= 'g')
        return PITCHES[c - 'a'];
    if (c >= 'A' && c <= 'G')
        return PITCHES[c - 'A'];
    return -1;
}

// Problems found while compiling the tracks.
static char dataErrors[512];

static void ReportError(const char* what, const char* where)
{
    size_t used = strlen(dataErrors);
    snprintf(dataErrors + used, sizeof(dataErrors) - used, "%s: %s\n", where, what);
}

// Parses a chord symbol ("Dm", "Bb", "Asus4") of `length` characters.
static bool ParseChord(const char* text, int length, Chord& chord)
{
    int root = LetterPitch(text[0]);
    if (root < 0)
        return false;
    int i = 1;
    if (i < length && text[i] == '#') {
        ++root;
        ++i;
    } else if (i < length && text[i] == 'b') {
        --root;
        ++i;
    }
    chord.root = (root + 12) % 12;
    for (const ChordQuality& quality : CHORD_QUALITIES) {
        if ((int)strlen(quality.name) == length - i && strncmp(quality.name, text + i, length - i) == 0) {
            chord.count = quality.count;
            for (int t = 0; t < quality.count; ++t)
                chord.tones[t] = quality.tones[t];
            return true;
        }
    }
    return false;
}

// Parses "Dm | Bb C | ..." into spans; returns the number of bars.
static int ParseChords(const char* text, std::vector<ChordSpan>& spans, const char* trackName)
{
    int bar = 0;
    const char* p = text;
    while (*p) {
        const char* barEnd = strchr(p, '|');
        if (!barEnd)
            barEnd = p + strlen(p);
        Chord chords[4];
        int count = 0;
        const char* q = p;
        while (q < barEnd) {
            while (q < barEnd && *q == ' ')
                ++q;
            const char* start = q;
            while (q < barEnd && *q != ' ')
                ++q;
            if (q > start && count < 4) {
                if (ParseChord(start, (int)(q - start), chords[count]))
                    ++count;
                else
                    ReportError("bad chord symbol", trackName);
            }
        }
        for (int c = 0; c < count; ++c) {
            float length = 8.0f / (float)count;
            spans.push_back({(float)bar * 8.0f + length * (float)c, (float)bar * 8.0f + length * (float)(c + 1),
                             chords[c]});
        }
        if (count > 0)
            ++bar;
        p = *barEnd ? barEnd + 1 : barEnd;
    }
    return bar;
}

// The chord sounding at an eighth position.
static const Chord& ChordAt(const std::vector<ChordSpan>& spans, float eighth)
{
    for (const ChordSpan& span : spans) {
        if (eighth < span.end)
            return span.chord;
    }
    return spans.back().chord;
}

// The pitch with pitch class `pc` in [near - 6, near + 5].
static int NearestPitch(int pc, int near)
{
    int low = near - 6;
    return low + ((pc - low) % 12 + 12) % 12;
}

// A close-position voicing of up to maxNotes notes, its average pitch nearest `center`. With more chord tones than
// maxNotes the root is left out (the bass has it). Returns the number of notes written to `notes`.
static int Voice(const Chord& chord, int center, int maxNotes, int* notes)
{
    int pcs[5];
    int count = 0;
    int first = chord.count > maxNotes ? 1 : 0;
    for (int t = first; t < chord.count && count < maxNotes; ++t)
        pcs[count++] = (chord.root + chord.tones[t]) % 12;
    float bestDistance = 1e9f;
    for (int low = center - 8; low <= center + 4; ++low) {
        int candidate[5];
        float sum = 0.0f;
        for (int n = 0; n < count; ++n) {
            int note = low + ((pcs[n] - low) % 12 + 12) % 12;
            candidate[n] = note;
            sum += (float)note;
        }
        float distance = fabsf(sum / (float)count - (float)center);
        if (distance < bestDistance) {
            bestDistance = distance;
            for (int n = 0; n < count; ++n)
                notes[n] = candidate[n];
        }
    }
    for (int i = 1; i < count; ++i) {
        for (int j = i; j > 0 && notes[j] < notes[j - 1]; --j)
            std::swap(notes[j], notes[j - 1]);
    }
    return count;
}

// Expands a layer or ostinato pattern: '|' and spaces are dropped, and a bar that ends in "*N" is repeated N times.
static std::string ExpandPattern(const char* text)
{
    std::string out;
    const char* p = text;
    while (*p) {
        const char* end = strchr(p, '|');
        if (!end)
            end = p + strlen(p);
        std::string bar;
        int repeat = 1;
        for (const char* q = p; q < end; ++q) {
            if (*q == '*') {
                repeat = (int)strtol(q + 1, nullptr, 10);
                break;
            }
            if (*q != ' ')
                bar += *q;
        }
        for (int r = 0; r < repeat; ++r)
            out += bar;
        p = *end ? end + 1 : end;
    }
    return out;
}

// --- Track definitions

// The layers of a track: BASE always plays; ENGAGED comes in as enemies close in, HEAVY when the fight is at its
// worst (the mixer fades them with audio::SetCombatIntensity). Tracks that are not fights use BASE only.
constexpr uint8_t BASE = 0;
constexpr uint8_t ENGAGED = 1;
constexpr uint8_t HEAVY = 2;

enum class DrumPattern {
    BROOD,          // title: a slow heartbeat on the big drum, the iron plate, a riser into the statement
    BRIEF,          // briefing: log drums ticking like a clock, a low pulse, risers at the turns
    WAR,            // combat: the big drums' pulse, then toms and frame drums, then the whole battery
    SIEGE,          // boss: three-three-two on the big drums, sub booms, iron, then everything
    AFTERMATH,      // victory: slow strokes of the big drum, a boom and the tam-tam under the last chord
    LAMENT,         // defeat: a boom, the iron plate, two soft strokes and the tam-tam
};

// Most segments one part is written in.
constexpr int MAX_SEGMENTS = 8;

// A written line: segments of notation played one after the other (nullptr ends the list early), in a layer.
struct Part {
    Instrument instrument;
    float gain;
    uint8_t layer;
    const char* segments[MAX_SEGMENTS];
};

constexpr int MAX_PARTS = 4;

// Chords voiced from the chord symbols: stabs, held pads, or the bass root alone (notes 1).
struct ChordLayer {
    const char* pattern;
    Instrument instrument;
    int center;             // average pitch of the voicings
    int notes;
    float gain;
    uint8_t layer;
};

constexpr int MAX_LAYERS = 3;

// Notes per chord layer (its channels).
constexpr int LAYER_NOTES = 4;

// A bass figure on the chord tones (see the notation at the top of the file).
struct Ostinato {
    const char* pattern;    // nullptr: none
    Instrument instrument;
    int center;             // the chord roots are taken nearest this pitch
    float gain;
    uint8_t layer;
};

constexpr int MAX_OSTINATOS = 2;

struct TrackDef {
    const char* name;
    float bpm;
    const char* chords;
    int introBars;              // bars played once before the loop
    bool loops;
    Part parts[MAX_PARTS];
    int partCount;
    ChordLayer layers[MAX_LAYERS];
    int layerCount;
    Ostinato ostinatos[MAX_OSTINATOS];
    int ostinatoCount;
    DrumPattern drums;
};

// Channels of the song layout (see the sequencer in mixer.cpp: a new note on a channel releases the old one).
constexpr int PART_CHANNEL = 0;          // written parts: 0 .. 3
constexpr int LAYER_CHANNEL = 4;         // chord layers: 4 channels each, 4 .. 15
constexpr int OSTINATO_CHANNEL = 16;     // 16 and 17
constexpr int DRUM_CHANNEL = DRUM_CHANNEL_FIRST; // drums: a channel per player, 18 .. 29

constexpr char REST_2[] = "r:16 | ";
constexpr char REST_8[] = "r:64 | ";

// TITLE: D minor, 62 bpm, brooding. The drone and the iron plate, then the choir over a heartbeat on the big drum
// (A); the low horns' motto over the cellos and a slow pulse (B); the motto in the low brass with the horns above,
// the whole battery and the braams (C).
constexpr char TITLE_MOTTO[] =
    "d4:6 eb4:2 | d4:8 | f4:4 eb4:2 d4:2 | c4:8 | bb3:6 c4:2 | d4:4 c4:2 bb3:2 | a3:8 | a3:8 | ";
constexpr char TITLE_HORNS_HIGH[] = "f4:8 | f4:8 | d4:8 | eb4:8 | f4:8 | f4:8 | eb4:8 | e4:8 | ";

static const TrackDef TITLE_TRACK = {
    "title", 62.0f,
    "D5 | D5 | "
    "Dm | Dm | Bb | Bb | Gm | Gm | Eb | A5 | "
    "Dm | Eb | Dm | Eb | Bb | C5 | Ab | A5 | "
    "Dm | Bb | Gm | Eb | Dm | Bb | Ab | A5",
    2, true,
    {
        {DRONE, 1.0f, BASE, {"d2:16 | ", "d2:192 | "}},
        {HORNS, 0.9f, BASE, {REST_2, REST_8, TITLE_MOTTO, TITLE_HORNS_HIGH}},
        {LOW_BRASS, 1.0f, BASE, {REST_2, REST_8, REST_8, "T-12", TITLE_MOTTO}},
    },
    3,
    {
        {"........*2|L-------*8|........*8|L-------*8", CHOIR, 50, 3, 0.85f, BASE},
        {"........*2|........*8|L-------*8|L-------*8", CELLOS, 45, 3, 0.75f, BASE},
    },
    2,
    {
        {"................*2|................*8|0-0-0-0-0-0-0-0-*8|>0-000-0->0-000-0-*8", SPICCATO, 38, 0.7f, BASE},
    },
    1,
    DrumPattern::BROOD,
};

// BRIEFING: D minor, 80 bpm, tense. Log drums tick over a staccato pulse and the drone; the choir holds; in the
// second half the horns climb a step at a time.
static const TrackDef BRIEFING_TRACK = {
    "briefing", 80.0f,
    "Dm | Dm | Eb | Eb | Dm | Dm | Bb | A5 | "
    "Dm | Dm | Eb | Eb | Gm | Gm | Ab | A5",
    0, true,
    {
        {DRONE, 1.0f, BASE, {"d2:64 | ", "d2:64 | "}},
        {HORNS, 0.8f, BASE, {REST_8, "d3:16 | eb3:16 | d3:8 f3:8 | e3:16 | "}},
    },
    2,
    {
        {"L-------*16", CHOIR, 48, 3, 0.7f, BASE},
        {"........*8|L-------*8", CELLOS, 43, 3, 0.6f, BASE},
    },
    2,
    {
        {"0---0---0---0---*16", SPICCATO, 38, 0.75f, BASE},
    },
    1,
    DrumPattern::BRIEF,
};

// COMBAT: D minor with the Phrygian E-flat, 124 bpm. BASE: the drone, cello and choir pads, the horns' riff, an
// eighth-note pulse and the big drums (enough in the mid range to be heard over the engines); ENGAGED: a galloping
// three-three-two ostinato, toms and frame drums; HEAVY: the riff in the low brass an octave down, braams, booms and
// the whole battery.
constexpr char COMBAT_RIFF[] =
    "d4:3 d4:1 eb4:2 d4:2 | f4:3 eb4:1 d4:2 c4:2 | d4:6 r:2 | r:8 | "
    "d4:3 d4:1 eb4:2 d4:2 | f4:3 eb4:1 d4:2 bb3:2 | a3:8 | r:8 | ";
constexpr char COMBAT_RIFF_G[] =
    "g3:3 g3:1 ab3:2 g3:2 | bb3:3 ab3:1 g3:2 f3:2 | g3:6 r:2 | r:8 | "
    "g3:3 g3:1 ab3:2 g3:2 | bb3:3 ab3:1 g3:2 eb3:2 | d3:8 | r:8 | ";

static const TrackDef COMBAT_TRACK = {
    "combat", 124.0f,
    "Dm | Dm | Eb | Eb | Dm | Dm | Bb | A5 | "
    "Gm | Gm | Eb | Eb | Gm | Gm | Ab | A5 | "
    "Dm | Eb | Dm | Eb | Bb | C5 | Ab | A5 | "
    "Dm | Dm | Bb | Bb | Gm | Gm | Ab | A5",
    0, true,
    {
        {DRONE, 1.0f, BASE, {"d2:64 | ", "g2:64 | ", "d2:64 | ", "d2:64 | "}},
        {HORNS, 1.0f, BASE, {COMBAT_RIFF, REST_8, COMBAT_RIFF, REST_8}},
        {LOW_BRASS, 1.0f, HEAVY, {REST_8, COMBAT_RIFF_G, REST_8, "T-12", COMBAT_RIFF}},
    },
    3,
    {
        {"L-------*32", CELLOS, 48, 3, 0.7f, BASE},
        {"L-------*32", CHOIR, 52, 3, 0.75f, BASE},
    },
    2,
    {
        {">0-0-0-0-0-0-0-0-*32", SPICCATO, 38, 0.65f, BASE},
        {">000>000>08>000>002>01*32", SPICCATO, 38, 0.8f, ENGAGED},
    },
    2,
    DrumPattern::WAR,
};

// BOSS: D minor, Phrygian and Locrian turns, 96 bpm, the zeppelin. BASE: the drone, the choir and a slow motto in
// the low brass over three-three-two on the big drums and sub booms; ENGAGED: the galloping ostinato, horn stabs and
// toms; HEAVY: braams, a high choir and the whole battery.
constexpr char BOSS_MOTTO[] = "d3:12 eb3:4 | d3:16 | f3:8 eb3:8 | d3:16 | ";
constexpr char BOSS_MOTTO_LOW[] = "bb2:12 c3:4 | db3:16 | g2:12 ab2:4 | a2:16 | ";

static const TrackDef BOSS_TRACK = {
    "boss", 96.0f,
    "Dm | Dm | Eb | Eb | Dm | Dm | Ab | Ab | "
    "Bbm | Bbm | Gm | Gm | Eb | Eb | A5 | A5 | "
    "Dmb2 | Eb | Dmb2 | Eb | Bbm | Ab | Gm | A5 | "
    "Dm | Dm | Eb | Eb | Ab | Ab | A5 | A5",
    0, true,
    {
        {DRONE, 1.0f, BASE, {"d2:64 | ", "bb1:64 | ", "d2:64 | ", "d2:64 | "}},
        {LOW_BRASS, 1.0f, BASE, {BOSS_MOTTO, BOSS_MOTTO_LOW, BOSS_MOTTO, BOSS_MOTTO}},
    },
    2,
    {
        {"L-------*32", CHOIR, 48, 3, 0.75f, BASE},
        {"X..x..x.*32", HORNS, 55, 3, 0.7f, ENGAGED},
        {"L-------*32", CHOIR, 57, 3, 0.55f, HEAVY},
    },
    3,
    {
        {">000>000>00>000>000>00*32", SPICCATO, 38, 0.8f, ENGAGED},
    },
    1,
    DrumPattern::SIEGE,
};

// VICTORY: no triumph, a weary, solemn close at 58 bpm: the horns sink over the choir and the low brass, the big
// drum strikes slowly, and an open fifth on D rings out.
static const TrackDef VICTORY_TRACK = {
    "victory", 58.0f,
    "Dm | Bb | D5",
    0, false,
    {
        {HORNS, 0.9f, BASE, {"a3:4 f3:4 | f3:4 d3:4 | d3:8_ | "}},
        {DRONE, 0.9f, BASE, {"d2:24_ | "}},
    },
    2,
    {
        {"L---L---|L-------|L-------", CHOIR, 50, 3, 0.8f, BASE},
        {"L-------|L-------|L-------", LOW_BRASS, 38, 1, 0.8f, BASE},
    },
    2,
    {},
    0,
    DrumPattern::AFTERMATH,
};

// DEFEAT: 54 bpm, the cellos fall a phrase over the choir and the drone; a boom, the iron plate and the tam-tam.
static const TrackDef DEFEAT_TRACK = {
    "defeat", 54.0f,
    "Dm | Gm | Eb | D5",
    0, false,
    {
        {CELLOS, 1.0f, BASE, {"a3:8 | g3:4 bb3:4 | g3:4 f3:2 eb3:2 | d3:8_ | "}},
        {DRONE, 1.0f, BASE, {"d2:32_ | "}},
    },
    2,
    {
        {"L-------|L-------|L-------|L-------", CHOIR, 48, 3, 0.75f, BASE},
    },
    1,
    {},
    0,
    DrumPattern::LAMENT,
};

// --- Compiling

// The compiled tracks, indexed by Music.
constexpr int SONG_COUNT = (int)Music::DEFEAT + 1;
static Song songs[SONG_COUNT];

// What the compiler of one track needs; `turns` counts the hits of each drum, so its players take turns.
struct TrackBuilder {
    const TrackDef* def;
    Song* song;
    std::vector<ChordSpan> chords;
    int bars;
    Rng rng;
    int turns[DRUM_COUNT];
};

// Tick of an eighth position.
static uint32_t EighthTick(float eighth)
{
    return (uint32_t)RoundToInt(eighth * (float)(TICKS_PER_BEAT / 2));
}

// Ticks in a bar and in a sixteenth.
constexpr uint32_t BAR_TICKS = 4 * TICKS_PER_BEAT;
constexpr uint32_t SIXTEENTH = TICKS_PER_BEAT / 4;
constexpr uint32_t EIGHTH = TICKS_PER_BEAT / 2;

// Fade of a note marked to ring out (seconds).
constexpr float RING_OUT = 2.5f;

// Level of the whole orchestra under the effects (the mixer's music volume comes on top).
constexpr float MUSIC_LEVEL = 0.50f;

// Output-frame fade length for a time in seconds.
static uint32_t ReleaseFrames(float seconds)
{
    return (uint32_t)(seconds * (float)MIX_RATE);
}

// Adds an event playing `sample` (rendered at sampleHz) at `hz`.
static void AddEvent(TrackBuilder& b, uint32_t tick, uint32_t lengthTicks, int channel, const Sample* sample,
                     float sampleHz, float hz, float gain, float pan, float release, uint8_t layer, uint8_t stem)
{
    float angle = (pan + 1.0f) * 0.25f * 3.14159265f;
    float g = fminf(gain * MUSIC_LEVEL, 1.0f) * 32767.0f;
    NoteEvent e;
    e.tick = tick;
    e.lengthTicks = lengthTicks;
    e.sample = sample;
    e.step = (uint32_t)RoundToInt((float)sample->rate / (float)MIX_RATE * hz / sampleHz * 65536.0f);
    e.gainL = (uint16_t)RoundToInt(fminf(g * cosf(angle) * 1.41421356f, 32767.0f));
    e.gainR = (uint16_t)RoundToInt(fminf(g * sinf(angle) * 1.41421356f, 32767.0f));
    e.releaseFrames = ReleaseFrames(release);
    e.channel = (uint8_t)channel;
    e.layer = layer;
    e.stem = stem;
    b.song->events.push_back(e);
}

// Adds a note of an instrument (MIDI pitch) from eighth `start` for `eighths`, gate as a fraction of the length.
static void AddNote(TrackBuilder& b, Instrument instrument, int channel, int midi, float start, float eighths,
                    float gate, float velocity, uint8_t layer, bool ringOut = false)
{
    const InstrumentStyle& style = INSTRUMENT_STYLES[instrument];
    const MultiSample& multi = instruments[instrument];
    int best = 0;
    for (int r = 1; r < (int)multi.roots.size(); ++r) {
        if (abs(multi.roots[r] - midi) < abs(multi.roots[best] - midi))
            best = r;
    }
    uint32_t tick = EighthTick(start);
    uint32_t end = EighthTick(start + eighths);
    uint32_t length = (uint32_t)fmaxf(1.0f, (float)(end - tick) * gate);
    AddEvent(b, tick, length, channel, &multi.samples[best], multi.hz[best], NoteHz((float)midi),
             style.gain * velocity, style.pan, ringOut ? RING_OUT : style.release, layer, (uint8_t)instrument);
}

// The first channel of a drum's players.
static int DrumChannel(Drum drum)
{
    int channel = DRUM_CHANNEL;
    for (int d = 0; d < (int)drum; ++d)
        channel += DRUM_STYLES[d].players;
    return channel;
}

// Adds a drum hit; a pitched drum (LOG_DRUM, BRAAM) plays MIDI note `midi`. Players of a drum take turns and stand
// a little apart, so a run rings and spreads.
static void AddDrum(TrackBuilder& b, uint32_t tick, Drum drum, float gain, uint8_t layer, float midi = 0.0f)
{
    const DrumStyle& style = DRUM_STYLES[drum];
    bool pitched = style.rootMidi > 0.0f;
    float hz = pitched ? NoteHz(midi) : 1.0f;
    float sampleHz = pitched ? NoteHz(style.rootMidi) : 1.0f;
    float human = 1.0f + 0.08f * b.rng.Bipolar();
    int player = b.turns[drum]++ % style.players;
    float pan = Clamp(style.pan + (player == 0 ? -0.12f : 0.12f) * (float)(style.players - 1), -1.0f, 1.0f);
    AddEvent(b, tick, 0, DrumChannel(drum) + player, &drums[drum], sampleHz, hz, style.gain * gain * human, pan,
             style.release, layer, (uint8_t)((int)INSTRUMENT_COUNT + (int)drum));
}

// A roll: `count` strokes `spacing` ticks apart from `tick`, the level moving from `from` to `to`.
static void AddRoll(TrackBuilder& b, uint32_t tick, int count, uint32_t spacing, Drum drum, float from, float to,
                    uint8_t layer)
{
    for (int i = 0; i < count; ++i) {
        float k = count > 1 ? (float)i / (float)(count - 1) : 1.0f;
        AddDrum(b, tick + (uint32_t)i * spacing, drum, from + (to - from) * k, layer);
    }
}

// A riser that ends on tick `end` (the downbeat after it).
static void AddRiser(TrackBuilder& b, uint32_t end, float gain, uint8_t layer)
{
    uint32_t ticks = (uint32_t)(RISER_SECONDS * b.def->bpm / 60.0f * (float)TICKS_PER_BEAT);
    uint32_t start = end > ticks ? end - ticks : 0;
    AddDrum(b, start, RISER, gain, layer);
}

// Reads one token of a part. Returns false at the end of the text.
struct Token {
    bool rest;
    int midi;
    float eighths;
    float gate;
    float velocity;
    bool ringOut;
};

// Reads a decimal number ("2", "0.667") and moves p past it (nxdk's strtof is not implemented).
static float ParseNumber(const char*& p)
{
    float value = 0.0f;
    while (*p >= '0' && *p <= '9') {
        value = value * 10.0f + (float)(*p - '0');
        ++p;
    }
    if (*p != '.' || p[1] < '0' || p[1] > '9')
        return value;
    ++p;
    float scale = 0.1f;
    while (*p >= '0' && *p <= '9') {
        value += (float)(*p - '0') * scale;
        scale *= 0.1f;
        ++p;
    }
    return value;
}

static bool NextToken(const char*& p, Token& token, int& transpose, const char* trackName)
{
    for (;;) {
        while (*p == ' ' || *p == '|')
            ++p;
        if (*p == 0)
            return false;
        if (*p != 'T')
            break;
        transpose = (int)strtol(p + 1, const_cast<char**>(&p), 10);
    }
    token.rest = *p == 'r';
    token.midi = 0;
    if (token.rest) {
        ++p;
    } else {
        int pc = LetterPitch(*p);
        if (pc < 0) {
            ReportError("bad note", trackName);
            return false;
        }
        ++p;
        if (*p == '#') {
            ++pc;
            ++p;
        } else if (*p == 'b' && p[1] >= '0' && p[1] <= '9') {
            --pc;
            ++p;
        }
        int octave = *p - '0';
        ++p;
        token.midi = (octave + 1) * 12 + pc + transpose;
    }
    token.eighths = 1.0f;
    if (*p == ':') {
        ++p;
        token.eighths = ParseNumber(p);
    }
    token.gate = 0.88f;
    token.velocity = 1.0f;
    token.ringOut = false;
    while (*p == '.' || *p == '>' || *p == '~' || *p == '_') {
        if (*p == '.')
            token.gate = 0.45f;
        else if (*p == '>')
            token.velocity = 1.2f;
        else if (*p == '~')
            token.gate = 1.0f;
        else
            token.ringOut = true;
        ++p;
    }
    return true;
}

// Reports a pattern or part whose length (in eighths) does not match the chords.
static void CheckLength(TrackBuilder& b, float eighths, const char* what)
{
    if (fabsf(eighths - (float)b.bars * 8.0f) <= 0.01f)
        return;
    char message[96];
    snprintf(message, sizeof(message), "%s is %d/100 eighths, chords are %d", what, RoundToInt(eighths * 100.0f),
             b.bars * 8);
    ReportError(message, b.def->name);
}

static void CompilePart(TrackBuilder& b, const Part& part, int channel)
{
    Token token;
    int transpose = 0;
    float position = 0.0f;
    for (const char* segment : part.segments) {
        if (!segment)
            break;
        const char* p = segment;
        while (NextToken(p, token, transpose, b.def->name)) {
            if (!token.rest) {
                float velocity = part.gain * token.velocity * (1.0f + 0.04f * b.rng.Bipolar());
                AddNote(b, part.instrument, channel, token.midi, position, token.eighths, token.gate, velocity,
                        part.layer, token.ringOut);
            }
            position += token.eighths;
        }
    }
    CheckLength(b, position, "a part");
}

static void CompileLayer(TrackBuilder& b, const ChordLayer& layer, int channel)
{
    std::string pattern = ExpandPattern(layer.pattern);
    float position = 0.0f;
    for (size_t i = 0; i < pattern.size(); ++i) {
        char c = pattern[i];
        float length = 1.0f;
        float gate = 0.5f;
        float velocity = c == 'X' ? 1.15f : 0.85f;
        if (c == 'L') {
            while (i + 1 < pattern.size() && pattern[i + 1] == '-') {
                length += 1.0f;
                ++i;
            }
            gate = 0.97f;
            velocity = 0.75f;
        }
        if (c == 'x' || c == 'X' || c == 'L') {
            const Chord& chord = ChordAt(b.chords, position);
            int notes[5];
            int count = 1;
            if (layer.notes == 1)
                notes[0] = NearestPitch(chord.root, layer.center);
            else
                count = Voice(chord, layer.center, layer.notes, notes);
            bool last = !b.def->loops && c == 'L' && position + length >= (float)b.bars * 8.0f - 0.01f;
            for (int n = 0; n < count; ++n) {
                AddNote(b, layer.instrument, channel + n, notes[n], position, length, gate, velocity * layer.gain,
                        layer.layer, last);
            }
        }
        position += length;
    }
    CheckLength(b, position, "a chord layer");
}

static void CompileOstinato(TrackBuilder& b, const Ostinato& ostinato, int channel)
{
    std::string pattern = ExpandPattern(ostinato.pattern);
    float position = 0.0f;
    bool accent = false;
    for (size_t i = 0; i < pattern.size(); ++i) {
        char c = pattern[i];
        if (c == '>') {
            accent = true;
            continue;
        }
        float length = 0.5f;
        while (i + 1 < pattern.size() && pattern[i + 1] == '-') {
            length += 0.5f;
            ++i;
        }
        if ((c >= '0' && c <= '3') || c == '8') {
            const Chord& chord = ChordAt(b.chords, position);
            int root = NearestPitch(chord.root, ostinato.center);
            int tone = c == '8' ? 12 : chord.tones[std::min(c - '0', chord.count - 1)];
            float velocity = (accent ? 1.2f : 0.85f) * ostinato.gain * (1.0f + 0.05f * b.rng.Bipolar());
            AddNote(b, ostinato.instrument, channel, root + tone, position, length, 0.7f, velocity, ostinato.layer);
        }
        accent = false;
        position += length;
    }
    CheckLength(b, position, "an ostinato");
}

// The root of the chord at `eighth` plus `interval` semitones, as the MIDI note in [lowest, lowest + 11].
static float RootNear(TrackBuilder& b, float eighth, int interval, int lowest)
{
    int pc = (ChordAt(b.chords, eighth).root + interval) % 12;
    return (float)(lowest + ((pc - lowest) % 12 + 12) % 12);
}

// BROOD, one bar: the iron plate and a riser in the intro, a heartbeat on the big drum throughout, frame drums and
// high drums in the second section, the whole battery with booms and braams in the third.
static void BroodBar(TrackBuilder& b, int bar, uint32_t barTick, float braamRoot)
{
    int intro = b.def->introBars;
    if (bar < intro) {
        if (bar == 0) {
            AddDrum(b, barTick, IRON, 0.9f, BASE);
            AddDrum(b, barTick, BOOM, 0.6f, BASE);
            AddDrum(b, barTick, TAM_TAM, 0.5f, BASE);
        } else {
            AddRiser(b, barTick + BAR_TICKS, 0.6f, BASE);
        }
        return;
    }
    int section = (bar - intro) / 8;
    int phraseBar = (bar - intro) % 8;
    AddDrum(b, barTick, TAIKO, section == 2 ? 1.0f : 0.75f, BASE);
    AddDrum(b, barTick + 3 * SIXTEENTH, TAIKO, 0.45f, BASE);
    if (section == 0) {
        if (phraseBar == 0)
            AddDrum(b, barTick, TAM_TAM, 0.5f, BASE);
        if (phraseBar == 4)
            AddDrum(b, barTick, IRON, 0.4f, BASE);
        return;
    }
    if (section == 1) {
        AddDrum(b, barTick + TICKS_PER_BEAT + EIGHTH, FRAME_DRUM, 0.3f, BASE);
        AddDrum(b, barTick + 3 * TICKS_PER_BEAT + EIGHTH, FRAME_DRUM, 0.35f, BASE);
        AddDrum(b, barTick + 2 * TICKS_PER_BEAT, TAIKO_HIGH, 0.35f, BASE);
        if (phraseBar == 7) {
            AddRiser(b, barTick + BAR_TICKS, 0.7f, BASE);
            AddRoll(b, barTick + 3 * TICKS_PER_BEAT, 4, SIXTEENTH, TAIKO_HIGH, 0.3f, 0.6f, BASE);
        }
        return;
    }
    if (phraseBar == 0 || phraseBar == 4) {
        AddDrum(b, barTick, BOOM, 0.9f, BASE);
        AddDrum(b, barTick, BRAAM, 0.9f, BASE, braamRoot);
    }
    if (phraseBar == 0)
        AddDrum(b, barTick, TAM_TAM, 0.6f, BASE);
    AddDrum(b, barTick + 2 * TICKS_PER_BEAT, TAIKO, 0.85f, BASE);
    AddDrum(b, barTick + 2 * TICKS_PER_BEAT + 3 * SIXTEENTH, TAIKO, 0.45f, BASE);
    AddDrum(b, barTick + TICKS_PER_BEAT, TOM, 0.5f, BASE);
    AddDrum(b, barTick + 3 * TICKS_PER_BEAT, TOM, 0.5f, BASE);
    AddRoll(b, barTick + 3 * TICKS_PER_BEAT, 4, SIXTEENTH, TAIKO_HIGH, 0.3f, 0.6f, BASE);
    if (phraseBar == 6)
        AddDrum(b, barTick, IRON, 0.5f, BASE);
}

// BRIEF, one bar: log drums ticking in eighths on the root and fifth, frame drums on two and four, the big drum
// every other bar, the iron plate at each phrase, and a riser into the next.
static void BriefBar(TrackBuilder& b, int bar, uint32_t barTick)
{
    int phraseBar = bar % 8;
    float barEighth = (float)bar * 8.0f;
    for (uint32_t i = 0; i < 8; ++i) {
        float pitch = RootNear(b, barEighth + (float)i, i % 2 == 0 ? 0 : 7, i % 2 == 0 ? 48 : 43);
        AddDrum(b, barTick + i * EIGHTH, LOG_DRUM, i % 4 == 0 ? 0.55f : 0.3f, BASE, pitch);
    }
    AddDrum(b, barTick + TICKS_PER_BEAT, FRAME_DRUM, 0.35f, BASE);
    AddDrum(b, barTick + 3 * TICKS_PER_BEAT, FRAME_DRUM, 0.35f, BASE);
    if (bar % 2 == 0)
        AddDrum(b, barTick, TAIKO, 0.55f, BASE);
    if (bar >= 8) {
        AddDrum(b, barTick + 2 * TICKS_PER_BEAT, TAIKO, 0.4f, BASE);
        AddDrum(b, barTick + 15 * SIXTEENTH, TOM, 0.3f, BASE);
    }
    if (phraseBar == 0)
        AddDrum(b, barTick, IRON, 0.45f, BASE);
    if (phraseBar == 7)
        AddRiser(b, barTick + BAR_TICKS, 0.5f, BASE);
}

// WAR, one bar, in three layers (see COMBAT_TRACK).
static void WarBar(TrackBuilder& b, int bar, uint32_t barTick, float braamRoot)
{
    int phraseBar = bar % 8;
    bool fill = phraseBar == 7;
    float barEighth = (float)bar * 8.0f;

    // BASE: the big drums' pulse and soft log drums.
    AddDrum(b, barTick, TAIKO, 0.9f, BASE);
    AddDrum(b, barTick + 2 * TICKS_PER_BEAT, TAIKO, 0.7f, BASE);
    for (uint32_t i = 0; i < 8; ++i) {
        float pitch = RootNear(b, barEighth + (float)i, i % 2 == 0 ? 0 : 7, i % 2 == 0 ? 48 : 43);
        AddDrum(b, barTick + i * EIGHTH, LOG_DRUM, i % 2 == 0 ? 0.3f : 0.18f, BASE, pitch);
    }
    if (phraseBar == 0)
        AddDrum(b, barTick, TAM_TAM, 0.35f, BASE);

    // ENGAGED: toms in a broken sixteenth line, frame drums on two and four, a tom run and a riser into each phrase.
    constexpr uint32_t TOM_STEPS[6] = {0, 3, 6, 8, 11, 14};
    constexpr float TOM_GAINS[6] = {0.9f, 0.5f, 0.6f, 0.8f, 0.5f, 0.6f};
    for (int i = 0; i < 6; ++i) {
        if (fill && TOM_STEPS[i] >= 8)
            continue;
        AddDrum(b, barTick + TOM_STEPS[i] * SIXTEENTH, TOM, TOM_GAINS[i], ENGAGED);
    }
    AddDrum(b, barTick + 3 * SIXTEENTH, FRAME_DRUM, 0.2f, ENGAGED);
    AddDrum(b, barTick + 4 * SIXTEENTH, FRAME_DRUM, 0.6f, BASE);
    AddDrum(b, barTick + 12 * SIXTEENTH, FRAME_DRUM, 0.6f, BASE);
    AddDrum(b, barTick + 7 * SIXTEENTH, TAIKO_HIGH, 0.45f, ENGAGED);
    AddDrum(b, barTick + 15 * SIXTEENTH, TAIKO_HIGH, 0.45f, ENGAGED);
    if (fill) {
        for (uint32_t i = 0; i < 8; ++i)
            AddDrum(b, barTick + (8 + i) * SIXTEENTH, TOM, 0.55f + 0.05f * (float)i, ENGAGED);
        AddRiser(b, barTick + BAR_TICKS, 0.55f, ENGAGED);
    }

    // HEAVY: the big drums on the off-beats, booms, braams and the iron plate, the snare's backbeat and rolls.
    constexpr uint32_t TAIKO_STEPS[4] = {3, 6, 11, 14};
    constexpr float TAIKO_GAINS[4] = {0.6f, 0.75f, 0.6f, 0.7f};
    for (int i = 0; i < 4; ++i)
        AddDrum(b, barTick + TAIKO_STEPS[i] * SIXTEENTH, TAIKO, TAIKO_GAINS[i], HEAVY);
    if (phraseBar == 0) {
        AddDrum(b, barTick, BOOM, 0.9f, HEAVY);
        AddDrum(b, barTick, BRAAM, 0.85f, HEAVY, braamRoot);
        AddDrum(b, barTick, TAM_TAM, 0.5f, HEAVY);
    } else if (phraseBar == 4) {
        AddDrum(b, barTick, BOOM, 0.7f, HEAVY);
        AddDrum(b, barTick, IRON, 0.5f, HEAVY);
    }
    if (fill) {
        AddRoll(b, barTick + 2 * TICKS_PER_BEAT, 16, 3, SNARE, 0.2f, 0.7f, HEAVY);
    } else {
        AddDrum(b, barTick + TICKS_PER_BEAT, SNARE, 0.45f, HEAVY);
        AddDrum(b, barTick + 3 * TICKS_PER_BEAT, SNARE, 0.45f, HEAVY);
    }
}

// SIEGE, one bar, in three layers (see BOSS_TRACK).
static void SiegeBar(TrackBuilder& b, int bar, uint32_t barTick, float braamRoot)
{
    int phraseBar = bar % 8;
    bool fill = phraseBar == 7;

    // BASE: three-three-two on the big drums, a boom every other bar, the iron plate and the tam-tam.
    AddDrum(b, barTick, TAIKO, 0.95f, BASE);
    AddDrum(b, barTick + 3 * EIGHTH, TAIKO, 0.7f, BASE);
    AddDrum(b, barTick + 6 * EIGHTH, TAIKO, 0.8f, BASE);
    if (bar % 2 == 0)
        AddDrum(b, barTick, BOOM, 0.8f, BASE);
    if (phraseBar == 0 || phraseBar == 4)
        AddDrum(b, barTick, IRON, 0.45f, BASE);
    if (phraseBar == 0)
        AddDrum(b, barTick, TAM_TAM, 0.5f, BASE);

    // ENGAGED: toms, frame drums on two and four, runs on the high drums.
    constexpr uint32_t TOM_STEPS[4] = {2, 5, 10, 13};
    for (uint32_t step : TOM_STEPS)
        AddDrum(b, barTick + step * SIXTEENTH, TOM, 0.55f, ENGAGED);
    AddDrum(b, barTick + TICKS_PER_BEAT, FRAME_DRUM, 0.55f, ENGAGED);
    AddDrum(b, barTick + 3 * TICKS_PER_BEAT, FRAME_DRUM, 0.55f, ENGAGED);
    if (phraseBar == 3 || fill)
        AddRoll(b, barTick + 2 * TICKS_PER_BEAT, 8, SIXTEENTH, TAIKO_HIGH, 0.35f, 0.8f, ENGAGED);

    // HEAVY: braams, more big drums, the snare.
    if (phraseBar == 0 || phraseBar == 4)
        AddDrum(b, barTick, BRAAM, 0.9f, HEAVY, braamRoot);
    AddDrum(b, barTick + 11 * SIXTEENTH, TAIKO, 0.55f, HEAVY);
    AddDrum(b, barTick + 14 * SIXTEENTH, TAIKO, 0.6f, HEAVY);
    if (fill)
        AddRoll(b, barTick + 2 * TICKS_PER_BEAT, 16, 3, SNARE, 0.2f, 0.75f, HEAVY);
    else
        AddDrum(b, barTick + 3 * TICKS_PER_BEAT, SNARE, 0.4f, HEAVY);
}

// AFTERMATH, one bar of three: slow strokes of the big drum, then a boom and the tam-tam under the last chord.
static void AftermathBar(TrackBuilder& b, int bar, uint32_t barTick)
{
    if (bar == 0) {
        AddDrum(b, barTick, TAIKO, 0.9f, BASE);
        AddDrum(b, barTick + 2 * TICKS_PER_BEAT, TAIKO, 0.6f, BASE);
        AddDrum(b, barTick, IRON, 0.35f, BASE);
    } else if (bar == 1) {
        AddDrum(b, barTick, TAIKO, 0.75f, BASE);
        AddDrum(b, barTick + 2 * TICKS_PER_BEAT, TAIKO, 0.5f, BASE);
    } else {
        AddDrum(b, barTick, BOOM, 1.0f, BASE);
        AddDrum(b, barTick, TAIKO, 0.9f, BASE);
        AddDrum(b, barTick, TAM_TAM, 0.7f, BASE);
    }
}

// LAMENT, one bar of four: a boom and the iron plate, two soft strokes, then a boom and the tam-tam.
static void LamentBar(TrackBuilder& b, int bar, uint32_t barTick)
{
    if (bar == 0) {
        AddDrum(b, barTick, BOOM, 0.8f, BASE);
        AddDrum(b, barTick, IRON, 0.45f, BASE);
    } else if (bar < b.bars - 1) {
        AddDrum(b, barTick, TAIKO, 0.45f, BASE);
        if (bar == 2)
            AddDrum(b, barTick, IRON, 0.35f, BASE);
    } else {
        AddDrum(b, barTick, BOOM, 0.7f, BASE);
        AddDrum(b, barTick, TAM_TAM, 0.6f, BASE);
    }
}

static void CompileDrums(TrackBuilder& b)
{
    for (int bar = 0; bar < b.bars; ++bar) {
        uint32_t barTick = (uint32_t)bar * BAR_TICKS;
        float braamRoot = RootNear(b, (float)bar * 8.0f, 0, 33);
        switch (b.def->drums) {
        case DrumPattern::BROOD:
            BroodBar(b, bar, barTick, braamRoot);
            break;
        case DrumPattern::BRIEF:
            BriefBar(b, bar, barTick);
            break;
        case DrumPattern::WAR:
            WarBar(b, bar, barTick, braamRoot);
            break;
        case DrumPattern::SIEGE:
            SiegeBar(b, bar, barTick, braamRoot);
            break;
        case DrumPattern::AFTERMATH:
            AftermathBar(b, bar, barTick);
            break;
        case DrumPattern::LAMENT:
            LamentBar(b, bar, barTick);
            break;
        }
    }
}

static void CompileTrack(const TrackDef& def, Song& song, uint32_t seed)
{
    TrackBuilder b{&def, &song, {}, 0, Rng(seed), {}};
    b.bars = ParseChords(def.chords, b.chords, def.name);
    song.bpm = def.bpm;
    song.loops = def.loops;
    for (int p = 0; p < def.partCount; ++p)
        CompilePart(b, def.parts[p], PART_CHANNEL + p);
    for (int l = 0; l < def.layerCount; ++l)
        CompileLayer(b, def.layers[l], LAYER_CHANNEL + l * LAYER_NOTES);
    for (int o = 0; o < def.ostinatoCount; ++o)
        CompileOstinato(b, def.ostinatos[o], OSTINATO_CHANNEL + o);
    CompileDrums(b);
    std::stable_sort(song.events.begin(), song.events.end(), [](const NoteEvent& a, const NoteEvent& c) {
        return a.tick < c.tick;
    });
    song.lengthTicks = (uint32_t)b.bars * BAR_TICKS;
    song.loopTick = (uint32_t)def.introBars * BAR_TICKS;
    song.loopEvent = 0;
    while (song.loopEvent < song.events.size() && song.events[song.loopEvent].tick < song.loopTick)
        ++song.loopEvent;
}

// Which parts are built: the title set, then the rest; and which tracks the mixer may play (set last, after each
// track's notes and samples are complete).
static bool titleBuilt = false;
static bool restBuilt = false;
static std::atomic<bool> songReady[SONG_COUNT];

// The title needs every instrument and drum; the rest of the tracks only compile.
void BuildTitleMusic()
{
    if (titleBuilt)
        return;
    titleBuilt = true;
    dataErrors[0] = 0;
    for (int i = 0; i < INSTRUMENT_COUNT; ++i)
        BuildInstrument((Instrument)i);
    BuildDrums();
    CompileTrack(TITLE_TRACK, songs[(int)Music::TITLE], 1);
    songReady[(int)Music::TITLE].store(true, std::memory_order_release);
}

void BuildMusic()
{
    BuildTitleMusic();
    if (restBuilt)
        return;
    restBuilt = true;
    struct Compiled {
        const TrackDef* def;
        Music music;
    };
    const Compiled tracks[] = {
        {&BRIEFING_TRACK, Music::BRIEFING}, {&COMBAT_TRACK, Music::COMBAT}, {&BOSS_TRACK, Music::BOSS},
        {&VICTORY_TRACK, Music::VICTORY}, {&DEFEAT_TRACK, Music::DEFEAT},
    };
    uint32_t seed = 2;
    for (const Compiled& track : tracks) {
        CompileTrack(*track.def, songs[(int)track.music], seed++);
        songReady[(int)track.music].store(true, std::memory_order_release);
    }
}

bool SongReady(Music music)
{
    return music == Music::NONE || songReady[(int)music].load(std::memory_order_acquire);
}

const Song& GetSong(Music music)
{
    return songs[(int)music];
}

uint32_t MusicBankBytes()
{
    uint32_t bytes = 0;
    for (const MultiSample& multi : instruments) {
        for (const Sample& sample : multi.samples)
            bytes += SampleBytes(sample);
    }
    for (const Sample& sample : drums)
        bytes += SampleBytes(sample);
    return bytes;
}

const char* MusicStemName(int stem)
{
    static const char* const NAMES[MUSIC_STEMS] = {
        "cellos", "spiccato", "horns", "lowbrass", "choir", "drone", "taiko", "taikohigh", "frame", "log", "tom",
        "snare", "boom", "iron", "tamtam", "riser", "braam",
    };
    return stem >= 0 && stem < MUSIC_STEMS ? NAMES[stem] : "?";
}

const char* MusicDataErrors()
{
    return dataErrors;
}

} // namespace audio
