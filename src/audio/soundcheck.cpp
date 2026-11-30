// The sound check (audio.h): one fixed sequence of the game's sounds, played through the real audio path, so the
// game's output can be recorded and compared with the PC render of the same sequence (`make audio_render` writes
// build/audio/soundcheck.wav): every effect in turn, then the title music and the combat music at full intensity.
#include "audio/audio.h"
#include "audio/mixer.h"

namespace audio {

namespace {

// One cue: when (seconds from the start), which effect, 2D or at a distance (m, ahead and a little right), pitch.
struct Cue {
    float at;
    Sfx sfx;
    float distance;
    float pitch;
};

// The effects part: guns, hits, a rocket, near and far explosions, a splash, the player hit, the cockpit sounds,
// the kill sting, the radio, the interface, the calls, the big blasts. Starts at EFFECTS_START.
constexpr float EFFECTS_START = 2.0f;
constexpr Cue EFFECT_CUES[] = {
    {0.0f, Sfx::GUN, 0.0f, 1.0f},          {0.071f, Sfx::GUN, 0.0f, 1.03f},     {0.143f, Sfx::GUN, 0.0f, 1.06f},
    {0.214f, Sfx::GUN, 0.0f, 1.0f},        {0.286f, Sfx::GUN, 0.0f, 1.03f},     {0.357f, Sfx::GUN, 0.0f, 1.06f},
    {0.429f, Sfx::GUN, 0.0f, 1.0f},        {0.5f, Sfx::GUN, 0.0f, 1.03f},       {0.571f, Sfx::GUN, 0.0f, 1.06f},
    {0.643f, Sfx::GUN, 0.0f, 1.0f},        {2.0f, Sfx::HIT, 40.0f, 1.2f},       {2.35f, Sfx::HIT, 40.0f, 1.2f},
    {2.7f, Sfx::HIT, 40.0f, 1.2f},         {4.0f, Sfx::ROCKET, 0.0f, 1.0f},     {6.5f, Sfx::EXPLOSION, 60.0f, 1.0f},
    {10.5f, Sfx::EXPLOSION, 900.0f, 1.0f}, {15.0f, Sfx::SPLASH, 80.0f, 1.0f},   {17.5f, Sfx::CRUNCH, 0.0f, 1.0f},
    {18.5f, Sfx::GLASS_CRACK, 0.0f, 1.0f}, {19.5f, Sfx::SPUTTER, 0.0f, 1.0f},   {21.0f, Sfx::OVERHEAT, 0.0f, 1.0f},
    {23.5f, Sfx::KILL_STING, 0.0f, 1.0f},  {25.0f, Sfx::RADIO_BLIP, 0.0f, 1.0f}, {26.0f, Sfx::WARNING, 0.0f, 1.0f},
    {27.0f, Sfx::PICKUP, 0.0f, 1.0f},      {28.5f, Sfx::RING, 0.0f, 1.0f},      {30.5f, Sfx::STUNT, 0.0f, 1.0f},
    {32.5f, Sfx::MENU_MOVE, 0.0f, 1.0f},   {33.0f, Sfx::MENU_SELECT, 0.0f, 1.0f}, {34.0f, Sfx::ENEMY_TAUNT, 0.0f, 1.0f},
    {37.0f, Sfx::GORILLA_DOWN, 0.0f, 1.0f}, {40.0f, Sfx::MONKEY_CHEER, 0.0f, 1.0f},
    {43.0f, Sfx::BIG_EXPLOSION, 300.0f, 1.0f}, {50.0f, Sfx::ZEPPELIN_DEATH, 0.0f, 1.0f},
};
constexpr int EFFECT_CUE_COUNT = sizeof(EFFECT_CUES) / sizeof(EFFECT_CUES[0]);

// Then the music: each part (track, intensity, stems) for its seconds, from MUSIC_START, and a short silence at the
// end.
constexpr float MUSIC_START = EFFECTS_START + 60.0f;
struct MusicPart {
    Music music;
    Scene scene;
    uint32_t stems;
    float seconds;
};
constexpr MusicPart MUSIC_PARTS[] = {
    {Music::TITLE, Scene::MENU, STEM_DRUMS | STEM_TONAL, 20.0f},
    {Music::COMBAT, Scene::SEA, STEM_DRUMS | STEM_TONAL, 20.0f},
    {Music::COMBAT, Scene::SEA, STEM_DRUMS, 12.0f},
    {Music::COMBAT, Scene::SEA, STEM_TONAL, 12.0f},
    {Music::TITLE, Scene::MENU, STEM_DRUMS, 16.0f},
    {Music::TITLE, Scene::MENU, STEM_TONAL, 16.0f},
};
constexpr int MUSIC_PART_COUNT = sizeof(MUSIC_PARTS) / sizeof(MUSIC_PARTS[0]);

// The next effect cue, and the music part playing (-1 none yet, MUSIC_PART_COUNT done).
int nextCue = 0;
int musicPart = -1;

} // namespace

void StartSoundCheck()
{
    nextCue = 0;
    musicPart = -1;
    MixerSetStems(STEM_DRUMS | STEM_TONAL);
    SetMusic(Music::NONE);
    SetScene(Scene::ISLAND);
    SetListener(Vec3(), Vec3(0.0f, 0.0f, -1.0f), Vec3(0.0f, 1.0f, 0.0f));
}

bool StepSoundCheck(float time)
{
    // The listener stays at the origin (the game must not move it while the check runs).
    SetListener(Vec3(), Vec3(0.0f, 0.0f, -1.0f), Vec3(0.0f, 1.0f, 0.0f));
    while (nextCue < EFFECT_CUE_COUNT && EFFECTS_START + EFFECT_CUES[nextCue].at <= time) {
        const Cue& cue = EFFECT_CUES[nextCue++];
        if (cue.distance > 0.0f)
            Play3D(cue.sfx, Vec3(cue.distance * 0.3f, 0.0f, -cue.distance), 1.0f, cue.pitch);
        else
            Play(cue.sfx, 1.0f, 0.0f, cue.pitch);
    }
    float partStart = MUSIC_START;
    int part = -1;
    for (int p = 0; p < MUSIC_PART_COUNT; ++p) {
        if (time >= partStart)
            part = p;
        partStart += MUSIC_PARTS[p].seconds;
    }
    if (time >= partStart)
        part = MUSIC_PART_COUNT;
    if (part != musicPart) {
        musicPart = part;
        if (part >= 0 && part < MUSIC_PART_COUNT) {
            const MusicPart& p = MUSIC_PARTS[part];
            // A new part starts its track from the beginning, with only its stems.
            SetMusic(Music::NONE);
            MixerSetStems(p.stems);
            SetScene(p.scene);
            SetMusic(p.music);
        } else if (part == MUSIC_PART_COUNT) {
            SetMusic(Music::NONE);
            MixerSetStems(STEM_DRUMS | STEM_TONAL);
        }
    }
    if (part >= 0 && part < MUSIC_PART_COUNT && MUSIC_PARTS[part].music == Music::COMBAT)
        SetCombatIntensity(1.0f);
    return part < MUSIC_PART_COUNT || time < partStart + 3.0f;
}

} // namespace audio
