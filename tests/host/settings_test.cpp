// The settings file (src/platform/settings_file.cpp): every setting saves and reads back, the difficulty among them; a
// fresh save and a save from before the difficulty (layout 3) read as MEDIUM; damaged files read as the defaults.
#include "platform/platform.h"

#include <stdio.h>
#include <string.h>

using namespace platform;

// Failed checks so far.
static int failures = 0;

static void Check(bool ok, const char* what)
{
    printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok)
        failures++;
}

static bool Same(const Settings& a, const Settings& b)
{
    return a.video == b.video && a.reflections == b.reflections && a.shadows == b.shadows && a.clouds == b.clouds &&
           a.bloom == b.bloom && a.invertY == b.invertY && a.musicVolume == b.musicVolume &&
           a.effectsVolume == b.effectsVolume && a.difficulty == b.difficulty;
}

// Saves and reads back.
static Settings RoundTrip(const Settings& settings)
{
    uint8_t bytes[SETTINGS_FILE_SIZE];
    EncodeSettings(settings, bytes);
    Settings read;
    if (!DecodeSettings(bytes, SETTINGS_FILE_SIZE, read))
        read.musicVolume = 99;
    return read;
}

int main()
{
    printf("settings file\n");
    Check(Settings().difficulty == Difficulty::MEDIUM, "a fresh save is MEDIUM");
    for (int i = 0; i < static_cast<int>(Difficulty::COUNT); i++) {
        Settings s;
        s.difficulty = static_cast<Difficulty>(i);
        static const char* const WHAT[] = {
            "EASY saves and reads back", "MEDIUM saves and reads back", "HARD saves and reads back",
        };
        Check(RoundTrip(s).difficulty == s.difficulty, WHAT[i]);
    }
    Settings changed;
    changed.video = VideoMode::P480;
    changed.reflections = Quality::HIGH;
    changed.shadows = Quality::OFF;
    changed.clouds = Quality::LOW;
    changed.bloom = false;
    changed.invertY = true;
    changed.musicVolume = 3;
    changed.effectsVolume = 7;
    changed.difficulty = Difficulty::EASY;
    Check(Same(RoundTrip(changed), changed), "every setting saves and reads back");

    // A save from before the difficulty: "RBS1", layout 3, the eight settings as their bytes.
    const uint8_t old[16] = {0x31, 0x53, 0x42, 0x52, 3, 0, 0, 0, 0, 2, 0, 1, 0, 1, 3, 7};
    Settings read;
    bool ok = DecodeSettings(old, sizeof(old), read);
    Settings expected = changed;
    expected.difficulty = Difficulty::MEDIUM;
    Check(ok && Same(read, expected), "an old save keeps its settings and reads as MEDIUM");
    Check(!DecodeSettings(old, sizeof(old) - 1, read) && Same(read, Settings()), "a short old save: the defaults");

    uint8_t bytes[SETTINGS_FILE_SIZE];
    EncodeSettings(changed, bytes);
    bytes[SETTINGS_FILE_SIZE - 1] = 9;
    Check(DecodeSettings(bytes, SETTINGS_FILE_SIZE, read) && read.difficulty == Difficulty::MEDIUM &&
              read.musicVolume == 3, "an unknown difficulty reads as MEDIUM, the rest kept");
    EncodeSettings(changed, bytes);
    bytes[0] ^= 0xFF;
    Check(!DecodeSettings(bytes, SETTINGS_FILE_SIZE, read) && Same(read, Settings()), "a wrong magic word");
    EncodeSettings(changed, bytes);
    bytes[4] = 9;
    Check(!DecodeSettings(bytes, SETTINGS_FILE_SIZE, read) && Same(read, Settings()), "an unknown layout");
    EncodeSettings(changed, bytes);
    Check(!DecodeSettings(bytes, SETTINGS_FILE_SIZE - 1, read), "a cut-off file: the defaults");
    uint8_t longer[SETTINGS_FILE_SIZE + 1] = {};
    memcpy(longer, bytes, SETTINGS_FILE_SIZE);
    Check(!DecodeSettings(longer, sizeof(longer), read), "a longer file: the defaults");

    printf("%s (%d failed)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
