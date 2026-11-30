// The host audio device and its model of the APU's DSP chain (host_audio.h).
#include "host_audio.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <vector>

namespace audio {

namespace {

// The model's state: on or off, logging, the scene.
bool dspOn = true;
bool logging = false;
Scene scene = Scene::MENU;

constexpr float RATE = (float)MIX_RATE;
constexpr float PI_F = 3.14159265f;

// A millibel level as a linear gain.
float FromMillibels(float millibels)
{
    return powf(10.0f, millibels / 2000.0f);
}

// RBJ peaking equaliser.
struct Peak {
    float b0 = 1.0f;
    float b1 = 0.0f;
    float b2 = 0.0f;
    float a1 = 0.0f;
    float a2 = 0.0f;
    float x1[2] = {};
    float x2[2] = {};
    float y1[2] = {};
    float y2[2] = {};

    void Set(float center, float semitones, float gainDb)
    {
        float a = powf(10.0f, gainDb / 40.0f);
        float w = 2.0f * PI_F * center / RATE;
        float octaves = semitones / 12.0f;
        float alpha = sinf(w) * sinhf(logf(2.0f) / 2.0f * octaves * w / sinf(w));
        float a0 = 1.0f + alpha / a;
        b0 = (1.0f + alpha * a) / a0;
        b1 = -2.0f * cosf(w) / a0;
        b2 = (1.0f - alpha * a) / a0;
        a1 = -2.0f * cosf(w) / a0;
        a2 = (1.0f - alpha / a) / a0;
    }

    float Process(float x, int channel)
    {
        float y = b0 * x + b1 * x1[channel] + b2 * x2[channel] - a1 * y1[channel] - a2 * y2[channel];
        x2[channel] = x1[channel];
        x1[channel] = x;
        y2[channel] = y1[channel];
        y1[channel] = y;
        return y;
    }
};

// One-pole lowpass per channel.
struct Smooth {
    float coef = 1.0f;
    float y[2] = {};

    void Set(float hz)
    {
        coef = 1.0f - expf(-2.0f * PI_F * hz / RATE);
    }

    float Process(float x, int channel)
    {
        y[channel] += (x - y[channel]) * coef;
        return y[channel];
    }
};

// The reverb: early reflections (four taps per side), then an eight-line feedback delay network whose loop gains
// give the decay time and whose loop lowpass gives the high-frequency ratio.
class Reverb {
public:
    void Set(const SceneSpace& space)
    {
        constexpr float LENGTHS_MS[LINES] = {29.7f, 37.1f, 41.1f, 43.7f, 53.3f, 61.9f, 71.3f, 79.1f};
        float size = 0.6f + 0.4f * space.density / 100.0f;
        for (int k = 0; k < LINES; ++k) {
            lengths[k] = (int)(LENGTHS_MS[k] * size * RATE / 1000.0f);
            lines[k].assign((size_t)lengths[k], 0.0f);
            positions[k] = 0;
            feedback[k] = powf(10.0f, -3.0f * (float)lengths[k] / (space.decayTime * RATE));
        }
        damping.Set(1200.0f + 6000.0f * fminf(space.decayHfRatio, 1.0f) * fminf(space.decayHfRatio, 1.0f));
        inputTone.Set(1500.0f + 8000.0f * FromMillibels((float)space.roomHf));
        reflectionsGain = FromMillibels((float)(space.room + space.reflections));
        lateGain = FromMillibels((float)(space.room + space.reverb)) * 0.35f;
        reflectionsDelay = (int)(space.reflectionsDelay * RATE);
        lateDelay = reflectionsDelay + (int)(space.reverbDelay * RATE);
        diffusion = space.diffusion / 100.0f;
    }

    // Adds the reverb of one stereo input frame to `out`.
    void Process(float inL, float inR, float& outL, float& outR)
    {
        float in = inputTone.Process((inL + inR) * 0.5f, 0);
        history[historyPosition] = in;
        constexpr float TAPS[4] = {1.0f, 1.31f, 1.73f, 2.21f};
        float earlyL = 0.0f;
        float earlyR = 0.0f;
        for (int t = 0; t < 4; ++t) {
            int delay = (int)((float)reflectionsDelay * TAPS[t]);
            float tap = Read(delay) * (1.0f - 0.18f * (float)t);
            if (t % 2 == 0)
                earlyL += tap;
            else
                earlyR += tap;
        }
        float late = Read(lateDelay);
        float outs[LINES];
        float sum = 0.0f;
        for (int k = 0; k < LINES; ++k) {
            outs[k] = damping.Process(lines[k][(size_t)positions[k]], k % 2);
            sum += outs[k];
        }
        // Householder feedback: each line gets its own output minus a quarter of the sum, scaled by its decay.
        float mixAmount = 0.25f * (0.5f + 0.5f * diffusion);
        for (int k = 0; k < LINES; ++k) {
            float feed = (outs[k] - mixAmount * sum) * feedback[k] + late * (k % 2 == 0 ? 1.0f : -1.0f);
            lines[k][(size_t)positions[k]] = feed;
            if (++positions[k] >= lengths[k])
                positions[k] = 0;
        }
        outL += earlyL * reflectionsGain + (outs[0] + outs[2] + outs[4] + outs[6]) * lateGain;
        outR += earlyR * reflectionsGain + (outs[1] + outs[3] + outs[5] + outs[7]) * lateGain;
        historyPosition = (historyPosition + 1) % HISTORY;
    }

private:
    static constexpr int LINES = 8;
    static constexpr int HISTORY = MIX_RATE;

    float Read(int delay)
    {
        int at = historyPosition - delay;
        while (at < 0)
            at += HISTORY;
        return history[at];
    }

    std::vector<float> lines[LINES];
    int lengths[LINES] = {};
    int positions[LINES] = {};
    float feedback[LINES] = {};
    Smooth damping;
    Smooth inputTone;
    float reflectionsGain = 0.0f;
    float lateGain = 0.0f;
    int reflectionsDelay = 0;
    int lateDelay = 0;
    float diffusion = 1.0f;
    float history[HISTORY] = {};
    int historyPosition = 0;
};

// The echo after the reverb: each side delayed and fed back, the echoes swapping sides.
class Echo {
public:
    Echo()
        : left((size_t)(ECHO_LEFT_MS * RATE / 1000.0f), 0.0f), right((size_t)(ECHO_RIGHT_MS * RATE / 1000.0f), 0.0f)
    {
    }

    void Process(float& l, float& r)
    {
        float dl = left[leftPosition];
        float dr = right[rightPosition];
        float fb = ECHO_FEEDBACK / 100.0f;
        left[leftPosition] = l + dr * fb;
        right[rightPosition] = r + dl * fb;
        leftPosition = (leftPosition + 1) % left.size();
        rightPosition = (rightPosition + 1) % right.size();
        float wet = ECHO_WET / 100.0f;
        l = l * (1.0f - wet) + dl * wet;
        r = r * (1.0f - wet) + dr * wet;
    }

private:
    std::vector<float> left;
    std::vector<float> right;
    size_t leftPosition = 0;
    size_t rightPosition = 0;
};

// The compressor: a peak detector with attack and release, the level above the threshold divided by the ratio.
class Compressor {
public:
    float Gain(float level)
    {
        float coef = level > envelope ? attack : release;
        envelope += (level - envelope) * coef;
        float db = 20.0f * log10f(envelope + 1e-9f);
        float over = db - THRESHOLD;
        float reduction = over > 0.0f ? over * (1.0f - 1.0f / RATIO) : 0.0f;
        return powf(10.0f, (MAKEUP - reduction) / 20.0f);
    }

private:
    static constexpr float THRESHOLD = COMPRESSOR_THRESHOLD;
    static constexpr float RATIO = COMPRESSOR_RATIO;
    static constexpr float MAKEUP = COMPRESSOR_GAIN;
    float attack = 1.0f - expf(-1.0f / (COMPRESSOR_ATTACK / 1000.0f * RATE));
    float release = 1.0f - expf(-1.0f / (COMPRESSOR_RELEASE / 1000.0f * RATE));
    float envelope = 0.0f;
};

Reverb reverb;
Echo echo;
Compressor compressor;
Peak radioEq;
Peak masterEq;
Smooth radioPreLowpass;
Peak radioBand;
Smooth radioLowCut;
bool configured = false;

void Configure()
{
    reverb.Set(GetSceneSpace(scene));
    radioEq.Set(RADIO_EQ_HZ, RADIO_EQ_WIDTH, RADIO_EQ_GAIN);
    masterEq.Set(MASTER_EQ_HZ, MASTER_EQ_WIDTH, MASTER_EQ_GAIN);
    radioPreLowpass.Set(RADIO_LOWPASS);
    radioBand.Set(RADIO_BAND_HZ, 20.0f, 9.0f);
    radioLowCut.Set(300.0f);
    configured = true;
}

// The radio chain on one sample: lowpass, drive into a soft clip, the band, then the equaliser.
float Radio(float x, int channel)
{
    float lowpassed = radioPreLowpass.Process(x, channel);
    float thin = lowpassed - radioLowCut.Process(lowpassed, channel);
    float driven = tanhf(thin * 3.0f) * 0.35f;
    return radioEq.Process(radioBand.Process(driven, channel), channel);
}

// The buses of one render.
std::vector<int16_t> musicBus;
std::vector<int16_t> effectsBus;
std::vector<int16_t> radioBus;

} // namespace

bool DeviceOpen()
{
    return true;
}

// No threads here: the bank builds right where Init asks for it.
void DeviceRunInBackground(void (*work)())
{
    work();
}

void DeviceWaitForBackground()
{
    // Nothing runs in the background.
}

void DeviceLog(const char* text)
{
    if (logging)
        printf("  %s\n", text);
}

void DeviceStatus(char* text, int size)
{
    snprintf(text, (size_t)size, "host");
}

bool DevicePlayEffect(const PlayCommand& command)
{
    (void)command;
    return false;
}

void DeviceFadeOutEffects(float seconds)
{
    (void)seconds;
}

void DeviceSetEffectsVolume(float volume)
{
    (void)volume;
}

void DeviceEffectLevels(float& effects, float& calls)
{
    effects = 0.0f;
    calls = 0.0f;
}

void DeviceSetScene(Scene wanted)
{
    scene = wanted;
    configured = false;
}

void DeviceUpdate(float dt)
{
    (void)dt;
}

namespace host {

void SetDsp(bool on)
{
    dspOn = on;
}

void SetLogging(bool on)
{
    logging = on;
}

void Render(int16_t* out, int frames)
{
    if (!configured)
        Configure();
    musicBus.resize((size_t)frames * 2);
    effectsBus.resize((size_t)frames * 2);
    radioBus.resize((size_t)frames * 2);
    MixerRender(musicBus.data(), effectsBus.data(), radioBus.data(), frames);
    const SceneSpace& space = GetSceneSpace(scene);
    // The effects' average reverb send, and the radio submix's level against the calls' dry share (their sends
    // are two to four times their dry gains in audio.cpp).
    constexpr float EFFECTS_SEND = 0.25f;
    constexpr float RADIO_PROCESSED = 2.0f;
    for (int i = 0; i < frames; ++i) {
        float sides[2];
        float sends[2] = {0.0f, 0.0f};
        for (int c = 0; c < 2; ++c) {
            size_t at = (size_t)(2 * i + c);
            float music = (float)musicBus[at] / 32768.0f;
            float effects = (float)effectsBus[at] / 32768.0f;
            float radio = (float)radioBus[at] / 32768.0f;
            if (!dspOn) {
                sides[c] = music + effects + radio;
                continue;
            }
            float radioWet = Radio(radio, c) * RADIO_PROCESSED;
            sides[c] = music + effects + radio + radioWet;
            sends[c] = music * space.musicSend + effects * EFFECTS_SEND + radioWet * RADIO_REVERB;
        }
        // The APU's headroom and the voices' gain, as on the console (mixer.h).
        for (int c = 0; c < 2; ++c) {
            sides[c] *= APU_HEADROOM * VOICE_GAIN;
            sends[c] *= APU_HEADROOM * VOICE_GAIN;
        }
        if (dspOn) {
            float wetL = 0.0f;
            float wetR = 0.0f;
            reverb.Process(sends[0], sends[1], wetL, wetR);
            if (space.echo)
                echo.Process(wetL, wetR);
            sides[0] += wetL;
            sides[1] += wetR;
            for (int c = 0; c < 2; ++c)
                sides[c] = masterEq.Process(sides[c], c);
            float gain = compressor.Gain(fmaxf(fabsf(sides[0]), fabsf(sides[1])));
            sides[0] *= gain;
            sides[1] *= gain;
        }
        for (int c = 0; c < 2; ++c) {
            float v = sides[c] * 32767.0f;
            v = v > 32767.0f ? 32767.0f : (v < -32768.0f ? -32768.0f : v);
            out[2 * i + c] = (int16_t)v;
        }
    }
}

} // namespace host

} // namespace audio
