// The software mixer (mixer.cpp): the music sequencer, the engine voices and (where the device has no voices of its
// own, as on the PC) the effect voices, mixed into separate 48 kHz stereo 16-bit buses (music, effects, radio), each
// with a soft limiter, so the device can give each bus its own effect sends. The game thread talks to it only through
// the Mixer* setters, which never block: effects go through a bounded lock-free queue (dropped when it is full, as
// when the device has stopped calling back), everything else through atomics the mixer reads at the start of each
// buffer.
#pragma once

#include "audio/audio.h"
#include "audio/music.h"
#include "audio/synth.h"

namespace audio {

// Effect voices (with priority stealing), engine voices and music voices.
constexpr int SFX_VOICES = 24;
constexpr int MAX_ENGINES = 32;
constexpr int MUSIC_VOICES = 48;

// The most engines heard at once (the loudest).
constexpr int AUDIBLE_ENGINES = 6;

// How a voice starts: an effect from the game, or a note from the sequencer.
struct PlayCommand {
    const Sample* sample = nullptr;
    uint32_t step = 65536;             // source frames per output frame, 16.16 fixed point
    uint16_t gainL = 0;                // 0..32767
    uint16_t gainR = 0;
    uint16_t lowpass = 16384;          // one-pole lowpass coefficient, 2.14 fixed point; 16384 = open
    uint32_t releaseFrames = 64;       // fade-out length at note-off or when stolen
    uint32_t delayFrames = 0;          // silence before the sound starts (distant explosions)
    uint32_t releaseIn = 0xFFFFFFFFu;  // frames until note-off; 0xFFFFFFFF: plays to its end
    float priority = 0.0f;             // higher steals lower when all voices are busy
    uint8_t sfx = 0;                   // which effect (instance limits)
    uint8_t maxInstances = 255;        // most voices of this effect at once: the oldest is replaced
    float reverb = 0.0f;               // the effect's send to the reverb, 0..1 (the APU's voices)
    float radio = 0.0f;                // its send to the radio's distortion, 0..1 (the radio bus in the mixer)
    float rear = 0.0f;                 // how much of it comes from behind, 0..1 (matrix surround)
    uint16_t fullL = 0;                // a music note: its gains with its layer fully in, and the layer
    uint16_t fullR = 0;
    uint8_t layer = 0;
    uint8_t stem = 255;                // a music note's stem (music.h), for the level log
};

// The most voices of an effect that play at once (audio.cpp's table).
int EffectMaxInstances(Sfx sfx);

// Queues an effect. Returns false (dropped) when the queue is full.
bool MixerPlay(const PlayCommand& command);

// Fades out every playing effect except the menu sounds over `seconds`.
void MixerFadeOutEffects(float seconds);

// The sound of one engine, computed by the game thread from the plane and the listener.
struct EngineParams {
    float gainL = 0.0f;
    float gainR = 0.0f;
    float rate = 1.0f;          // playback rate of the drone (pitch and Doppler)
    float throttleMix = 0.0f;   // 0 idle layer .. 1 full-throttle layer
    float lowpass = 1.0f;       // one-pole lowpass coefficient (1 open), for distance
    float whineGain = 0.0f;     // supercharger whine
    float whineRate = 1.0f;
    float windGain = 0.0f;      // fly-by rush of air
    float windRate = 1.0f;
};

// Sets the target sound of engine slot 0..MAX_ENGINES-1; the mixer glides to it over one buffer. Zero gains
// silence it.
void MixerSetEngine(int slot, EngineType type, const EngineParams& params);

// Starts a music track (cross-fading from the current one); NONE fades out. Cancels a queued next track.
void MixerSetMusic(Music music);

// Starts `music` (fading in) once the playing track has played its last note (a one-shot: VICTORY, DEFEAT), or now
// if none is playing; the one-shot's ring-out fades out over 1.5 s under it, so there is no gap.
void MixerSetNextMusic(Music music);

// Music level (volume times ducking) and master level, 0..1; the mixer glides to them.
void MixerSetMusicGain(float gain);
void MixerSetMasterVolume(float volume);

// Which parts of the music play: the drums, the tonal instruments, or both (the default). For the sound check's
// stems; new notes only, so a change is heard from the next notes on.
constexpr uint32_t STEM_DRUMS = 1;
constexpr uint32_t STEM_TONAL = 2;
void MixerSetStems(uint32_t stems);

// The fight's intensity, 0..1: the music's layers 1 and 2 fade in and out with it (music.h NoteEvent).
void MixerSetIntensity(float intensity);

// Mixes `frames` stereo frames (interleaved left, right) of each bus: the music, the effects (engines and the
// mixer's own effect voices) and the radio (effect voices with a radio send). `radio` may be null: those voices
// then go to `effects`. `frames` is even (the music and the engines are mixed at half the rate). Called by the
// audio device's thread only.
void MixerRender(int16_t* music, int16_t* effects, int16_t* radio, int frames);

// For tests: voices sounding now (effects + music).
int MixerActiveVoices();

// What the mixer has been doing, for the diagnostics log: read from another thread, so values may be a block apart.
struct MixerStats {
    uint32_t blocks;            // blocks mixed since start
    uint32_t frames;            // output frames since the last TakeMixerStats
    int32_t peak;               // largest output sample since then
    float rms;                  // output RMS since then (0..32767), and of the music and the effects buses alone
    float musicRms;
    float effectsRms;
    int voices;                 // effect + music voices sounding
    int engines;                // engine voices sounding
    int music;                  // track playing (Music), and the last one asked for
    int request;
    float musicGain;
    float masterGain;
    float limiterGain;
    uint32_t repairs;           // non-finite values found and reset
};

// Returns the statistics and starts the next period.
MixerStats TakeMixerStats();

// Mean levels (mean square, full scale 1, after the music level and the master) since the last TakeMixerLevels:
// each music stem's (music.h), the engines', the mixer's own effects'. Estimated from each voice's gain and its
// sample's power, not measured, so it costs next to nothing.
struct MixerLevels {
    float stems[MUSIC_STEMS];
    float engines;
    float effects;
};
MixerLevels TakeMixerLevels();

// --- Scenes

// The reverb of a scene in the I3DL2 guideline's units (levels in millibels), how much of the music and of the
// engines goes into it, and whether an echo follows the reverb (the canyon's walls).
struct SceneSpace {
    int32_t room;
    int32_t roomHf;
    float decayTime;
    float decayHfRatio;
    int32_t reflections;
    float reflectionsDelay;
    int32_t reverb;
    float reverbDelay;
    float diffusion;
    float density;
    float musicSend;
    float engineSend;
    bool echo;
};

const SceneSpace& GetSceneSpace(Scene scene);

// The DSP chains' settings (audio_xodk.cpp; the host tools' model uses the same): the radio's distortion (gain dB,
// edge %, its band's centre and width Hz, the lowpass before it Hz) and equaliser (Hz, semitones, dB), the master
// equaliser and compressor (gain dB, attack ms, release ms, threshold dB, ratio), the radio's reverb send, and the
// canyon echo (wet %, feedback %, left and right delays in ms).
constexpr float RADIO_DRIVE_GAIN = -14.0f;
constexpr float RADIO_EDGE = 35.0f;
constexpr float RADIO_BAND_HZ = 1700.0f;
constexpr float RADIO_BAND_WIDTH = 2200.0f;
constexpr float RADIO_LOWPASS = 3800.0f;
constexpr float RADIO_EQ_HZ = 1300.0f;
constexpr float RADIO_EQ_WIDTH = 12.0f;
constexpr float RADIO_EQ_GAIN = 5.0f;
constexpr float MASTER_EQ_HZ = 55.0f;
constexpr float MASTER_EQ_WIDTH = 12.0f;
constexpr float MASTER_EQ_GAIN = 2.0f;
constexpr float COMPRESSOR_GAIN = 4.0f;
constexpr float COMPRESSOR_ATTACK = 25.0f;
constexpr float COMPRESSOR_RELEASE = 220.0f;
constexpr float COMPRESSOR_THRESHOLD = -16.0f;
constexpr float COMPRESSOR_RATIO = 3.0f;
constexpr float RADIO_REVERB = 0.12f;

// The APU mixes every voice 6 dB down and every mixbin 6 dB down again (XODK's headroom), so the game's output sits
// 12 dB under what it gives the voices. Each voice plays at VOICE_GAIN (+6 dB, the most XODK allows) and the master
// compressor's make-up (COMPRESSOR_GAIN) brings back the rest, holding the peaks.
constexpr float APU_HEADROOM = 0.25f;
constexpr float VOICE_GAIN = 2.0f;
constexpr float OUTPUT_GAIN_DECIBELS = 6.0f; // of the whole mix, the APU's last step
constexpr float ECHO_WET = 30.0f;
constexpr float ECHO_FEEDBACK = 25.0f;
constexpr float ECHO_LEFT_MS = 380.0f;
constexpr float ECHO_RIGHT_MS = 460.0f;

// --- Device (audio_xodk.cpp on the Xbox; a host test supplies its own)

// Opens the output device at MIX_RATE stereo S16 and starts calling MixerRender from its own thread. False: no
// audio.
bool DeviceOpen();

// Runs `work` on a background thread (the sound bank build), or right here where there are no threads.
void DeviceRunInBackground(void (*work)());

// Waits until the background work has finished.
void DeviceWaitForBackground();

// Writes a line to the debug log (the serial port on the Xbox).
void DeviceLog(const char* text);

// The output device's state in a few words (registers, queue), for the diagnostics log.
void DeviceStatus(char* text, int size);

// Plays an effect on the device's own voices (the APU's hardware voices). False when it has none: the mixer plays
// it. Game thread.
bool DevicePlayEffect(const PlayCommand& command);

// Fades out the device's effects except the menu sounds over `seconds`. Game thread.
void DeviceFadeOutEffects(float seconds);

// The level of the device's effects (the options' effects volume), 0..1. Game thread.
void DeviceSetEffectsVolume(float volume);

// The device's own effects' mean square right now (full scale 1, estimated from their gains and samples): the effects
// and the apes' calls apart. Game thread.
void DeviceEffectLevels(float& effects, float& calls);

// Sets the reverb's space. Game thread.
void DeviceSetScene(Scene scene);

// Per-frame work of the device (fades, voices that have finished). Game thread.
void DeviceUpdate(float dt);

} // namespace audio
