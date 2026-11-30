// Host check of the audio code (no SDL): the host device with its model of the APU's DSP effects, then WAV files of
// every effect variant, a montage of the effects, the apes' calls alone, engine sweeps and fly-bys, a busy battle
// mix and each music state (the fights with their intensity rising and falling), with peak / RMS / DC levels, a
// search for whistle-like pure high tones, synthesis time, memory and the mixer's cost (per part: music, engines,
// effects). Usage: audio_render OUT_DIR
#include "audio/audio.h"
#include "audio/mixer.h"
#include "audio/music.h"
#include "audio/sfx.h"
#include "host_audio.h"

#include <chrono>
#include <math.h>
#include <stdio.h>
#include <string>
#include <vector>

using namespace audio;

// Output folder for the WAV files.
static std::string outDir;

// Most voices (effects + music) sounding at once.
static int maxVoices = 0;

// Mixing time (seconds) spent in MixerRender and the audio seconds it produced.
static double mixSeconds = 0.0;
static double mixedAudio = 0.0;

static double Now()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// --- WAV files and levels

static void WriteWav(const std::string& name, const int16_t* data, size_t frames, int channels, int rate)
{
    std::string path = outDir + "/" + name + ".wav";
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) {
        printf("cannot write %s\n", path.c_str());
        return;
    }
    uint32_t bytes = (uint32_t)(frames * channels * 2);
    uint32_t header[11] = {0x46464952u, 36 + bytes, 0x45564157u, 0x20746D66u, 16,
                           (uint32_t)(1 | (channels << 16)), (uint32_t)rate, (uint32_t)(rate * channels * 2),
                           (uint32_t)((channels * 2) | (16 << 16)), 0x61746164u, bytes};
    fwrite(header, sizeof(header), 1, f);
    fwrite(data, 2, frames * channels, f);
    fclose(f);
}

// Prints peak (dBFS), RMS (dBFS), DC offset and the largest sample-to-sample jump (click detector) of a buffer at
// `rate` frames per second.
static void Levels(const std::string& name, const int16_t* data, size_t count, int channels, int rate = MIX_RATE)
{
    double sum = 0.0;
    double dc = 0.0;
    int peak = 0;
    int jump = 0;
    for (size_t i = 0; i < count; ++i) {
        int v = data[i];
        sum += (double)v * v;
        dc += v;
        if (abs(v) > peak)
            peak = abs(v);
        if (i >= (size_t)channels && abs(v - data[i - channels]) > jump)
            jump = abs(v - data[i - channels]);
    }
    double rms = sqrt(sum / (double)(count ? count : 1));
    printf("  %-28s %6.2f s  peak %6.1f dBFS  rms %6.1f dBFS  dc %6.1f  max step %5d\n", name.c_str(),
           (double)count / channels / rate, 20.0 * log10((peak + 1e-9) / 32768.0),
           20.0 * log10((rms + 1e-9) / 32768.0), dc / (double)(count ? count : 1), jump);
}

// --- Mixer capture

// Collects mixer output; `step` runs between buffers (game-side calls), with the time in seconds.
struct Capture {
    std::vector<int16_t> data;

    template <typename F>
    void Run(float seconds, F step)
    {
        constexpr int FRAMES = 1024;
        int buffers = (int)(seconds * MIX_RATE / FRAMES);
        int16_t buffer[FRAMES * 2];
        for (int b = 0; b < buffers; ++b) {
            float t = (float)b * FRAMES / MIX_RATE;
            step(t, (float)FRAMES / MIX_RATE);
            double start = Now();
            host::Render(buffer, FRAMES);
            mixSeconds += Now() - start;
            mixedAudio += (double)FRAMES / MIX_RATE;
            if (MixerActiveVoices() > maxVoices)
                maxVoices = MixerActiveVoices();
            data.insert(data.end(), buffer, buffer + FRAMES * 2);
        }
    }

    void Save(const std::string& name)
    {
        WriteWav(name, data.data(), data.size() / 2, 2, MIX_RATE);
        Levels(name, data.data(), data.size(), 2);
        printf("    most voices at once: %d\n", maxVoices);
        maxVoices = 0;
    }
};

static const char* SFX_NAMES[(int)Sfx::COUNT] = {
    "gun", "rocket", "hit", "explosion", "big_explosion", "splash", "pickup", "ring", "stunt", "warning",
    "baboon_bark", "baboon_hurt", "gorilla_war_cry", "menu_move", "menu_select", "overheat", "glass_crack",
    "sputter", "radio_blip", "crunch", "kill_sting", "zeppelin_death", "gorilla_hurt", "gorilla_down",
    "baboon_down", "thunder",
};

// --- Scenes

// Writes a looping sample played three times round (the loop seam is in the file twice).
static void SaveLoop(const std::string& name, const Sample& loop)
{
    std::vector<int16_t> data(loop.data.begin(), loop.data.begin() + loop.frames);
    for (int r = 0; r < 2; ++r)
        data.insert(data.end(), loop.data.begin() + loop.loopStart, loop.data.begin() + loop.loopEnd);
    WriteWav(name, data.data(), data.size(), 1, (int)loop.rate);
    Levels(name, data.data(), data.size(), 1, (int)loop.rate);
}

static void FindWhistles(const std::string& name, const int16_t* data, size_t frames, int channels, int rate);

static void FindBlips(const std::string& name, const int16_t* data, size_t frames, int channels, int rate);

static void SaveEffects()
{
    printf("Effects (bank samples, %d Hz mono):\n", SFX_RATE);
    for (int s = 0; s < (int)Sfx::COUNT; ++s) {
        for (int v = 0; v < SfxVariantCount((Sfx)s); ++v) {
            const Sample& sample = SfxVariant((Sfx)s, v);
            std::string name = std::string("sfx_") + SFX_NAMES[s] + "_" + std::to_string(v);
            WriteWav(name, sample.data.data(), sample.frames, 1, (int)sample.rate);
            Levels(name, sample.data.data(), sample.frames, 1, (int)sample.rate);
            FindWhistles(name, sample.data.data(), sample.frames, 1, (int)sample.rate);
            FindBlips(name, sample.data.data(), sample.frames, 1, (int)sample.rate);
        }
    }
    const char* types[4] = {"pirate", "player", "zeppelin_fall", "rain"};
    const char* layers[2] = {"low", "high"};
    for (int t = 0; t < (int)EngineType::COUNT; ++t) {
        for (int l = 0; l < 2; ++l) {
            const Sample& loop = EngineLoop((EngineType)t, (EngineLayer)l);
            std::string name = std::string("loop_engine_") + types[t] + "_" + layers[l];
            SaveLoop(name, loop);
        }
    }
    SaveLoop("loop_whine", WhineLoop());
    SaveLoop("loop_wind", WindLoop());
}

// Lets the mixer finish what is playing.
static void Settle()
{
    Capture idle;
    idle.Run(1.0f, [](float, float) {
        SetMusic(Music::NONE);
        Update(1024.0f / MIX_RATE);
    });
}

static void SaveGunBurst()
{
    printf("Mixer scenes (%d Hz stereo):\n", MIX_RATE);
    Capture c;
    float next = 0.0f;
    c.Run(3.0f, [&](float t, float dt) {
        Update(dt);
        while (next <= t && t < 2.0f) {
            Play(Sfx::GUN, 1.0f, (int)(next * 14.0f) % 2 == 0 ? -0.2f : 0.2f);
            next += 1.0f / 14.0f;
        }
        if (t >= 2.0f && t < 2.03f)
            Play(Sfx::OVERHEAT);
    });
    c.Save("scene_gun_burst_overheat");
}

static void SaveEngineSweep()
{
    EngineId player = CreateEngine(EngineType::PLAYER);
    Capture c;
    c.Run(12.0f, [&](float t, float dt) {
        float throttle = t < 8.0f ? t / 8.0f : 1.0f;
        float boost = t > 8.5f && t < 11.0f ? 1.0f : 0.0f;
        Vec3 plane(0, 0, -75.0f * t);
        SetEngine(player, plane, Vec3(0, 0, -75), throttle, 1.0f, boost);
        SetListener(plane + Vec3(0, 2, 12), Vec3(0, 0, -1), Vec3(0, 1, 0));
        Update(dt);
    });
    DestroyEngine(player);
    c.Save("scene_engine_player_sweep_boost");

    EngineId pirate = CreateEngine(EngineType::PIRATE);
    Capture p;
    p.Run(8.0f, [&](float t, float dt) {
        SetEngine(pirate, Vec3(0, 0, -15), Vec3(0, 0, -60), t / 8.0f, 1.0f);
        SetListener(Vec3(0, 0, 0), Vec3(0, 0, -1), Vec3(0, 1, 0));
        Update(dt);
    });
    DestroyEngine(pirate);
    p.Save("scene_engine_pirate_sweep");
    Settle();
}

static void SaveFlyBy()
{
    EngineId pirate = CreateEngine(EngineType::PIRATE);
    Capture c;
    c.Run(10.0f, [&](float t, float dt) {
        float x = -600.0f + 120.0f * t;
        SetEngine(pirate, Vec3(x, 8, -20), Vec3(120, 0, 0), 0.9f, 1.0f);
        SetListener(Vec3(0, 0, 0), Vec3(0, 0, -1), Vec3(0, 1, 0));
        Update(dt);
    });
    DestroyEngine(pirate);
    c.Save("scene_flyby_pirate");
    Settle();
}

// A fight like the mission's: combat music, the player's engine and eight pirates (six heard), gun bursts before
// each kill, hits, kills (explosion, sting, cheer), calm stretches, a radio call and the zeppelin's blast.
static void SaveBattle(bool music, const char* name)
{
    EngineId player = CreateEngine(EngineType::PLAYER);
    EngineId pirates[8];
    for (EngineId& e : pirates)
        e = CreateEngine(EngineType::PIRATE);
    SetMusic(music ? Music::COMBAT : Music::NONE);
    SetScene(Scene::ISLAND);
    constexpr float KILLS[5] = {5.0f, 9.0f, 21.0f, 25.5f, 37.0f};
    constexpr float SPLASH_DELAY = 2.5f;
    int nextSplash = 0;
    bool rocket = false;
    bool pickup = false;
    int nextKill = 0;
    float nextShot = 0.0f;
    float nextHit = 0.3f;
    bool radio = false;
    bool zeppelin = false;
    Capture c;
    c.Run(45.0f, [&](float t, float dt) {
        Vec3 plane(0, 0, -80.0f * t);
        SetListener(plane + Vec3(0, 2, 12), Vec3(0, 0, -1), Vec3(0, 1, 0));
        float boost = t > 13.0f && t < 16.0f ? 1.0f : 0.0f;
        SetEngine(player, plane, Vec3(0, 0, -80), boost > 0.0f ? 1.0f : 0.6f, 1.0f, boost);
        SetCombatIntensity(t < 4.0f ? 0.2f : (t < 30.0f ? 0.9f : 0.4f));
        for (int i = 0; i < 8; ++i) {
            float a = t * 0.4f + (float)i * 0.785f;
            float r = 60.0f + 50.0f * (float)i;
            Vec3 position = plane + Vec3(cosf(a) * r, 10.0f, sinf(a) * r);
            Vec3 velocity = Vec3(-sinf(a) * r * 0.4f, 0.0f, cosf(a) * r * 0.4f) + Vec3(0, 0, -80);
            SetEngine(pirates[i], position, velocity, 0.6f, 1.0f);
        }
        bool firing = nextKill < 5 && t > KILLS[nextKill] - 1.5f;
        while (nextShot <= t) {
            if (firing)
                Play(Sfx::GUN, 0.55f, 0.0f);
            nextShot += 1.0f / 14.0f;
        }
        while (firing && nextHit <= t) {
            Play3D(Sfx::HIT, plane + Vec3(0, 0, -120), 0.7f);
            nextHit += 0.45f;
        }
        if (!firing)
            nextHit = t;
        if (nextKill < 5 && t >= KILLS[nextKill]) {
            Play3D(Sfx::EXPLOSION, plane + Vec3(30.0f, 0.0f, -120.0f), 1.0f);
            Play(Sfx::KILL_STING);
            Play(Sfx::MONKEY_CHEER, 0.9f);
            Play3D(Sfx::GORILLA_DOWN, plane + Vec3(30.0f, 0.0f, -120.0f), 1.0f);
            ++nextKill;
        }
        if (nextSplash < nextKill && t >= KILLS[nextSplash] + SPLASH_DELAY) {
            Play3D(Sfx::SPLASH, plane + Vec3(40.0f, 0.0f, -300.0f), 1.0f);
            ++nextSplash;
        }
        if (t > 12.0f && !rocket) {
            rocket = true;
            Play(Sfx::ROCKET);
        }
        if (t > 15.0f && !pickup) {
            pickup = true;
            Play(Sfx::PICKUP);
        }
        if (t > 30.0f && !radio) {
            radio = true;
            Play(Sfx::RADIO_BLIP);
            DuckMusic(2.5f);
        }
        if (t > 41.0f && !zeppelin) {
            zeppelin = true;
            Play3D(Sfx::BIG_EXPLOSION, plane + Vec3(0, 150, -400), 1.0f);
        }
        Update(dt);
    });
    DestroyEngine(player);
    for (EngineId e : pirates)
        DestroyEngine(e);
    c.Save(name);
    FindBlips(name, c.data.data(), c.data.size() / 2, 2, MIX_RATE);
    SetScene(Scene::MENU);
    Settle();
}

static void SaveMusicChanges()
{
    Capture c;
    c.Run(24.0f, [](float t, float dt) {
        Music m = t < 6.0f ? Music::TITLE : (t < 12.0f ? Music::COMBAT : Music::VICTORY);
        SetMusic(m);
        if (m == Music::VICTORY)
            SetMusicNext(Music::TITLE);
        Update(dt);
    });
    c.Save("scene_music_changes");
    Settle();
}

// The game's music path, three times round: TITLE (silence in the first round), COMBAT (engines, guns), BOSS,
// VICTORY with TITLE queued after it (the results screen), then NONE. Prints the mixer's cost per 60 Hz frame
// (800 output frames) in each state, which must not grow from one round to the next.
static void MeasureTransitions()
{
    printf("Music transitions (mixer cost per 60 Hz frame of audio, average / worst, and voices):\n");
    EngineId player = CreateEngine(EngineType::PLAYER);
    EngineId pirates[6];
    for (EngineId& e : pirates)
        e = CreateEngine(EngineType::PIRATE);
    struct Stage {
        const char* name;
        float seconds;
        bool fight;
    };
    constexpr Stage STAGES[5] = {
        {"TITLE", 12.0f, false}, {"COMBAT", 15.0f, true}, {"BOSS", 15.0f, true},
        {"VICTORY+TITLE", 12.0f, false}, {"NONE", 6.0f, false},
    };
    constexpr int FRAMES = 800;
    static int16_t buffer[FRAMES * 2];
    float t = 0.0f;
    for (int round = 0; round < 3; ++round) {
        for (int stage = 0; stage < 5; ++stage) {
            const Stage& st = STAGES[stage];
            switch (stage) {
            case 0:
                SetMusic(round == 0 ? Music::NONE : Music::TITLE);
                break;
            case 1:
                SetMusic(Music::COMBAT);
                break;
            case 2:
                SetMusic(Music::BOSS);
                break;
            case 3:
                SetMusic(Music::NONE);
                SetMusic(Music::VICTORY);
                SetMusicNext(Music::TITLE);
                break;
            default:
                SetMusic(Music::NONE);
                break;
            }
            double total = 0.0;
            double worst = 0.0;
            int frames = (int)(st.seconds * 60.0f);
            int voices = 0;
            for (int f = 0; f < frames; ++f) {
                float dt = 1.0f / 60.0f;
                t += dt;
                SetListener(Vec3(0, 2, 12), Vec3(0, 0, -1), Vec3(0, 1, 0));
                float volume = st.fight ? 1.0f : 0.0f;
                SetEngine(player, Vec3(), Vec3(0, 0, -80), 0.7f, volume);
                for (int i = 0; i < 6; ++i)
                    SetEngine(pirates[i], Vec3(100.0f * (float)i, 20, -200), Vec3(0, 0, -70), 0.6f, volume);
                if (st.fight && f % 4 == 0)
                    Play(Sfx::GUN, 0.5f);
                Update(dt);
                double start = Now();
                host::Render(buffer, FRAMES);
                double cost = Now() - start;
                if (f >= frames / 2) {
                    total += cost;
                    if (cost > worst)
                        worst = cost;
                }
                if (MixerActiveVoices() > voices)
                    voices = MixerActiveVoices();
            }
            printf("  round %d %-14s %6.1f us / %6.1f us  voices %2d\n", round + 1, st.name,
                   total / (frames - frames / 2) * 1e6, worst * 1e6, voices);
        }
    }
    DestroyEngine(player);
    for (EngineId e : pirates)
        DestroyEngine(e);
    Settle();
}

// The zeppelin's death as the game should play it: boss music, the fall bed for 18 s (the hull 400 m away, falling
// faster), then ZEPPELIN_DEATH and VICTORY at impact.
static void SaveZeppelinFall()
{
    SetMusic(Music::BOSS);
    EngineId fall = CreateEngine(EngineType::ZEPPELIN_FALL);
    Capture c;
    c.Run(18.0f, [&](float t, float dt) {
        float k = t / 18.0f;
        SetListener(Vec3(0, 300, 0), Vec3(0, 0, -1), Vec3(0, 1, 0));
        SetEngine(fall, Vec3(100.0f, 400.0f - 380.0f * k * k, -400.0f), Vec3(0, -40.0f * k, -10), k, 1.0f);
        Update(dt);
    });
    DestroyEngine(fall);
    Play(Sfx::ZEPPELIN_DEATH);
    SetMusic(Music::NONE);
    SetMusic(Music::VICTORY);
    c.Run(10.0f, [&](float, float dt) {
        Update(dt);
    });
    c.Save("scene_zeppelin_fall");
    Settle();
}

// The end of a won mission as the game plays it: the zeppelin hits the sea (ZEPPELIN_DEATH, explosions, VICTORY
// with the title theme queued after it), the results come up 8 s later. Checks the hand-over for holes.
static void SaveVictoryEnding()
{
    EngineId player = CreateEngine(EngineType::PLAYER);
    bool results = false;
    Capture c;
    SetMusic(Music::BOSS);
    c.Run(4.0f, [&](float, float dt) {
        SetEngine(player, Vec3(), Vec3(), 0.6f, 1.0f);
        Update(dt);
    });
    Play(Sfx::ZEPPELIN_DEATH);
    Play3D(Sfx::BIG_EXPLOSION, Vec3(0, 0, -300));
    SetMusic(Music::NONE);
    SetMusic(Music::VICTORY);
    SetMusicNext(Music::TITLE);
    c.Run(16.0f, [&](float t, float dt) {
        SetEngine(player, Vec3(), Vec3(), 0.6f, results ? 0.0f : 1.0f);
        if (t >= 8.0f && !results) {
            results = true;
            SetEngine(player, Vec3(), Vec3(), 0.0f, 0.0f);
            FadeOutEffects();
        }
        Update(dt);
    });
    DestroyEngine(player);
    c.Save("scene_victory_ending");

    // The quietest 50 ms from the impact to the end: the hand-over must never leave a hole.
    size_t window = (size_t)MIX_RATE / 20 * 2;
    double quietest = 0.0;
    for (size_t at = (size_t)MIX_RATE * 4 * 2; at + window <= c.data.size(); at += window) {
        double sum = 0.0;
        for (size_t i = at; i < at + window; ++i)
            sum += (double)c.data[i] * c.data[i];
        double level = 10.0 * log10(sum / (double)window / 1073741824.0 + 1e-12);
        if (at == (size_t)MIX_RATE * 4 * 2 || level < quietest)
            quietest = level;
    }
    printf("    quietest 50 ms after the impact: %.1f dBFS\n", quietest);
    Settle();
}

// RMS (dBFS) of the gun at the game's level and rate (14 a second, alternating sides) against the player's engine
// at cruise heard from the chase camera, each alone.
static void MeasureGunAgainstEngine()
{
    EngineId player = CreateEngine(EngineType::PLAYER);
    Capture engine;
    engine.Run(3.0f, [&](float, float dt) {
        SetListener(Vec3(0, 2, 12), Vec3(0, 0, -1), Vec3(0, 1, 0));
        SetEngine(player, Vec3(), Vec3(), 0.6f, 1.0f);
        Update(dt);
    });
    DestroyEngine(player);
    Settle();
    Capture gun;
    float next = 0.0f;
    bool left = false;
    audio::Rng pitch(77);
    gun.Run(3.0f, [&](float t, float dt) {
        while (next <= t) {
            Play(Sfx::GUN, 0.55f, left ? -0.45f : 0.45f, pitch.Range(0.96f, 1.04f));
            left = !left;
            next += 1.0f / 14.0f;
        }
        Update(dt);
    });
    gun.Save("scene_gun_alone");

    // The same burst over the cruising engine, as the player hears it.
    player = CreateEngine(EngineType::PLAYER);
    Capture both;
    next = 0.0f;
    both.Run(5.0f, [&](float t, float dt) {
        SetListener(Vec3(0, 2, 12), Vec3(0, 0, -1), Vec3(0, 1, 0));
        SetEngine(player, Vec3(), Vec3(), 0.6f, 1.0f);
        while (next <= t && t > 1.0f && t < 4.0f) {
            Play(Sfx::GUN, 0.55f, left ? -0.45f : 0.45f, pitch.Range(0.96f, 1.04f));
            left = !left;
            next += 1.0f / 14.0f;
        }
        if (next < t && t <= 1.0f)
            next = 1.0f;
        Update(dt);
    });
    DestroyEngine(player);
    both.Save("scene_gun_burst_over_engine");
    printf("Gun against engine (RMS over 1-3 s):\n");
    const char* names[2] = {"player engine at cruise", "gun at 14 Hz"};
    const Capture* captures[2] = {&engine, &gun};
    for (int c = 0; c < 2; ++c) {
        const std::vector<int16_t>& d = captures[c]->data;
        double sum = 0.0;
        size_t from = (size_t)MIX_RATE * 2;
        for (size_t i = from; i < d.size(); ++i)
            sum += (double)d[i] * d[i];
        printf("  %-26s %6.1f dBFS\n", names[c], 10.0 * log10(sum / (double)(d.size() - from) / 1073741824.0));
    }
    Settle();
}

// The rain against the player's engine at cruise, as the game sets them (weather.cpp: volume 0.4 + 0.35 x rain,
// throttle the rain, boost the speed's share x the rain): each alone and over the engine, with their levels. The
// engine must stay clearly above even a storm.
static double RmsDb(const std::vector<int16_t>& d, size_t from)
{
    double sum = 0.0;
    for (size_t i = from; i < d.size(); ++i)
        sum += (double)d[i] * d[i];
    return 10.0 * log10(sum / (double)(d.size() - from) / 1073741824.0 + 1e-12);
}

// The same, weighted roughly as the ear hears it (a 12 dB/octave cut below 400 Hz, as A-weighting does): rain is
// mostly high hiss and the engine mostly low thump, so plain RMS flatters the engine.
static double WeightedDb(const std::vector<int16_t>& d, size_t from)
{
    Biquad ear;
    ear.SetHighpass(400.0f, 0.7f, (float)MIX_RATE);
    double sum = 0.0;
    for (size_t i = 0; i + 1 < d.size(); i += 2) {
        float v = ear.Process(((float)d[i] + (float)d[i + 1]) * 0.5f);
        if (i >= from)
            sum += (double)v * v;
    }
    return 10.0 * log10(sum / (double)((d.size() - from) / 2) / 1073741824.0 + 1e-12);
}

static void MeasureRainAgainstEngine()
{
    printf("Rain against the engine (RMS over 2-6 s, and weighted for the ear):\n");
    double weighted = 0.0;
    auto run = [&](bool engineOn, float rain, const char* name) {
        EngineId player = engineOn ? CreateEngine(EngineType::PLAYER) : -1;
        EngineId drops = rain > 0.0f ? CreateEngine(EngineType::RAIN) : -1;
        Capture c;
        c.Run(6.0f, [&](float, float dt) {
            SetListener(Vec3(0, 2, 12), Vec3(0, 0, -1), Vec3(0, 1, 0));
            if (player >= 0)
                SetEngine(player, Vec3(), Vec3(), 0.6f, 1.0f);
            if (drops >= 0)
                SetEngine(drops, Vec3(0, 2, 12), Vec3(), rain, 0.4f + 0.35f * rain, 0.54f * rain);
            Update(dt);
        });
        if (player >= 0)
            DestroyEngine(player);
        if (drops >= 0)
            DestroyEngine(drops);
        if (name != nullptr)
            c.Save(name);
        double level = RmsDb(c.data, (size_t)MIX_RATE * 4);
        weighted = WeightedDb(c.data, (size_t)MIX_RATE * 4);
        Settle();
        return level;
    };
    double engine = run(true, 0.0f, nullptr);
    double engineWeighted = weighted;
    const float rains[3] = {0.3f, 0.75f, 1.0f};
    const char* names[3] = {"light rain", "heavy rain", "storm"};
    const char* files[3] = {"scene_rain_light_over_engine", "scene_rain_heavy_over_engine", "scene_storm_over_engine"};
    printf("  %-26s %6.1f dBFS, weighted %6.1f\n", "player engine at cruise", engine, engineWeighted);
    for (int i = 0; i < 3; ++i) {
        double alone = run(false, rains[i], nullptr);
        double aloneWeighted = weighted;
        run(true, rains[i], files[i]);
        printf("  %-26s %6.1f dBFS, weighted %6.1f (%.1f dB under the engine, weighted %.1f)\n", names[i], alone,
               aloneWeighted, engine - alone, engineWeighted - aloneWeighted);
    }
}

// --- Whistle search

// In-place radix-2 FFT of n (a power of two) complex values.
static void Fft(std::vector<float>& re, std::vector<float>& im)
{
    size_t n = re.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (size_t length = 2; length <= n; length <<= 1) {
        double angle = -2.0 * 3.14159265358979 / (double)length;
        for (size_t i = 0; i < n; i += length) {
            for (size_t k = 0; k < length / 2; ++k) {
                float wr = (float)cos(angle * (double)k);
                float wi = (float)sin(angle * (double)k);
                size_t a = i + k;
                size_t b = i + k + length / 2;
                float xr = re[b] * wr - im[b] * wi;
                float xi = re[b] * wi + im[b] * wr;
                re[b] = re[a] - xr;
                im[b] = im[a] - xi;
                re[a] += xr;
                im[a] += xi;
            }
        }
    }
}

// Looks for whistle-like tones in a recording (interleaved stereo, or mono): narrow spectral peaks above 1.2 kHz that
// stand 18 dB over their neighbourhood and are not drowned by the rest of the spectrum (within 30 dB of its loudest
// band), held for 250 ms or more at about the same frequency, below 0.42 of the rate (the edge of a band-limited
// noise is not a tone). Prints each, or "none".
static void FindWhistles(const std::string& name, const int16_t* data, size_t frames, int channels, int rate)
{
    constexpr size_t N = 2048;
    size_t hop = N / 2;
    std::vector<float> window(N);
    for (size_t i = 0; i < N; ++i)
        window[i] = 0.5f - 0.5f * (float)cos(2.0 * 3.14159265358979 * (double)i / (double)(N - 1));
    float binHz = (float)rate / (float)N;
    int lowBin = (int)(1200.0f / binHz);
    int highBin = (int)(0.42f * (float)N);
    float trackHz = 0.0f;
    float trackStart = 0.0f;
    int trackFrames = 0;
    int found = 0;
    std::vector<float> re(N);
    std::vector<float> im(N);
    std::vector<float> db(N / 2);
    for (size_t at = 0; at + N <= frames; at += hop) {
        for (size_t i = 0; i < N; ++i) {
            float v = 0.0f;
            for (int c = 0; c < channels; ++c)
                v += (float)data[(at + i) * (size_t)channels + (size_t)c];
            re[i] = v * window[i];
            im[i] = 0.0f;
        }
        Fft(re, im);
        float loudest = -1e9f;
        for (size_t k = 1; k < N / 2; ++k) {
            db[k] = 10.0f * log10f(re[k] * re[k] + im[k] * im[k] + 1e-3f);
            loudest = fmaxf(loudest, db[k]);
        }
        float bestHz = 0.0f;
        float bestProminence = 0.0f;
        for (int k = lowBin; k < highBin; ++k) {
            if (db[(size_t)k] < db[(size_t)k - 1] || db[(size_t)k] < db[(size_t)k + 1])
                continue;
            float around = 0.0f;
            int count = 0;
            for (int d = 6; d <= 14; ++d) {
                around += db[(size_t)(k - d)] + db[(size_t)(k + d)];
                count += 2;
            }
            float prominence = db[(size_t)k] - around / (float)count;
            if (prominence > 18.0f && db[(size_t)k] > loudest - 30.0f && prominence > bestProminence) {
                bestProminence = prominence;
                bestHz = (float)k * binHz;
            }
        }
        float t = (float)at / (float)rate;
        if (bestHz > 0.0f && trackFrames > 0 && fabsf(bestHz - trackHz) < trackHz * 0.04f) {
            ++trackFrames;
            continue;
        }
        float held = (float)(trackFrames * (int)hop) / (float)rate;
        if (trackFrames > 0 && held >= 0.25f && found < 6) {
            printf("    whistle? %s: %.0f Hz for %.2f s at %.1f s\n", name.c_str(), trackHz, held, trackStart);
            ++found;
        }
        trackFrames = bestHz > 0.0f ? 1 : 0;
        trackHz = bestHz;
        trackStart = t;
    }
    if (found == 0)
        printf("    no whistle-like tones in %s\n", name.c_str());
}

// Looks for short tonal blips (the "plink" of a struck small bar or a water drop): a narrow spectral peak above
// 1 kHz, standing 14 dB over its neighbourhood (a band of noise does not), within 24 dB of the loudest band above
// 1 kHz, held at about the same frequency for 20 to 300 ms. Prints each with its time, at most 12, or "none".
static void FindBlips(const std::string& name, const int16_t* data, size_t frames, int channels, int rate)
{
    size_t n = rate >= 44100 ? 1024 : 512;
    size_t hop = n / 4;
    std::vector<float> window(n);
    for (size_t i = 0; i < n; ++i)
        window[i] = 0.5f - 0.5f * (float)cos(2.0 * 3.14159265358979 * (double)i / (double)(n - 1));
    float binHz = (float)rate / (float)n;
    int lowBin = (int)(1000.0f / binHz);
    int highBin = (int)(0.42f * (float)n);
    std::vector<float> re(n);
    std::vector<float> im(n);
    std::vector<float> db(n / 2);
    // Up to 4 peaks tracked at once: frequency, start frame, frames held, matched this frame.
    struct Track {
        float hz;
        size_t start;
        int held;
        bool seen;
    };
    std::vector<Track> tracks;
    int found = 0;
    float frameSeconds = (float)hop / (float)rate;
    auto finish = [&](const Track& t) {
        float seconds = (float)t.held * frameSeconds;
        if (seconds < 0.02f || seconds > 0.3f)
            return;
        if (found < 12)
            printf("    blip: %s: %.0f Hz for %.0f ms at %.2f s\n", name.c_str(), t.hz, seconds * 1000.0f,
                   (float)t.start / (float)rate);
        ++found;
    };
    for (size_t at = 0; at + n <= frames; at += hop) {
        for (size_t i = 0; i < n; ++i) {
            float v = 0.0f;
            for (int c = 0; c < channels; ++c)
                v += (float)data[(at + i) * (size_t)channels + (size_t)c];
            re[i] = v * window[i];
            im[i] = 0.0f;
        }
        Fft(re, im);
        float loudest = -1e9f;
        for (size_t k = 1; k < n / 2; ++k) {
            db[k] = 10.0f * log10f(re[k] * re[k] + im[k] * im[k] + 1e-3f);
            if ((int)k >= lowBin)
                loudest = fmaxf(loudest, db[k]);
        }
        for (Track& t : tracks)
            t.seen = false;
        bool audible = loudest > 60.0f;
        for (int k = lowBin + 10; k < highBin - 10 && audible; ++k) {
            if (db[(size_t)k] < db[(size_t)k - 1] || db[(size_t)k] < db[(size_t)k + 1])
                continue;
            float around = 0.0f;
            for (int d = 4; d <= 10; ++d)
                around += db[(size_t)(k - d)] + db[(size_t)(k + d)];
            float prominence = db[(size_t)k] - around / 14.0f;
            if (prominence < 14.0f || db[(size_t)k] < loudest - 24.0f)
                continue;
            float hz = (float)k * binHz;
            bool matched = false;
            for (Track& t : tracks) {
                if (!t.seen && fabsf(t.hz - hz) < t.hz * 0.03f + binHz) {
                    t.seen = true;
                    ++t.held;
                    matched = true;
                    break;
                }
            }
            if (!matched && tracks.size() < 8)
                tracks.push_back({hz, at, 1, true});
        }
        for (size_t i = 0; i < tracks.size();) {
            if (tracks[i].seen) {
                ++i;
                continue;
            }
            finish(tracks[i]);
            tracks.erase(tracks.begin() + (long)i);
        }
    }
    for (const Track& t : tracks)
        finish(t);
    if (found == 0)
        printf("    no tonal blips in %s\n", name.c_str());
    else if (found > 12)
        printf("    ... %d tonal blips in %s in all\n", found, name.c_str());
}

// --- Music states, the montage and the calls

// A music state as the game plays it: the track, the scene, how long, and the fight's intensity over time.
struct MusicState {
    const char* name;
    Music music;
    Scene scene;
    float seconds;
    float (*intensity)(float t);
};

static float NoFight(float t)
{
    (void)t;
    return 0.0f;
}

// Combat: quiet patrol, enemies close in, the worst of it, then it eases.
static float CombatArc(float t)
{
    if (t < 20.0f)
        return 0.05f;
    if (t < 40.0f)
        return 0.4f;
    if (t < 65.0f)
        return 0.95f;
    return 0.25f;
}

// The boss: the zeppelin arrives, then its escorts and guns are all over the player.
static float BossArc(float t)
{
    return t < 20.0f ? 0.2f : (t < 30.0f ? 0.5f : 0.95f);
}

static void SaveMusic()
{
    printf("Music (%d Hz stereo, through the DSP model):\n", MIX_RATE);
    const MusicState states[] = {
        {"music_title", Music::TITLE, Scene::MENU, 100.0f, NoFight},
        {"music_briefing", Music::BRIEFING, Scene::MENU, 48.0f, NoFight},
        {"music_combat_rising", Music::COMBAT, Scene::SEA, 80.0f, CombatArc},
        {"music_boss", Music::BOSS, Scene::SEA, 60.0f, BossArc},
        {"music_victory", Music::VICTORY, Scene::MENU, 16.0f, NoFight},
        {"music_defeat", Music::DEFEAT, Scene::MENU, 16.0f, NoFight},
    };
    for (const MusicState& state : states) {
        SetScene(state.scene);
        Capture c;
        c.Run(state.seconds, [&](float t, float dt) {
            SetMusic(state.music);
            SetCombatIntensity(state.intensity(t));
            Update(dt);
        });
        c.Save(state.name);
        FindWhistles(state.name, c.data.data(), c.data.size() / 2, 2, MIX_RATE);
        FindBlips(state.name, c.data.data(), c.data.size() / 2, 2, MIX_RATE);
        const Song& song = GetSong(state.music);
        printf("    %zu events, %.1f s per pass\n", song.events.size(),
               (double)song.lengthTicks * 60.0 / (song.bpm * TICKS_PER_BEAT));
        Settle();
    }

    // Combat at each intensity alone, 20 s each, for comparing the layers.
    SetScene(Scene::SEA);
    const float levels[3] = {0.0f, 0.4f, 1.0f};
    const char* names[3] = {"music_combat_base", "music_combat_engaged", "music_combat_heavy"};
    for (int i = 0; i < 3; ++i) {
        Capture c;
        c.Run(20.0f, [&](float, float dt) {
            SetMusic(Music::COMBAT);
            SetCombatIntensity(levels[i]);
            Update(dt);
        });
        c.Save(names[i]);
        Settle();
    }
    SetScene(Scene::MENU);
}

// One effect of the montage: when, which, 2D or at a distance, and the scene it plays in.
struct MontageCue {
    float at;
    Sfx sfx;
    float distance;     // 0: a 2D sound
    float pitch;
};

// Every effect the fight has, in turn, with room around each, over the island (and the canyon for the last ones):
// guns, hits, a rocket, near and far explosions, splashes, the player hit, the zeppelin, the interface.
static void SaveMontage()
{
    printf("Effects montage:\n");
    std::vector<MontageCue> cues;
    float t = 0.5f;
    for (int i = 0; i < 20; ++i)
        cues.push_back({t + (float)i / 14.0f, Sfx::GUN, 0.0f, 1.0f + 0.03f * (float)(i % 3)});
    t += 2.2f;
    for (int i = 0; i < 6; ++i)
        cues.push_back({t + 0.35f * (float)i, Sfx::HIT, 40.0f, 1.2f});
    t += 2.8f;
    cues.push_back({t, Sfx::ROCKET, 0.0f, 1.0f});
    t += 2.2f;
    cues.push_back({t, Sfx::EXPLOSION, 60.0f, 1.0f});
    t += 3.5f;
    cues.push_back({t, Sfx::EXPLOSION, 900.0f, 1.0f});
    t += 5.0f;
    cues.push_back({t, Sfx::SPLASH, 80.0f, 1.0f});
    t += 2.0f;
    for (int i = 0; i < 3; ++i)
        cues.push_back({t + 0.7f * (float)i, Sfx::CRUNCH, 0.0f, 1.0f});
    t += 2.6f;
    cues.push_back({t, Sfx::GLASS_CRACK, 0.0f, 1.0f});
    t += 1.5f;
    cues.push_back({t, Sfx::SPUTTER, 0.0f, 1.0f});
    t += 1.5f;
    cues.push_back({t, Sfx::OVERHEAT, 0.0f, 1.0f});
    t += 1.8f;
    cues.push_back({t, Sfx::KILL_STING, 0.0f, 1.0f});
    t += 1.5f;
    cues.push_back({t, Sfx::RADIO_BLIP, 0.0f, 1.0f});
    t += 1.0f;
    cues.push_back({t, Sfx::WARNING, 0.0f, 1.0f});
    t += 1.2f;
    cues.push_back({t, Sfx::PICKUP, 0.0f, 1.0f});
    t += 1.5f;
    cues.push_back({t, Sfx::RING, 0.0f, 1.0f});
    t += 2.0f;
    cues.push_back({t, Sfx::STUNT, 0.0f, 1.0f});
    t += 2.0f;
    cues.push_back({t, Sfx::BIG_EXPLOSION, 300.0f, 1.0f});
    t += 7.0f;
    cues.push_back({t, Sfx::ZEPPELIN_DEATH, 0.0f, 1.0f});
    t += 9.0f;
    float canyonFrom = t;
    cues.push_back({t, Sfx::EXPLOSION, 150.0f, 1.0f});
    t += 4.0f;
    for (int i = 0; i < 10; ++i)
        cues.push_back({t + (float)i / 14.0f, Sfx::GUN, 0.0f, 1.0f});
    t += 3.0f;
    cues.push_back({t, Sfx::MENU_MOVE, 0.0f, 1.0f});
    cues.push_back({t + 0.4f, Sfx::MENU_SELECT, 0.0f, 1.0f});
    t += 2.0f;
    size_t next = 0;
    Capture c;
    c.Run(t, [&](float now, float dt) {
        SetScene(now < canyonFrom ? Scene::ISLAND : Scene::CANYON);
        SetListener(Vec3(), Vec3(0, 0, -1), Vec3(0, 1, 0));
        while (next < cues.size() && cues[next].at <= now) {
            const MontageCue& cue = cues[next++];
            if (cue.distance > 0.0f)
                Play3D(cue.sfx, Vec3(cue.distance * 0.3f, 0.0f, -cue.distance), 1.0f, cue.pitch);
            else
                Play(cue.sfx, 1.0f, 0.0f, cue.pitch);
        }
        Update(dt);
    });
    c.Save("sfx_montage");
    FindWhistles("sfx_montage", c.data.data(), c.data.size() / 2, 2, MIX_RATE);
    FindBlips("sfx_montage", c.data.data(), c.data.size() / 2, 2, MIX_RATE);
    SetScene(Scene::MENU);
    Settle();
}

// The apes' calls alone, each variant, with gaps (the calls' own ration is passed by waiting it out): Red's barks,
// pain and scream, the gorillas' war cries, grunts and death roars, over the radio and the cockpit as in the game.
static void SaveCalls()
{
    printf("Calls:\n");
    const Sfx calls[] = {Sfx::MONKEY_CHEER, Sfx::MONKEY_HURT, Sfx::BABOON_DOWN, Sfx::ENEMY_TAUNT, Sfx::GORILLA_HURT,
                         Sfx::GORILLA_DOWN};
    std::vector<std::pair<float, Sfx>> cues;
    float t = 0.5f;
    for (Sfx call : calls) {
        for (int v = 0; v < SfxVariantCount(call); ++v) {
            cues.push_back({t, call});
            float seconds = (float)SfxVariant(call, v).frames / (float)SfxVariant(call, v).rate;
            t += fmaxf(3.0f, seconds + 1.2f);
        }
        t += 1.0f;
    }
    SetScene(Scene::ISLAND);
    size_t next = 0;
    Capture c;
    c.Run(t, [&](float now, float dt) {
        while (next < cues.size() && cues[next].first <= now)
            Play(cues[next++].second, 1.0f);
        Update(dt);
    });
    c.Save("calls");
    FindWhistles("calls", c.data.data(), c.data.size() / 2, 2, MIX_RATE);
    SetScene(Scene::MENU);
    Settle();
}

// Bullet hits alone: a burst of 20 rapid hits as the guns land them (14 a second, the game's pitch spread), then
// single hits with room around them, and three hits on the player's own plane.
static void SaveHits()
{
    printf("Hits:\n");
    SetScene(Scene::ISLAND);
    audio::Rng spread(91);
    Capture c;
    float next = 0.3f;
    int burst = 0;
    float single = 2.5f;
    int singles = 0;
    float own = 7.5f;
    int owns = 0;
    c.Run(10.0f, [&](float now, float dt) {
        SetListener(Vec3(), Vec3(0, 0, -1), Vec3(0, 1, 0));
        while (burst < 20 && next <= now) {
            Play3D(Sfx::HIT, Vec3(spread.Range(-20.0f, 20.0f), 0.0f, -60.0f), 0.7f, spread.Range(1.1f, 1.3f));
            next += 1.0f / 14.0f;
            ++burst;
        }
        while (singles < 8 && single <= now) {
            Play3D(Sfx::HIT, Vec3(10.0f, 0.0f, -40.0f), 0.8f, spread.Range(1.1f, 1.3f));
            single += 0.6f;
            ++singles;
        }
        while (owns < 3 && own <= now) {
            Play(Sfx::CRUNCH, 1.0f, 0.0f, spread.Range(0.94f, 1.06f));
            own += 0.7f;
            ++owns;
        }
        Update(dt);
    });
    c.Save("hits");
    FindWhistles("hits", c.data.data(), c.data.size() / 2, 2, MIX_RATE);
    FindBlips("hits", c.data.data(), c.data.size() / 2, 2, MIX_RATE);
    SetScene(Scene::MENU);
    Settle();
}

// The sound check (soundcheck.cpp) as the game plays it with soundcheck=1 in autoplay.txt, for comparing with a
// recording of the game: build/audio/soundcheck.wav.
static void SaveSoundCheck()
{
    printf("Sound check:\n");
    StartSoundCheck();
    Capture c;
    bool running = true;
    float length = 0.0f;
    while (running) {
        c.Run(1.0f, [&](float now, float dt) {
            running = StepSoundCheck(length + now) && running;
            Update(dt);
        });
        length += 1.0f;
    }
    c.Save("soundcheck");
    SetScene(Scene::MENU);
    Settle();

    // The same without the DSP model (no compressor), for measuring the music's stems against each other.
    host::SetDsp(false);
    StartSoundCheck();
    Capture dry;
    running = true;
    length = 0.0f;
    while (running) {
        dry.Run(1.0f, [&](float now, float dt) {
            running = StepSoundCheck(length + now) && running;
            Update(dt);
        });
        length += 1.0f;
    }
    dry.Save("soundcheck_dry");
    host::SetDsp(true);
    SetScene(Scene::MENU);
    Settle();
}

// The mixer's cost on the host for each part alone, per 60 Hz frame of audio: the combat music at full intensity,
// six engines, and a fight's effects (14 shots a second, hits, an explosion every 2 s) as the mixer would play them
// (on the Xbox the APU's voices play the effects instead).
static void MeasureParts()
{
    printf("Mixer cost by part (host, microseconds per 60 Hz frame, average over 10 s):\n");
    constexpr int FRAMES = 800;
    static int16_t music[FRAMES * 2];
    static int16_t effects[FRAMES * 2];
    auto measure = [&](const char* name, auto step) {
        double total = 0.0;
        int frames = 600;
        for (int f = 0; f < frames; ++f) {
            step(f);
            Update(1.0f / 60.0f);
            double start = Now();
            MixerRender(music, effects, nullptr, FRAMES);
            total += Now() - start;
        }
        printf("  %-28s %6.1f us\n", name, total / frames * 1e6);
        Settle();
    };
    measure("nothing playing", [](int) {
        SetMusic(Music::NONE);
    });
    measure("combat music, intensity 1", [](int) {
        SetMusic(Music::COMBAT);
        SetCombatIntensity(1.0f);
    });
    SetMusic(Music::NONE);
    Settle();
    EngineId engines[6];
    for (EngineId& e : engines)
        e = CreateEngine(EngineType::PIRATE);
    measure("six engines", [&](int) {
        SetListener(Vec3(0, 2, 12), Vec3(0, 0, -1), Vec3(0, 1, 0));
        for (int i = 0; i < 6; ++i)
            SetEngine(engines[i], Vec3(60.0f * (float)i, 20, -150), Vec3(0, 0, -70), 0.6f, 1.0f, i == 0 ? 0.5f : 0.0f);
    });
    for (EngineId e : engines)
        DestroyEngine(e);
    EngineId fight[6];
    for (EngineId& e : fight)
        e = CreateEngine(EngineType::PIRATE);
    measure("combat music + six engines", [&](int) {
        SetMusic(Music::COMBAT);
        SetCombatIntensity(1.0f);
        SetListener(Vec3(0, 2, 12), Vec3(0, 0, -1), Vec3(0, 1, 0));
        for (int i = 0; i < 6; ++i)
            SetEngine(fight[i], Vec3(60.0f * (float)i, 20, -150), Vec3(0, 0, -70), 0.6f, 1.0f, i == 0 ? 0.5f : 0.0f);
    });
    for (EngineId e : fight)
        DestroyEngine(e);
    SetMusic(Music::NONE);
    Settle();
    measure("a fight's effects", [](int f) {
        SetListener(Vec3(), Vec3(0, 0, -1), Vec3(0, 1, 0));
        if (f % 4 == 0)
            Play(Sfx::GUN, 0.5f);
        if (f % 25 == 0)
            Play3D(Sfx::HIT, Vec3(0, 0, -100), 0.7f);
        if (f % 120 == 0)
            Play3D(Sfx::EXPLOSION, Vec3(50, 0, -200), 1.0f);
    });
}

int main(int argc, char** argv)
{
    if (argc < 2) {
        printf("usage: audio_render OUT_DIR\n");
        return 1;
    }
    outDir = argv[1];

    // The bank in the order Init builds it, each part timed (Init then finds it built).
    double start = Now();
    BuildTitleMusic();
    double title = Now();
    BuildMenuSounds();
    BuildSfxBank();
    double effects = Now();
    BuildMusic();
    double music = Now();
    bool ok = Init();
    double synthesis = Now() - start;
    printf("Init: %s, synthesis %.1f ms (title music %.1f, effects %.1f, other music %.1f); bank memory: effects + "
           "engines %.2f MB, music %.2f MB\n", ok ? "ok" : "FAILED", synthesis * 1000.0, (title - start) * 1000.0,
           (effects - title) * 1000.0, (music - effects) * 1000.0, SfxBankBytes() / 1048576.0,
           MusicBankBytes() / 1048576.0);
    const char* errors = MusicDataErrors();
    if (errors[0]) {
        printf("Music data errors:\n%s", errors);
        return 1;
    }
    SaveEffects();
    SaveGunBurst();
    SaveEngineSweep();
    SaveFlyBy();
    double battleStart = mixSeconds;
    double battleAudio = mixedAudio;
    SaveBattle(true, "scene_battle");
    SaveBattle(false, "scene_battle_effects");
    double battleCost = (mixSeconds - battleStart) / (mixedAudio - battleAudio);
    SaveMusicChanges();
    MeasureTransitions();
    MeasureGunAgainstEngine();
    MeasureRainAgainstEngine();
    SaveZeppelinFall();
    SaveVictoryEnding();
    SaveMusic();
    SaveMontage();
    SaveCalls();
    SaveHits();
    SaveSoundCheck();
    MeasureParts();
    printf("Mixing cost: %.2f ms per second of audio overall, %.2f ms per second in the battle scene\n",
           mixSeconds / mixedAudio * 1000.0, battleCost * 1000.0);
    return 0;
}
