// The console around the game: the debug log, the player's settings (saved where the dashboard lists them), going
// back to the dashboard and starting the game again (a new video mode takes a restart).
// platform_xodk.cpp is the XODK implementation; tests/host/platform_null.cpp the host tests' one.
#pragma once

#include <stdint.h>

namespace platform {

// The video modes the options menu offers; the console's AV pack and dashboard settings decide which are there.
enum class VideoMode : uint8_t {
    P480,  // 640 x 480 (480p, or 480i without the HDTV pack)
    P720,  // 1280 x 720
    I1080, // 1920 x 1080 interlaced
    COUNT,
};

// Effect quality levels.
enum class Quality : uint8_t {
    OFF,
    LOW,
    HIGH,
    COUNT,
};

// How hard the mission is (game/difficulty.cpp has what each changes). HARD is the game as it was first made.
enum class Difficulty : uint8_t {
    EASY,
    MEDIUM,
    HARD,
    COUNT,
};

// What the options menu changes. The defaults are the remaster's look: 720p, everything on. The game always draws in
// 16-bit colour (R5G6B5 with the GPU's dithering, Z24S8 depth): there is no colour depth to choose.
struct Settings {
    VideoMode video = VideoMode::P720;
    Quality reflections = Quality::LOW;    // LOW: sky, clouds, island, planes; HIGH: the island's landmarks too
    Quality shadows = Quality::HIGH;
    Quality clouds = Quality::HIGH;
    bool bloom = true;
    bool invertY = false;
    uint8_t musicVolume = 8;           // 0..10
    uint8_t effectsVolume = 10;        // 0..10
    Difficulty difficulty = Difficulty::MEDIUM; // a save from before the setting reads as MEDIUM too
};

// One line to the debug output (the serial port on a console with a debug kernel; xemu's serial log).
void Log(const char* text);

// The saved settings (the defaults when there are none or they do not read back).
Settings LoadSettings();

// Saves the settings; false when the save could not be written.
bool SaveSettings(const Settings& settings);

// The settings file's bytes (settings_file.cpp): a magic word, the layout's number, then one byte per setting in
// Settings' order. Layout 3 (from before the difficulty) still reads, with the difficulty at its default.
constexpr int SETTINGS_FILE_SIZE = 17;
// Writes the file's SETTINGS_FILE_SIZE bytes.
void EncodeSettings(const Settings& settings, uint8_t (&bytes)[SETTINGS_FILE_SIZE]);
// Reads a file's bytes into settings (kept in range); false, with the defaults, when they are not a settings file.
bool DecodeSettings(const uint8_t* bytes, int length, Settings& settings);

// Whether the console offers a video mode (its AV pack and the dashboard's HD settings). 480p is always offered.
bool VideoModeOffered(VideoMode mode);

// Starts the game again from its own disc or folder (applies a new video mode). Does not return
// when it works.
void RestartGame();

// Back to the dashboard. Does not return.
[[noreturn]] void QuitToDashboard();

} // namespace platform
