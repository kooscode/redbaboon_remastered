// The mission's sky over time (docs/design.md §5): the weather picked from the seed (a start and what it turns into
// as the fight goes on), the time of day following the mission's progress from the afternoon into night, so the
// zeppelin is fought by moonlight; and what the weather draws: the overcast deck, rain around the camera (all on the
// GPU) and rain shafts far off, lightning in storms and dark cloudy nights (a bolt, one to three flickers that light
// the scene and the clouds, thunder at once with the flash), raindrops on the lens and the rain's sound. Everything
// changes in fixed steps from the seed, never the clock.
#include "game/world.h"

namespace game {

namespace {

// How fast the time of day follows the mission's progress (per second: a base and a share of the gap), and the
// night it jumps to when the zeppelin's arrival cuts to the pirates' tower (if the fight got there early).
constexpr float TIME_RATE = 0.004f;
constexpr float TIME_CATCH_UP = 0.12f;
constexpr float BOSS_NIGHT = 0.78f;
// The weather turns from its start to its end over this much of the time of day, from a point the seed picks.
constexpr float TURN_LENGTH = 0.2f;

// The overcast deck: its height, size, grid, how far its texture repeats, and where it fades out at its edge.
constexpr float DECK_HEIGHT = 1300.0f;
constexpr float DECK_HALF_SIZE = 12000.0f;
constexpr int DECK_CELLS = 32;
constexpr float DECK_TILE = 1500.0f;
constexpr float DECK_FADE_START = 7000.0f;
constexpr float DECK_FADE_END = 11500.0f;

// Rain: the drops' fall speed and the wind's push on them (m/s), the shafts far off.
constexpr float RAIN_FALL = 11.0f;
constexpr Vec3 RAIN_WIND = Vec3(3.0f, 0.0f, -1.8f);
constexpr int RAIN_SHAFTS = 8;

// Lightning: the gap between strikes (seconds, at full strength; a strike is sometimes followed by a second one
// within a second), how far away they strike (m), the cloud base the bolt comes from, the bolt's segments and its
// branch's. A strike's light is one to three quick flickers, then a short fade.
constexpr float STRIKE_GAP_MIN = 3.0f;
constexpr float STRIKE_GAP_MAX = 22.0f;
constexpr float STRIKE_PAIR_CHANCE = 0.25f;
constexpr float STRIKE_NEAR = 700.0f;
constexpr float STRIKE_FAR = 4200.0f;
constexpr float CLOUD_BASE = 1150.0f;
constexpr int BOLT_POINTS = 13;
constexpr int BRANCH_POINTS = 6;
constexpr int MAX_FLICKERS = 3;
constexpr float FLASH_FADE = 0.09f;
// Raindrops on the lens of the camera following the plane while it rains, behaving as on a window pane (false:
// none). At most this many beads (with the rolling drops' trails); how many land each second in the heaviest rain;
// their sizes when they land and the size at which one starts to roll (overlay units); how fast a rolling drop
// falls (units/s per unit of radius, and at most); the clear oval in the middle of the screen (shares of its width
// and height) where the reticle and the fight are.
constexpr bool LENS_DROPS = true;
constexpr int MAX_LENS_DROPS = 64;
constexpr float LENS_DROP_RATE = 9.0f;
constexpr float LENS_DROP_SMALL = 2.0f;
constexpr float LENS_DROP_BIG = 5.0f;
constexpr float LENS_DROP_ROLL = 6.5f;
constexpr float LENS_ROLL_PULL = 60.0f;
constexpr float LENS_ROLL_FASTEST = 170.0f;
constexpr float LENS_TRAIL_GAP = 7.0f;
constexpr float LENS_CLEAR_X = 0.3f;
constexpr float LENS_CLEAR_Y = 0.32f;

// One bead on the lens: where (overlay units), how big, how fast it gathers water, how long it has been there and
// will stay, whether it runs (its speed down, its sideways jog and how long that lasts, how long it is caught, how
// drawn out it is and the way since its last trail bead), or is a bead a running drop left behind.
struct LensDropState {
    float x;
    float y;
    float radius;
    float growth;
    float age;
    float life;
    bool rolling;
    bool trail;
    float speed;
    float jog;
    float jogTime;
    float pause;
    float stretch;
    float sinceTrail;
};

// Dark cloudy weather (an overcast deck at dusk or night) has lightning too, less often than a storm.
constexpr float DARK_CLOUD_LIGHTNING = 0.35f;

struct WeatherState {
    bool titleMode = true;
    WeatherKind start = WeatherKind::SCATTERED;
    WeatherKind end = WeatherKind::SCATTERED;
    float turnAt = 1.0f;         // the time of day the weather starts to turn
    float timeOfDay = TITLE_TIME_OF_DAY;
    WeatherMix mix;
    SkyLight sky;
    Rng rng;
    float rainShare = 1.0f;      // the settings' share of the rain drawn (clouds quality)
    // The camera's velocity (from its steps), for the rain's streaks.
    Vec3 lastCamera;
    Vec3 cameraVelocity;
    bool cameraKnown = false;
    // Rain shafts: where (on the ground) and how wide.
    Vec3 shafts[RAIN_SHAFTS];
    float shaftWidth[RAIN_SHAFTS] = {};
    // Lightning: the time to the next strike, the strike's age (s; < 0: none), its light and flickers (start, length
    // and strength of each), and its bolt (if one shows).
    float strikeTimer = 0.0f;
    float strikeAge = -1.0f;
    float strikeLight = 0.0f;
    int flickers = 0;
    float flickerStart[MAX_FLICKERS] = {};
    float flickerLength[MAX_FLICKERS] = {};
    float flickerLevel[MAX_FLICKERS] = {};
    // The raindrops on the lens, their random numbers (apart from the weather's, so they change nothing else) and the
    // share of a new drop due.
    LensDropState drops[MAX_LENS_DROPS] = {};
    int dropCount = 0;
    Rng dropRng;
    float dropDue = 0.0f;
    int boltPoints = 0;
    Vec3 bolt[BOLT_POINTS];
    int branchPoints = 0;
    Vec3 branch[MAX_FLICKERS][BRANCH_POINTS];
    audio::EngineId rainSound = -1;
};

WeatherState weather;

// Autoplay's fixed weather and starting time of day (-1: none), its timelapse (seconds from the start to deep night)
// and its still view (0: none).
int overrideWeather = -1;
int overrideTime = -1;
int timelapse = -1;
int stillView = 0;

float Smooth(float t)
{
    t = Clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

uint32_t ColorOf(const Vec3& c, float alpha)
{
    return PackARGB(Clamp(c.x, 0.0f, 1.0f), Clamp(c.y, 0.0f, 1.0f), Clamp(c.z, 0.0f, 1.0f), Clamp(alpha, 0.0f, 1.0f));
}

// A weather from a table of weights (percent, summing to 100).
WeatherKind Pick(Rng& rng, const int* weights)
{
    int roll = static_cast<int>(rng.Uniform() * 100.0f);
    for (int i = 0; i < static_cast<int>(WeatherKind::COUNT); i++) {
        roll -= weights[i];
        if (roll < 0)
            return static_cast<WeatherKind>(i);
    }
    return WeatherKind::SCATTERED;
}

// The light of the strike at its age: full in each flicker, dark between them, a short fade after the last.
float FlashCurve(float age)
{
    if (age < 0.0f || weather.flickers == 0)
        return 0.0f;
    for (int i = 0; i < weather.flickers; i++) {
        float t = age - weather.flickerStart[i];
        if (t >= 0.0f && t < weather.flickerLength[i])
            return weather.flickerLevel[i];
    }
    int last = weather.flickers - 1;
    float end = weather.flickerStart[last] + weather.flickerLength[last];
    if (age < end)
        return 0.0f;
    return weather.flickerLevel[last] * expf(-(age - end) / FLASH_FADE * 3.0f);
}

// How long the strike's light lasts in all.
float FlashTime()
{
    if (weather.flickers == 0)
        return 0.0f;
    int last = weather.flickers - 1;
    return weather.flickerStart[last] + weather.flickerLength[last] + FLASH_FADE;
}

// A jagged line from `from` toward `to`: each point wanders sideways from the straight line by up to `jag` of a
// segment's length.
int Jagged(const Vec3& from, const Vec3& to, Vec3* points, int count, float jag, Rng& rng)
{
    Vec3 step = (to - from) * (1.0f / (count - 1));
    float length = Length(step);
    Vec3 at = from;
    points[0] = from;
    for (int i = 1; i < count; i++) {
        at = at + step + Vec3(rng.Range(-1.0f, 1.0f), 0.0f, rng.Range(-1.0f, 1.0f)) * (length * jag);
        points[i] = at;
    }
    return count;
}

// A strike somewhere around the camera: the bolt (most strikes; the rest light the clouds from inside), its
// flickers, and the thunder at once with the flash (louder and sharper near).
void Strike(const Vec3& camera)
{
    Rng& rng = weather.rng;
    float angle = rng.Range(0.0f, 2.0f * PI);
    float distance = rng.Range(STRIKE_NEAR, STRIKE_FAR);
    Vec3 ground = Vec3(camera.x + cosf(angle) * distance, 0.0f, camera.z + sinf(angle) * distance);
    ground.y = GroundHeight(ground.x, ground.z);
    bool visible = rng.Uniform() < 0.65f;
    weather.boltPoints = 0;
    weather.branchPoints = 0;
    if (visible) {
        Vec3 top = ground + Vec3(rng.Range(-150.0f, 150.0f), CLOUD_BASE - ground.y, rng.Range(-150.0f, 150.0f));
        weather.boltPoints = Jagged(top, ground, weather.bolt, BOLT_POINTS, 0.45f, rng);
        // A branch, forking a little differently at each re-flash.
        int from = 3 + static_cast<int>(rng.Uniform() * 3.0f);
        Vec3 start = weather.bolt[from];
        Vec3 out = Vec3(rng.Range(-1.0f, 1.0f), 0.0f, rng.Range(-1.0f, 1.0f)) * 260.0f;
        for (int f = 0; f < MAX_FLICKERS; f++) {
            Vec3 end = start + out + Vec3(rng.Range(-60.0f, 60.0f), -(start.y - ground.y) * 0.45f, 0.0f);
            weather.branchPoints = Jagged(start, end, weather.branch[f], BRANCH_POINTS, 0.5f, rng);
        }
    }
    float near = 1.0f - (distance - STRIKE_NEAR) / (STRIKE_FAR - STRIKE_NEAR);
    weather.strikeAge = 0.0f;
    weather.strikeLight = (0.45f + 0.55f * near) * (visible ? 1.0f : 0.7f);
    // One to three flashes of 30-80 ms with dark gaps of 40-120 ms, the first the brightest, the others varied.
    weather.flickers = 1 + static_cast<int>(rng.Uniform() * 2.999f);
    float at = 0.0f;
    for (int i = 0; i < weather.flickers; i++) {
        weather.flickerStart[i] = at;
        weather.flickerLength[i] = rng.Range(0.03f, 0.08f);
        weather.flickerLevel[i] = i == 0 ? 1.0f : rng.Range(0.45f, 0.9f);
        at += weather.flickerLength[i] + rng.Range(0.04f, 0.12f);
    }
    const render::Camera& view = CurrentCamera();
    Vec3 toward = Normalize(ground - view.position);
    float pan = Dot(toward, QuatRight(view.rotation)) * 0.6f;
    audio::Play(audio::Sfx::THUNDER, 0.45f + 0.55f * near, pan, 0.8f + 0.2f * near);
}

void UpdateLightning(float dt, const Vec3& camera)
{
    if (weather.strikeAge >= 0.0f) {
        weather.strikeAge += dt;
        if (weather.strikeAge > FlashTime())
            weather.strikeAge = -1.0f;
    }
    // A storm, or a dark overcast sky at dusk and night.
    float dark = Clamp((weather.mix.overcast - 0.35f) * 2.0f, 0.0f, 1.0f) *
                 Clamp((weather.sky.night - 0.3f) * 2.0f, 0.0f, 1.0f);
    float strength = fmaxf(weather.mix.storm, DARK_CLOUD_LIGHTNING * dark);
    if (strength < 0.1f || world.titleMode)
        return;
    weather.strikeTimer -= dt;
    if (weather.strikeTimer > 0.0f)
        return;
    if (weather.rng.Uniform() < STRIKE_PAIR_CHANCE)
        weather.strikeTimer = weather.rng.Range(0.4f, 1.2f);
    else
        weather.strikeTimer = weather.rng.Range(STRIKE_GAP_MIN, STRIKE_GAP_MAX) / strength;
    Strike(camera);
}

// The raindrops on the lens, as on a window pane: small round beads land while it rains (mostly toward the edges,
// never on the middle) and sit pinned; some gather water and, once heavy enough, run down as teardrops: they
// hesitate, lurch and speed up with gravity, catch and relax toward round, jog a little sideways now and then, leave
// a trail of tiny beads that fade and swallow the beads in their way. Two beads that touch run into one.
LensDropState* AddBead(float x, float y, float radius, float life)
{
    if (weather.dropCount >= MAX_LENS_DROPS)
        return nullptr;
    LensDropState& d = weather.drops[weather.dropCount++];
    d = LensDropState();
    d.stretch = 1.0f;
    d.x = x;
    d.y = y;
    d.radius = radius;
    d.life = life;
    return &d;
}

void UpdateLensDrops(float dt)
{
    float width = static_cast<float>(render::ScreenWidth());
    float height = static_cast<float>(render::ScreenHeight());
    float rain = weather.mix.rain * weather.rainShare;
    render::Camera still;
    bool landing = LENS_DROPS && rain > 0.05f && !world.titleMode && Player().alive && !StillView(still);
    if (landing)
        weather.dropDue += dt * LENS_DROP_RATE * rain * sqrtf(rain);
    Rng& rng = weather.dropRng;
    while (weather.dropDue >= 1.0f) {
        weather.dropDue -= 1.0f;
        float x = 0.0f;
        float y = 0.0f;
        for (int tries = 0; tries < 6; tries++) {
            x = rng.Range(0.0f, width);
            y = rng.Range(0.0f, height);
            float ox = (x - width * 0.5f) / (width * LENS_CLEAR_X);
            float oy = (y - height * 0.5f) / (height * LENS_CLEAR_Y);
            if (ox * ox + oy * oy > 1.0f)
                break;
        }
        LensDropState* d = AddBead(x, y, rng.Range(LENS_DROP_SMALL, LENS_DROP_BIG), rng.Range(3.0f, 7.0f));
        if (d == nullptr)
            break;
        // About one in three gathers enough water to run.
        d->growth = rng.Uniform() < 0.35f ? rng.Range(1.5f, 4.0f) : 0.0f;
    }
    weather.dropDue = fminf(weather.dropDue, 1.0f);
    int count = weather.dropCount;
    for (int i = 0; i < count; i++) {
        LensDropState& d = weather.drops[i];
        d.age += dt;
        if (!d.rolling) {
            d.radius += d.growth * dt * (landing ? 1.0f : 0.3f);
            // Pinned to the glass until it is heavy enough to run.
            if (d.radius >= LENS_DROP_ROLL && !d.trail) {
                d.rolling = true;
                d.life = d.age + 20.0f;
                d.pause = rng.Range(0.2f, 0.6f);
            }
            continue;
        }
        // Caught on the glass: it stops, relaxes back toward round, then lurches on.
        if (d.pause > 0.0f) {
            d.pause -= dt;
            d.speed = 0.0f;
            d.stretch = 1.0f + (d.stretch - 1.0f) * expf(-dt * 6.0f);
            continue;
        }
        if (rng.Uniform() < dt * 0.9f)
            d.pause = rng.Range(0.08f, 0.45f);
        // Gravity pulls it down faster the heavier it is; now and then it jogs a little sideways for a moment.
        d.speed = fminf(d.speed + LENS_ROLL_PULL * (d.radius / LENS_DROP_ROLL) * dt, LENS_ROLL_FASTEST);
        if (d.jogTime > 0.0f) {
            d.jogTime -= dt;
        } else if (rng.Uniform() < dt * 1.5f) {
            d.jog = rng.Range(-0.45f, 0.45f);
            d.jogTime = rng.Range(0.05f, 0.2f);
        } else {
            d.jog = 0.0f;
        }
        float step = d.speed * dt;
        d.y += step;
        d.x += d.jog * step;
        // A teardrop drawn out by its speed, its head round below.
        float wanted = 1.5f + fminf(d.speed / 150.0f, 0.7f);
        d.stretch += (wanted - d.stretch) * fminf(dt * 10.0f, 1.0f);
        // A thin wet trail of tiny beads behind it; the water it leaves makes it a little smaller.
        d.sinceTrail += step;
        if (d.sinceTrail > LENS_TRAIL_GAP) {
            d.sinceTrail = 0.0f;
            float tail = d.radius * (2.0f * d.stretch - 1.0f);
            LensDropState* bead = AddBead(d.x + rng.Range(-0.6f, 0.6f), d.y - tail, rng.Range(0.7f, 1.3f),
                                          rng.Range(0.8f, 2.0f));
            if (bead != nullptr)
                bead->trail = true;
            d.radius = fmaxf(d.radius - 0.08f, LENS_DROP_ROLL * 0.8f);
        }
    }
    // Two beads that touch run into one (the bigger, or the rolling one, keeps going).
    for (int a = 0; a < weather.dropCount; a++) {
        for (int b = a + 1; b < weather.dropCount; b++) {
            LensDropState& p = weather.drops[a];
            LensDropState& q = weather.drops[b];
            if (p.trail || q.trail)
                continue;
            float dx = p.x - q.x;
            float dy = p.y - q.y;
            float reach = (p.radius + q.radius) * 0.8f;
            if (dx * dx + dy * dy > reach * reach)
                continue;
            float radius = sqrtf(p.radius * p.radius + q.radius * q.radius * 0.8f);
            if (q.rolling && !p.rolling)
                p = q;
            p.radius = radius;
            weather.drops[b] = weather.drops[--weather.dropCount];
            b--;
        }
    }
    int i = 0;
    while (i < weather.dropCount) {
        const LensDropState& d = weather.drops[i];
        if (d.age > d.life || d.y > height + d.radius * 2.0f) {
            weather.drops[i] = weather.drops[--weather.dropCount];
            continue;
        }
        i++;
    }
}

// The rain's loop: louder and heavier with the rain, at the listener (it is everywhere).
void UpdateRainSound(const Vec3& camera)
{
    float rain = weather.mix.rain;
    if (rain < 0.02f) {
        if (weather.rainSound >= 0)
            audio::SetEngine(weather.rainSound, camera, Vec3(), 0.0f, 0.0f);
        return;
    }
    if (weather.rainSound < 0)
        weather.rainSound = audio::CreateEngine(audio::EngineType::RAIN);
    float speed = world.titleMode ? 0.0f : Clamp(Player().flight.speed / MAX_SPEED, 0.0f, 1.0f);
    audio::SetEngine(weather.rainSound, camera, Vec3(), rain, 0.4f + 0.35f * rain, speed * rain);
}

} // namespace

// --- Start and steps

void OverrideSky(const AutoplaySettings& settings)
{
    int kind = settings.weather;
    overrideWeather = kind >= 0 && kind < static_cast<int>(WeatherKind::COUNT) ? kind : -1;
    overrideTime = settings.timePercent >= 0 && settings.timePercent <= 100 ? settings.timePercent : -1;
    timelapse = settings.timelapse;
    stillView = settings.view;
}

bool StillView(render::Camera& camera)
{
    if (stillView == 0 || weather.titleMode)
        return false;
    // Beside the zeppelin and a little below her, looking up at her flank and her lit underside.
    if (stillView == 3) {
        const Zeppelin& z = world.zeppelin;
        if (z.state == ZeppelinState::ABSENT || z.state == ZeppelinState::SUNK)
            return false;
        Vec3 position = Lerp(z.prevPosition, z.position, world.drawAlpha);
        Quat rotation = QuatSlerp(z.prevRotation, z.rotation, world.drawAlpha);
        camera = render::Camera();
        camera.position = position + Rotate(rotation, Vec3(-165.0f, -45.0f, -40.0f));
        camera.rotation = QuatLook(position + Vec3(0.0f, -8.0f, 0.0f) - camera.position, WORLD_UP);
        return true;
    }
    // From high over the lighthouse's mole, looking out over the sea toward where the sun sets (south-west) or the
    // moon rises (north-east, over the island and the pirates' tower), a little above the horizon.
    bool moon = stillView == 2;
    Vec3 azimuth = moon ? Vec3(0.7071f, 0.0f, -0.7071f) : Vec3(-0.6428f, 0.0f, 0.7660f);
    float pitch = (moon ? 12.0f : 7.0f) * DEG;
    Vec3 forward = azimuth * cosf(pitch) + WORLD_UP * sinf(pitch);
    camera = render::Camera();
    camera.position = assets.lighthouseLamp + Vec3(0.0f, 90.0f, 0.0f) - azimuth * 200.0f;
    camera.rotation = QuatLook(forward, WORLD_UP);
    return true;
}

void ResetWeather(uint32_t seed, bool titleMode)
{
    if (weather.rainSound >= 0)
        audio::DestroyEngine(weather.rainSound);
    weather = WeatherState();
    weather.titleMode = titleMode;
    weather.rng = Rng(seed ^ 0x77EA7E55u);
    weather.dropRng = Rng(seed ^ 0x0D50D5u);
    if (titleMode) {
        weather.timeOfDay = TITLE_TIME_OF_DAY;
    } else {
        // The afternoon's weather, and what it turns into by the night's fight: often the same or heavier cloud,
        // rain or a thunderstorm about half the time.
        static const int STARTS[static_cast<int>(WeatherKind::COUNT)] = {25, 30, 20, 8, 0, 0, 17};
        static const int ENDS[static_cast<int>(WeatherKind::COUNT)] = {10, 15, 15, 10, 20, 25, 5};
        weather.start = Pick(weather.rng, STARTS);
        weather.end = Pick(weather.rng, ENDS);
        weather.turnAt = weather.rng.Range(0.3f, 0.55f);
        weather.timeOfDay = 0.0f;
        if (overrideWeather >= 0) {
            weather.start = static_cast<WeatherKind>(overrideWeather);
            weather.end = weather.start;
        }
        if (overrideTime >= 0)
            weather.timeOfDay = overrideTime / 100.0f;
    }
    for (int i = 0; i < RAIN_SHAFTS; i++) {
        float angle = weather.rng.Range(0.0f, 2.0f * PI);
        float range = weather.rng.Range(1800.0f, 4800.0f);
        weather.shafts[i] = Vec3(cosf(angle) * range, 0.0f, sinf(angle) * range);
        weather.shaftWidth[i] = weather.rng.Range(450.0f, 900.0f);
    }
    weather.strikeTimer = weather.rng.Range(2.0f, 6.0f);
    weather.mix = WeatherOf(weather.start);
    weather.sky = DaylightAt(weather.timeOfDay, weather.mix);
}

void UpdateWeather(float dt)
{
    const render::Camera& camera = CurrentCamera();
    if (weather.cameraKnown && dt > 0.0f) {
        Vec3 velocity = (camera.position - weather.lastCamera) * (1.0f / dt);
        // A camera cut is not a velocity.
        if (LengthSq(velocity) > 400.0f * 400.0f)
            velocity = weather.cameraVelocity;
        weather.cameraVelocity = Lerp(weather.cameraVelocity, velocity, 0.2f);
    }
    weather.lastCamera = camera.position;
    weather.cameraKnown = true;

    if (!weather.titleMode && timelapse > 0) {
        float start = overrideTime >= 0 ? overrideTime / 100.0f : 0.0f;
        weather.timeOfDay = Lerp(start, 1.0f, Clamp(world.time / timelapse, 0.0f, 1.0f));
    } else if (!weather.titleMode && !world.titleMode) {
        float target = MissionProgress();
        float step = dt * (TIME_RATE + TIME_CATCH_UP * fmaxf(target - weather.timeOfDay, 0.0f));
        weather.timeOfDay = fmaxf(weather.timeOfDay, fminf(target, weather.timeOfDay + step));
        // The zeppelin is always fought at night: if the fight got here early, the cut to her arrival brings it.
        if (CurrentPhase() == Phase::BOSS && world.revealTimer > 0.0f)
            weather.timeOfDay = fmaxf(weather.timeOfDay, BOSS_NIGHT);
    }
    float turn = Smooth((weather.timeOfDay - weather.turnAt) / TURN_LENGTH);
    weather.mix = MixWeather(WeatherOf(weather.start), WeatherOf(weather.end), turn);
    // The clouds setting: OFF keeps the plain cumulus sky, LOW draws less rain.
    platform::Quality quality = CurrentSettings().clouds;
    if (quality == platform::Quality::OFF)
        weather.mix = WeatherOf(WeatherKind::SCATTERED);
    weather.rainShare = quality == platform::Quality::LOW ? 0.55f : 1.0f;
    UpdateLightning(dt, camera.position);
    UpdateRainSound(camera.position);
    UpdateLensDrops(dt);

    weather.sky = DaylightAt(weather.timeOfDay, weather.mix);
    float flash = weather.strikeLight * FlashCurve(weather.strikeAge);
    if (flash > 0.0f) {
        weather.sky.environment.lightning = flash;
        weather.sky.cloudLight += Vec3(0.9f, 0.95f, 1.15f) * flash;
    }
}

const SkyLight& CurrentSky()
{
    return weather.sky;
}

float TimeOfDay()
{
    return weather.timeOfDay;
}

const WeatherMix& CurrentWeather()
{
    return weather.mix;
}

void LogWeather()
{
    int percent = static_cast<int>(weather.timeOfDay * 100.0f + 0.5f);
    int turn = static_cast<int>(weather.turnAt * 100.0f + 0.5f);
    LogEvent("weather %s, turning to %s from %d %%; time of day %d %%", WeatherName(weather.start),
             WeatherName(weather.end), turn, percent);
}

void SilenceWeather()
{
    if (weather.rainSound >= 0)
        audio::SetEngine(weather.rainSound, weather.lastCamera, Vec3(), 0.0f, 0.0f);
}

// --- Building

void BuildWeather()
{
    assets.overcast = render::CreateTexture(content::MakeOvercastTexture(), true, true, true);
    assets.rainCurtain = render::CreateTexture(content::MakeRainCurtainTexture(), true, false);
    assets.lensDrop = render::CreateTexture(content::MakeLensDropTexture(), true, false);
    // The deck: a flat grid high over the map, its texture repeating every DECK_TILE metres, fading out toward its
    // edge (past the fog's end, so its rim never shows).
    MeshData mesh;
    int side = DECK_CELLS + 1;
    for (int j = 0; j < side; j++) {
        for (int i = 0; i < side; i++) {
            float x = (static_cast<float>(i) / DECK_CELLS * 2.0f - 1.0f) * DECK_HALF_SIZE;
            float z = (static_cast<float>(j) / DECK_CELLS * 2.0f - 1.0f) * DECK_HALF_SIZE;
            float r = sqrtf(x * x + z * z);
            float alpha = Clamp((DECK_FADE_END - r) / (DECK_FADE_END - DECK_FADE_START), 0.0f, 1.0f);
            Vertex v;
            v.px = x;
            v.py = DECK_HEIGHT;
            v.pz = z;
            v.nx = 0.0f;
            v.ny = -1.0f;
            v.nz = 0.0f;
            v.u = x / DECK_TILE;
            v.v = z / DECK_TILE;
            v.color = PackARGB(1.0f, 1.0f, 1.0f, alpha);
            mesh.vertices.push_back(v);
        }
    }
    for (int j = 0; j < DECK_CELLS; j++) {
        for (int i = 0; i < DECK_CELLS; i++) {
            uint16_t a = static_cast<uint16_t>(j * side + i);
            uint16_t b = static_cast<uint16_t>(a + 1);
            uint16_t c = static_cast<uint16_t>(a + side);
            uint16_t d = static_cast<uint16_t>(c + 1);
            mesh.indices.insert(mesh.indices.end(), {a, c, b, b, c, d});
        }
    }
    assets.deck = render::CreateMesh(mesh);
}

// --- Drawing

void DrawWeatherDeck(const render::Camera& camera)
{
    float overcast = weather.mix.overcast;
    if (overcast < 0.02f || assets.deck == render::NO_MESH)
        return;
    render::Material deck;
    deck.texture = assets.overcast;
    deck.unlit = true;
    deck.blend = render::Blend::ALPHA;
    deck.cullBackFaces = false;
    deck.environmentLight = false;
    deck.fogDensity = 0.8f;
    deck.reflect = render::REFLECT_DETAIL;
    // Grey-lit from above and below by the time of day's light, a little darker under rain; it drifts with the wind.
    Vec3 shade = weather.sky.cloudLight * (0.78f - 0.12f * weather.mix.rain);
    deck.tint = ColorOf(shade, Clamp(overcast * 1.15f, 0.0f, 1.0f));
    float drift = world.time * 6.0f / DECK_TILE;
    deck.uvOffset = {fmodf(drift * RAIN_WIND.x / 3.0f, 1.0f), fmodf(drift * RAIN_WIND.z / 3.0f, 1.0f)};
    (void)camera;
    render::DrawMesh(assets.deck, MatIdentity(), deck);
}

void DrawWeather(const render::Camera& camera)
{
    float rain = weather.mix.rain * weather.rainShare;
    if (rain < 0.02f)
        return;
    const render::Environment& e = weather.sky.environment;
    // Rain shafts hanging under the deck far off (they take the scene's light, so a flash shows them up at night).
    if (weather.rainShare >= 1.0f && assets.rainCurtain != render::NO_TEXTURE) {
        render::Beam shafts[RAIN_SHAFTS];
        int count = 0;
        for (int i = 0; i < RAIN_SHAFTS; i++) {
            Vec3 at = weather.shafts[i];
            if (LengthSq(at - camera.position) < 900.0f * 900.0f)
                continue;
            render::Beam& b = shafts[count++];
            b.from = Vec3(at.x, CLOUD_BASE, at.z);
            b.to = Vec3(at.x, -40.0f, at.z);
            b.fromWidth = weather.shaftWidth[i];
            b.toWidth = weather.shaftWidth[i] * 1.2f;
            uint32_t color = ColorOf(Vec3(0.55f, 0.58f, 0.63f), 0.55f * rain);
            b.fromColor = color;
            b.toColor = color;
        }
        render::DrawBeams(assets.rainCurtain, shafts, count, render::Blend::ALPHA, 0.6f);
    }
    // The rain around the camera: grey streaks lit like the haze, brighter in a flash.
    render::Rain drops;
    drops.amount = rain;
    drops.fall = Vec3(RAIN_WIND.x, -RAIN_FALL, RAIN_WIND.z) * (1.0f + 0.4f * weather.mix.storm);
    drops.viewerVelocity = weather.cameraVelocity;
    drops.time = world.time;
    // Rain catches what light there is: pale grey by day, a cold grey-blue at night, white in a flash.
    Vec3 light = Lerp(Vec3(0.78f, 0.8f, 0.85f), Vec3(0.36f, 0.40f, 0.50f), weather.sky.night) +
                 Vec3(0.8f, 0.85f, 1.0f) * e.lightning;
    drops.color = ColorOf(light, 0.3f + 0.12f * weather.mix.storm);
    render::DrawRain(drops);
}

void DrawWeatherScreen()
{
    float flash = weather.sky.environment.lightning;
    if (weather.dropCount > 0) {
        render::LensDrop drops[MAX_LENS_DROPS];
        for (int i = 0; i < weather.dropCount; i++) {
            const LensDropState& d = weather.drops[i];
            render::LensDrop& out = drops[i];
            out.x = d.x;
            out.y = d.y;
            out.radius = d.radius;
            // A resting bead, or a teardrop once it runs (relaxing toward round when it is caught).
            out.stretch = d.stretch;
            out.shape = d.rolling && d.stretch > 1.25f ? 1 : 0;
            float fade = d.trail ? 0.6f : 1.0f;
            out.alpha = fade * Clamp(d.age / 0.08f, 0.0f, 1.0f) * Clamp((d.life - d.age) / 0.6f, 0.0f, 1.0f);
        }
        // The highlight is the sun's or the moon's (whichever lights the scene), on the side the light comes from;
        // a flash lights the drops up.
        const render::Camera& camera = CurrentCamera();
        const render::Environment& e = weather.sky.environment;
        Vec2 light = {-0.6f, -0.8f};
        float sx = 0.0f;
        float sy = 0.0f;
        if (render::Project(camera.position + e.sunDirection * 1000.0f, sx, sy)) {
            light.x = sx - render::ScreenWidth() * 0.5f;
            light.y = sy - render::ScreenHeight() * 0.5f;
        }
        Vec3 shine = Lerp(Vec3(1.0f, 0.95f, 0.85f), Vec3(0.8f, 0.86f, 1.0f), weather.sky.night) + Vec3(1, 1, 1) * flash;
        // At night only the moon's faint glint shows until a flash catches them.
        uint32_t highlight = ColorOf(shine, Lerp(0.8f, 0.35f, weather.sky.night) + 0.6f * flash);
        render::DrawLensDrops(assets.lensDrop, drops, weather.dropCount, highlight, light, 1.0f + 1.5f * flash);
    }
    if (flash < 0.02f)
        return;
    float w = static_cast<float>(render::ScreenWidth());
    float h = static_cast<float>(render::ScreenHeight());
    render::DrawImage(render::NO_TEXTURE, 0.0f, 0.0f, w, h, 0.0f, 0.0f, 1.0f, 1.0f,
                      ColorOf(Vec3(0.75f, 0.8f, 1.0f), 0.16f * flash), render::Blend::ADDITIVE);
}

int LightningBeams(render::Beam* beams, int max)
{
    float light = FlashCurve(weather.strikeAge);
    if (light < 0.05f || weather.boltPoints < 2)
        return 0;
    // The branch of the flash showing (the fade after the last keeps the last one's).
    int flash = 0;
    for (int i = 0; i < weather.flickers; i++) {
        if (weather.strikeAge >= weather.flickerStart[i])
            flash = i;
    }
    int count = 0;
    // A wide violet glow and a white-hot core along each segment of the bolt, thinner on the branch.
    for (int part = 0; part < 2; part++) {
        const Vec3* points = part == 0 ? weather.bolt : weather.branch[flash];
        int n = part == 0 ? weather.boltPoints : weather.branchPoints;
        float scale = part == 0 ? 1.0f : 0.55f;
        for (int i = 0; i + 1 < n && count + 2 <= max; i++) {
            render::Beam& glow = beams[count++];
            glow.from = points[i];
            glow.to = points[i + 1];
            glow.fromWidth = 22.0f * scale;
            glow.toWidth = 22.0f * scale;
            glow.fromColor = ColorOf(Vec3(0.55f, 0.6f, 1.0f), 0.35f * light);
            glow.toColor = glow.fromColor;
            render::Beam& core = beams[count++];
            core = glow;
            core.fromWidth = 3.5f * scale;
            core.toWidth = 3.5f * scale;
            core.fromColor = ColorOf(Vec3(0.95f, 0.96f, 1.0f), light);
            core.toColor = core.fromColor;
        }
    }
    return count;
}

} // namespace game
