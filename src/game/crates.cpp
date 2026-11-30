// Supply crates (docs/design.md §2 and §8): a kill may drop one, a repair or a rocket crate. It tumbles out of the
// wreck with some of its speed, then a cargo chute opens and it comes down slowly, swaying, inside a soft green glow
// (additive sprites from the particle system) that also shows it on the radar. Flying close is enough to take it:
// the pickup sphere grows with the plane's speed, and a crate a little off the nose is drawn in. A crate that
// reaches the ground or the sea stays there a while, its glow fading, then is gone. When the zeppelin arrives, a
// supply drop: a stick of crates, rockets and repairs in turn, comes down across the sky ahead of the player.
#include "game/world.h"

namespace game {

constexpr int SCORE_CRATE = 100;
constexpr float CRATE_SCALE = 1.6f;             // the 2 m crate mesh drawn 3.2 m
constexpr float CRATE_HALF = CRATE_SCALE;       // half its height, centre to top
constexpr float GRAVITY_FALL = 9.8f;
constexpr float CARRY = 0.4f;                   // the share of the wreck's velocity the crate leaves with
constexpr float FREE_FALL_DRAG = 0.6f;          // velocity lost per second before the chute opens (fraction)
constexpr float CHUTE_DELAY = 0.6f;             // seconds of free fall before the chute opens
constexpr float CHUTE_OPEN_TIME = 0.8f;         // seconds the canopy takes to fill
constexpr float CHUTE_DRAG = 2.5f;              // how fast the open chute brings the fall to its sink speed (1/s)
constexpr float SWAY_ANGLE = 0.2f;              // the pendulum swing under the canopy (radians)
constexpr float SWAY_PERIOD = 3.4f;             // seconds per swing
constexpr float SWAY_DRIFT = 0.9f;              // m/s of drift the swing gives the canopy
constexpr float GROUND_TIME = 15.0f;            // seconds a landed crate stays
constexpr float GROUND_FADE = 4.0f;             // its glow fades over the last this many
constexpr float CHUTE_PIVOT = CRATE_HALF + content::CRATE_CHUTE_HEIGHT + 0.6f; // the swing's pivot, over the centre
constexpr float MAGNET_RANGE = 60.0f;           // a crate this close ...
constexpr float MAGNET_CONE = 0.5f;             // ... and ahead of the nose (cosine of the angle off it) ...
constexpr float MAGNET_SPEED = 40.0f;           // ... is drawn toward the plane at up to this speed (m/s)
// The glow: a wide soft halo and a brighter core, pulsing gently; signal green with a little warmth.
constexpr uint32_t HALO_COLOR = 0x5878E070u;
constexpr uint32_t CORE_COLOR = 0x80B0FFA0u;
constexpr float HALO_SIZE = 13.0f;
constexpr float CORE_SIZE = 5.0f;
constexpr float PULSE_RATE = 3.2f;              // radians per second
// At dusk and night a red strobe on the chute's apex (or a landed crate's harness): a short flash once a second.
constexpr float STROBE_PERIOD = 1.0f;
constexpr float STROBE_ON = 0.08f;
constexpr float STROBE_NIGHT = 0.15f;           // the strobe works from this much night on
// The supply drop: it starts a second after the zeppelin's reveal and lets a crate go every SUPPLY_GAP seconds, in a
// fan from left to right across SUPPLY_SPREAD round the player, opening toward the zeppelin (where the fight goes),
// at two distances, a little above the player's height.
constexpr float SUPPLY_DELAY = EMERGE_TIME + 1.0f;
constexpr float SUPPLY_GAP = 0.4f;
constexpr float SUPPLY_SPREAD = 140.0f * DEG;
constexpr float SUPPLY_NEAR = 250.0f;
constexpr float SUPPLY_FAR = 400.0f;
constexpr float SUPPLY_ABOVE = 30.0f;           // metres over the player's height, plus up to 50 more
constexpr float SUPPLY_CLEARANCE = 120.0f;      // at least this high over the ground under it

enum class CrateKind {
    REPAIR,
    ROCKETS,
};

struct Crate {
    bool active = false;
    CrateKind kind = CrateKind::REPAIR;
    Vec3 position;          // the crate's centre at rest under the canopy (the pickup point)
    Vec3 velocity;
    float age = 0.0f;       // seconds since the drop
    float landed = -1.0f;   // seconds on the ground, or < 0 in the air
    float spin = 0.0f;      // heading
    float tumble = 0.0f;    // free-fall tumble angle
    float phase = 0.0f;     // the swing's phase and the glow's pulse, per slot
    bool supply = false;    // from the boss fight's supply drop
    Vec3 swingAxis;         // horizontal axis the swing turns about
};

// The supply drop under way: crates still to let go, the time to the next, and the fan's centre and heading.
struct SupplyDrop {
    int count = 0;
    int released = 0;
    float timer = 0.0f;
    Vec3 center;
    float heading = 0.0f;
};

// The crates out there.
static Crate crates[MAX_CRATES];

// The supply drop, if one is coming down.
static SupplyDrop supply;

// --- Helpers

// 0 while the chute is packed, rising to 1 once it is full.
static float ChuteOpen(const Crate& c)
{
    return Clamp((c.age - CHUTE_DELAY) / CHUTE_OPEN_TIME, 0.0f, 1.0f);
}

// The strobe's light now: 1 during its flash, 0 between (each crate's on its own beat).
static float StrobeFlash(const Crate& c)
{
    if (CurrentSky().night < STROBE_NIGHT)
        return 0.0f;
    return fmodf(c.age + c.phase * 0.31f, STROBE_PERIOD) < STROBE_ON ? 1.0f : 0.0f;
}

// The swing under the canopy, radians about the crate's swing axis.
static float SwingAngle(const Crate& c)
{
    if (c.landed >= 0.0f)
        return 0.0f;
    return SWAY_ANGLE * ChuteOpen(c) * sinf(c.age * (2.0f * PI / SWAY_PERIOD) + c.phase);
}

// How bright the glow is: full in the air, fading over the end of the time on the ground.
static float GlowStrength(const Crate& c)
{
    if (c.landed < 0.0f)
        return 1.0f;
    return Clamp((GROUND_TIME - c.landed) / GROUND_FADE, 0.0f, 1.0f);
}

static void TakeCrate(Crate& c, Plane& player)
{
    c.active = false;
    audio::Play(audio::Sfx::PICKUP, 1.0f);
    if (c.kind == CrateKind::REPAIR) {
        player.health = fminf(player.maxHealth, player.health + player.maxHealth * 0.35f);
        AddScore(SCORE_CRATE, "REPAIR");
    } else {
        player.rockets = player.rockets + 4 > PLAYER_ROCKETS ? PLAYER_ROCKETS : player.rockets + 4;
        AddScore(SCORE_CRATE, "ROCKETS");
    }
    LogEvent(c.supply ? "supply crate picked up" : "crate picked up");
}

// The fall: free fall with the wreck's carried speed, then the chute's drag to a slow sink with a gentle drift
// along the swing. Lands on the ground or the sea.
static void FallCrate(Crate& c, float dt)
{
    c.age += dt;
    if (c.landed >= 0.0f) {
        c.landed += dt;
        return;
    }
    float open = ChuteOpen(c);
    if (open <= 0.0f) {
        c.velocity.y -= GRAVITY_FALL * dt;
        c.velocity *= 1.0f / (1.0f + FREE_FALL_DRAG * dt);
        c.tumble += 4.0f * dt;
    } else {
        // The chute pulls the velocity toward a slow sink plus the swing's drift, harder as it fills.
        float swing = cosf(c.age * (2.0f * PI / SWAY_PERIOD) + c.phase);
        Vec3 drift = Cross(c.swingAxis, WORLD_UP) * (SWAY_DRIFT * swing * open);
        Vec3 target(drift.x, -CRATE_SINK_SPEED, drift.z);
        float pull = 1.0f - expf(-CHUTE_DRAG * open * dt);
        c.velocity += (target - c.velocity) * pull;
        c.tumble *= 1.0f / (1.0f + 6.0f * dt);
    }
    c.position += c.velocity * dt;
    c.spin += 0.3f * dt;
    float rest = GroundHeight(c.position.x, c.position.z) + CRATE_HALF;
    if (c.position.y < rest) {
        c.position.y = rest;
        c.velocity = Vec3();
        c.landed = 0.0f;
        c.tumble = 0.0f;
    }
}

// Draws a crate a little off the nose toward the plane (fair: only ahead of it, and only near).
static void PullCrate(Crate& c, const Plane& player, float dt)
{
    Vec3 to = player.flight.position - c.position;
    float distance = Length(to);
    if (distance > MAGNET_RANGE || distance < 0.01f)
        return;
    Vec3 forward = QuatForward(player.flight.rotation);
    if (Dot(forward, -to) < MAGNET_CONE * distance)
        return;
    float speed = MAGNET_SPEED * (1.0f - distance / MAGNET_RANGE);
    c.position += to * (speed * dt / distance);
}

// A free slot, set up as a new crate of that kind at that point (its swing and pulse from the slot, without drawing
// on the mission's random numbers), or nullptr when all are taken.
static Crate* NewCrate(CrateKind kind, const Vec3& at, const Vec3& velocity)
{
    for (int i = 0; i < MAX_CRATES; i++) {
        Crate& c = crates[i];
        if (c.active)
            continue;
        c = Crate();
        c.active = true;
        c.kind = kind;
        c.position = at;
        c.velocity = velocity;
        c.phase = i * 2.39996f;
        c.swingAxis = Vec3(cosf(c.phase), 0.0f, sinf(c.phase));
        return &c;
    }
    return nullptr;
}

// Lets the supply drop's crates go one by one: the fan is laid out round the player when the first one goes.
static void UpdateSupply(float dt)
{
    if (supply.released >= supply.count)
        return;
    supply.timer -= dt;
    if (supply.timer > 0.0f)
        return;
    supply.timer = SUPPLY_GAP;
    if (supply.released == 0) {
        const FlightState& f = Player().flight;
        Vec3 toward = QuatForward(f.rotation);
        if (world.zeppelin.state != ZeppelinState::ABSENT)
            toward = world.zeppelin.position - f.position;
        supply.center = f.position;
        supply.heading = atan2f(toward.z, toward.x);
    }
    int k = supply.released++;
    float share = supply.count > 1 ? static_cast<float>(k) / (supply.count - 1) : 0.5f;
    float angle = supply.heading + (share - 0.5f) * SUPPLY_SPREAD;
    float distance = k % 2 == 0 ? SUPPLY_NEAR : SUPPLY_FAR;
    Vec3 at = supply.center + Vec3(cosf(angle), 0.0f, sinf(angle)) * distance;
    at.y = supply.center.y + SUPPLY_ABOVE + 25.0f * (k % 3);
    at.y = fmaxf(at.y, GroundHeight(at.x, at.z) + SUPPLY_CLEARANCE);
    at.y = fminf(at.y, CEILING - 100.0f);
    CrateKind kind = k % 2 == 0 ? CrateKind::ROCKETS : CrateKind::REPAIR;
    Crate* crate = NewCrate(kind, at, Vec3(0.0f, -4.0f, 0.0f));
    if (crate == nullptr)
        return;
    crate->supply = true;
    LogEvent("supply crate dropped (%s)", kind == CrateKind::REPAIR ? "repair" : "rockets");
}

// --- Public

float CratePickupRadius(float speed)
{
    return CRATE_PICKUP_BASE + CRATE_PICKUP_PER_SPEED * fmaxf(speed, 0.0f);
}

void ClearCrates()
{
    for (Crate& c : crates)
        c.active = false;
    supply = SupplyDrop();
}

void DropSupplyCrates(int count)
{
    supply = SupplyDrop();
    supply.count = count;
    supply.timer = SUPPLY_DELAY;
    LogEvent("supply drop: %d crates", count);
}

void DropCrate(const Vec3& at, const Vec3& velocity, bool certain)
{
    const Plane& player = Player();
    // A badly hurt player always gets a crate (a repair one) from the next kill.
    bool critical = player.alive && player.health < player.maxHealth * 0.25f;
    float chance = certain || critical ? 1.0f : 0.35f;
    if (world.rng.Uniform() > chance)
        return;
    bool free = false;
    for (const Crate& c : crates)
        free = free || !c.active;
    if (!free)
        return;
    bool hurt = player.health < player.maxHealth * 0.6f;
    bool lowAmmo = player.rockets < 3;
    CrateKind kind = hurt || (!lowAmmo && world.rng.Uniform() < 0.6f) ? CrateKind::REPAIR : CrateKind::ROCKETS;
    NewCrate(kind, at, velocity * CARRY);
    LogEvent("crate dropped (%s)", kind == CrateKind::REPAIR ? "repair" : "rockets");
    HudCrateTip();
}

void UpdateCrates(float dt)
{
    UpdateSupply(dt);
    Plane& player = Player();
    for (Crate& c : crates) {
        if (!c.active)
            continue;
        FallCrate(c, dt);
        if (c.landed > GROUND_TIME) {
            c.active = false;
            continue;
        }
        if (player.alive) {
            PullCrate(c, player, dt);
            float radius = CratePickupRadius(player.flight.speed);
            if (LengthSq(player.flight.position - c.position) <= radius * radius) {
                TakeCrate(c, player);
                continue;
            }
        }
        // The glow, drawn with the particles (one step's life, like a rocket's).
        float strength = GlowStrength(c);
        float pulse = 0.85f + 0.15f * sinf(c.age * PULSE_RATE + c.phase);
        uint32_t haloAlpha = static_cast<uint32_t>((HALO_COLOR >> 24) * strength * pulse);
        uint32_t coreAlpha = static_cast<uint32_t>((CORE_COLOR >> 24) * strength);
        Glow(c.position, HALO_SIZE * pulse, (HALO_COLOR & 0x00FFFFFFu) | (haloAlpha << 24));
        Glow(c.position, CORE_SIZE, (CORE_COLOR & 0x00FFFFFFu) | (coreAlpha << 24));
    }
}

void DrawCrates()
{
    for (const Crate& c : crates) {
        if (!c.active)
            continue;
        render::Material m;
        m.texture = assets.propsTexture;
        m.tint = c.kind == CrateKind::REPAIR ? 0xFFFFFFFF : 0xFFFF9080;
        float glow = 0.12f * GlowStrength(c);
        m.emissive = Vec3(0.15f + glow * 0.4f, 0.12f + glow, 0.05f + glow * 0.3f);
        // The crate and the chute swing as one about a pivot inside the canopy.
        Quat heading = QuatAxisAngle(WORLD_UP, c.spin);
        Quat swing = QuatAxisAngle(c.swingAxis, SwingAngle(c));
        Quat tumble = QuatAxisAngle(c.swingAxis, c.tumble);
        Vec3 pivot = c.position + Vec3(0.0f, CHUTE_PIVOT, 0.0f);
        Vec3 down = Rotate(swing, Vec3(0.0f, -CHUTE_PIVOT, 0.0f));
        Vec3 center = pivot + down;
        Vec3 scale(CRATE_SCALE, CRATE_SCALE, CRATE_SCALE);
        render::DrawMesh(assets.crate, MatTRS(center, swing * tumble * heading, scale), m);
        float open = ChuteOpen(c);
        if (open <= 0.0f || c.landed >= 0.0f)
            continue;
        // The canopy fills out of a streamer: narrow and close to the crate at first.
        render::Material chute;
        chute.texture = assets.propsTexture;
        chute.cullBackFaces = false;
        chute.specular = 0.1f;
        // The strobe's flash lights the canopy red for a moment.
        float flash = StrobeFlash(c) * CurrentSky().night;
        chute.emissive = Vec3(0.06f + 0.9f * flash, 0.07f + 0.08f * flash, 0.04f + 0.05f * flash);
        float width = 0.15f + 0.85f * open * open;
        float height = 0.4f + 0.6f * open;
        Vec3 top = center + Rotate(swing, Vec3(0.0f, CRATE_HALF, 0.0f));
        render::DrawMesh(assets.crateChute, MatTRS(top, swing * heading, Vec3(width, height, width)), chute);
    }
}

int CrateStrobes(Vec3* positions, float* flashes, int max)
{
    int count = 0;
    for (const Crate& c : crates) {
        if (!c.active || count >= max || CurrentSky().night < STROBE_NIGHT)
            continue;
        Quat swing = QuatAxisAngle(c.swingAxis, SwingAngle(c));
        Vec3 pivot = c.position + Vec3(0.0f, CHUTE_PIVOT, 0.0f);
        Vec3 center = pivot + Rotate(swing, Vec3(0.0f, -CHUTE_PIVOT, 0.0f));
        // On the canopy's apex in the air, on the harness over a landed crate.
        float open = ChuteOpen(c);
        float up = c.landed >= 0.0f || open <= 0.0f ? CRATE_HALF + 0.4f :
                                                       CRATE_HALF + content::CRATE_CHUTE_HEIGHT * (0.4f + 0.6f * open);
        positions[count] = center + Rotate(swing, Vec3(0.0f, up, 0.0f));
        flashes[count] = StrobeFlash(c);
        count++;
    }
    return count;
}

int CratePositions(Vec3* positions, int max)
{
    int count = 0;
    for (const Crate& c : crates) {
        if (!c.active || count >= max)
            continue;
        positions[count++] = c.position;
    }
    return count;
}

} // namespace game
