// Mission seeds (docs/design.md §9): mixing clock readings into a seed (splitmix64), and the settings in autoplay.txt
// (key=value lines: seed=, weather=, time=, timelapse=, view= and difficulty=). Hand-rolled parsing: nxdk's strtol
// and strtof assert on input they dislike, and the file is written by hand.
#include "game/game.h"

namespace game {

// --- Helpers

static uint64_t SplitMix(uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

static bool Space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static char Lower(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

// True when text[0..length) equals word, ignoring case.
static bool Equals(const char* text, int length, const char* word)
{
    int i = 0;
    for (; i < length && word[i]; i++) {
        if (Lower(text[i]) != word[i])
            return false;
    }
    return i == length && word[i] == '\0';
}

static int HexDigit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c = Lower(c);
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

// A 32-bit number: 0x and 1-8 hex digits, or 1-10 decimal digits up to 4294967295. False for anything else.
static bool ParseNumber(const char* text, int length, uint32_t& out)
{
    if (length > 2 && text[0] == '0' && Lower(text[1]) == 'x') {
        if (length > 10)
            return false;
        uint32_t value = 0;
        for (int i = 2; i < length; i++) {
            int digit = HexDigit(text[i]);
            if (digit < 0)
                return false;
            value = value << 4 | static_cast<uint32_t>(digit);
        }
        out = value;
        return true;
    }
    if (length < 1 || length > 10)
        return false;
    uint64_t value = 0;
    for (int i = 0; i < length; i++) {
        if (text[i] < '0' || text[i] > '9')
            return false;
        value = value * 10 + static_cast<uint64_t>(text[i] - '0');
    }
    if (value > 0xFFFFFFFFull)
        return false;
    out = static_cast<uint32_t>(value);
    return true;
}

// The seed= value: "fixed", or a number. Anything else leaves the setting unset (the clock seed).
static void ParseSeed(const char* value, int length, AutoplaySettings& settings)
{
    uint32_t seed = 0;
    if (Equals(value, length, "fixed")) {
        settings.seedSet = true;
        settings.seed = FIXED_SEED;
    } else if (ParseNumber(value, length, seed)) {
        settings.seedSet = true;
        settings.seed = seed;
    }
}

// The weather= value: a weather's name (WeatherKind's order, world.h). Anything else leaves it to the seed.
static void ParseWeather(const char* value, int length, AutoplaySettings& settings)
{
    static const char* const NAMES[] = {"clear", "scattered", "broken", "overcast", "rain", "storm", "mist"};
    for (int i = 0; i < static_cast<int>(sizeof(NAMES) / sizeof(NAMES[0])); i++) {
        if (Equals(value, length, NAMES[i]))
            settings.weather = i;
    }
}

// The time= value: a percentage of the day's run, 0..100. Anything else leaves the afternoon.
static void ParseTime(const char* value, int length, AutoplaySettings& settings)
{
    uint32_t percent = 0;
    if (length <= 3 && ParseNumber(value, length, percent) && percent <= 100)
        settings.timePercent = static_cast<int>(percent);
}

// The timelapse= value: 1..999 seconds.
static void ParseTimelapse(const char* value, int length, AutoplaySettings& settings)
{
    uint32_t seconds = 0;
    if (length <= 3 && ParseNumber(value, length, seconds) && seconds > 0)
        settings.timelapse = static_cast<int>(seconds);
}

// The view= value: sunset, moon or zeppelin.
static void ParseView(const char* value, int length, AutoplaySettings& settings)
{
    if (Equals(value, length, "sunset"))
        settings.view = 1;
    else if (Equals(value, length, "moon"))
        settings.view = 2;
    else if (Equals(value, length, "zeppelin"))
        settings.view = 3;
}

// The difficulty= value: easy, medium or hard. Anything else leaves HARD.
static void ParseDifficulty(const char* value, int length, AutoplaySettings& settings)
{
    if (Equals(value, length, "easy"))
        settings.difficulty = platform::Difficulty::EASY;
    else if (Equals(value, length, "medium"))
        settings.difficulty = platform::Difficulty::MEDIUM;
    else if (Equals(value, length, "hard"))
        settings.difficulty = platform::Difficulty::HARD;
}

// The scenes= value: mission seconds, comma-separated, rising. The list ends at the first that is not.
static void ParseScenes(const char* value, int length, AutoplaySettings& settings)
{
    settings.sceneCount = 0;
    int start = 0;
    while (start < length && settings.sceneCount < AutoplaySettings::MAX_SCENES) {
        int end = start;
        while (end < length && value[end] != ',')
            end++;
        uint32_t seconds = 0;
        int before = settings.sceneCount > 0 ? settings.scenes[settings.sceneCount - 1] : 0;
        if (end - start > 4 || !ParseNumber(value + start, end - start, seconds) || static_cast<int>(seconds) <= before)
            return;
        settings.scenes[settings.sceneCount++] = static_cast<int>(seconds);
        start = end + 1;
    }
}

// The hold= and swap= values: 1..9999 seconds.
static void ParseSeconds(const char* value, int length, int& setting)
{
    uint32_t seconds = 0;
    if (length <= 4 && ParseNumber(value, length, seconds) && seconds > 0)
        setting = static_cast<int>(seconds);
}

// --- Seeds

uint32_t MixSeed(uint64_t a, uint64_t b)
{
    return static_cast<uint32_t>(SplitMix(SplitMix(a) ^ b) >> 32);
}

AutoplaySettings ParseAutoplaySettings(const char* text, int length)
{
    AutoplaySettings settings;
    int i = 0;
    while (i < length) {
        int end = i;
        while (end < length && text[end] != '\n' && text[end] != '\0')
            end++;
        // One line: "key = value", "# comment" or blank; a # also ends the value.
        int stop = i;
        while (stop < end && text[stop] != '#')
            stop++;
        int equals = i;
        while (equals < stop && text[equals] != '=')
            equals++;
        if (equals < stop) {
            int keyStart = i;
            int keyEnd = equals;
            while (keyStart < keyEnd && Space(text[keyStart]))
                keyStart++;
            while (keyEnd > keyStart && Space(text[keyEnd - 1]))
                keyEnd--;
            int valueStart = equals + 1;
            int valueEnd = stop;
            while (valueStart < valueEnd && Space(text[valueStart]))
                valueStart++;
            while (valueEnd > valueStart && Space(text[valueEnd - 1]))
                valueEnd--;
            if (Equals(text + keyStart, keyEnd - keyStart, "seed"))
                ParseSeed(text + valueStart, valueEnd - valueStart, settings);
            else if (Equals(text + keyStart, keyEnd - keyStart, "terrainviews"))
                settings.terrainViews = valueEnd - valueStart == 1 && text[valueStart] == '1';
            else if (Equals(text + keyStart, keyEnd - keyStart, "soundcheck"))
                settings.soundCheck = valueEnd - valueStart == 1 && text[valueStart] == '1';
            else if (Equals(text + keyStart, keyEnd - keyStart, "gpuprofile"))
                settings.gpuProfile = valueEnd - valueStart == 1 && text[valueStart] == '1';
            else if (Equals(text + keyStart, keyEnd - keyStart, "weather"))
                ParseWeather(text + valueStart, valueEnd - valueStart, settings);
            else if (Equals(text + keyStart, keyEnd - keyStart, "time"))
                ParseTime(text + valueStart, valueEnd - valueStart, settings);
            else if (Equals(text + keyStart, keyEnd - keyStart, "timelapse"))
                ParseTimelapse(text + valueStart, valueEnd - valueStart, settings);
            else if (Equals(text + keyStart, keyEnd - keyStart, "view"))
                ParseView(text + valueStart, valueEnd - valueStart, settings);
            else if (Equals(text + keyStart, keyEnd - keyStart, "difficulty"))
                ParseDifficulty(text + valueStart, valueEnd - valueStart, settings);
            else if (Equals(text + keyStart, keyEnd - keyStart, "trial"))
                settings.trial = valueEnd - valueStart == 1 ? text[valueStart] - '0' : 0;
            else if (Equals(text + keyStart, keyEnd - keyStart, "occlusion"))
                settings.occlusion = !(valueEnd - valueStart == 1 && text[valueStart] == '0');
            else if (Equals(text + keyStart, keyEnd - keyStart, "scenes"))
                ParseScenes(text + valueStart, valueEnd - valueStart, settings);
            else if (Equals(text + keyStart, keyEnd - keyStart, "hold"))
                ParseSeconds(text + valueStart, valueEnd - valueStart, settings.hold);
            else if (Equals(text + keyStart, keyEnd - keyStart, "swap"))
                ParseSeconds(text + valueStart, valueEnd - valueStart, settings.swap);
        }
        if (end < length && text[end] == '\0')
            break;
        i = end + 1;
    }
    return settings;
}

} // namespace game
