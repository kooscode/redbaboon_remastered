// The difficulty levels (src/game/difficulty.cpp, docs/design.md §2): the table's numbers, HARD's equal to the game's
// before the levels, and each level's mission flying to them: the planes each wave puts up, the zeppelin's running and
// wrecked engines and their health, the escorts she launches, what enemy fire takes off the player, and the supply drop
// when she arrives (the table's crates, several of them taken by the autopilot).
#include "game/world.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

using namespace game;
using platform::Difficulty;

constexpr float MAX_MINUTES = 15.0f;

// Failed checks so far.
static int failures = 0;

// What a mission's log showed: planes down in each wave, escorts launched, the supply drop's crates let go and taken.
struct Tally {
    int down[3] = {};
    int escorts = 0;
    int supplyDropped = 0;
    int supplyTaken = 0;
};
static Tally tally;

// --- Helpers

static void Check(bool ok, const char* what)
{
    printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok)
        failures++;
}

static void CountLine(const char* line)
{
    Phase phase = CurrentPhase();
    bool down = strstr(line, " down") != nullptr && (strstr(line, "] fighter ") || strstr(line, "] ace "));
    if (down && phase >= Phase::WAVE1 && phase <= Phase::WAVE3)
        tally.down[static_cast<int>(phase) - static_cast<int>(Phase::WAVE1)]++;
    if (strstr(line, "escort ") && strstr(line, " launched"))
        tally.escorts++;
    if (strstr(line, "supply crate dropped"))
        tally.supplyDropped++;
    if (strstr(line, "supply crate picked up"))
        tally.supplyTaken++;
}

static const char* NameOf(Difficulty difficulty)
{
    return TuningOf(difficulty).name;
}

// --- Tests

static void TestTable()
{
    printf("the table\n");
    const DifficultyTuning& hard = TuningOf(Difficulty::HARD);
    // The game's numbers before the difficulty levels: waves of 4, 6 (3 fighters, 2 aces, 1 more) and 4 (3 raiders and
    // the strafer), 14 escorts, four engines of 152 health, enemy fire at full damage.
    bool before = hard.wave1 == 4 && hard.wave2Fighters == 3 && hard.wave2Aces == 2 && hard.wave2Trailers == 1 &&
                  hard.wave3Raiders == 3 && hard.escorts == 14 && hard.engines == 4 && hard.engineHealth == 152.0f &&
                  hard.enemyDamage == 1.0f;
    Check(before, "HARD is the game as it was");
    SetDifficulty(Difficulty::COUNT);
    Check(CurrentDifficulty() == Difficulty::HARD, "an unknown difficulty is HARD");
    for (int i = 0; i < static_cast<int>(Difficulty::COUNT); i++) {
        const DifficultyTuning& t = TuningOf(static_cast<Difficulty>(i));
        int planes = t.wave1 + t.wave2Fighters + t.wave2Aces + t.wave2Trailers + t.wave3Raiders + 1;
        printf("  %-6s waves %d + %d + %d = %d planes, %d escorts, %d engines of %.0f, enemy damage %.0f%%, "
               "%d supply crates\n", t.name, t.wave1, t.wave2Fighters + t.wave2Aces + t.wave2Trailers,
               t.wave3Raiders + 1, planes, t.escorts, t.engines, t.engineHealth, t.enemyDamage * 100.0f, t.supplyCrates);
    }
    const DifficultyTuning& easy = TuningOf(Difficulty::EASY);
    const DifficultyTuning& medium = TuningOf(Difficulty::MEDIUM);
    auto planes = [](const DifficultyTuning& t) {
        return t.wave1 + t.wave2Fighters + t.wave2Aces + t.wave2Trailers + t.wave3Raiders + 1;
    };
    Check(planes(easy) < planes(medium) && planes(medium) < planes(hard), "planes: EASY < MEDIUM < HARD");
    Check(planes(easy) * 2 <= planes(hard) + 1, "EASY about half of HARD's planes");
    Check(easy.wave1 >= 2 && easy.wave2Aces >= 1 && easy.wave3Raiders >= 1, "every wave at least its scripted planes");
    Check(easy.enemyDamage < medium.enemyDamage && medium.enemyDamage < hard.enemyDamage, "enemy damage grows");
    Check(easy.engines < medium.engines && medium.engines < hard.engines, "engines: EASY < MEDIUM < HARD");
    Check(easy.engineHealth < medium.engineHealth && medium.engineHealth < hard.engineHealth, "engine health grows");
    Check(easy.escorts < medium.escorts && medium.escorts < hard.escorts && easy.escorts % 2 == 0 &&
              medium.escorts % 2 == 0, "escorts grow, in pairs");
    Check(easy.supplyCrates >= medium.supplyCrates && medium.supplyCrates >= hard.supplyCrates,
          "supply crates: EASY >= MEDIUM >= HARD");
    Check(hard.supplyCrates >= 5 && easy.supplyCrates <= 8 && easy.supplyCrates <= MAX_CRATES / 2,
          "supply crates 5 to 8, room left for kills' crates");
}

// Each level's mission: the autopilot flies the fixed seed; every wave's planes are the table's, and the zeppelin
// has the table's engines (the rest wrecked, out of the fight) and health.
static void TestMission(Difficulty difficulty)
{
    printf("%s mission\n", NameOf(difficulty));
    const DifficultyTuning& t = TuningOf(difficulty);
    SetDifficulty(difficulty);
    tally = Tally();
    StartMission(FIXED_SEED);
    int steps = static_cast<int>(MAX_MINUTES * 60.0f / STEP);
    bool bossChecked = false;
    int wrecked = 0;
    int running = 0;
    bool healthOk = true;
    for (int i = 0; i < steps && MissionOutcome() == Outcome::PLAYING; i++) {
        UpdateMission(AutopilotInput(), STEP);
        const Zeppelin& z = world.zeppelin;
        if (bossChecked || z.state == ZeppelinState::ABSENT)
            continue;
        bossChecked = true;
        for (int e = 0; e < z.engineCount; e++) {
            wrecked += z.engineWrecked[e] ? 1 : 0;
            running += z.engineHealth[e] > 0.0f ? 1 : 0;
            float expected = z.engineWrecked[e] ? 0.0f : t.engineHealth;
            healthOk = healthOk && z.engineHealth[e] == expected;
        }
    }
    const Zeppelin& z = world.zeppelin;
    // Wrecked pods come in pairs from the rear, so what flies stays symmetric on EASY.
    bool rear = t.engines >= 4 || (z.engineWrecked[3] && (t.engines >= 3 || z.engineWrecked[2]));
    Results results = MissionResults();
    printf("  %s at %.0f s, score %d; planes down per wave %d, %d, %d; escorts %d; engines %d running, %d wrecked; "
           "supply crates %d dropped, %d taken\n",
           MissionOutcome() == Outcome::VICTORY ? "VICTORY" : "no victory", world.time, results.score, tally.down[0],
           tally.down[1], tally.down[2], tally.escorts, running, wrecked, tally.supplyDropped, tally.supplyTaken);
    Check(MissionOutcome() == Outcome::VICTORY, "the autopilot wins");
    Check(results.difficulty == difficulty, "the results carry the difficulty");
    Check(tally.down[0] == t.wave1, "wave 1's planes");
    Check(tally.down[1] == t.wave2Fighters + t.wave2Aces + t.wave2Trailers, "wave 2's planes");
    Check(tally.down[2] == t.wave3Raiders + 1, "wave 3's planes");
    Check(tally.escorts <= t.escorts + 2, "escorts no more than the table's (and the last stand's two aces)");
    Check(z.engineTargets == t.engines && running == t.engines && wrecked == z.engineCount - t.engines,
          "the table's engines run, the others are wrecked");
    Check(rear, "the rear pods are the wrecked ones");
    Check(healthOk && z.engineMaxHealth == t.engineHealth, "each running engine has the table's health");
    Check(tally.supplyDropped == t.supplyCrates, "the supply drop has the table's crates");
    Check(tally.supplyTaken >= 2, "the autopilot takes several of them");
}

// A turret's tracer and a flak burst at the player, who is held still: what they take off is the table's share.
static void TestEnemyDamage(Difficulty difficulty)
{
    const DifficultyTuning& t = TuningOf(difficulty);
    SetDifficulty(difficulty);
    StartMission(FIXED_SEED);
    Plane& player = Player();
    player.invulnerable = 0.0f;
    Vec3 at = player.flight.position;
    Vec3 forward = QuatForward(player.flight.rotation);
    float health = player.health;
    FireTurretBullet(at + forward * 40.0f, forward * -420.0f);
    for (int i = 0; i < 30; i++)
        UpdateProjectiles(STEP);
    float tracer = health - player.health;
    health = player.health;
    FireFlak(at + Vec3(0.0f, 10.0f, 0.0f), Vec3(), 0.001f);
    UpdateProjectiles(STEP);
    float flak = health - player.health;
    printf("  %-6s a turret tracer takes %.2f, a flak burst 10 m off %.2f\n", t.name, tracer, flak);
    char what[96];
    snprintf(what, sizeof(what), "%s: enemy fire hits at %.0f%% of HARD's", t.name, t.enemyDamage * 100.0f);
    Check(fabsf(tracer - 1.8f * t.enemyDamage) < 1e-4f && fabsf(flak - 6.0f * t.enemyDamage) < 1e-3f, what);
}

int main()
{
    SetLog(CountLine);
    if (!LoadAssets(nullptr)) {
        printf("asset loading failed\n");
        return 1;
    }
    Check(CurrentDifficulty() == Difficulty::HARD, "missions are HARD until a difficulty is set");
    TestTable();
    for (int i = 0; i < static_cast<int>(Difficulty::COUNT); i++)
        TestMission(static_cast<Difficulty>(i));
    printf("enemy fire\n");
    for (int i = 0; i < static_cast<int>(Difficulty::COUNT); i++)
        TestEnemyDamage(static_cast<Difficulty>(i));
    SetDifficulty(Difficulty::HARD);
    printf("%s (%d failed)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
