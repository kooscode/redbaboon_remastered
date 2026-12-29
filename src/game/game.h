// Game: the mission "Raid on Isla Platano" (docs/design.md §2, §3, §8). What main.cpp and the host tests use:
// asset loading, the mission's fixed-step update and drawing, the title fly-by, the menu screens and the autopilot.
#pragma once

#include "platform/input.h"
#include "platform/platform.h"

#include <stdint.h>

namespace content {
struct Terrain;
}

namespace game {

// The fixed simulation step (docs/design.md §4).
constexpr float STEP = 1.0f / 60.0f;

// --- Assets

// Called between loading steps (what is being built, 0..1 done), on the loading thread: it must not draw.
using ProgressFunction = void (*)(const char* what, float fraction);

// Makes the title logo texture, so the loading screen can show it (call right after render::Init).
void LoadLogo();

// Generates every mesh and texture (content) and hands them to the renderer. Runs on a loading thread of its own
// while the main thread draws the loading screen. Returns false on failure.
bool LoadAssets(ProgressFunction progress);

// --- Loading screen (loading_screen.cpp): a serial's opening reel while the loading thread builds the world.

// Makes the screen's own textures (paper, grain, vignette, the fighter's silhouette). Main thread, before loading.
void PrepareLoadingScreen();
// Draws the island's survey map and its route for the screen (LoadAssets calls it once the terrain exists).
void MakeLoadingMap(const content::Terrain& terrain);
// Starts a frame with nothing in 3D, for the loading screen alone.
void BeginLoadingFrame();
// Overlay: the loading screen at `time` seconds from its start, with the loading's progress (0..1) and step name
// (LoadAssets's progress names); opacity below 1 lets the frame under it show through (the dissolve at the end).
void DrawLoadingScreen(float time, float progress, const char* step, float opacity);
// How long the screen runs at least, so its cards can be read (seconds).
float LoadingScreenMinimumTime();

// The Captain's portrait on a television on the fritz, faint over the whole loading screen (intro_screen.cpp):
// its textures (made by PrepareLoadingScreen; main thread), drawn `time` seconds after the set starts tuning in at
// `strength` 0..1, and released when the loading screen is over (main thread, after its last frame).
void CreateIntroArt();
void DrawIntroPortrait(float time, float strength);
void ReleaseIntroArt();

// --- Mission seeds (seed.cpp)

// The seed of the title fly-by, and of test runs with seed=fixed in autoplay.txt.
constexpr uint32_t FIXED_SEED = 0x5EED1234u;

// autoplay.txt: key=value lines, # comments; seed=fixed, seed=0x1234ABCD or seed=<decimal>. No (valid) seed line:
// seedSet is false and each mission takes a clock seed.
// weather= names a weather for the whole mission (clear, scattered, broken, overcast, rain, storm, mist) and time= the
// time of day it starts at in percent (0 late afternoon, 22 golden hour, 42 sunset, 58 dusk, 76 night, 100 deep
// night), for test recordings; without them the seed picks the weather and the mission starts in the afternoon.
// timelapse=SECONDS runs the time of day from its start to deep night in that many seconds whatever the mission does,
// and view=sunset or view=moon holds the camera still on the sea toward the setting sun or the rising moon, without
// the HUD (to judge the light's change from one view); view=zeppelin watches the zeppelin from close by once she is
// out.
struct AutoplaySettings {
    bool seedSet = false;
    uint32_t seed = 0;
    int weather = -1;   // a WeatherKind, or -1
    int timePercent = -1;
    int timelapse = -1; // seconds, or -1
    int view = 0;       // 0 the game's camera, 1 toward the sunset, 2 toward the moon, 3 the zeppelin
    bool terrainViews = false; // terrainviews=1: the camera holds the terrain's still views (terrain_views.cpp)
    bool soundCheck = false;   // soundcheck=1: play the audio's sound check (audio.h) instead of flying
    bool gpuProfile = false;   // gpuprofile=1: the renderer measures the GPU's time and pixels by stage (render.h)
    // difficulty=easy, medium or hard; autoplay and the attract demo fly HARD without it, as before the setting.
    platform::Difficulty difficulty = platform::Difficulty::HARD;
    // scenes=20,95,...: instead of flying on, autoplay stops the mission at each of these mission seconds in turn (the
    // steps before it run at once, undrawn) and draws that frame, still, for `hold` seconds: the same pictures in every
    // run, to measure and to compare.
    static constexpr int MAX_SCENES = 16;
    int sceneCount = 0;
    int scenes[MAX_SCENES] = {};
    int hold = 12;
    int swap = 0;              // swap=8: a still scene goes this many seconds with occlusion, then as many without
    int trial = 0;             // trial=N: swap= turns the change being tried (render::SetTrial) on and off instead
    bool occlusion = true;     // occlusion=0: also draw what the island hides (render::SetOcclusion)
};
AutoplaySettings ParseAutoplaySettings(const char* text, int length);
// Turns the terrain's still views on for the missions (autoplay recordings of the ground).
void SetTerrainViews(bool on);
// A 32-bit seed from two 64-bit readings (clock counters), mixed with splitmix64.
uint32_t MixSeed(uint64_t a, uint64_t b);

// --- Difficulty (difficulty.cpp): what each level changes, in one table.

// Enemy planes per wave, the zeppelin's engines and their health, and how hard enemy fire hits the player. HARD is
// the game as it was first made, number for number.
struct DifficultyTuning {
    const char* name;      // as the menus and the HUD show it
    int wave1;             // wave 1: the raider crossing the nose, its wingman, then the rest from the left (2..4)
    int wave2Fighters;     // wave 2: fighters from the pirate tower first (1..3),
    int wave2Aces;         // then the named aces (1 or 2),
    int wave2Trailers;     // then the fighters after them
    int wave3Raiders;      // wave 3: raiders for the harbour (1..3; with 2 or more the last is the ace Scar), then
                           // the one strafing the wharf
    int escorts;           // fighters the zeppelin launches in pairs while she flies (the last stand's aces besides)
    int engines;           // her engine pods to destroy (2..4): the others are wrecked already when she arrives
    float engineHealth;    // each engine's health
    float enemyDamage;     // what enemy bullets, turret tracers and flak take off the player, as a share of HARD's
    int supplyCrates;      // crates in the supply drop when the zeppelin arrives
};

const DifficultyTuning& TuningOf(platform::Difficulty difficulty);
// The missions started from now on take this difficulty (HARD until it is set: the host tests, autoplay).
void SetDifficulty(platform::Difficulty difficulty);
platform::Difficulty CurrentDifficulty();
// The current difficulty's numbers.
const DifficultyTuning& Tuning();

// --- Mission

enum class Outcome {
    PLAYING,
    VICTORY, // the zeppelin is down and the victory cinematic has finished
    DEFEAT,  // the last life is lost
};

struct Results {
    int score = 0;
    int kills = 0;
    int aces = 0;
    int rings = 0;
    int ringCount = 0;
    int stunts = 0;
    int shotsFired = 0;
    int shotsHit = 0;
    int livesLeft = 0;
    int timeBonus = 0;
    float time = 0.0f;   // mission time in seconds
    int rank = 0;        // index into RankName
    platform::Difficulty difficulty = platform::Difficulty::HARD; // the difficulty it was flown at
};

// Frames: every Draw function below starts the frame (render::BeginFrame) unless it says it is an overlay;
// main.cpp ends each frame with render::EndFrame.

// Starts a mission whose randomness comes from seed (logged as "seed XXXXXXXX").
void StartMission(uint32_t seed);
// Fixes the next missions' sky for autoplay recordings (AutoplaySettings: -1 or 0 leave each to the game).
void OverrideSky(const AutoplaySettings& settings);
// One fixed step of the mission with this frame's controller state.
void UpdateMission(const input::State& pad, float dt);
// Draws the world and the HUD. alpha (0..1): how far the frame is between the last two steps.
void DrawMission(float alpha);
Outcome MissionOutcome();
Results MissionResults();
const char* RankName(int rank);
// Silences the engines while the game is paused (the next step turns them back on).
void PauseMission();
// Stops engine sounds and music started by the mission (when leaving it for a menu).
void StopMission();

// --- Title fly-by (a slow camera around the island)

void StartTitle();
void UpdateTitle(float dt);
void DrawTitleScene(float alpha);

// --- Menus and screens (menus.cpp)

// Overlay on the title scene: logo, PRESS START, BACK TO QUIT and the game's version (e.g. "0.03").
void DrawTitleScreen(float time, const char* version);
// Overlay on the title scene: the mission briefing, with the difficulty it will be flown at (CurrentDifficulty).
void DrawBriefing(float time);
// Overlay on the paused mission; selection: 0 Resume, 1 Options, 2 Controls, 3 Restart, 4 Quit.
void DrawPauseMenu(int selection);
// Overlay on the paused mission: the controls diagram.
void DrawControlsScreen(float time);
// Overlay on the island fly-by (ShowResultsFlyby): values count up, then the rank stamp slams in.
void DrawResults(const Results& results, float time);
// The results' sounds (count-up ticks, the stamp's thud); call once per frame with the screen's time.
void UpdateResults(float time, float dt);
// Switches the scene behind the results to the slow island fly-by (the mission keeps running under it).
void ShowResultsFlyby();
// Overlay; selection: 0 Retry, 1 Quit.
void DrawDefeat(const Results& results, int selection, float time);
// Overlay during the attract demo.
void DrawDemoBanner(float time);

constexpr int PAUSE_ITEMS = 5;
constexpr int DEFEAT_ITEMS = 2;

// --- Settings and the options menu (options.cpp)

void SetInvertY(bool invert);
bool InvertY();

// Puts settings into effect: the renderer's effects, the volumes, the flight stick (not the video mode).
void ApplySettings(const platform::Settings& settings);
const platform::Settings& CurrentSettings();

enum class OptionsResult {
    STAYING,  // the menu is still open
    CLOSED,   // closed (the settings are saved and in effect)
    RESTART,  // closed with a new resolution: the player asked to restart the game now
};

void OpenOptions();
// One frame of the menu with this frame's controller state.
OptionsResult UpdateOptions(const input::State& pad);
// Overlay on the title scene or the paused mission.
void DrawOptions(float time);
// Overlay: the renderer's frame counters in a corner (a hidden debug readout).
void DrawDebugReadout(float frameMs);

// --- Autopilot and logging (tests, attract mode)

// The controller input an AI pilot gives for the player's plane this step (same path as a real pad).
input::State AutopilotInput();

// Receives one line per mission event (phase changes, kills, deaths); nullptr turns logging off.
using LogFunction = void (*)(const char* line);
void SetLog(LogFunction log);

} // namespace game
