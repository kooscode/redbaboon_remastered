// Particle effects (docs/design.md §5): explosions in layers (a flash that lights the surroundings, a turbulent
// fireball that chokes into dense dark smoke rolling upward, a shock ring, sparks, embers drifting up, tumbling debris
// trailing smoke or fire), damage smoke that thickens and blackens as a plane is hurt, engine fire, muzzle flashes,
// hit sparks with a puff, flak bursts, splashes and spray. A fixed pool of billboards from the particle atlas (the
// renderer sorts the alpha ones).
#include "game/world.h"

namespace game {

// Particle atlas frames (content.h: 4 x 4).
constexpr int FRAME_SMOKE = 0;
constexpr int FRAME_FIRE = 4;
constexpr int FRAME_SPARK = 8;
constexpr int FRAME_FLASH = 9;
constexpr int FRAME_EMBERS = 10;
constexpr int FRAME_GLOW = 11;
constexpr int FRAME_DEBRIS = 12;
constexpr int ATLAS_SIZE = 4;

constexpr int MAX_PARTICLES = 1400;
// Big effects (fireballs, smoke columns, splashes) stop adding particles past this many live ones, so a busy
// moment (the zeppelin's death with kills around it) cannot pile up fill-rate cost; small ones still get the rest.
constexpr int BIG_EFFECT_BUDGET = 700;
constexpr float DEBRIS_TRAIL_GAP = 0.03f;  // seconds between a debris chunk's smoke puffs
constexpr float NEAR_FADE = 18.0f;         // alpha particles fade out within this distance of the camera
// The zeppelin's splash: one column, rising about 2 s and falling about 2 s. Big effects are kept lean for the GPU's
// fill rate (three 40-billboard columns dropped the sinking to 52 fps on the console, 2026-11-11); billboards are
// also capped in screen size (MAX_SCREEN).
constexpr int ZEPPELIN_COLUMN = 30;
constexpr int ZEPPELIN_RING = 16;
constexpr int ZEPPELIN_FOAM = 16;
constexpr float COLUMN_RISE = 2.0f;        // seconds for every part of the column to reach its height
constexpr float MAX_SCREEN = 0.35f;        // a billboard covers at most this much of the screen height
// The billboards together cover at most this many screens (overdraw at 720p is the GPU's dearest cost: a blast right
// at the camera reached nine screens, 15 ms): past it the biggest on screen are shrunk, down to MIN_SCREEN at most.
constexpr float FILL_BUDGET = 1.25f;
constexpr float MIN_SCREEN = 0.06f;

enum class Look {
    ALPHA,    // smoke, debris, spray: blended, sorted back to front
    ADDITIVE, // fire, flashes, glows
    STREAK,   // additive spark streaks along the velocity
    RING,     // an additive shock ring facing the camera, its radius the size
};

// The brightest flash of the moment, which lights the surroundings (render::SetFlash): where, how far it reaches,
// its colour, and how long it lasts and has left.
struct Flash {
    Vec3 position;
    float radius = 1.0f;
    Vec3 color;
    float life = 0.0f;
    float maxLife = 1.0f;
};
static Flash flash;

constexpr int RING_SEGMENTS = 24;

// At night, flashes and big flames get a halo each (in the same draw as the fire), at most this many.
constexpr int MAX_NIGHT_HALOS = 300;
constexpr float NIGHT_HALO_FIRE = 2.0f; // flames this big (m) and bigger get one

struct Particle {
    Vec3 position;
    Vec3 velocity;
    float life;      // seconds left
    float maxLife;
    float size0;
    float size1;
    float rotation;
    float spin;
    float drag;      // velocity lost per second (fraction)
    float lift;      // m/s^2 upward (negative = falls)
    uint32_t color0; // colour at birth and at death (0xAARRGGBB)
    uint32_t color1;
    int frame;
    int frames;      // > 1: animates through the frames over its life
    Look look;
    float trail;     // > 0: leaves a smoke puff every this many seconds (debris)
    float trailTimer;
    bool burning;    // the trail is fire and black smoke
};

// The pool; live particles are packed at the front.
static Particle particles[MAX_PARTICLES];
static int particleCount = 0;

// Draw buffers, rebuilt every frame.
static render::Billboard alphaBoards[MAX_PARTICLES];
static render::Billboard addBoards[MAX_PARTICLES + MAX_NIGHT_HALOS];
static render::Streak streaks[MAX_PARTICLES + 8 * RING_SEGMENTS];

// --- Pool

static uint32_t LerpColor(uint32_t a, uint32_t b, float t)
{
    uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        float ca = static_cast<float>((a >> shift) & 0xFF);
        float cb = static_cast<float>((b >> shift) & 0xFF);
        uint32_t c = static_cast<uint32_t>(Lerp(ca, cb, t) + 0.5f);
        out |= (c & 0xFF) << shift;
    }
    return out;
}

// A new particle with neutral settings, or nullptr when the pool is full (effects are optional).
static Particle* NewParticle(const Vec3& position, const Vec3& velocity, float life, Look look)
{
    if (particleCount >= MAX_PARTICLES)
        return nullptr;
    Particle& p = particles[particleCount++];
    p = Particle();
    p.position = position;
    p.velocity = velocity;
    p.life = life;
    p.maxLife = life;
    p.size0 = 1.0f;
    p.size1 = 1.0f;
    p.color0 = 0xFFFFFFFF;
    p.color1 = 0xFFFFFFFF;
    p.frames = 1;
    p.look = look;
    p.rotation = world.rng.Range(0.0f, 2.0f * PI);
    return p.life > 0.0f ? &p : nullptr;
}

static Vec3 RandomDirection()
{
    for (int i = 0; i < 8; i++) {
        Vec3 v(world.rng.Range(-1, 1), world.rng.Range(-1, 1), world.rng.Range(-1, 1));
        float l = LengthSq(v);
        if (l > 0.01f && l <= 1.0f)
            return v / sqrtf(l);
    }
    return Vec3(0, 1, 0);
}

void ClearEffects()
{
    particleCount = 0;
    flash = Flash();
}

// Lights the surroundings for `life` seconds, unless a brighter flash is still burning.
static void LightFlash(const Vec3& position, float radius, const Vec3& color, float life)
{
    float now = flash.life > 0.0f ? Length(flash.color) * flash.life / flash.maxLife : 0.0f;
    if (Length(color) < now)
        return;
    flash.position = position;
    flash.radius = radius;
    flash.color = color;
    flash.life = life;
    flash.maxLife = life;
}

// --- Effects

void SmokePuff(const Vec3& position, const Vec3& velocity, float size, float darkness)
{
    Particle* p = NewParticle(position, velocity, world.rng.Range(1.6f, 2.6f), Look::ALPHA);
    if (!p)
        return;
    float shade = Lerp(0.75f, 0.2f, darkness);
    p->size0 = size;
    p->size1 = size * 3.2f;
    p->color0 = PackARGB(shade, shade * 0.95f, shade * 0.9f, 0.75f);
    p->color1 = PackARGB(shade + 0.2f, shade + 0.18f, shade + 0.16f, 0.0f);
    p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
    p->spin = world.rng.Range(-0.6f, 0.6f);
    p->drag = 1.2f;
    p->lift = 1.5f;
}

void TrailPuff(const Vec3& position, const Vec3& velocity, float damage)
{
    // Thin grey wisps at first, thick oily black smoke near the end: size, darkness and life grow with the damage.
    damage = Clamp(damage, 0.0f, 1.0f);
    Particle* p = NewParticle(position, velocity, Lerp(1.6f, 3.4f, damage), Look::ALPHA);
    if (!p)
        return;
    float shade = Lerp(0.45f, 0.07f, damage);
    p->size0 = Lerp(1.8f, 3.5f, damage);
    p->size1 = Lerp(7.0f, 17.0f, damage);
    p->color0 = PackARGB(shade, shade * 0.94f, shade * 0.88f, Lerp(0.45f, 0.85f, damage));
    p->color1 = PackARGB(shade + 0.18f, shade + 0.16f, shade + 0.14f, 0.0f);
    p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
    p->spin = world.rng.Range(-0.6f, 0.6f);
    p->drag = 1.0f;
    p->lift = 1.5f;
}

void Vapour(const Vec3& position, uint32_t color)
{
    Particle* p = NewParticle(position, Vec3(), 1.5f, Look::ALPHA);
    if (!p)
        return;
    p->size0 = 1.5f;
    p->size1 = 5.0f;
    p->color0 = color;
    p->color1 = color & 0x00FFFFFF;
    p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
    p->spin = world.rng.Range(-0.5f, 0.5f);
}

void EngineFire(const Vec3& position, const Vec3& velocity, float size)
{
    Particle* p = NewParticle(position, velocity, 0.4f, Look::ADDITIVE);
    if (!p)
        return;
    p->size0 = size;
    p->size1 = size * 0.6f;
    p->color0 = 0xFFFFE6A0;
    p->color1 = 0x00FF5A10;
    p->frame = FRAME_FIRE;
    p->frames = 4;
    p->spin = world.rng.Range(-3.0f, 3.0f);
    p->lift = 2.0f;
}

void PieceSmoke(const Vec3& position)
{
    if (particleCount > BIG_EFFECT_BUDGET)
        return;
    Particle* p = NewParticle(position, Vec3(0.0f, 1.0f, 0.0f), world.rng.Range(2.2f, 2.8f), Look::ALPHA);
    if (!p)
        return;
    p->size0 = 6.0f;
    p->size1 = 18.0f;
    p->color0 = 0xB0141210;
    p->color1 = 0x00403A36;
    p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
    p->spin = world.rng.Range(-0.6f, 0.6f);
    p->drag = 1.0f;
    p->lift = 1.5f;
}

void ZeppelinSplash(const Vec3& position)
{
    // The column: white water thrown up to heights spread evenly from 8 to 80 m, every part reaching its height at
    // the same moment (so it stands as one column), then falling back into the sea (sunk particles end there).
    for (int i = 0; i < ZEPPELIN_COLUMN; i++) {
        float height = Lerp(8.0f, 80.0f, (i + world.rng.Uniform()) / ZEPPELIN_COLUMN);
        Vec3 v(world.rng.Range(-3.0f, 3.0f), 2.0f * height / COLUMN_RISE, world.rng.Range(-3.0f, 3.0f));
        Vec3 at(position.x + world.rng.Range(-10.0f, 10.0f), 1.0f, position.z + world.rng.Range(-10.0f, 10.0f));
        Particle* p = NewParticle(at, v, 5.0f, Look::ALPHA);
        if (!p)
            break;
        p->size0 = world.rng.Range(18.0f, 24.0f);
        p->size1 = 32.0f;
        p->color0 = 0xF8F4F7F2;
        p->color1 = 0x40E0E8EC;
        p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
        p->spin = world.rng.Range(-0.4f, 0.4f);
        p->lift = -2.0f * height / (COLUMN_RISE * COLUMN_RISE);
    }
    // An orange blast inside the column: fire only, as dark smoke here would grey the water.
    for (int i = 0; i < 4; i++) {
        Vec3 at = position + Vec3(world.rng.Range(-10.0f, 10.0f), 10.0f + i * 8.0f, world.rng.Range(-10.0f, 10.0f));
        Particle* p = NewParticle(at, Vec3(0.0f, 12.0f, 0.0f), world.rng.Range(0.7f, 1.0f), Look::ADDITIVE);
        if (!p)
            break;
        p->size0 = world.rng.Range(30.0f, 40.0f);
        p->size1 = 55.0f;
        p->color0 = 0xFFFFF6D5;
        p->color1 = 0x00FF6A1A;
        p->frame = FRAME_FIRE;
        p->frames = 4;
        p->spin = world.rng.Range(-1.0f, 1.0f);
        p->drag = 2.5f;
    }
    // A ring of spray racing out low over the water to about 60 m.
    for (int i = 0; i < ZEPPELIN_RING; i++) {
        float a = i * (2.0f * PI / ZEPPELIN_RING) + world.rng.Range(-0.1f, 0.1f);
        Vec3 out(cosf(a), 0.0f, sinf(a));
        Vec3 at = Vec3(position.x, 2.0f, position.z) + out * 15.0f;
        Particle* p = NewParticle(at, out * 45.0f + Vec3(0.0f, 9.0f, 0.0f), world.rng.Range(2.2f, 2.8f), Look::ALPHA);
        if (!p)
            break;
        p->size0 = 8.0f;
        p->size1 = 22.0f;
        p->color0 = 0xE0F4F7F2;
        p->color1 = 0x00E0E8EC;
        p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
        p->drag = 1.0f;
        p->lift = -6.0f;
    }
    // Mist that hangs over the spot and drifts, and foam left on the water.
    for (int i = 0; i < 5; i++) {
        Vec3 at = position + Vec3(world.rng.Range(-30.0f, 30.0f), world.rng.Range(15.0f, 40.0f),
                                  world.rng.Range(-30.0f, 30.0f));
        Particle* p = NewParticle(at, Vec3(2.5f, 1.5f, 1.0f), world.rng.Range(7.0f, 8.0f), Look::ALPHA);
        if (!p)
            break;
        p->size0 = 40.0f;
        p->size1 = 80.0f;
        p->color0 = 0x90D8DCDF;
        p->color1 = 0x00D8DCDF;
        p->frame = FRAME_SMOKE + i % 4;
        p->spin = world.rng.Range(-0.1f, 0.1f);
    }
    // Foam over the waterline where the hull goes under.
    for (int i = 0; i < ZEPPELIN_FOAM; i++) {
        Vec3 at(position.x + world.rng.Range(-60.0f, 60.0f), 0.8f, position.z + world.rng.Range(-60.0f, 60.0f));
        Particle* p = NewParticle(at, Vec3(), world.rng.Range(10.0f, 14.0f), Look::ALPHA);
        if (!p)
            break;
        p->size0 = world.rng.Range(8.0f, 12.0f);
        p->size1 = 15.0f;
        p->color0 = 0xC0F4F7F2;
        p->color1 = 0x00F4F7F2;
        p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
        p->spin = world.rng.Range(-0.05f, 0.05f);
    }
    audio::Play3D(audio::Sfx::SPLASH, position, 1.0f, 0.6f);
}

// A big black smoke puff for the columns over the burning zeppelin.
void SmokeColumnPuff(const Vec3& position, const Vec3& velocity)
{
    if (particleCount > BIG_EFFECT_BUDGET)
        return;
    Particle* p = NewParticle(position, velocity + Vec3(0.0f, 10.0f, 0.0f), world.rng.Range(4.0f, 5.5f), Look::ALPHA);
    if (!p)
        return;
    p->size0 = world.rng.Range(20.0f, 30.0f);
    p->size1 = world.rng.Range(45.0f, 60.0f);
    p->color0 = 0xC0201C1A;
    p->color1 = 0x00403A36;
    p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
    p->spin = world.rng.Range(-0.3f, 0.3f);
    p->drag = 0.6f;
    p->lift = 2.0f;
}

void FirePuff(const Vec3& position, const Vec3& velocity, float size)
{
    if (size > 10.0f && particleCount > BIG_EFFECT_BUDGET)
        return;
    Particle* p = NewParticle(position, velocity, world.rng.Range(0.35f, 0.55f), Look::ADDITIVE);
    if (!p)
        return;
    p->size0 = size;
    p->size1 = size * 0.4f;
    p->color0 = 0xFFFFE6A0;
    p->color1 = 0x00FF5A10;
    p->frame = FRAME_FIRE;
    p->frames = 4;
    p->spin = world.rng.Range(-2.0f, 2.0f);
    p->drag = 2.0f;
    p->lift = 3.0f;
}

void Sparks(const Vec3& position, const Vec3& normal, int count)
{
    for (int i = 0; i < count; i++) {
        Vec3 dir = Normalize(normal * 0.8f + RandomDirection());
        Particle* p = NewParticle(position, dir * world.rng.Range(30.0f, 70.0f), world.rng.Range(0.15f, 0.35f),
                                  Look::STREAK);
        if (!p)
            return;
        p->size0 = 0.25f;
        p->size1 = 0.1f;
        p->color0 = 0xFFFFF0C0;
        p->color1 = 0x00FF9030;
        p->drag = 3.0f;
        p->lift = -20.0f;
    }
    Particle* flash = NewParticle(position, Vec3(), 0.08f, Look::ADDITIVE);
    if (flash) {
        flash->size0 = 4.0f;
        flash->size1 = 2.0f;
        flash->color0 = 0xFFFFF4D0;
        flash->color1 = 0x00FFC060;
        flash->frame = FRAME_FLASH;
    }
}

void MuzzleFlash(const Vec3& position, const Vec3& velocity)
{
    // At night the guns' flashes light the plane and what is near it, for a frame or two.
    float night = CurrentSky().night;
    if (night > 0.05f)
        LightFlash(position, 18.0f, Vec3(0.6f, 0.42f, 0.18f) * night, 0.06f);
    Particle* p = NewParticle(position, velocity, 1.0f / 30.0f, Look::ADDITIVE);
    if (!p)
        return;
    p->size0 = 2.2f;
    p->size1 = 1.6f;
    p->color0 = 0xFFFFF0B0;
    p->color1 = 0x80FFB040;
    p->frame = FRAME_FLASH;
}

// One puff of a debris chunk's smoke trail: 2.5 m growing to 8 m over 1.5 s; grey, or black behind burning pieces.
static void DebrisSmoke(const Vec3& position, bool burning)
{
    Particle* p = NewParticle(position, Vec3(0.0f, 1.0f, 0.0f), burning ? 2.2f : 1.5f, Look::ALPHA);
    if (!p)
        return;
    p->size0 = 2.5f;
    p->size1 = burning ? 10.0f : 8.0f;
    p->color0 = burning ? 0xB0161412 : 0x80524C48;
    p->color1 = burning ? 0x00403A36 : 0x005A5552;
    p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
    p->spin = world.rng.Range(-0.6f, 0.6f);
    p->drag = 1.0f;
}

// Tumbling plane chunks; every second one trails smoke.
static void Debris(const Vec3& position, const Vec3& velocity, int count, float speed)
{
    for (int i = 0; i < count; i++) {
        Vec3 v = velocity * 0.6f + RandomDirection() * world.rng.Range(speed * 0.4f, speed);
        v.y += speed * 0.3f;
        Particle* p = NewParticle(position, v, world.rng.Range(1.5f, 2.0f), Look::ALPHA);
        if (!p)
            return;
        p->size0 = world.rng.Range(1.2f, 2.4f);
        p->size1 = p->size0;
        p->frame = FRAME_DEBRIS + static_cast<int>(world.rng.Next() % 4);
        p->spin = world.rng.Range(-10.0f, 10.0f);
        p->drag = 0.3f;
        p->lift = -12.0f;
        p->color0 = 0xFF6A625C;
        p->color1 = 0xC0302C28;
        // Most chunks trail smoke; every third one burns as it falls (its trail is fire and black smoke).
        p->trail = i % 4 != 3 ? DEBRIS_TRAIL_GAP : 0.0f;
        p->burning = i % 3 == 0;
    }
}

void Explosion(const Vec3& position, float size, const Vec3& velocity)
{
    // Over budget: only the flash, the light and the sound, so a kill still reads.
    bool busy = particleCount > BIG_EFFECT_BUDGET;
    LightFlash(position, size * 7.0f, Vec3(0.95f, 0.62f, 0.3f), 0.4f);
    Particle* bang = NewParticle(position, velocity * 0.3f, 3.0f / 30.0f, Look::ADDITIVE);
    if (bang) {
        bang->size0 = size * 3.2f;
        bang->size1 = size * 2.2f;
        bang->color0 = 0xFFFFF4DC;
        bang->color1 = 0x80FFB050;
        bang->frame = FRAME_FLASH;
    }
    // Glow: a wide soft halo of light around the blast (the bloom of a bright light in the eye), when glow is on.
    if (CurrentSettings().bloom) {
        Particle* halo = NewParticle(position, velocity * 0.3f, 0.5f, Look::ADDITIVE);
        if (halo) {
            halo->size0 = size * 6.0f;
            halo->size1 = size * 4.0f;
            halo->color0 = 0x90FFB060;
            halo->color1 = 0x00FF6020;
            halo->frame = FRAME_GLOW;
        }
    }
    // The shock ring: a faint bright circle racing out and fading in a third of a second.
    Particle* ring = NewParticle(position, velocity * 0.3f, 0.32f, Look::RING);
    if (ring) {
        ring->size0 = size * 0.5f;
        ring->size1 = size * 4.5f;
        ring->color0 = 0x60FFF0D8;
        ring->color1 = 0x00FFE0B0;
    }
    // The fireball: turbulent flame puffs, white-hot at the core, through orange to a deep red as they swell and
    // slow, the first ones bigger and shorter, the last ones lingering low.
    int fireballs = busy ? 1 : 5 + static_cast<int>(size / 5.0f);
    for (int i = 0; i < fireballs; i++) {
        float spread = static_cast<float>(i) / std::max(fireballs - 1, 1);
        Vec3 v = velocity * 0.35f + RandomDirection() * (size * Lerp(0.3f, 0.9f, spread));
        Particle* p = NewParticle(position + RandomDirection() * (size * 0.2f), v, Lerp(0.55f, 1.25f, spread),
                                  Look::ADDITIVE);
        if (!p)
            break;
        p->size0 = size * world.rng.Range(0.6f, 0.95f);
        p->size1 = size * Lerp(1.5f, 2.1f, spread);
        p->color0 = spread < 0.4f ? 0xFFFFF0C8 : 0xFFFFC870;
        p->color1 = 0x00B02808;
        p->frame = FRAME_FIRE;
        p->frames = 4;
        p->spin = world.rng.Range(-1.4f, 1.4f);
        p->drag = 3.0f;
        p->lift = 4.0f;
    }
    // The fire chokes into dense, dark smoke that rolls upward and spreads for several seconds.
    int smokes = busy ? 0 : 4 + static_cast<int>(size / 6.0f);
    for (int i = 0; i < smokes; i++) {
        Vec3 v = velocity * 0.25f + RandomDirection() * (size * 0.35f) + Vec3(0.0f, size * 0.35f, 0.0f);
        Particle* p = NewParticle(position + RandomDirection() * (size * 0.3f), v, world.rng.Range(4.5f, 7.0f),
                                  Look::ALPHA);
        if (!p)
            break;
        p->size0 = size * world.rng.Range(0.7f, 1.0f);
        p->size1 = size * world.rng.Range(3.0f, 4.2f);
        p->color0 = i % 3 == 0 ? 0xE8281C14 : 0xE0141110;
        p->color1 = 0x00625A54;
        p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
        p->spin = world.rng.Range(-0.4f, 0.4f);
        p->drag = 1.6f;
        p->lift = 3.0f;
    }
    if (!busy) {
        // Embers drifting up out of the smoke, and sparks flung out fast.
        int embers = 6 + static_cast<int>(size * 0.5f);
        for (int i = 0; i < embers; i++) {
            Vec3 v = velocity * 0.3f + RandomDirection() * world.rng.Range(4.0f, size * 1.2f) + Vec3(0.0f, 4.0f, 0.0f);
            Particle* p = NewParticle(position + RandomDirection() * (size * 0.4f), v, world.rng.Range(1.4f, 3.0f),
                                      Look::ADDITIVE);
            if (!p)
                break;
            p->size0 = world.rng.Range(0.8f, 1.8f);
            p->size1 = p->size0 * 0.4f;
            p->color0 = 0xFFFFB050;
            p->color1 = 0x00FF4010;
            p->frame = i % 3 == 0 ? FRAME_EMBERS : FRAME_SPARK;
            p->drag = 1.2f;
            p->lift = 2.5f;
            p->spin = world.rng.Range(-4.0f, 4.0f);
        }
        Sparks(position, Vec3(0, 0.5f, 0), 8 + static_cast<int>(size * 0.5f));
        Debris(position, velocity, size >= 15.0f ? 9 : 5, 14.0f + size);
    }

    // Shake, flash and rumble scale with distance from the camera.
    float distance = Length(position - CurrentCamera().position);
    float near = Clamp(1.0f - distance / (80.0f + size * 10.0f), 0.0f, 1.0f);
    if (near > 0.0f) {
        CameraShake(0.8f * near);
        Rumble(near, near, 450);
    }
    audio::Play3D(size > 30.0f ? audio::Sfx::BIG_EXPLOSION : audio::Sfx::EXPLOSION, position, 1.0f,
                  world.rng.Range(0.9f, 1.1f));
}

// A bullet's hit: sparks, a bright pin flash and a small puff of dark smoke off the skin.
void HitPuff(const Vec3& position, const Vec3& normal)
{
    Sparks(position, normal, 4);
    Particle* p = NewParticle(position, normal * 3.0f, world.rng.Range(0.6f, 1.0f), Look::ALPHA);
    if (!p)
        return;
    p->size0 = 0.8f;
    p->size1 = 3.2f;
    p->color0 = 0xA0302A26;
    p->color1 = 0x00605A54;
    p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
    p->drag = 2.0f;
    p->lift = 1.0f;
}

void FlakBurst(const Vec3& position)
{
    Particle* flash = NewParticle(position, Vec3(), 0.1f, Look::ADDITIVE);
    if (flash) {
        flash->size0 = 14.0f;
        flash->size1 = 8.0f;
        flash->color0 = 0xFFFFC060;
        flash->color1 = 0x00FF8020;
        flash->frame = FRAME_FLASH;
    }
    for (int i = 0; i < 4; i++) {
        Particle* p = NewParticle(position + RandomDirection() * 3.0f, RandomDirection() * 4.0f, 3.0f, Look::ALPHA);
        if (!p)
            return;
        p->size0 = 9.0f;
        p->size1 = 20.0f;
        p->color0 = 0xE02B2B2B;
        p->color1 = 0x00404040;
        p->frame = FRAME_SMOKE + i;
        p->drag = 1.0f;
        p->lift = 0.3f;
    }
    Sparks(position, Vec3(), 5);
    audio::Play3D(audio::Sfx::EXPLOSION, position, 0.5f, 1.5f);
}

void Splash(const Vec3& position, float size)
{
    int count = 6 + static_cast<int>(size);
    for (int i = 0; i < count; i++) {
        Vec3 v(world.rng.Range(-0.4f, 0.4f) * size, world.rng.Range(1.5f, 3.5f) * size,
               world.rng.Range(-0.4f, 0.4f) * size);
        Particle* p = NewParticle(Vec3(position.x, 0.5f, position.z), v, world.rng.Range(1.2f, 2.2f), Look::ALPHA);
        if (!p)
            return;
        p->size0 = size * 0.8f;
        p->size1 = size * 2.0f;
        p->color0 = 0xF0F4F7F2;
        p->color1 = 0x00DDE8EE;
        p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
        p->drag = 0.8f;
        p->lift = -GRAVITY * 0.6f;
    }
    audio::Play3D(audio::Sfx::SPLASH, position, Clamp(size / 10.0f, 0.3f, 1.0f));
}

// Fine water spray behind a plane flying low over the sea.
void Spray(const Vec3& position, const Vec3& velocity)
{
    Vec3 v = velocity * 0.3f + Vec3(world.rng.Range(-3, 3), world.rng.Range(3, 7), world.rng.Range(-3, 3));
    Particle* p = NewParticle(Vec3(position.x, 0.3f, position.z), v, world.rng.Range(0.6f, 1.0f), Look::ALPHA);
    if (!p)
        return;
    p->size0 = 2.5f;
    p->size1 = 7.0f;
    p->color0 = 0xC0F4F7F2;
    p->color1 = 0x00F4F7F2;
    p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
    p->drag = 1.5f;
    p->lift = -6.0f;
}

// White vapour wisps when flying through a cloud.
void CloudWisp(const Vec3& position, const Vec3& velocity)
{
    Vec3 offset = RandomDirection() * 6.0f;
    Particle* p = NewParticle(position + velocity * 0.25f + offset, velocity * 0.85f, 0.5f, Look::ALPHA);
    if (!p)
        return;
    p->size0 = 4.0f;
    p->size1 = 9.0f;
    p->color0 = 0xA0FFFFFF;
    p->color1 = 0x00FFFFFF;
    p->frame = FRAME_SMOKE + static_cast<int>(world.rng.Next() % 4);
}

// A soft glow sprite (fake bloom on lamps, rocket exhausts).
void Glow(const Vec3& position, float size, uint32_t color)
{
    Particle* p = NewParticle(position, Vec3(), 1.2f / 60.0f, Look::ADDITIVE);
    if (!p)
        return;
    p->size0 = size;
    p->size1 = size;
    p->color0 = color;
    p->color1 = color;
    p->frame = FRAME_GLOW;
}

// --- Update and draw

void UpdateEffects(float dt)
{
    flash.life = fmaxf(0.0f, flash.life - dt);
    int i = 0;
    while (i < particleCount) {
        Particle& p = particles[i];
        p.life -= dt;
        bool sunk = p.lift < 0.0f && p.position.y < 0.0f && p.look != Look::STREAK;
        if (p.life <= 0.0f || sunk) {
            if (sunk && p.trail > 0.0f)
                Splash(p.position, 2.0f);
            particles[i] = particles[--particleCount];
            continue;
        }
        p.velocity *= 1.0f / (1.0f + p.drag * dt);
        p.velocity.y += p.lift * dt;
        p.position += p.velocity * dt;
        p.rotation += p.spin * dt;
        if (p.trail > 0.0f) {
            p.trailTimer -= dt;
            if (p.trailTimer <= 0.0f) {
                p.trailTimer = p.trail;
                DebrisSmoke(p.position, p.burning);
                if (p.burning)
                    FirePuff(p.position, p.velocity * 0.2f, 2.2f);
            }
        }
        i++;
    }
}

// Each billboard's share of the screen's height (KeepWithinFillBudget), alpha ones first, then additive.
static float screenShares[MAX_PARTICLES * 2 + MAX_NIGHT_HALOS];

// The screens the billboards cover when none is taller than `cap` of the screen's height.
static float ScreensCovered(int count, float cap, float aspect)
{
    float screens = 0.0f;
    for (int i = 0; i < count; i++) {
        float share = fminf(screenShares[i], cap);
        screens += share * share / aspect;
    }
    return screens;
}

// Shrinks the billboards that cover the most of the screen until they all cover FILL_BUDGET screens or less: the
// largest share of the screen's height any may take is lowered (by halving the interval) to the highest that fits.
static void KeepWithinFillBudget(const render::Camera& camera, render::Billboard* alpha, int alphaCount,
                                 render::Billboard* additive, int additiveCount)
{
    Vec3 forward = QuatForward(camera.rotation);
    float height = 2.0f * tanf(camera.fovY * 0.5f);
    float aspect = ScreenAspect();
    int count = 0;
    auto measure = [&](const render::Billboard* boards, int n) {
        for (int i = 0; i < n; i++) {
            float depth = fmaxf(Dot(boards[i].position - camera.position, forward), 0.5f);
            screenShares[count++] = boards[i].size / (height * depth);
        }
    };
    measure(alpha, alphaCount);
    measure(additive, additiveCount);
    if (ScreensCovered(count, MAX_SCREEN, aspect) <= FILL_BUDGET)
        return;
    float low = MIN_SCREEN;
    float high = MAX_SCREEN;
    for (int step = 0; step < 12; step++) {
        float middle = (low + high) * 0.5f;
        if (ScreensCovered(count, middle, aspect) > FILL_BUDGET)
            high = middle;
        else
            low = middle;
    }
    int index = 0;
    auto shrink = [&](render::Billboard* boards, int n) {
        for (int i = 0; i < n; i++) {
            float share = screenShares[index++];
            if (share > low)
                boards[i].size *= low / share;
        }
    };
    shrink(alpha, alphaCount);
    shrink(additive, additiveCount);
}

void DrawEffects()
{
    const render::Camera& camera = CurrentCamera();
    // At night a blast lights its surroundings farther and harder: there is nothing else to light them.
    float night = CurrentSky().night;
    if (flash.life > 0.0f) {
        float t = flash.life / flash.maxLife;
        float strength = t * t * (1.0f + 0.35f * night);
        render::SetFlash(flash.position, flash.radius * (1.0f + 0.6f * night), flash.color * strength);
    }
    int nightHalos = 0;
    Vec3 viewDir = QuatForward(camera.rotation);
    // Billboard size that covers MAX_SCREEN of the screen height at depth 1: bigger ones are shrunk (fill rate).
    float maxSize = 2.0f * tanf(camera.fovY * 0.5f) * MAX_SCREEN;
    int alphaCount = 0;
    int addCount = 0;
    int streakCount = 0;
    for (int i = 0; i < particleCount; i++) {
        const Particle& p = particles[i];
        float t = 1.0f - p.life / p.maxLife;
        uint32_t color = LerpColor(p.color0, p.color1, t);
        float size = Lerp(p.size0, p.size1, t);
        if (p.look == Look::STREAK) {
            render::Streak& s = streaks[streakCount++];
            s.from = p.position - p.velocity * 0.04f;
            s.to = p.position;
            s.width = size;
            s.color = color;
            continue;
        }
        if (p.look == Look::RING) {
            // A circle of short streaks in the plane facing the camera.
            if (streakCount + RING_SEGMENTS > MAX_PARTICLES + 8 * RING_SEGMENTS)
                continue;
            Vec3 right = QuatRight(camera.rotation);
            Vec3 up = QuatUp(camera.rotation);
            for (int k = 0; k < RING_SEGMENTS; k++) {
                float a0 = k * (2.0f * PI / RING_SEGMENTS);
                float a1 = (k + 1) * (2.0f * PI / RING_SEGMENTS);
                render::Streak& s = streaks[streakCount++];
                s.from = p.position + (right * cosf(a0) + up * sinf(a0)) * size;
                s.to = p.position + (right * cosf(a1) + up * sinf(a1)) * size;
                s.width = size * 0.18f;
                s.color = color;
            }
            continue;
        }
        float depth = Dot(p.position - camera.position, viewDir);
        if (depth < 0.5f)
            continue;
        size = fminf(size, maxSize * depth);
        render::Billboard* b = nullptr;
        if (p.look == Look::ALPHA) {
            b = &alphaBoards[alphaCount++];
        } else {
            b = &addBoards[addCount++];
        }
        // Alpha particles fade out right in front of the camera (no screen-filling smoke).
        if (p.look == Look::ALPHA) {
            float near = Clamp((Length(p.position - camera.position) - size * 0.5f) / NEAR_FADE, 0.0f, 1.0f);
            uint32_t alpha = static_cast<uint32_t>(((color >> 24) & 0xFF) * near);
            color = (color & 0x00FFFFFF) | (alpha << 24);
        }
        b->position = p.position;
        b->size = size;
        b->rotation = p.rotation;
        b->color = color;
        b->frame = p.frame + (p.frames > 1 ? static_cast<int>(t * p.frames * 0.999f) : 0);
        // A wide soft halo around flashes and flames once the light goes: the glow of fire in the dark air.
        bool glowing = p.frame == FRAME_FLASH || (p.frame == FRAME_FIRE && size >= NIGHT_HALO_FIRE);
        if (p.look == Look::ADDITIVE && glowing && night > 0.05f && nightHalos < MAX_NIGHT_HALOS) {
            render::Billboard& halo = addBoards[addCount++];
            nightHalos++;
            halo.position = p.position;
            halo.size = size * 2.6f;
            halo.rotation = 0.0f;
            uint32_t alpha = static_cast<uint32_t>(((color >> 24) & 0xFF) * 0.3f * night);
            halo.color = (color & 0x00FFFFFFu) | (alpha << 24);
            halo.frame = FRAME_GLOW;
        }
    }

    KeepWithinFillBudget(camera, alphaBoards, alphaCount, addBoards, addCount);
    if (alphaCount > 0)
        render::DrawBillboards(assets.particles, ATLAS_SIZE, ATLAS_SIZE, alphaBoards, alphaCount, render::Blend::ALPHA);
    if (addCount > 0)
        render::DrawBillboards(assets.particles, ATLAS_SIZE, ATLAS_SIZE, addBoards, addCount, render::Blend::ADDITIVE);
    if (streakCount > 0)
        render::DrawStreaks(assets.streak, streaks, streakCount, render::Blend::ADDITIVE);
}

} // namespace game
