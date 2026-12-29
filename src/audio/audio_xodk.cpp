// The audio device on XODK (mixer.h's Device* functions), on the MCPX APU (xodk::audio::apu) and its GP DSP effects
// (<xodk/audio/effects.hpp>). docs/design.md §6 has the layout:
//
// - Effects play on hardware voices: every variant of every effect is given its own static mono voices at start-up
//   (its buffer submitted once), so playing one is a few register writes: pitch, speaker gains, the start delay in
//   the amplitude envelope, the send, the start. Most effects send to the reverb (more when far away); the apes'
//   calls and the radio squelch send to submix 1, the radio's distortion and equaliser.
// - The music and the engines are mixed in software (mixer.cpp) into two buses, each streamed through a stereo
//   voice that plays to the speakers and sends to the reverb (the music more, the engines a little). Every voice
//   keeps its direct sound, so a console or an emulator without the DSP's output still plays everything dry.
// - The reverb is the APU's I3DL2 reverb, set per scene; the master chain has a low-end equaliser and a compressor;
//   in the canyon an echo follows the reverb. The speaker mode is the console's (stereo, mono or matrix surround);
//   in surround, sounds behind go to the rear speakers.
//
// Without the DSP program the effects calls fail and nothing sends anywhere; xemu with "Use DSP" off runs the calls
// but plays only the voices' direct sound. Either way every voice is heard, dry. The stream callback, which runs in
// the APU's DPC, only counts the buffers that have played; a feeder thread at time-critical priority mixes the next
// buffer of each stream into each one that has played and queues it again. Calls into the APU come from the game
// thread and the feeder, under one lock (the driver's voice writes are a sequence of register writes that another
// thread must not interleave).
#include "audio/mixer.h"
#include "audio/synth.h"
#include "audio/sfx.h"

#include "platform/platform.h"

#include <SDL3/SDL.h>
#include <xodk.hpp>
#include <xodk/audio/effects.hpp>

#include <stdio.h>
#include <string.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace audio {

namespace {

namespace apu = xodk::audio::apu;

// --- Streams (the music and the engines)

// Two buffers of 32 ms each: one plays while the other waits in the APU's queue (64 ms from the mixer to the
// speakers).
constexpr int BUFFER_COUNT = 2;
constexpr int BUFFER_FRAMES = 1536;
constexpr int CHANNELS = 2;
constexpr uint32_t BUFFER_BYTES = BUFFER_FRAMES * CHANNELS * sizeof(int16_t);
// How often the feeder looks for played buffers.
constexpr auto FEEDER_POLL = std::chrono::milliseconds(2);

enum StreamIndex {
    MUSIC_STREAM,
    ENGINE_STREAM,
    STREAM_COUNT
};

// A stream: its voice, its buffers in contiguous memory, which one is refilled next and how many have played.
struct Stream {
    apu::Voice voice;
    apu::Buffer buffers[BUFFER_COUNT];
    int16_t* memory[BUFFER_COUNT] = {};
    int nextToFill = 0;
    std::atomic<int> played = 0;
    std::atomic<uint32_t> queued = 0;    // buffers queued since the start
    std::atomic<uint32_t> restarts = 0;  // times the voice had run dry and was started again
    std::atomic<uint32_t> failures = 0;  // QueueBuffer calls that failed
};

Stream streams[STREAM_COUNT];
bool opened = false;

// Serialises every call into the APU driver between the game thread and the feeder.
std::mutex apuLock;

// The sound bank's background build.
void (*backgroundWork)() = nullptr;
std::thread backgroundThread;
std::thread feederThread;

// Runs in the APU's DPC when a buffer has played: it only counts (the feeder refills).
void OnBufferPlayed(apu::Voice* voice, void* context)
{
    (void)voice;
    static_cast<Stream*>(context)->played++;
}

// Mixes the next buffer of both streams and queues them.
void QueueNext()
{
    int musicIndex = streams[MUSIC_STREAM].nextToFill;
    int engineIndex = streams[ENGINE_STREAM].nextToFill;
    MixerRender(streams[MUSIC_STREAM].memory[musicIndex], streams[ENGINE_STREAM].memory[engineIndex], nullptr,
                BUFFER_FRAMES);
    std::lock_guard<std::mutex> lock(apuLock);
    for (Stream& stream : streams) {
        int index = stream.nextToFill;
        if (apu::QueueBuffer(stream.voice, stream.buffers[index]) != apu::Result::SUCCESS) {
            stream.failures++;
            continue;
        }
        stream.queued++;
        stream.nextToFill = (index + 1) % BUFFER_COUNT;
    }
}

// Keeps the streams fed: for each buffer both have played, the next is mixed and queued behind the one playing. A
// voice that ran dry is started again.
void Feed()
{
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_TIME_CRITICAL);
    for (;;) {
        int musicPlayed = streams[MUSIC_STREAM].played.load();
        int enginePlayed = streams[ENGINE_STREAM].played.load();
        int both = musicPlayed < enginePlayed ? musicPlayed : enginePlayed;
        if (both > BUFFER_COUNT)
            both = BUFFER_COUNT;
        for (Stream& stream : streams)
            stream.played -= both;
        for (int i = 0; i < both; i++)
            QueueNext();
        {
            std::lock_guard<std::mutex> lock(apuLock);
            for (Stream& stream : streams) {
                if (apu::GetVoiceState(stream.voice) != apu::VoiceState::STOPPED)
                    continue;
                if (apu::StartVoice(stream.voice) == apu::Result::SUCCESS)
                    stream.restarts++;
            }
        }
        std::this_thread::sleep_for(FEEDER_POLL);
    }
}

bool OpenStream(Stream& stream, const char* name)
{
    apu::Format format = {MIX_RATE, CHANNELS, sizeof(int16_t), apu::Codec::PCM, apu::VoiceType::STREAM_2D};
    apu::Result result = apu::CreateVoice(stream.voice, format);
    if (result != apu::Result::SUCCESS) {
        char line[112];
        snprintf(line, sizeof(line), "RedBaboon audio: no %s stream voice: %s", name, apu::DescribeResult(result));
        platform::Log(line);
        return false;
    }
    static_cast<void>(apu::SetMasterGain(stream.voice, VOICE_GAIN));
    for (int i = 0; i < BUFFER_COUNT; i++) {
        // The voice processor reads the buffers from contiguous memory.
        stream.memory[i] = static_cast<int16_t*>(xodk::runtime::memory::AllocateContiguous(BUFFER_BYTES));
        if (stream.memory[i] == nullptr) {
            platform::Log("RedBaboon audio: no memory for a stream's buffers");
            return false;
        }
        memset(stream.memory[i], 0, BUFFER_BYTES);
        stream.buffers[i] = apu::Buffer{stream.memory[i], BUFFER_BYTES};
    }
    apu::SetBufferCallback(stream.voice, OnBufferPlayed, &stream);
    return true;
}

// --- The DSP: reverb per scene, the submixes' chains, the master chain

// The submix of the radio's distortion and equaliser.
constexpr apu::EffectChain RADIO_CHAIN = apu::EffectChain::SUBMIX_1;
constexpr apu::Send RADIO_SEND = apu::Send::SUBMIX_1;

// What the APU's output measured below the PC model of its path (after the headroom the model already has), in xemu
// with its DSP on: the sound check's recording against its render (tests/host/audio_render, soundcheck=1 in
// autoplay.txt), 4-5 dB across every band. Added to the master compressor's make-up.
constexpr float OUTPUT_TRIM = 4.0f;

// Whether the DSP program runs (the effects work), the speaker mode, and the canyon's echo (0: none).
bool dsp = false;
apu::SpeakerMode speakers = apu::SpeakerMode::STEREO;
apu::Effect canyonEcho{};

// The effects in the chains (handles the driver fills in).
apu::Effect radioDistortion{};
apu::Effect radioEqualizer{};
apu::Effect masterEqualizer{};
apu::Effect masterCompressor{};

// A scene's reverb as the APU takes it.
apu::I3DL2Reverb ReverbOf(const SceneSpace& space)
{
    return apu::I3DL2Reverb{space.room, space.roomHf, 0.0f, space.decayTime, space.decayHfRatio, space.reflections,
                            space.reflectionsDelay, space.reverb, space.reverbDelay, space.diffusion, space.density,
                            5000.0f};
}

void Check(const char* what, apu::Result result)
{
    if (result == apu::Result::SUCCESS)
        return;
    char line[128];
    snprintf(line, sizeof(line), "RedBaboon audio: %s: %s", what, apu::DescribeResult(result));
    platform::Log(line);
}

apu::EffectParameters Equalizer(float center, float bandwidth, float gain)
{
    apu::EffectParameters parameters = apu::DefaultEffectParameters(apu::EffectType::PARAMETRIC_EQUALIZER);
    parameters.equalizer = apu::ParametricEqualizerParameters{center, bandwidth, gain};
    return parameters;
}

// Sets up the chains (the reverb comes with the first scene). Under apuLock.
void SetUpEffects()
{
    apu::EffectStatistics statistics{};
    dsp = apu::GetEffectStatistics(&statistics) == apu::Result::SUCCESS && statistics.running;
    speakers = apu::GetSpeakerMode();
    if (!dsp)
        return;

    // The radio: a narrow, driven band, then its presence pushed up.
    apu::EffectParameters distortion = apu::DefaultEffectParameters(apu::EffectType::DISTORTION);
    distortion.distortion = apu::DistortionParameters{RADIO_DRIVE_GAIN, RADIO_EDGE, RADIO_BAND_HZ, RADIO_BAND_WIDTH,
                                                      RADIO_LOWPASS};
    Check("radio distortion", apu::AddEffect(RADIO_CHAIN, distortion, &radioDistortion));
    Check("radio equaliser", apu::AddEffect(RADIO_CHAIN, Equalizer(RADIO_EQ_HZ, RADIO_EQ_WIDTH, RADIO_EQ_GAIN),
                                            &radioEqualizer));
    Check("radio output", apu::SetEffectChainOutput(RADIO_CHAIN, 1.0f, RADIO_REVERB));

    // The master: the sub thump of the blasts and drums up a little, then a compressor for punch and to hold the
    // peaks.
    apu::EffectParameters masterLow = Equalizer(MASTER_EQ_HZ, MASTER_EQ_WIDTH, MASTER_EQ_GAIN);
    Check("master equaliser", apu::AddEffect(apu::EffectChain::MASTER, masterLow, &masterEqualizer));
    apu::EffectParameters compressor = apu::DefaultEffectParameters(apu::EffectType::COMPRESSOR);
    compressor.compressor = apu::CompressorParameters{COMPRESSOR_GAIN + OUTPUT_TRIM, COMPRESSOR_ATTACK,
                                                      COMPRESSOR_RELEASE, COMPRESSOR_THRESHOLD, COMPRESSOR_RATIO};
    Check("master compressor", apu::AddEffect(apu::EffectChain::MASTER, compressor, &masterCompressor));
}

// --- Effect voices

// One hardware voice holding one variant of an effect.
struct EffectVoice {
    apu::Voice voice;
    const Sample* sample = nullptr;
    uint8_t sfx = 0;
    bool started = false;       // started by us and not yet seen stopped
    float priority = 0.0f;
    uint32_t serial = 0;
    float fadeLeft = 0.0f;      // seconds left of a fade-out (0: none), of fadeTotal
    float power = 0.0f;         // its estimated mean square while it plays (the level log)
    bool call = false;          // an ape's call (sent to the radio)
    float fadeTotal = 0.0f;
};

// Most hardware voices for effects, and the most buffer pages they may map (of the driver's 2048).
constexpr int MAX_EFFECT_VOICES = 128;
constexpr uint32_t PAGE_BUDGET = 1600;

// The effects' level against the mixer's buses, which have a make-up gain of 1.4 (mixer.cpp's MAKEUP).
constexpr float EFFECT_GAIN = 1.4f;

// Fade-out when a voice is stolen or replaced (the amplitude envelope's release, in 512-frame units: 43 ms).
constexpr uint32_t RELEASE_UNITS = 4;

// The longest start delay the amplitude envelope holds (its 12-bit field, in 512-frame units).
constexpr uint32_t MAX_DELAY_UNITS = 4095;

EffectVoice effectVoices[MAX_EFFECT_VOICES];
int effectVoiceCount = 0;
uint32_t effectPages = 0;
uint32_t effectSerial = 0;
float effectsVolume = 1.0f;

// Each effect's voices: a range of effectVoices.
int firstVoice[(int)Sfx::COUNT];
int voiceCount[(int)Sfx::COUNT];

// Counts of what happened, for the log.
uint32_t effectsPlayed = 0;
uint32_t effectsDropped = 0;

uint32_t PagesOf(const Sample& sample)
{
    uintptr_t start = reinterpret_cast<uintptr_t>(sample.data.data());
    uint32_t bytes = sample.frames * sizeof(int16_t);
    return static_cast<uint32_t>(((start & 4095u) + bytes + 4095u) / 4096u);
}

bool MakeEffectVoice(Sfx sfx, const Sample& sample)
{
    if (effectVoiceCount >= MAX_EFFECT_VOICES || sample.frames == 0)
        return false;
    uint32_t pages = PagesOf(sample);
    if (effectPages + pages > PAGE_BUDGET)
        return false;
    EffectVoice& v = effectVoices[effectVoiceCount];
    apu::Format format = {sample.rate, 1, sizeof(int16_t), apu::Codec::PCM, apu::VoiceType::STATIC_2D};
    if (apu::CreateVoice(v.voice, format) != apu::Result::SUCCESS)
        return false;
    apu::Buffer buffer{sample.data.data(), sample.frames * static_cast<uint32_t>(sizeof(int16_t))};
    if (apu::SubmitBuffer(v.voice, buffer) != apu::Result::SUCCESS) {
        apu::DestroyVoice(v.voice);
        return false;
    }
    v.sample = &sample;
    v.sfx = static_cast<uint8_t>(sfx);
    effectPages += pages;
    effectVoiceCount++;
    return true;
}

// Voices an effect gets: one more than it may play at once (a stolen one still fades out), and at least one per
// variant.
int VoicesWanted(Sfx sfx, int maxInstances)
{
    int variants = SfxVariantCount(sfx);
    int wanted = maxInstances + 1;
    return wanted > variants ? wanted : variants;
}

// Gives every effect its voices, the variants in turn. Runs once the bank is built (the first Play after it).
void MakeEffectVoices()
{
    for (int s = 0; s < (int)Sfx::COUNT; s++) {
        Sfx sfx = static_cast<Sfx>(s);
        firstVoice[s] = effectVoiceCount;
        int variants = SfxVariantCount(sfx);
        int wanted = VoicesWanted(sfx, EffectMaxInstances(sfx));
        for (int i = 0; i < wanted && variants > 0; i++) {
            if (!MakeEffectVoice(sfx, SfxVariant(sfx, i % variants)))
                break;
        }
        voiceCount[s] = effectVoiceCount - firstVoice[s];
    }
    char line[128];
    snprintf(line, sizeof(line), "RedBaboon audio: %d effect voices, %u buffer pages", effectVoiceCount,
             static_cast<unsigned>(effectPages));
    platform::Log(line);
}

bool effectVoicesMade = false;

// Marks voices the hardware has stopped as free.
bool Sounding(EffectVoice& v)
{
    if (v.started && apu::GetVoiceState(v.voice) == apu::VoiceState::STOPPED)
        v.started = false;
    return v.started;
}

// Speaker gains of an effect: front left and right, and in matrix surround the share from behind in the rears.
void SetGains(EffectVoice& v, float left, float right, float rear)
{
    float back = speakers == apu::SpeakerMode::SURROUND ? rear * 0.7f : 0.0f;
    float front = 1.0f - back;
    static_cast<void>(apu::SetChannelGains(v.voice, left * front, right * front, 0.0f, 0.0f, left * back,
                                           right * back));
}

// Starts an effect on voice v (stopped). Under apuLock.
void StartEffect(EffectVoice& v, const PlayCommand& c)
{
    float pitch = (float)c.step / 65536.0f * (float)MIX_RATE / (float)v.sample->rate;
    static_cast<void>(apu::SetPitch(v.voice, pitch));
    float level = effectsVolume * EFFECT_GAIN;
    float left = (float)c.gainL / 32767.0f * level;
    float right = (float)c.gainR / 32767.0f * level;
    float radio = c.radio * level;
    SetGains(v, left, right, c.rear);
    v.power = 0.5f * (left * left + right * right) * v.sample->power;
    v.call = radio > 0.0f;
    static_cast<void>(apu::SetMasterGain(v.voice, VOICE_GAIN));
    uint32_t delay = c.delayFrames / 512u;
    apu::Envelope envelope = {delay < MAX_DELAY_UNITS ? delay : MAX_DELAY_UNITS, 0, 0, 0, 255, RELEASE_UNITS};
    static_cast<void>(apu::SetAmplitudeEnvelope(v.voice, &envelope));
    if (dsp && radio > 0.0f)
        static_cast<void>(apu::SetVoiceSend(v.voice, RADIO_SEND, radio > 2.0f ? 2.0f : radio));
    else
        static_cast<void>(apu::SetVoiceSend(v.voice, apu::Send::REVERB, dsp ? c.reverb * level : 0.0f));
    static_cast<void>(apu::SetPlaybackOffset(v.voice, 0));
    if (apu::StartVoice(v.voice) != apu::Result::SUCCESS)
        return;
    v.started = true;
    v.priority = c.priority;
    v.serial = ++effectSerial;
    v.fadeLeft = 0.0f;
}

bool Menu(uint8_t sfx)
{
    return sfx == (uint8_t)Sfx::MENU_MOVE || sfx == (uint8_t)Sfx::MENU_SELECT;
}

} // namespace

// --- The device

void DeviceLog(const char* text)
{
    platform::Log(text);
}

void DeviceStatus(char* text, int size)
{
    apu::EffectStatistics statistics{};
    int sounding = 0;
    {
        std::lock_guard<std::mutex> lock(apuLock);
        static_cast<void>(apu::GetEffectStatistics(&statistics));
        for (int i = 0; i < effectVoiceCount; i++) {
            if (Sounding(effectVoices[i]))
                sounding++;
        }
    }
    snprintf(text, size,
             "apu: streams queued %u/%u restarts %u/%u failures %u/%u; effects %d/%d playing, %u played, %u dropped; "
             "dsp %s %u/%u cycles, %u skipped; %s",
             static_cast<unsigned>(streams[MUSIC_STREAM].queued.load()),
             static_cast<unsigned>(streams[ENGINE_STREAM].queued.load()),
             static_cast<unsigned>(streams[MUSIC_STREAM].restarts.load()),
             static_cast<unsigned>(streams[ENGINE_STREAM].restarts.load()),
             static_cast<unsigned>(streams[MUSIC_STREAM].failures.load()),
             static_cast<unsigned>(streams[ENGINE_STREAM].failures.load()), sounding, effectVoiceCount,
             static_cast<unsigned>(effectsPlayed), static_cast<unsigned>(effectsDropped), dsp ? "on" : "off",
             static_cast<unsigned>(statistics.estimatedCycles), static_cast<unsigned>(statistics.cycleBudget),
             static_cast<unsigned>(statistics.framesSkipped), apu::DescribeSpeakerMode(speakers));
}

void DeviceRunInBackground(void (*work)())
{
    backgroundWork = work;
    backgroundThread = std::thread([] {
        backgroundWork();
    });
}

void DeviceWaitForBackground()
{
    if (backgroundThread.joinable())
        backgroundThread.join();
}

bool DevicePlayEffect(const PlayCommand& c)
{
    if (!opened || c.sample == nullptr)
        return false;
    int s = c.sfx;
    std::lock_guard<std::mutex> lock(apuLock);
    if (!effectVoicesMade) {
        // The bank is complete once the music is (it builds last); until then the mixer plays the menu sounds.
        if (!SfxReady(Sfx::ZEPPELIN_DEATH) || !SfxReady(Sfx::BABOON_DOWN))
            return false;
        MakeEffectVoices();
        effectVoicesMade = true;
    }
    if (voiceCount[s] == 0)
        return false;

    // Too many of this effect: the oldest fades out (its voice is free once the hardware has stopped it).
    int instances = 0;
    int oldest = -1;
    int free = -1;
    for (int i = firstVoice[s]; i < firstVoice[s] + voiceCount[s]; i++) {
        EffectVoice& v = effectVoices[i];
        if (!Sounding(v)) {
            if (free < 0 || v.sample == c.sample)
                free = i;
            continue;
        }
        if (v.fadeLeft > 0.0f || apu::GetVoiceState(v.voice) == apu::VoiceState::STOPPING)
            continue;
        instances++;
        if (oldest < 0 || v.serial < effectVoices[oldest].serial)
            oldest = i;
    }
    if (instances >= c.maxInstances && oldest >= 0)
        static_cast<void>(apu::ReleaseVoice(effectVoices[oldest].voice));
    if (free < 0) {
        effectsDropped++;
        return true;
    }
    StartEffect(effectVoices[free], c);
    effectsPlayed++;
    return true;
}

void DeviceFadeOutEffects(float seconds)
{
    if (!opened)
        return;
    std::lock_guard<std::mutex> lock(apuLock);
    for (int i = 0; i < effectVoiceCount; i++) {
        EffectVoice& v = effectVoices[i];
        if (!Sounding(v) || Menu(v.sfx) || v.fadeLeft > 0.0f)
            continue;
        v.fadeTotal = seconds > 0.02f ? seconds : 0.02f;
        v.fadeLeft = v.fadeTotal;
    }
}

void DeviceEffectLevels(float& effects, float& calls)
{
    effects = 0.0f;
    calls = 0.0f;
    if (!opened)
        return;
    std::lock_guard<std::mutex> lock(apuLock);
    for (int i = 0; i < effectVoiceCount; i++) {
        EffectVoice& v = effectVoices[i];
        if (!Sounding(v))
            continue;
        float fade = v.fadeLeft > 0.0f ? v.fadeLeft / v.fadeTotal : 1.0f;
        (v.call ? calls : effects) += v.power * fade * fade;
    }
}

void DeviceSetEffectsVolume(float volume)
{
    effectsVolume = volume;
}

void DeviceSetScene(Scene scene)
{
    if (!opened)
        return;
    std::lock_guard<std::mutex> lock(apuLock);
    if (!dsp)
        return;
    const SceneSpace& space = GetSceneSpace(scene);
    Check("reverb", apu::SetReverb(ReverbOf(space)));
    static_cast<void>(apu::SetVoiceSend(streams[MUSIC_STREAM].voice, apu::Send::REVERB, space.musicSend));
    static_cast<void>(apu::SetVoiceSend(streams[ENGINE_STREAM].voice, apu::Send::REVERB, space.engineSend));
    if (space.echo && canyonEcho.identifier == 0) {
        apu::EffectParameters echo = apu::DefaultEffectParameters(apu::EffectType::ECHO);
        echo.echo = apu::EchoParameters{ECHO_WET, ECHO_FEEDBACK, ECHO_LEFT_MS, ECHO_RIGHT_MS, true};
        Check("canyon echo", apu::AddEffect(apu::EffectChain::REVERB, echo, &canyonEcho));
    } else if (!space.echo && canyonEcho.identifier != 0) {
        Check("canyon echo off", apu::RemoveEffect(canyonEcho));
        canyonEcho = apu::Effect{};
    }
}

void DeviceUpdate(float dt)
{
    if (!opened || !(dt > 0.0f))
        return;
    std::lock_guard<std::mutex> lock(apuLock);
    for (int i = 0; i < effectVoiceCount; i++) {
        EffectVoice& v = effectVoices[i];
        if (v.fadeLeft <= 0.0f || !Sounding(v))
            continue;
        v.fadeLeft -= dt;
        if (v.fadeLeft <= 0.0f) {
            v.fadeLeft = 0.0f;
            static_cast<void>(apu::StopVoice(v.voice));
            continue;
        }
        static_cast<void>(apu::SetMasterGain(v.voice, VOICE_GAIN * v.fadeLeft / v.fadeTotal));
    }
}

bool DeviceOpen()
{
    if (opened)
        return true;
    apu::Result result = apu::Initialize();
    if (result != apu::Result::SUCCESS) {
        char line[96];
        snprintf(line, sizeof(line), "RedBaboon audio: no APU: %s", apu::DescribeResult(result));
        platform::Log(line);
        return false;
    }
    // The level the mix is made for: XODK's default up to 0.1.14, 0 dB after it.
    Check("output gain", apu::SetOutputGain(OUTPUT_GAIN_DECIBELS));
    if (!OpenStream(streams[MUSIC_STREAM], "music") || !OpenStream(streams[ENGINE_STREAM], "engine"))
        return false;
    SetUpEffects();
    for (int i = 0; i < BUFFER_COUNT; i++)
        QueueNext();
    for (Stream& stream : streams) {
        if (apu::StartVoice(stream.voice) != apu::Result::SUCCESS) {
            platform::Log("RedBaboon audio: a stream voice did not start");
            return false;
        }
    }
    feederThread = std::thread(Feed);
    feederThread.detach();
    opened = true;
    char line[160];
    snprintf(line, sizeof(line), "RedBaboon audio: APU, music and engine streams 48000 Hz stereo, 2 x 32 ms; dsp %s; "
             "speakers %s (console %s)", dsp ? "on" : "off (no effects)", apu::DescribeSpeakerMode(speakers),
             apu::DescribeSpeakerMode(apu::GetConsoleSpeakerMode()));
    platform::Log(line);
    return true;
}

} // namespace audio
