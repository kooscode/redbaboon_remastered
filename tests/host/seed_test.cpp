// Mission seeds (game/seed.cpp): autoplay.txt's settings parser (seed=fixed, hex, decimal, comments, junk, unknown
// keys, Windows line ends, difficulty=) and the clock seed mixing.
#include "game/game.h"

#include <stdio.h>
#include <string.h>

using namespace game;

static int failures = 0;

static void Check(bool ok, const char* what)
{
    printf("  %-60s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok)
        failures++;
}

// The settings of a file's text.
static AutoplaySettings Parse(const char* text)
{
    return ParseAutoplaySettings(text, static_cast<int>(strlen(text)));
}

static bool Seeds(const char* text, uint32_t seed)
{
    AutoplaySettings s = Parse(text);
    return s.seedSet && s.seed == seed;
}

static bool Clock(const char* text)
{
    return !Parse(text).seedSet;
}

int main()
{
    printf("autoplay.txt settings\n");
    Check(Clock(""), "empty file: clock seed");
    Check(Clock("1\n"), "old \"1\" file: clock seed");
    Check(Seeds("seed=fixed", FIXED_SEED), "seed=fixed");
    Check(Seeds("  SEED = Fixed  \r\n", FIXED_SEED), "spaces, case and CRLF");
    Check(Seeds("seed=0x1234ABCD\n", 0x1234ABCDu), "hex");
    Check(Seeds("seed=0XffffFFFF", 0xFFFFFFFFu), "hex, upper X, all bits");
    Check(Seeds("seed=4294967295", 0xFFFFFFFFu), "largest decimal");
    Check(Seeds("seed=0", 0u), "zero");
    Check(Clock("seed=4294967296"), "decimal too big: ignored");
    Check(Clock("seed=0x123456789"), "hex too long: ignored");
    Check(Clock("seed=12ab"), "junk: ignored");
    Check(Clock("seed=0x"), "hex without digits: ignored");
    Check(Clock("seed="), "empty value: ignored");
    Check(Clock("# seed=fixed\n"), "commented out");
    Check(Seeds("seed=42 # the answer", 42u), "comment after the value");
    Check(Seeds("speed=9\nfoo\n\nseed=7\n", 7u), "unknown keys and lines skipped");
    Check(Seeds("seed=1\nseed=2", 2u), "the last seed line wins");
    const char nul[] = "seed=5\0seed=6";
    Check(ParseAutoplaySettings(nul, sizeof(nul) - 1).seed == 5u, "stops at a NUL byte");

    printf("autoplay.txt sky\n");
    AutoplaySettings sky = Parse("seed=fixed\nweather=Storm\ntime=90\n");
    Check(sky.seedSet && sky.weather == 5 && sky.timePercent == 90, "weather=storm, time=90");
    AutoplaySettings none = Parse("seed=fixed\n");
    Check(none.weather == -1 && none.timePercent == -1, "no sky lines: the seed's weather, the afternoon");
    AutoplaySettings lapse = Parse("timelapse=120\nview=Moon\n");
    Check(lapse.timelapse == 120 && lapse.view == 2, "timelapse=120, view=moon");
    AutoplaySettings bad = Parse("weather=snow\ntime=101\n");
    Check(bad.weather == -1 && bad.timePercent == -1, "unknown weather and time over 100: ignored");

    printf("autoplay.txt difficulty\n");
    using platform::Difficulty;
    Check(Parse("seed=fixed\n").difficulty == Difficulty::HARD, "no difficulty line: HARD, as before the setting");
    Check(Parse("difficulty=easy").difficulty == Difficulty::EASY, "difficulty=easy");
    Check(Parse(" Difficulty = MEDIUM \r\n").difficulty == Difficulty::MEDIUM, "difficulty=medium, spaces and case");
    Check(Parse("difficulty=easy\ndifficulty=hard").difficulty == Difficulty::HARD, "difficulty=hard, the last wins");
    Check(Parse("difficulty=insane").difficulty == Difficulty::HARD, "unknown difficulty: HARD");

    printf("autoplay.txt scenes\n");
    AutoplaySettings scenes = Parse("scenes=20,95,300\nhold=8\n");
    Check(scenes.sceneCount == 3 && scenes.scenes[0] == 20 && scenes.scenes[2] == 300 && scenes.hold == 8,
          "scenes=20,95,300, hold=8");
    Check(Parse("seed=fixed\n").sceneCount == 0, "no scenes line: the mission is flown");
    Check(Parse("swap=6").swap == 6 && Parse("occlusion=0").occlusion == false && Parse("").occlusion,
          "swap=6, occlusion=0");
    Check(Parse("scenes=20,10,30").sceneCount == 1, "the list ends where it stops rising");

    printf("clock seeds\n");
    Check(MixSeed(1, 2) != MixSeed(1, 3) && MixSeed(1, 2) != MixSeed(2, 2), "different readings, different seeds");
    Check(MixSeed(7, 9) == MixSeed(7, 9), "same readings, same seed");

    printf(failures ? "FAILED (%d)\n" : "PASSED (0 failed)\n", failures);
    return failures ? 1 : 0;
}
