// RedBaboon Remastered: start-up and the main loop (docs/design.md §8). Initialises the GPU (XODK's OpenGL through
// SDL3's video), SDL3's gamepads, the sound bank (on the APU) and the content, then runs a
// fixed 1/60 s update with an accumulator and draws once per frame, interpolated between steps. The screens: title
// (island fly-by), briefing, mission, pause, results, defeat, and the attract demo (the autopilot flies the mission
// after 20 s on the title). Autoplay (a D:\autoplay.txt file or a REDBABOON_AUTOPLAY=1 build) skips the title and
// flies the mission on autopilot forever, logging each run's timeline to the debug output (the serial log).
// Every mission takes a seed from the clock (logged as "seed XXXXXXXX"), unless autoplay.txt names one: its
// key=value lines (# comments) know seed=fixed (5eed1234, repeatable test runs), seed=0x1234ABCD and seed=<decimal>;
// an empty file, or no seed line, keeps the clock seed.
#include "audio/audio.h"
#include "game/game.h"
#include "platform/input.h"
#include "platform/platform.h"
#include "render/render.h"
#include "version.h"

#include <SDL3/SDL.h>

#include <math.h>
#include <stdio.h>

#include <atomic>
#include <thread>

#ifndef REDBABOON_AUTOPLAY
#define REDBABOON_AUTOPLAY 0
#endif

namespace {

constexpr float MAX_FRAME_TIME = 0.1f;    // longer frames are clamped (no spiral of death after a hitch)
constexpr float ATTRACT_DELAY = 20.0f;    // seconds of no input on the title before the demo starts
constexpr float RESULTS_MIN_TIME = 3.0f;  // seconds before the results can be dismissed
constexpr float AUTOPLAY_RESULTS_TIME = 10.0f; // autoplay shows the results this long before the next mission
constexpr float AUTOPLAY_BRIEFING_TIME = 6.0f; // and the briefing (controls diagram) this long before each mission
constexpr float STICK_MENU = 0.5f;        // stick deflection that moves a menu cursor
constexpr float QUIT_FADE = 0.4f;         // seconds of fade to black and silence before the dashboard
constexpr const char* AUTOPLAY_FILE = "D:\\autoplay.txt";
constexpr int AUTOPLAY_FILE_MAX = 1024;   // bytes of autoplay.txt read (settings beyond are ignored)
constexpr int STATS_FRAMES = 300;         // autoplay logs the frame rate every this many frames

enum class Screen {
    TITLE,
    BRIEFING,
    PLAYING,
    PAUSED,
    RESULTS,
    DEFEAT,
    DEMO,     // attract mode: the autopilot flies until any input
    AUTOPLAY, // the autopilot flies mission after mission (overnight tests)
    AUTOPLAY_RESULTS, // autoplay holds the results (or defeat) screen, then flies again
    AUTOPLAY_BRIEFING, // autoplay shows the briefing before each mission, so recordings include it
    CONTROLS,         // the controls diagram, from the pause menu
    OPTIONS,          // the options menu, from the title or the pause menu
    QUITTING,         // BACK on the title: fades out, then returns to the dashboard
    SCENE,            // autoplay.txt's scenes=: the mission stopped at a moment, drawn still
    SOUND_CHECK,      // autoplay.txt's soundcheck=1: the audio's sound check over a still title scene
};

// The screens' names for the log, in Screen's order.
constexpr const char* SCREEN_NAMES[] = {"title", "briefing", "playing", "paused", "results", "defeat", "demo",
                                        "autoplay", "autoplay results", "autoplay briefing", "controls", "options",
                                        "quitting", "scene", "sound check"};
static_assert(sizeof(SCREEN_NAMES) / sizeof(SCREEN_NAMES[0]) == static_cast<size_t>(Screen::SOUND_CHECK) + 1);

struct App {
    Screen screen = Screen::TITLE;
    float screenTime = 0.0f;  // seconds on the current screen
    float idleTime = 0.0f;    // seconds without input (title attract)
    int selection = 0;
    float lastStickY = 0.0f;  // menu stick of the previous frame (moves are edges)
    bool pending[static_cast<int>(input::Button::COUNT)] = {}; // presses not yet seen by a step
    game::Results results;
    int runs = 0;             // autoplay missions flown
    bool victory = false;     // how the last mission ended (autoplay results)
    int statsFrames = 0;      // frames and seconds since the last frame-rate line
    float statsTime = 0.0f;
    float slowest = 0.0f;     // longest frame in that time
    render::FrameStats statsSum;      // the renderer's counters added up over that time, by stage
    render::FrameStats statsHeaviest; // and the frame in it with the longest submit and GPU wait
    game::AutoplaySettings autoplay; // autoplay.txt's settings (a fixed seed for test runs)
    int scene = 0;            // the still scene being shown (autoplay.txt's scenes=)
    bool sceneSwap = true;    // which side of autoplay.txt's swap= it shows
    float sceneTime = 0.0f;   // and for how long, in seconds
    uint32_t missions = 0;    // missions started (mixed into the clock seed)
    Screen optionsFrom = Screen::TITLE; // where the options menu returns to
    bool debugReadout = false; // the hidden frame-time readout (both triggers held, right stick clicked)
    float frameMs = 0.0f;     // the last frame's time, for the readout
};

// The application's state.
App app;

// --- Helpers

void DebugLine(const char* line)
{
    char text[200];
    snprintf(text, sizeof(text), "RedBaboon: %s", line);
    platform::Log(text);
}

// Logs a start-up step with the milliseconds since the title started.
void LogTime(const char* what)
{
    char line[96];
    snprintf(line, sizeof(line), "%s, %llu ms", what, static_cast<unsigned long long>(SDL_GetTicks()));
    DebugLine(line);
}

// Starts SDL's gamepad support and opens the pad (a thread of its own at start-up: the USB start-up mostly waits).
void InputStartup()
{
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
        DebugLine("SDL gamepad init failed");
    input::Init();
    LogTime("controller start-up done");
}

// The loading thread's progress, which the loading screen shows.
std::atomic<float> loadingFraction = 0.0f;
std::atomic<const char*> loadingStep = "Starting";
std::atomic<bool> loadingDone = false;
bool loadingOk = false;

// The loading thread's progress callback: logs each step's start (start-up time on the console) and publishes it.
void LoadingProgress(const char* what, float fraction)
{
    unsigned long long now = SDL_GetTicks();
    char line[96];
    snprintf(line, sizeof(line), "loading %s (%d%%), %llu ms", what, static_cast<int>(fraction * 100.0f), now);
    DebugLine(line);
    loadingStep = what;
    loadingFraction = fraction;
}

void LoadInBackground()
{
    loadingOk = game::LoadAssets(LoadingProgress);
    loadingDone = true;
}

bool Pressed(const input::State& pad, input::Button button)
{
    return pad.pressed[static_cast<int>(button)];
}

bool AnyInput(const input::State& pad)
{
    for (int i = 0; i < static_cast<int>(input::Button::COUNT); i++) {
        if (pad.pressed[i])
            return true;
    }
    float stick = fabsf(pad.leftX) + fabsf(pad.leftY) + fabsf(pad.rightX) + fabsf(pad.rightY);
    return stick > 0.5f || pad.leftTrigger > 0.3f || pad.rightTrigger > 0.3f;
}

// Menu cursor moves from the d-pad or the left stick. Returns -1, 0 or 1.
int MenuMove(const input::State& pad)
{
    int move = 0;
    if (Pressed(pad, input::Button::DPAD_UP) || (pad.leftY < -STICK_MENU && app.lastStickY >= -STICK_MENU))
        move = -1;
    if (Pressed(pad, input::Button::DPAD_DOWN) || (pad.leftY > STICK_MENU && app.lastStickY <= STICK_MENU))
        move = 1;
    app.lastStickY = pad.leftY;
    if (move != 0)
        audio::Play(audio::Sfx::MENU_MOVE, 0.6f);
    return move;
}

bool Confirm(const input::State& pad)
{
    bool yes = Pressed(pad, input::Button::A) || Pressed(pad, input::Button::START);
    if (yes)
        audio::Play(audio::Sfx::MENU_SELECT, 0.8f);
    return yes;
}

void Go(Screen screen)
{
    app.screen = screen;
    app.screenTime = 0.0f;
    app.selection = 0;
}

void ToTitle()
{
    game::StopMission();
    game::StartTitle();
    app.idleTime = 0.0f;
    Go(Screen::TITLE);
}

// The next mission's seed: autoplay.txt's, or else the clock (the performance counter, the CPU's time-stamp counter
// and SDL's nanosecond ticks, mixed).
uint32_t MissionSeed()
{
    if (app.autoplay.seedSet)
        return app.autoplay.seed;
    app.missions++;
    uint64_t clock = SDL_GetPerformanceCounter() ^ (static_cast<uint64_t>(app.missions) << 48);
    return game::MixSeed(clock ^ __builtin_ia32_rdtsc(), SDL_GetTicksNS());
}

// The difficulty a mission on this screen is flown at: the player's setting, or for autoplay and the attract demo
// autoplay.txt's (HARD without a difficulty line).
platform::Difficulty MissionDifficulty(Screen screen)
{
    bool played = screen == Screen::PLAYING || screen == Screen::BRIEFING;
    return played ? game::CurrentSettings().difficulty : app.autoplay.difficulty;
}

void ToMission(Screen screen)
{
    game::SetDifficulty(MissionDifficulty(screen));
    game::StartMission(MissionSeed());
    Go(screen);
}

// Autoplay's still scenes (AutoplaySettings.scenes): flies the mission to the current one's moment at once, undrawn.
// Going on from the scene before it, or anew for the first.
void ToScene()
{
    if (app.scene == 0) {
        game::SetDifficulty(MissionDifficulty(Screen::AUTOPLAY));
        game::StartMission(MissionSeed());
    }
    int from = app.scene > 0 ? app.autoplay.scenes[app.scene - 1] : 0;
    int steps = static_cast<int>((app.autoplay.scenes[app.scene] - from) / game::STEP + 0.5f);
    for (int i = 0; i < steps; i++)
        game::UpdateMission(game::AutopilotInput(), game::STEP);
    game::PauseMission();
    app.sceneTime = 0.0f;
    char line[64];
    snprintf(line, sizeof(line), "scene %d at %d s", app.scene, app.autoplay.scenes[app.scene]);
    DebugLine(line);
    Go(Screen::SCENE);
}

// The sound check: the title scene held still and silent (its planes' engines off), the audio's sequence over it.
void ToSoundCheck()
{
    game::StopMission();
    game::StartTitle();
    game::PauseMission();
    audio::StartSoundCheck();
    Go(Screen::SOUND_CHECK);
}

void ToAutoplayBriefing()
{
    game::StopMission();
    game::StartTitle();
    audio::SetMusic(audio::Music::BRIEFING);
    game::SetDifficulty(MissionDifficulty(Screen::AUTOPLAY));
    Go(Screen::AUTOPLAY_BRIEFING);
}

// --- Screens (once per frame)

void FrameTitle(const input::State& pad, float dt)
{
    app.idleTime = AnyInput(pad) ? 0.0f : app.idleTime + dt;
    if (app.screen == Screen::TITLE) {
        if (Confirm(pad)) {
            audio::SetMusic(audio::Music::BRIEFING);
            game::SetDifficulty(MissionDifficulty(Screen::BRIEFING));
            Go(Screen::BRIEFING);
        } else if (Pressed(pad, input::Button::Y)) {
            audio::Play(audio::Sfx::MENU_SELECT, 0.8f);
            game::OpenOptions();
            app.optionsFrom = Screen::TITLE;
            Go(Screen::OPTIONS);
        } else if (Pressed(pad, input::Button::BACK)) {
            audio::Play(audio::Sfx::MENU_SELECT, 0.8f);
            Go(Screen::QUITTING);
        }
        else if (app.idleTime > ATTRACT_DELAY)
            ToMission(Screen::DEMO);
        return;
    }
    if (Pressed(pad, input::Button::B)) {
        audio::SetMusic(audio::Music::TITLE);
        Go(Screen::TITLE);
        return;
    }
    if (app.screenTime > 0.3f && Confirm(pad))
        ToMission(Screen::PLAYING);
}

void FramePaused(const input::State& pad)
{
    app.selection = (app.selection + MenuMove(pad) + game::PAUSE_ITEMS) % game::PAUSE_ITEMS;
    if (Pressed(pad, input::Button::B) || Pressed(pad, input::Button::START)) {
        Go(Screen::PLAYING);
        return;
    }
    if (!Pressed(pad, input::Button::A))
        return;
    audio::Play(audio::Sfx::MENU_SELECT, 0.8f);
    switch (app.selection) {
    case 0:
        Go(Screen::PLAYING);
        break;
    case 1:
        game::OpenOptions();
        app.optionsFrom = Screen::PAUSED;
        app.screen = Screen::OPTIONS;
        break;
    case 2:
        Go(Screen::CONTROLS);
        break;
    case 3:
        ToMission(Screen::PLAYING);
        break;
    default:
        ToTitle();
        break;
    }
}

void FrameDefeat(const input::State& pad)
{
    app.selection = (app.selection + MenuMove(pad) + game::DEFEAT_ITEMS) % game::DEFEAT_ITEMS;
    if (app.screenTime < 1.0f || !Confirm(pad))
        return;
    if (app.selection == 0)
        ToMission(Screen::PLAYING);
    else
        ToTitle();
}

// Checks how a flown mission ended and moves on.
void CheckOutcome()
{
    game::Outcome outcome = game::MissionOutcome();
    if (outcome == game::Outcome::PLAYING)
        return;
    app.results = game::MissionResults();
    if (app.screen == Screen::AUTOPLAY) {
        char line[160];
        snprintf(line, sizeof(line), "run %d: %s, score %d, kills %d, rings %d, time %d s, rank %s", ++app.runs,
                 outcome == game::Outcome::VICTORY ? "VICTORY" : "DEFEAT", app.results.score, app.results.kills,
                 app.results.rings, static_cast<int>(app.results.time), game::RankName(app.results.rank));
        DebugLine(line);
        app.victory = outcome == game::Outcome::VICTORY;
        if (app.victory) {
            game::ShowResultsFlyby();
            audio::SetMusicNext(audio::Music::TITLE);
        }
        Go(Screen::AUTOPLAY_RESULTS);
        return;
    }
    if (app.screen == Screen::DEMO) {
        ToTitle();
        return;
    }
    // The results show over the island fly-by, and the title theme follows the victory fanfare.
    if (outcome == game::Outcome::VICTORY) {
        game::ShowResultsFlyby();
        audio::SetMusicNext(audio::Music::TITLE);
    }
    Go(outcome == game::Outcome::VICTORY ? Screen::RESULTS : Screen::DEFEAT);
}

void Frame(const input::State& pad, float dt)
{
    app.screenTime += dt;
    switch (app.screen) {
    case Screen::TITLE:
    case Screen::BRIEFING:
        FrameTitle(pad, dt);
        break;
    case Screen::PLAYING:
        if (Pressed(pad, input::Button::START)) {
            game::PauseMission();
            audio::Play(audio::Sfx::MENU_SELECT, 0.8f);
            Go(Screen::PAUSED);
        }
        CheckOutcome();
        break;
    case Screen::PAUSED:
        FramePaused(pad);
        break;
    case Screen::OPTIONS: {
        game::OptionsResult result = game::UpdateOptions(pad);
        if (result == game::OptionsResult::RESTART)
            platform::RestartGame();
        if (result != game::OptionsResult::STAYING) {
            Screen back = app.optionsFrom;
            app.screen = back;
            app.selection = back == Screen::PAUSED ? 1 : 0;
        }
        break;
    }
    case Screen::CONTROLS:
        if (Pressed(pad, input::Button::B) || Pressed(pad, input::Button::A) || Pressed(pad, input::Button::START)) {
            audio::Play(audio::Sfx::MENU_SELECT, 0.8f);
            Go(Screen::PAUSED);
            app.selection = 2;
        }
        break;
    case Screen::RESULTS:
        game::UpdateResults(app.screenTime, dt);
        if (app.screenTime > RESULTS_MIN_TIME && Confirm(pad))
            ToTitle();
        break;
    case Screen::DEFEAT:
        FrameDefeat(pad);
        break;
    case Screen::DEMO:
        if (app.screenTime > 1.0f && AnyInput(pad))
            ToTitle();
        else
            CheckOutcome();
        break;
    case Screen::AUTOPLAY:
        CheckOutcome();
        break;
    case Screen::AUTOPLAY_RESULTS:
        if (app.victory)
            game::UpdateResults(app.screenTime, dt);
        if (app.screenTime > AUTOPLAY_RESULTS_TIME)
            ToAutoplayBriefing();
        break;
    case Screen::AUTOPLAY_BRIEFING:
        if (app.screenTime > AUTOPLAY_BRIEFING_TIME)
            ToMission(Screen::AUTOPLAY);
        break;
    case Screen::SCENE:
        // (Longer frames are clamped, so the jump to the scene does not count.)
        app.sceneTime += dt;
        if (app.autoplay.swap > 0) {
            bool on = static_cast<int>(app.sceneTime) / app.autoplay.swap % 2 == 0;
            if (on != app.sceneSwap) {
                app.sceneSwap = on;
                if (app.autoplay.trial)
                    render::SetTrial(on ? app.autoplay.trial : 0);
                else
                    render::SetOcclusion(on);
                DebugLine(on ? "swap: on" : "swap: off");
            }
        }
        if (app.sceneTime >= static_cast<float>(app.autoplay.hold)) {
            app.scene = (app.scene + 1) % app.autoplay.sceneCount;
            ToScene();
        }
        break;
    case Screen::SOUND_CHECK:
        if (!audio::StepSoundCheck(app.screenTime)) {
            DebugLine("sound check done");
            ToTitle();
        }
        break;
    case Screen::QUITTING:
        audio::SetMasterVolume(fmaxf(0.0f, 1.0f - app.screenTime / QUIT_FADE));
        if (app.screenTime > QUIT_FADE)
            platform::QuitToDashboard();
        break;
    }
}

// --- Steps (fixed 1/60 s)

void Step(const input::State& pad)
{
    switch (app.screen) {
    case Screen::TITLE:
    case Screen::BRIEFING:
    case Screen::AUTOPLAY_BRIEFING:
    case Screen::QUITTING:
        game::UpdateTitle(game::STEP);
        break;
    case Screen::PLAYING:
        game::UpdateMission(pad, game::STEP);
        break;
    case Screen::RESULTS:
    case Screen::DEFEAT:
    case Screen::AUTOPLAY_RESULTS:
        game::UpdateMission(input::State(), game::STEP);
        break;
    case Screen::DEMO:
    case Screen::AUTOPLAY:
        game::UpdateMission(game::AutopilotInput(), game::STEP);
        break;
    case Screen::PAUSED:
    case Screen::CONTROLS:
    case Screen::SCENE:
    case Screen::SOUND_CHECK:
        break;
    case Screen::OPTIONS:
        if (app.optionsFrom == Screen::TITLE)
            game::UpdateTitle(game::STEP);
        break;
    }
}

void Draw(float alpha)
{
    switch (app.screen) {
    case Screen::TITLE:
        game::DrawTitleScene(alpha);
        game::DrawTitleScreen(app.screenTime, VERSION);
        break;
    case Screen::QUITTING: {
        game::DrawTitleScene(alpha);
        game::DrawTitleScreen(1.0f + app.screenTime, VERSION);
        float black = fminf(1.0f, app.screenTime / QUIT_FADE);
        float width = static_cast<float>(render::ScreenWidth());
        float height = static_cast<float>(render::ScreenHeight());
        render::DrawRect(0.0f, 0.0f, width, height, static_cast<uint32_t>(black * 255.0f) << 24);
        break;
    }
    case Screen::BRIEFING:
    case Screen::AUTOPLAY_BRIEFING:
        game::DrawTitleScene(alpha);
        game::DrawBriefing(app.screenTime);
        break;
    case Screen::SOUND_CHECK:
        game::DrawTitleScene(alpha);
        break;
    case Screen::PLAYING:
    case Screen::AUTOPLAY:
        game::DrawMission(alpha);
        break;
    case Screen::SCENE:
        game::DrawMission(1.0f);
        break;
    case Screen::DEMO:
        game::DrawMission(alpha);
        game::DrawDemoBanner(app.screenTime);
        break;
    case Screen::PAUSED:
        game::DrawMission(alpha);
        game::DrawPauseMenu(app.selection);
        break;
    case Screen::CONTROLS:
        game::DrawMission(alpha);
        game::DrawControlsScreen(app.screenTime);
        break;
    case Screen::OPTIONS:
        if (app.optionsFrom == Screen::TITLE)
            game::DrawTitleScene(alpha);
        else
            game::DrawMission(alpha);
        game::DrawOptions(app.screenTime);
        break;
    case Screen::RESULTS:
        game::DrawMission(alpha);
        game::DrawResults(app.results, app.screenTime);
        break;
    case Screen::DEFEAT:
        game::DrawMission(alpha);
        game::DrawDefeat(app.results, app.selection, app.screenTime);
        break;
    case Screen::AUTOPLAY_RESULTS:
        game::DrawMission(alpha);
        if (app.victory)
            game::DrawResults(app.results, app.screenTime);
        else
            game::DrawDefeat(app.results, 0, app.screenTime);
        break;
    }
    if (app.debugReadout)
        game::DrawDebugReadout(app.frameMs);
    render::EndFrame();
}

// Tenths of a millisecond as "M.T" (the debug output has no floating-point conversions).
void FormatMs(char* text, size_t size, float ms)
{
    int tenths = static_cast<int>(ms * 10.0f + 0.5f);
    snprintf(text, size, "%d.%d", tenths / 10, tenths % 10);
}

// Thousands, rounded, of a counter summed over `frames`.
int Thousands(float sum, int frames)
{
    return static_cast<int>(sum / frames / 1000.0f + 0.5f);
}

// The renderer's counters by stage, each divided by `frames`: a line of totals, then the stages a few to a line (the
// debug output cuts long lines): "name draws/GL draws/thousands of triangles/thousands of vertices/vertex ms/ms",
// and with GPU profiling "/GPU ms/thousands of pixels" after them.
void LogStages(const char* title, const render::FrameStats& stats, int frames)
{
    bool profile = render::GpuProfile();
    int stagesPerLine = profile ? 3 : 4;
    char text[200];
    char ms[16];
    char vertexMs[16];
    FormatMs(ms, sizeof(ms), stats.submitMs / frames);
    FormatMs(vertexMs, sizeof(vertexMs), stats.vertexMs / frames);
    snprintf(text, sizeof(text), "%s: submit %s ms, %d draws, %d gl draws, %dk indices, %dk vertices, vertex %s ms, "
             "%d state, %d constants", title, ms, stats.drawCalls / frames, stats.glDraws / frames,
             Thousands(stats.indices, frames), Thousands(stats.vertices, frames), vertexMs,
             stats.stateChanges / frames, stats.constants / frames);
    DebugLine(text);
    int used = 0;
    int inLine = 0;
    for (int i = 0; i < render::STAGE_COUNT; i++) {
        const render::StageStats& stage = stats.stages[i];
        if (stage.draws == 0 && stage.glDraws == 0)
            continue;
        if (inLine == 0)
            used = snprintf(text, sizeof(text), "%s:", title);
        FormatMs(ms, sizeof(ms), stage.ms / frames);
        FormatMs(vertexMs, sizeof(vertexMs), stage.vertexMs / frames);
        const char* name = render::StageName(static_cast<render::Stage>(i));
        used += snprintf(text + used, sizeof(text) - used, " %s %d/%d/%dk/%dk/%s/%s", name,
                         (stage.draws + frames / 2) / frames, (stage.glDraws + frames / 2) / frames,
                         Thousands(stage.triangles, frames), Thousands(stage.vertices, frames), vertexMs, ms);
        if (profile) {
            char gpuMs[16];
            FormatMs(gpuMs, sizeof(gpuMs), stage.gpuMs / frames);
            used += snprintf(text + used, sizeof(text) - used, "/%s/%dk", gpuMs, Thousands(stage.pixels, frames));
        }
        if (++inLine == stagesPerLine) {
            DebugLine(text);
            inLine = 0;
        }
    }
    if (inLine > 0)
        DebugLine(text);
}

// Adds a frame's counters to the interval's sum.
void AddFrameStats(render::FrameStats& sum, const render::FrameStats& frame)
{
    sum.drawCalls += frame.drawCalls;
    sum.triangles += frame.triangles;
    sum.submitMs += frame.submitMs;
    sum.glDraws += frame.glDraws;
    sum.indices += frame.indices;
    sum.vertices += frame.vertices;
    sum.vertexMs += frame.vertexMs;
    sum.stateChanges += frame.stateChanges;
    sum.constants += frame.constants;
    for (int i = 0; i < render::STAGE_COUNT; i++) {
        sum.stages[i].draws += frame.stages[i].draws;
        sum.stages[i].glDraws += frame.stages[i].glDraws;
        sum.stages[i].triangles += frame.stages[i].triangles;
        sum.stages[i].indices += frame.stages[i].indices;
        sum.stages[i].vertices += frame.stages[i].vertices;
        sum.stages[i].vertexMs += frame.stages[i].vertexMs;
        sum.stages[i].gpuMs += frame.stages[i].gpuMs;
        sum.stages[i].pixels += frame.stages[i].pixels;
        sum.stages[i].stateChanges += frame.stages[i].stateChanges;
        sum.stages[i].constants += frame.stages[i].constants;
        sum.stages[i].ms += frame.stages[i].ms;
    }
}

// Autoplay: a line with the frame rate, the slowest frame and the renderer's counters every few seconds, and the
// counters by stage: averaged over the interval and for its frame with the longest submit time.
void LogFrameStats(float dt)
{
    app.statsFrames++;
    app.statsTime += dt;
    app.slowest = dt > app.slowest ? dt : app.slowest;
    render::FrameStats last = render::LastFrameStats();
    AddFrameStats(app.statsSum, last);
    if (last.submitMs + last.gpuWaitMs >= app.statsHeaviest.submitMs + app.statsHeaviest.gpuWaitMs)
        app.statsHeaviest = last;
    if (app.statsFrames < STATS_FRAMES)
        return;
    render::FrameStats stats = last;
    // Integers only: the debug output has no floating-point conversions.
    char line[160];
    int fpsTenths = static_cast<int>(app.statsFrames * 10.0f / app.statsTime);
    snprintf(line, sizeof(line), "%d.%d fps, slowest %d ms, %d draws, %d triangles, %d culled, gpu wait %d.%d ms, "
             "submit %d.%d ms (push wait %d.%d)", fpsTenths / 10, fpsTenths % 10, static_cast<int>(app.slowest * 1000.0f),
             stats.drawCalls, stats.triangles, stats.culled, static_cast<int>(stats.gpuWaitMs),
             static_cast<int>(stats.gpuWaitMs * 10.0f) % 10, static_cast<int>(stats.submitMs),
             static_cast<int>(stats.submitMs * 10.0f) % 10, static_cast<int>(stats.pushWaitMs),
             static_cast<int>(stats.pushWaitMs * 10.0f) % 10);
    DebugLine(line);
    LogStages("stages average", app.statsSum, app.statsFrames);
    LogStages("stages heaviest", app.statsHeaviest, 1);
    app.statsSum = render::FrameStats();
    app.statsHeaviest = render::FrameStats();
    app.statsFrames = 0;
    app.statsTime = 0.0f;
    app.slowest = 0.0f;
}

// True for autoplay: a REDBABOON_AUTOPLAY build, or D:\autoplay.txt (its settings go to app.autoplay).
bool ReadAutoplay()
{
    FILE* file = fopen(AUTOPLAY_FILE, "r");
    if (!file)
        return REDBABOON_AUTOPLAY != 0;
    static char text[AUTOPLAY_FILE_MAX]; // not on the main thread's stack (see the Makefile)
    int length = static_cast<int>(fread(text, 1, sizeof(text), file));
    fclose(file);
    app.autoplay = game::ParseAutoplaySettings(text, length);
    game::OverrideSky(app.autoplay);
    game::SetTerrainViews(app.autoplay.terrainViews);
    render::SetGpuProfile(app.autoplay.gpuProfile);
    render::SetOcclusion(app.autoplay.occlusion);
    render::SetTrial(app.autoplay.trial);
    if (app.autoplay.gpuProfile)
        DebugLine("gpu profile: the GPU finishes each draw before the next (stage gpu ms and pixels)");
    if (app.autoplay.seedSet) {
        char line[48];
        snprintf(line, sizeof(line), "autoplay seed %08x", static_cast<unsigned>(app.autoplay.seed));
        DebugLine(line);
    }
    return true;
}

// The loading screen at 60 frames a second while the loading thread builds the world (its textures and meshes
// go to the GPU between frames), for at least the screen's minimum time; then the screens start and the reel
// dissolves into the island behind them.
void RunLoadingScreen(std::thread& inputThread)
{
    constexpr float DISSOLVE_TIME = 1.4f;
    constexpr float LOADING_UPLOAD_MS = 10.0f;
    // The content loads once the start's transition (from the dashboard's last frame) has played and freed its render
    // targets, 7.2 MB at 720p: the loaded content leaves too little room beside them.
    std::thread loader;
    bool loaderStarted = false;
    Uint64 start = SDL_GetTicksNS();
    Uint64 last = start;
    float dissolveStart = -1.0f;
    for (;;) {
        if (!loaderStarted && !render::StartTransitionPlaying()) {
            loader = std::thread(LoadInBackground);
            loaderStarted = true;
        }
        render::ServiceUploads(LOADING_UPLOAD_MS);
        Uint64 now = SDL_GetTicksNS();
        float time = static_cast<float>(now - start) / 1e9f;
        float dt = static_cast<float>(now - last) / 1e9f;
        last = now;
        bool ready = loadingDone && render::PendingUploads() == 0;
        if (dissolveStart < 0.0f && ready && time >= game::LoadingScreenMinimumTime()) {
            loader.join();
            if (!loadingOk)
                DebugLine("content upload incomplete");
            // The sound bank builds on its own thread during the loading; make sure it is complete.
            audio::WaitUntilLoaded();
            LogTime("sound bank ready");
            inputThread.join();
            LogTime("input ready");
            render::LogMemory();
            bool autoplay = ReadAutoplay();
            if (autoplay && app.autoplay.soundCheck) {
                DebugLine("sound check");
                ToSoundCheck();
            } else if (autoplay && app.autoplay.sceneCount > 0) {
                ToScene();
            } else if (autoplay) {
                DebugLine("autoplay");
                ToAutoplayBriefing();
            } else {
                ToTitle();
            }
            dissolveStart = time;
        }
        if (dissolveStart < 0.0f) {
            game::BeginLoadingFrame();
            game::DrawLoadingScreen(time, loadingFraction, loadingStep, 1.0f);
        } else {
            float faded = (time - dissolveStart) / DISSOLVE_TIME;
            if (faded >= 1.0f)
                return;
            game::UpdateTitle(dt);
            game::DrawTitleScene(1.0f);
            game::DrawLoadingScreen(time, 1.0f, "Ready", 1.0f - faded * faded);
        }
        render::EndFrame();
        audio::Update(dt);
    }
}

} // namespace

// --- Main

int main()
{
    char start[48];
#ifdef REDBABOON_PROFILE
    snprintf(start, sizeof(start), "start, version %s (profile build)", VERSION);
#elif defined(REDBABOON_TRACE)
    snprintf(start, sizeof(start), "start, version %s (trace build)", VERSION);
#else
    snprintf(start, sizeof(start), "start, version %s", VERSION);
#endif
    DebugLine(start);
    platform::Settings settings = platform::LoadSettings();
    if (!render::Init(settings)) {
        DebugLine("render init failed");
        return 1;
    }
    LogTime("render ready");
    // The loading screen's own textures first, so its first frame comes at once.
    game::LoadLogo();
    game::PrepareLoadingScreen();
    // The controller start-up mostly waits (SDL polls the USB hubs for half a second in 1 ms sleeps, which takes
    // about 1.7 s), so it runs on its own thread while the sound bank and the content are built.
    std::thread inputThread(InputStartup);
    if (!audio::Init())
        DebugLine("audio unavailable, running silent");
    LogTime("audio ready");
    // The title theme plays over the loading screen.
    audio::SetMusic(audio::Music::TITLE);
    game::SetLog(DebugLine);
    game::ApplySettings(settings);
    RunLoadingScreen(inputThread);
    game::ReleaseIntroArt();
    // For play-testing (xodk pad): from here the game reads the pads, and each screen it goes to is logged.
    char ready[64];
    snprintf(ready, sizeof(ready), "ready, on the %s screen", SCREEN_NAMES[static_cast<int>(app.screen)]);
    DebugLine(ready);
    Screen logged = app.screen;

    float accumulator = 0.0f;
    Uint64 frequency = SDL_GetPerformanceFrequency();
    Uint64 last = SDL_GetPerformanceCounter();
    while (true) {
        input::Update();
        const input::State& pad = input::Get();
        for (int i = 0; i < static_cast<int>(input::Button::COUNT); i++)
            app.pending[i] = app.pending[i] || pad.pressed[i];

        Uint64 now = SDL_GetPerformanceCounter();
        float dt = static_cast<float>(now - last) / static_cast<float>(frequency);
        last = now;
        if (dt > MAX_FRAME_TIME)
            dt = MAX_FRAME_TIME;
        if (dt < 0.0f)
            dt = 0.0f;

        app.frameMs = dt * 1000.0f;
        if (pad.leftTrigger > 0.8f && pad.rightTrigger > 0.8f && Pressed(pad, input::Button::RIGHT_STICK))
            app.debugReadout = !app.debugReadout;
        Screen before = app.screen;
        Frame(pad, dt);
        if (app.screen != before) {
            accumulator = 0.0f;
            for (bool& press : app.pending)
                press = false;
        }
        accumulator += dt;
        while (accumulator >= game::STEP) {
            // Each press reaches exactly one step, even when a frame runs none or several.
            input::State stepPad = pad;
            for (int i = 0; i < static_cast<int>(input::Button::COUNT); i++) {
                stepPad.pressed[i] = app.pending[i];
                app.pending[i] = false;
            }
            Step(stepPad);
            accumulator -= game::STEP;
        }
        if (app.screen != logged) {
            logged = app.screen;
            char line[64];
            snprintf(line, sizeof(line), "screen: %s", SCREEN_NAMES[static_cast<int>(logged)]);
            DebugLine(line);
        }
        audio::Update(dt);
        Draw(accumulator / game::STEP);
        if (app.screen == Screen::AUTOPLAY || app.screen == Screen::AUTOPLAY_RESULTS ||
            app.screen == Screen::SCENE)
            LogFrameStats(dt);
    }
    return 0;
}
