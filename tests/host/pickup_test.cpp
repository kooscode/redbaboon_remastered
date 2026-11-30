// Unit tests of the supply crates (src/game/crates.cpp, docs/design.md §2): the chute's slow sink and drift, the time
// on the ground, a player turning back after the kill reaching the crate with the real flight model, and the pickup
// sphere: flying close takes the crate, passing at a distance does not. Prints the measured numbers.
#include "game/world.h"

#include <math.h>
#include <stdio.h>

using namespace game;

constexpr Vec3 OVER_SEA = Vec3(0.0f, 300.0f, -4600.0f); // far out to sea, north of the island
constexpr Vec3 FAR_AWAY = Vec3(4500.0f, 1500.0f, 4500.0f);

// Failed checks so far.
static int failures = 0;

// --- Helpers

static void Check(bool ok, const char* what, float value)
{
    printf("  %-52s %9.2f  %s\n", what, value, ok ? "ok" : "FAIL");
    if (!ok)
        failures++;
}

// A fresh mission with no crates and the player parked far from everything.
static void Reset()
{
    StartMission(1);
    ClearCrates();
    Plane& player = Player();
    ResetFlight(player.flight, FAR_AWAY, Quat(), PLAYER_FLIGHT.cruiseSpeed);
}

// The one crate's position, or false when there is none.
static bool CratePosition(Vec3& position)
{
    return CratePositions(&position, 1) == 1;
}

static void Wait(float seconds)
{
    int steps = static_cast<int>(seconds / STEP + 0.5f);
    for (int i = 0; i < steps; i++)
        UpdateCrates(STEP);
}

// Heading (radians) from forward toward the target, positive to the right.
static float BearingError(const FlightState& s, const Vec3& target)
{
    Vec3 to = target - s.position;
    Vec3 forward = QuatForward(s.rotation);
    Vec3 right = QuatRight(s.rotation);
    return atan2f(to.x * right.x + to.z * right.z, to.x * forward.x + to.z * forward.z);
}

// --- Tests

static void TestFall()
{
    printf("the fall under the chute\n");
    Reset();
    Check(GroundHeight(OVER_SEA.x, OVER_SEA.z) == 0.0f, "the test point is over the sea (m)", 0.0f);
    DropCrate(OVER_SEA, Vec3(64.0f, 0.0f, 0.0f), true);
    Vec3 start;
    CratePosition(start);
    Wait(2.0f);
    Vec3 open;
    CratePosition(open);
    Check(start.y - open.y < 12.0f, "height lost before the chute fills (m)", start.y - open.y);
    Wait(4.0f);
    Vec3 a;
    CratePosition(a);
    Wait(10.0f);
    Vec3 b;
    CratePosition(b);
    float sink = (a.y - b.y) / 10.0f;
    Check(fabsf(sink - CRATE_SINK_SPEED) < 0.25f, "sink speed under the chute (m/s; was 3.0)", sink);
    float drift = Length(Vec3(b.x - start.x, 0.0f, b.z - start.z));
    Check(drift < 40.0f, "drift from the kill in 16 s (m)", drift);
    // From 300 m it takes minutes to come down; then it stays a while on the water.
    float aloft = 16.0f;
    Vec3 p = b;
    while (aloft < 600.0f && CratePosition(p) && p.y > CRATE_SINK_SPEED * 2.0f + 1.7f) {
        Wait(1.0f);
        aloft += 1.0f;
    }
    Check(aloft > 200.0f, "seconds in the air from 300 m (was ~100)", aloft);
    Wait(12.0f);
    Check(CratePosition(p), "still there 12 s after landing", 1.0f);
    Wait(8.0f);
    Check(!CratePosition(p), "gone 20 s after landing", 0.0f);
}

// The player shoots down a fighter 150 m ahead and 50 m to the side, in a break turn (so the plane flies past its
// crate), flies on a second and a half, then turns back for it with a simple steering of the turn and pitch sticks
// (the real flight model, at cruise speed).
static void TestTurnBack()
{
    printf("turning back for the crate\n");
    Reset();
    Plane& player = Player();
    Vec3 east(1.0f, 0.0f, 0.0f);
    Vec3 north(0.0f, 0.0f, -1.0f);
    Vec3 start = OVER_SEA - east * 150.0f - north * 50.0f;
    ResetFlight(player.flight, start, QuatLook(east, WORLD_UP), PLAYER_FLIGHT.cruiseSpeed);
    Vec3 wreck = Normalize(east + north) * FIGHTER_FLIGHT.cruiseSpeed;
    DropCrate(OVER_SEA, wreck, true);
    Vec3 dropped;
    CratePosition(dropped);
    float time = 0.0f;
    Vec3 crate = dropped;
    bool taken = false;
    while (time < 40.0f) {
        if (!CratePosition(crate)) {
            taken = true;
            break;
        }
        FlightControls c;
        if (time > 1.5f) {
            float error = BearingError(player.flight, crate);
            c.turn = Clamp(error * 2.5f, -1.0f, 1.0f);
            float climb = (crate.y - player.flight.position.y) / 60.0f;
            float level = QuatForward(player.flight.rotation).y;
            if (fabsf(error) < 0.6f)
                c.pitch = Clamp((climb - level) * 4.0f, -1.0f, 1.0f);
        }
        UpdateFlight(player.flight, PLAYER_FLIGHT, c, STEP);
        UpdateCrates(STEP);
        time += STEP;
    }
    Check(taken, "crate taken after turning back", taken ? 1.0f : 0.0f);
    Check(time > 4.0f, "not on the first pass (s)", time);
    Check(time < 20.0f, "seconds from the kill to the pickup", time);
    float lost = dropped.y - crate.y;
    Check(lost < 25.0f, "height the crate lost meanwhile (m)", lost);
    Check(lost < 3.0f * time * 0.6f, "old fall at 3 m/s over that time, for comparison (m)", 3.0f * time);
}

// A level pass at cruise speed with the crate hanging at this sideways distance from the plane's path: taken?
static bool Pass(float offset, float speed)
{
    Reset();
    DropCrate(OVER_SEA, Vec3(), true);
    Wait(3.0f);
    Vec3 crate;
    CratePosition(crate);
    Plane& player = Player();
    Vec3 east(1.0f, 0.0f, 0.0f);
    Vec3 north(0.0f, 0.0f, -1.0f);
    ResetFlight(player.flight, crate - east * 300.0f + north * offset, QuatLook(east, WORLD_UP), speed);
    for (int i = 0; i < static_cast<int>(6.0f / STEP); i++) {
        player.flight.position += east * (speed * STEP);
        UpdateCrates(STEP);
        if (!CratePosition(crate))
            return true;
    }
    return false;
}

static void TestRadius()
{
    printf("the pickup sphere\n");
    float cruise = PLAYER_FLIGHT.cruiseSpeed;
    Check(fabsf(CratePickupRadius(cruise) - 24.0f) < 0.1f, "radius at cruise (m; was 10)", CratePickupRadius(cruise));
    Check(CratePickupRadius(PLAYER_FLIGHT.boostSpeed) < 30.0f, "radius at full boost (m)",
          CratePickupRadius(PLAYER_FLIGHT.boostSpeed));
    Check(Pass(0.0f, cruise), "taken flying straight through it", 0.0f);
    Check(Pass(15.0f, cruise), "taken passing 15 m off", 15.0f);
    Check(Pass(22.0f, cruise), "taken passing 22 m off", 22.0f);
    Check(Pass(26.0f, cruise), "taken passing 26 m off (drawn in from ahead)", 26.0f);
    Check(!Pass(34.0f, cruise), "missed passing 34 m off", 34.0f);
    Check(!Pass(45.0f, PLAYER_FLIGHT.boostSpeed), "missed passing 45 m off at full boost", 45.0f);
}

int main()
{
    TestFall();
    TestTurnBack();
    TestRadius();
    printf(failures ? "pickup_test: %d FAILED\n" : "pickup_test: all ok\n", failures);
    return failures ? 1 : 0;
}
