// The difficulty levels (docs/design.md §2): one table of what each changes. HARD is the game as it was first made;
// MEDIUM is EASY with more enemies and a little more bite. The options menu picks it (saved with the settings);
// autoplay and the attract demo fly HARD unless autoplay.txt says otherwise.
#include "game/world.h"

namespace game {

namespace {

// In platform::Difficulty's order. Planes per wave: HARD 4 + 6 + 4 = 14, MEDIUM 3 + 4 + 3 = 10, EASY 2 + 3 + 2 = 7.
// The boss fight's supply drop: more crates the easier the level.
constexpr DifficultyTuning TUNINGS[static_cast<int>(platform::Difficulty::COUNT)] = {
    // name     wave1 wave2 (fighters, aces, after) wave3 escorts engines health  enemy damage  supply crates
    {"EASY",    2,    2, 1, 0,                      1,    6,      2,      84.0f,  0.5f,         8},
    {"MEDIUM",  3,    2, 2, 0,                      2,    10,     3,      114.0f, 0.72f,        6},
    {"HARD",    4,    3, 2, 1,                      3,    14,     4,      152.0f, 1.0f,         5},
};

platform::Difficulty difficulty = platform::Difficulty::HARD;

} // namespace

const DifficultyTuning& TuningOf(platform::Difficulty level)
{
    int index = static_cast<int>(level);
    if (index < 0 || index >= static_cast<int>(platform::Difficulty::COUNT))
        index = static_cast<int>(platform::Difficulty::HARD);
    return TUNINGS[index];
}

void SetDifficulty(platform::Difficulty level)
{
    difficulty = level < platform::Difficulty::COUNT ? level : platform::Difficulty::HARD;
}

platform::Difficulty CurrentDifficulty()
{
    return difficulty;
}

const DifficultyTuning& Tuning()
{
    return TuningOf(difficulty);
}

} // namespace game
