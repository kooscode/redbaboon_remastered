// The settings file's bytes (platform.h): what platform_xodk.cpp writes into the save and reads back, kept apart from
// the console so the host tests can check it (tests/host/settings_test.cpp).
#include "platform/platform.h"

namespace platform {

namespace {

constexpr uint32_t SETTINGS_MAGIC = 0x52425331; // "RBS1"
// Layout 3: the eight settings up to the effects' volume (16 bytes in all). Layout 4 adds the difficulty.
constexpr uint32_t LAYOUT_BEFORE_DIFFICULTY = 3;
constexpr uint32_t LAYOUT_DIFFICULTY = 4;
constexpr int HEADER_SIZE = 8;
constexpr int LAYOUT_3_SIZE = HEADER_SIZE + 8;

void WriteWord(uint8_t* bytes, uint32_t value)
{
    for (int i = 0; i < 4; i++)
        bytes[i] = static_cast<uint8_t>(value >> (i * 8));
}

uint32_t ReadWord(const uint8_t* bytes)
{
    uint32_t value = 0;
    for (int i = 0; i < 4; i++)
        value |= static_cast<uint32_t>(bytes[i]) << (i * 8);
    return value;
}

// Keeps loaded values inside their ranges (a damaged file must not select a mode that does not exist).
Settings Sanitized(Settings settings)
{
    Settings defaults;
    if (settings.video >= VideoMode::COUNT)
        settings.video = defaults.video;
    if (settings.video == VideoMode::I1080) {
        Log("RedBaboon: the saved 1080i does not fit the game's memory; 720p instead");
        settings.video = defaults.video;
    }
    if (settings.reflections >= Quality::COUNT)
        settings.reflections = defaults.reflections;
    if (settings.shadows >= Quality::COUNT)
        settings.shadows = defaults.shadows;
    if (settings.clouds >= Quality::COUNT)
        settings.clouds = defaults.clouds;
    if (settings.musicVolume > 10)
        settings.musicVolume = defaults.musicVolume;
    if (settings.effectsVolume > 10)
        settings.effectsVolume = defaults.effectsVolume;
    if (settings.difficulty >= Difficulty::COUNT)
        settings.difficulty = defaults.difficulty;
    return settings;
}

} // namespace

void EncodeSettings(const Settings& settings, uint8_t (&bytes)[SETTINGS_FILE_SIZE])
{
    WriteWord(bytes, SETTINGS_MAGIC);
    WriteWord(bytes + 4, LAYOUT_DIFFICULTY);
    uint8_t* value = bytes + HEADER_SIZE;
    value[0] = static_cast<uint8_t>(settings.video);
    value[1] = static_cast<uint8_t>(settings.reflections);
    value[2] = static_cast<uint8_t>(settings.shadows);
    value[3] = static_cast<uint8_t>(settings.clouds);
    value[4] = settings.bloom ? 1 : 0;
    value[5] = settings.invertY ? 1 : 0;
    value[6] = settings.musicVolume;
    value[7] = settings.effectsVolume;
    value[8] = static_cast<uint8_t>(settings.difficulty);
}

bool DecodeSettings(const uint8_t* bytes, int length, Settings& settings)
{
    settings = Settings();
    if (length < HEADER_SIZE || ReadWord(bytes) != SETTINGS_MAGIC)
        return false;
    uint32_t layout = ReadWord(bytes + 4);
    bool before = layout == LAYOUT_BEFORE_DIFFICULTY && length == LAYOUT_3_SIZE;
    bool current = layout == LAYOUT_DIFFICULTY && length == SETTINGS_FILE_SIZE;
    if (!before && !current)
        return false;
    const uint8_t* value = bytes + HEADER_SIZE;
    Settings read;
    read.video = static_cast<VideoMode>(value[0]);
    read.reflections = static_cast<Quality>(value[1]);
    read.shadows = static_cast<Quality>(value[2]);
    read.clouds = static_cast<Quality>(value[3]);
    read.bloom = value[4] != 0;
    read.invertY = value[5] != 0;
    read.musicVolume = value[6];
    read.effectsVolume = value[7];
    if (current)
        read.difficulty = static_cast<Difficulty>(value[8]);
    settings = Sanitized(read);
    return true;
}

} // namespace platform
