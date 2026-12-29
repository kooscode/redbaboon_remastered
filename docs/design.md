# RedBaboon Remastered: design

A 3D arcade dogfighting game for the original Xbox, remastered at 720p on XODK (the Xbox Open Development Kit:
OpenGL 1.5 with ARB vertex programs, NV register combiners and texture shaders for 3D, SDL3 for the controller and
the video modes, the MCPX APU for sound). 1930s alternate-history air combat in a dark, serious world of intelligent
apes, with arcade handling, stunts, sky pirates and a war zeppelin to bring down, in a world, characters and level
of its own. The remaster's art direction: realistic, not cartoon; the pulp-serial tone only in the presentation.

## 1. The pitch

You are **Captain "Red" Baboon**, a scarred baboon flying ace in leather helmet, goggles and a long scarf, in a
heavy radial-engine fighter in weathered dark crimson. The **Silverback Syndicate**, gorilla sky pirates, are raiding the banana plantations of **Isla Platano**.
Your guns fire bananas (yellow tracers), your rockets are banana rockets. Shoot the pirates down, fly through the
canyon rings for bonus points, and bring down their flagship, the zeppelin **Silverback**.

Tone: bright, sunny, cartoon-pulp. Saturated colours, warm late-afternoon light, big explosions, banana peels as
debris.

## 2. The level: "Raid on Isla Platano" (one level, 8-12 minutes)

The map is 8 km x 8 km. A large volcanic island in the middle (peak ~600 m) with a deep canyon cutting through it
east-west, beaches, palm groves, a harbour village with a lighthouse on the south shore, the pirates' rock-tower base
on a small island to the north-east, small islets around, and open sea to the edges. Flight is limited to a 10 km
square and 2000 m altitude: past the edge a radio message turns you back, then the plane auto-turns.

Mission flow (game/mission.cpp drives it; each phase shows an objective line and radio messages):

1. **Intro** (4 s): camera sweeps around the player's plane flying over the harbour. Radio: "Pirates over the
   harbour, Red! Get 'em!"
2. **Wave 1**: 4 pirate fighters (gunmetal with hazard-yellow stripes) attacking over the harbour. They are easy (slow
   turn, poor aim).
3. **Canyon run** (optional, runs in parallel): 8 stunt rings along the canyon; each ring +250 points, all 8 +2000.
4. **Wave 2**: 6 fighters including 2 aces (purple with twin tail fins, faster, better aim, use stunts to evade).
   Destroyed planes may drop a crate (banana crate = repair 35 %, rocket crate = +4 rockets). It tumbles out of the
   wreck with 40 % of its speed, a cargo chute (bone and oxblood gores) opens after 0.6 s, and it sinks at 1.2 m/s
   (it fell at 3 m/s before), swaying, inside a soft pulsing green glow; on the radar it is a green square in a
   pulsing glow (the HUD's only green). The player's best turn (62 deg/s at the 75 m/s cruise: a 70 m radius, 180 deg
   in about 3 s) brings a pilot who overshoots back to it in about 8 s, by when it has come down about 14 m. Flying
   close takes it: the pickup sphere is 18 m + 0.08 s x the plane's speed (24 m at cruise, 28 m at full boost; it
   was 10 m), and a crate within 60 m and inside 60 deg of the nose is drawn toward the plane (taken passing up to
   about 27 m off at cruise; passing 34 m off misses it). On the ground or the sea it stays 15 s, its glow fading
   over the last 4 s (`game/crates.cpp`; `tests/host/pickup_test.cpp` checks these numbers).
5. **Boss**: the zeppelin Silverback arrives from the north-east (180 m long, cruising 15 m/s in a wide circle over
   the island at 400 m). 4 gondola turrets fire flak/tracers at the player within 900 m. 4 engine pods are the
   targets: each has its own health and smokes when damaged, burns when destroyed. Up to 3 escort fighters at a
   time keep launching from it (6 in total). When all 4 engines are gone the zeppelin tilts nose down, burns along
   its length with chained explosions and crashes into the sea: **victory**.
   **Supply drop**: as she arrives the harbour calls "Supply drop coming down, Red! Grab those crates!" and, a second
   after her reveal, a stick of crates (rockets and repairs in turn; 8, 6 or 5 by difficulty, below) is let go one
   every 0.4 s in a 140 deg fan round the player opening toward her, 250 and 400 m out, 30-80 m above the player's
   height (at least 120 m over the ground under them). They come down under their chutes like any crate, green on
   the radar, strobing at night, and stay up for minutes at 1.2 m/s, so the player can stock up before and during
   the fight (`DropSupplyCrates`; up to 16 crates are out at once).
6. **Victory**: slow-motion camera on the falling zeppelin, then the results screen: kills, rings, stunts, accuracy,
   time, score, and a rank (Chimp, Monkey, Baboon, Silverback).
7. **Defeat**: health 0 = the plane catches fire and goes down (or hits the ground/sea). The player has 3 lives;
   respawn in the air near the harbour with 2 s invulnerability. After the last life: "Shot down!" screen with
   Retry / Quit.

The numbers above are **HARD**, the game as it was first made. The options' DIFFICULTY (EASY, MEDIUM, HARD; MEDIUM
for a fresh save and for a save from before the setting) picks one of three rows of a single table
(`game/difficulty.cpp`, `DifficultyTuning`); a change from the pause menu waits for the next mission. MEDIUM is
EASY with more enemies and a little more bite:

| | EASY | MEDIUM | HARD |
|---|---|---|---|
| Wave 1 (the raider crossing the nose, its wingman, then from the left) | 2 | 3 | 4 |
| Wave 2 (fighters, then the aces 9 s later, then fighters 10 s after them) | 2 + 1 (Knuckles) | 2 + 2 | 3 + 2 + 1 |
| Wave 3 (raiders for the harbour, the last the ace Scar from 2 up, then the strafer) | 1 + 1 | 2 + 1 | 3 + 1 |
| Enemy planes in the waves | 7 (50 %) | 10 (71 %) | 14 |
| Escorts the zeppelin launches in pairs (the last stand's two aces besides) | 6 | 10 | 14 |
| Running engines (the others wrecked already: dark, a thin smoke trail, no target) | 2 (the front pair) | 3 (one rear pod wrecked) | 4 |
| Each engine's health | 84 (55 %) | 114 (75 %) | 152 |
| Enemy bullets, turret tracers and flak on the player | 50 % | 72 % | 100 % |
| Crates in the supply drop when the zeppelin arrives | 8 | 6 | 5 |

The briefing, the intro's chapter card ("CHAPTER ONE - EASY"), the results and the "Shot down!" screen show the
difficulty; there is no high-score table, so the results note it beside the score. Autoplay and the attract demo
fly HARD unless autoplay.txt has a `difficulty=` line, so the test seeds fly exactly as before; the host tests
check the table, each level's waves, engines, enemy damage and supply drop in a flown mission (the drop has the
table's crates and the autopilot takes at least two; `tests/host/difficulty_test.cpp`) and the settings file
(`tests/host/settings_test.cpp`).

## 3. Controls (Xbox controller, an arcade flight scheme)

| Input | Action |
|---|---|
| Left stick | Pitch (up = nose down, inverted option in pause menu) and turn: left/right banks AND turns the plane (auto-coordinated yaw); the plane levels its wings when released |
| Right stick Y | Throttle: up = boost, down = brake/slow for tight turns. Boost and stunts share one recharging meter |
| Right stick X | Rudder (flat yaw, for fine aim) |
| Right trigger | Banana machine guns (hold; heat meter, overheats for 2 s) |
| Left trigger | Banana rocket (8; mild homing toward the locked target) |
| A | Stunt: with the left stick up = loop, down = Immelmann turn (half loop + roll, a fast 180), left/right = barrel roll (dodges: bullets miss during the roll) |
| B | Cycle target (nearest in front first) |
| X | Hold: target view (camera looks at the locked target from behind the player) |
| Y | Look back |
| White / Black | Camera: chase / close chase |
| Start | Pause menu (Resume, Invert Y, Restart, Quit) |
| Back | Show mission objective and the score so far; on the title screen, quit to the dashboard |

## 4. Shared conventions (src/core/)

- `core/vmath.h`: Vec3, Quat, Mat4, Rng, PackARGB. World is right-handed, +Y up, sea level y = 0, metres.
  Objects face -Z. Mat4 is row-major with row vectors (p' = p * M); "first A then B" = A * B.
- `core/geometry.h`: Vertex (pos, normal, uv, ARGB colour; 36 bytes), MeshData (16-bit indexed triangle list),
  ImageData (ARGB, power-of-two sizes).
- Colours are 0xAARRGGBB everywhere.
- Time step: the game updates with a fixed 1/60 s step (accumulator), rendering once per frame.

## 5. Rendering (src/render/, XODK's OpenGL on the NV2A)

Interface: `render/render.h`. Implementation: `render/render_xodk.cpp`, with `render/mesh_chunks.*` (chunking and
vertex-cache order), `render/occlusion.*` (what the island hides), `render/bloom*` (the glow over the picture) and
`render/font_deco.*` (the stroke-drawn deco font).

- **Video:** 720p by default, 480p and 1080i in the options (a change restarts the game); the modes the console's AV
  pack and dashboard settings offer. **16-bit colour only**: R5G6B5 with the GPU's ordered dithering (GL_DITHER) and
  a Z24S8 depth buffer (XODK pairs 16-bit colour with it): 16-bit colour halves the memory traffic of 32-bit for every
  pixel, the cheapest speed-up on the NV2A, and 24-bit depth keeps the GPU's Z-cull, which XODK turns off for Z16
  (XODK's PERFORMANCE.md §4), so the hidden pixels behind the opaque draws, nearest first, are never shaded. The
  stencil is unused; Z24S8 costs 1.75 MB more than Z16 at 720p, and the GL's staging ring for client arrays is cut
  to 512 KB (XODK_GL_STAGING_BYTES; every draw reads a buffer object), which gives back 1.5 MB. Textures avoid smooth low-contrast gradients and carry a little noise for the dither.
  xemu does not dither, so its screenshots band where a console does not.
- **Recorded frame:** DrawMesh and the rest record commands; EndFrame plays them: the sea's reflection (if any),
  then the 3D scene in two depth ranges, each with its own projection and half of the depth buffer (1-140 m in
  the front half, 138 m to the far plane in the back half, so the cockpit and the shoreline 3 km away are both free
  of z-fighting), then the 2D overlay. The near range's opaque draws go first, so the far range's pixels they hide
  fail the depth test before they are shaded; then the far range's opaque draws, the sky (dome, stars, sun, moon)
  just short of the far plane where nothing was drawn (only the depth is cleared when the sky is up), the far
  range's other draws as recorded, and the near range's other draws over them. The terrain's blocks go nearest
  first.
- **Draws are cheap only when few** (the console is CPU-bound on building the GL commands, not on the GPU): a mesh's
  chunks keep their indices one after the other, so each run of visible chunks is one GL draw; a mesh can be made of
  parts (CreateMesh with part starts) that each draw picks from with a bit mask, so the terrain is four blocks of
  4 x 4 tiles (a mesh a block for each level of detail, below) and each prop layer's groups a few meshes (a part
  per group, as many as 16-bit indices allow); runs of opaque draws are sorted by program, combiners, texture and buffer; vertex program
  constants that have not changed are not sent again; the terrain's textures and combiner constants stay set from
  one block to the next; the player's scarf is one mesh moved on the CPU (DrawDynamicMesh); the overlay merges a
  batch into the last one with its texture when nothing drawn in between overlaps it. None of it changes a pixel.
- **GPU work is the limit since the batching** (the 1.6 at 720p: 20-57 fps with the processor done in 5.5-10 ms;
  props, terrain, reflection and sea cost the most), so the GPU is sent as little as keeps the look:
  - Chunks hold at most 256 triangles and span at most 400 m, so each culls well against the view, the depth
    ranges, the material's visible distances and, in the reflection, the mirrored view (more GL draws, about
    150-240 a frame, which the processor has time for).
  - Terrain: three levels of detail by the tile's nearest point: full resolution to 600 m, half (with skirts) to
    1800 m, a quarter beyond. Each level's heights blend into the next coarser level's over the last quarter of its
    distance (geomorphing in the TERRAIN program: texture u is the height at the next level, v when the blend
    starts), so a tile changes level without popping. Deep tiles (coarse already) have one level.
  - Props in layers (content::PropLayer: small, medium, jungle trunks, jungle crowns, landmarks, and distant
    versions of the medium props and the landmarks), each drawn between its own distances (Material min/max
    distance: the distance fade, an alpha-tested dissolve, so a layer and its distant version meet at a line):
    small props to 800 m, trunks to 900 m, crowns to 3 km, medium props to 1 km and their distant version to
    2.5 km, landmarks to 1.4 km and their distant version to the fog. Groups are 1 km cells. They are drawn with the
    PROP program (baked light, world space: 48 instructions instead of 64).
  - Reflection: the terrain a level coarser (half resolution near, a quarter beyond 600 m) without skirts, with the
    REFLECTED TERRAIN program (no geomorph, no wet sheen: 56 instructions instead of 81); at HIGH only the landmark
    layers of the props.
  - Fill: the billboards of a frame (smoke, fire, flashes, halos) cover at most 1.25 screens at 720p; past that the
    biggest on screen are shrunk (a blast right at the camera reached nine screens, 15 ms); the damage vignette is a
    frame of four quads, not a full-screen one; the sky dome draws only where the scene left the screen empty.
  - What the island hides is not sent (`render/occlusion.*`, class `Horizon`): from the terrain's height field, a
    horizon around the camera in sectors, each with the steepest slope up to each distance. A chunk, prop group,
    plane or terrain tile wholly behind it is skipped, in the view and in the sea's reflection (the eye mirrored, with
    room for the waves' wobble). Every height it uses is the lowest the ground can have there at any level of detail,
    so nothing of which a pixel would show is skipped; tests/host/occlusion_test.cpp marches rays against it. Sectors
    are kept while the eye stays within a few metres, and 64 of them are looked at again each frame. Chunks that face
    away as a whole are skipped too (`FacingCone`). A run of visible chunks goes on through up to 300 indices of
    hidden ones, since a draw costs the CPU more than those cost the GPU.
  - Terrain chunks with no rock anywhere on them take a shorter way through the combiners (TERRAIN_GROUND: 6 stages
    and 2 textures instead of 8 and 4), to the same colours.
  - The terrain's four maps and the sea's wave maps are filtered bilinearly, from the nearest mip level
    (CreateTexture's `blendMips` false): on the console the terrain cost 19.5 ms with trilinear filtering in the
    canyon and 17.0 ms without. It is the one saving here that changes pixels; leaving the last argument out in
    game/assets.cpp turns it back.
  - The sky dome's indices are in post-transform cache order.
  - The sea is culled against the view only: past its full fog it is still what covers the lower half of the sky
    and the clouds beyond it.
- **Counters by stage:** the game names the stage it draws (render::SetStage: sky, clouds, terrain, sea, props, palms,
  planes by level of detail, plane parts, zeppelin, objects, particles, lights, weather, shadows, HUD; the reflection
  is a stage of its own); FrameStats counts each stage's draws, GL draws, triangles, state changes, constants and
  submit time, and autoplay logs them every 300 frames, averaged and for the slowest frame (`stages average:`,
  `stages heaviest:`: `name draws/GL draws/thousands of triangles/thousands of vertices/vertex ms/ms`; the vertices
  counted through a 16-entry post-transform cache, the vertex ms estimated from them and the programs' length),
  after the line with the frame rate, the slowest frame, the GPU wait, the submit time and its push buffer wait.
  `gpuprofile=1` in autoplay.txt makes the GPU finish each draw before the next and adds each stage's GPU ms and
  pixels (slow: for measuring, not for the frame rate). `make gpu_model` (§9) estimates the same per stage on the
  host. In a trace build (`make trace`, §9), autoplay or not, XODK's frame statistics (`gl::CreateFrameStatistics`) log one line every 5 s,
  `render: frames: ...`: frames per second, frame and CPU ms, the GPU's ms in all and by pass (`reflection`, `opaque`,
  `sky`, `blended`, `overlay`, from GL_TIMESTAMP queries read frames later, so nothing waits; xemu has no timer and
  shows `gpu -`), draws, push buffer waits and free memory.
- **The start:** the dashboard's last frame (or the game's own, after a restart) stays on the screen from the moment
  the game starts and opens onto the loading reel in an iris over 1.2 s (XODK's `gl::DrawTransition`, from
  `video::TakePreviousTitleFrame`), like a 1930s serial opening a scene. Its two render targets take 7.2 MB at 720p
  and are freed when it ends; the content starts loading only then (main.cpp), as the loaded game leaves too little
  room beside them.
- **Loading:** CreateTexture/CreateMesh work from any thread: they prepare the data (mip chains, chunks, tangents)
  on the caller and queue it; the GL thread uploads 10 ms a frame on the loading screen, 2 ms in play. The loading
  thread waits while more than 6 MB is queued. Opaque textures of 128 x 128 and up are compressed to DXT1 on upload,
  normal maps and alpha atlases to DXT5 when asked for; the font is LA8. The loading thread logs each step's time
  (`load: island map 1234 ms`). Making the content is most of the loading on the console (its float and noise code
  runs about 45 times slower than on a PC): the noise keeps each seed's last lattice cell and its 3 x 3 cells (a
  texture's next texel nearly always falls in them) and wraps without a division, and the island map skips the work
  the deep sea bed does not use, all with the same output.
- **Overlay:** 480 units high and as wide as the aspect makes it (853 at 16:9), scaled to the mode; the HUD keeps
  its layout at every resolution.

Programs (ARB_vertex_program text, assembled by XODK) and pixel setups (NV_register_combiners, with
NV_texture_shader for the sea):

| Draw | Vertex program | Texture stages | General combiner stages |
|---|---|---|---|
| Lit meshes (far planes, props, glass) | LIT: sun diffuse + hemisphere ambient + Blinn-Phong + fresnel rim + point flash, fog to the horizon colour of the view direction, height haze | 0 albedo | 1: texture x light x 2; final: + specular/fog colour |
| Props, palms (Material.baked) | PROP: UNLIT less what baked scenery never uses (world space, no emissive, depth bias, uv offset, detail or underwater fade); 48 instructions | 0 albedo | 1 |
| Unlit (sky, billboards, decals) | UNLIT: vertex colour, depth bias, LOD fade, flash, fog | 0 albedo, 1 detail | 1-2: albedo x 2 x detail x 4 |
| Terrain (DrawTerrain) | TERRAIN: the height blended toward the next level's (geomorph), then albedo (vertex colour) x (1 - fog), the rock projections' weight nz^2 / (nx^2 + nz^2) in its alpha, fog colour + a wet sheen (the sun's highlight on the vertex normal at the waterline and in rain), coordinates from the position (rock on x-y and on z-y, island map, ground turned 30 degrees) | 0 rock detail on (x, y), 1 island map (normal + rock alpha, 1024 x 1024 DXT5), 2 ground detail, 3 rock detail on (z, y) (detail tiles 512 x 512 DXT5: normal + luminance) | all 8: N.L of the island map's normal (its length is the sky's occlusion), each detail's bump . L (constants: the sun in each texture's frame), the two rock projections by weight, ground or rock by the rock alpha, N.L + bump x relief, sun x max(N.L, 0) + ambient x occlusion^2, x luminance x 2, x albedo x 4; final: + fog and sheen |
| Planes and zeppelin up close | BUMP: L and H in the tangent frame (primary, secondary), Fresnel, world reflection vector, fog coordinate | 0 albedo, 1 normal map + gloss, 2 sky cube map, 3 damage map | all 8: N.L and N.H (dot products), sun x N.L + ambient, x albedo, damage threshold (damage - mask) x 4 and blend to soot/scorched paint, (N.H)^16 by squaring in the alpha portions, x gloss, + specular, + sky reflection x gloss x Fresnel x reflectivity; final: GL fog + emissive |
| Sea | SEA: water colour x (1 - Fresnel)(1 - fog) (Fresnel 0.08 looking down to 0.8 at grazing angles; the water a muted turquoise-blue to deep blue-green, 74 % opaque at the shore and opaque from 7 m down, so the bed shows only in the shallowest band), fog colour, half vector + reflection weight through a pass-through stage, projective reflection coordinates wobbled by travelling sines | 0 wave normals, 1 ripple normals (texture shader 2D), 2 reflection (projective 2D), 3 pass-through | all 8: (waves + ripples) / 2, N.H, (N.H)^32 by five squarings (sun glitter), reflection x weight + water; final: + fog + glitter x sun |
| Rain | RAIN: each drop's fixed point moved by the frame's phase, wrapped into a 44 x 32 x 44 m box around the camera (FRC), stretched along the drops' velocity seen from the moving camera, widened across the view, faded at the box's edge; drops past the rain's amount get no alpha | 0 white | 1 |
| 2D overlay | SCREEN | 0 font/HUD | 1 |

- **Bloom and vignette** (render/bloom_xodk.cpp, the options' bloom setting): what is brighter than 0.74 of the scene
  goes from the back buffer straight into a texture an eighth of its size, is blurred twice and added, in one blended
  pass that also darkens the corners by up to 20 %; the HUD is drawn after it. It costs 1.7-1.9 ms, so it runs only
  with the sun ahead and in sight or a blast's flash near, and fades out for 5 s when frames come later than 17.1 ms
  on average (`BloomAmount`): the frame rate goes first. It needs XODK 0.1.16 or later (the back buffer as a texture);
  with an older one the game builds and runs without it.
- **Sea reflection:** the recorded frame is played once more into a 256 x 128 texture, mirrored about the sea with
  an oblique near plane on the water and flipped winding, with coarse meshes (the terrain a level coarser than drawn
  and without skirts, with the REFLECTED TERRAIN program; SetReflectionMesh: the planes' silhouettes, the rings'
  coarse copy) and, at LOW, without the island's landmarks and the small parts (propellers, canopies, the scarf,
  rockets) (Material.reflect); the rest of the props are never reflected.
- **Sky:** a dome with the zenith-to-horizon gradient and sun glow (golden hour, sun 20 degrees high in the
  south-west), cumulus clusters lit per puff from the sun, horizon banks at 5.6 km (upright on the sea's far edge
  however the camera banks, their feet fading into the haze, bluer and fainter at night), high cirrus, light shafts whose
  strength follows how much of the sun the island, the zeppelin or cloud hides, a restrained lens flare, and the
  whiteout and wisps of flying through cloud (game/sky.cpp).
- **Time of day** (game/daylight.cpp, game/weather.cpp): one parameter, 0 (late afternoon) .. 0.22 (golden hour,
  the renderer's defaults and the title) .. 0.42 (sunset) .. 0.58 (dusk) .. 0.76 (night) .. 1 (deep night), follows
  the mission's progress (`MissionProgress`: the phases, their kills, the breather's time, the zeppelin's engines),
  never the clock, so the zeppelin is always fought at night (if the fight gets there early, the cut to her arrival
  brings the night). Keyframes set the whole environment: the sun's height and colour, the ambient, the sky's
  zenith, middle and horizon, the glow, the fog's reach, and `unlitLight`, which tints everything whose light is
  baked (props, smoke, mist) from the golden hour it was baked in to sunset orange, dusk and moonlit blue. The
  terrain is lit per pixel by the environment's sun (or moon) and ambient, so its relief follows the light.
  The light turns from the sun (south-west, sinking into the sea) to the full moon (north-east, over the pirates'
  tower where the zeppelin comes from) while both are dim; the sky's glow and warm horizon swap from the set sun to
  the moon at 0.66, faded out around it. The game tints the clouds (`cloudLight`), the planes' rim (a cool moonlit
  edge, stronger at night) and their fill, the zeppelin's own hemisphere light and the planar shadows' strength.
  The night keeps a deep blue sky, lighter toward the horizon and the moon, so planes stay silhouetted.
- **Night sky:** 1100 stars (a mesh of 2-pixel quads, a third of them along a band, dimmer near the horizon, one
  additive draw following the camera), the moon (a disc with seas and a halo in one sprite) and the sky's glow
  around it, its silver glitter path on the sea (the sea's glitter colour and sparkles follow the light).
- **Weather** (game/weather.cpp): each mission's seed picks a start (clear, scattered, broken, overcast or mist) and
  what it turns into as the light goes (often the same or heavier cloud; rain or a thunderstorm about half the
  time), from a point between 30 % and 55 % of the day. The weathers are amounts that mix (cumulus cover, overcast,
  rain, storm, mist): cover hides part of the cumulus field (the zeppelin's bank stays); the overcast is a deck at
  1300 m (a 24 km grid, one draw, the deck texture tiling every 1.5 km, fading out past the fog) that greys and
  darkens the sky and hides the sun, the moon and the stars; rain is drawn by the RAIN program (2400 drops in one
  buffer, one draw, no work per drop on the processor), with rain shafts far off (one draw of tall ribbons) and a
  wet sheen and darker water on the sea; mist lowers the haze (`hazeHeight`, `hazeFloor`) and thickens the jungle's
  mist into banks. Lightning strikes in a storm, and in any dark overcast sky at dusk and night (less often): every
  3-22 s, a quarter of the time a second strike within a second; a jagged bolt with a branch (most strikes; the rest
  light the cloud from inside), one to three flashes of 30-80 ms with dark gaps of 40-120 ms (the first the
  brightest; the bolt shows on each, its branch forking a little differently) and a quick fade, that light the sky, the fog, the ambient, the
  baked light, the clouds, the planes and the zeppelin's hull (`Environment.lightning`: no extra pass) and the
  screen a little, and the thunder at once with the flash (louder and sharper near), all from the weather's own
  random numbers. The rain's sound is a looping
  engine voice at the listener. The options' CLOUDS setting: OFF keeps the plain cumulus sky (no weather), LOW
  draws about half the rain and no shafts.
- **Raindrops on the lens** (game/weather.cpp, `render::DrawLensDrops`): while it rains, drops land on the lens of
  the camera following the plane as on a window pane (about 9 a second in the heaviest rain, a few in light rain,
  none in an oval around the reticle): small round beads, a little flattened below, pinned where they land; about
  one in three gathers water and, once heavy enough, runs down as a teardrop (its round head below, its tail
  tapering up, longer the faster it runs): it hesitates, lurches and speeds up with gravity, catches now and then and
  relaxes back toward a bead, jogs a little sideways, leaves a thin trail of tiny beads that fade and swallows the
  beads in its way; beads that touch run into one; up to 64 beads in all, gone a few seconds after the rain stops.
  Each is a tiny, mostly clear lens: the drop texture (`content::MakeLensDropTexture`: the bead and the teardrop, the
  scene showing through the whole drop, a darker lower edge and a faint lighter upper edge, no tint) times the frame
  seen through it upside down and shrunk, for which the sea's mirrored, blurred render of the same frame stands in
  (the drops are about ten pixels wide, so a copy of the real frame would not show), and one small glint
  on its upper side toward the sun or moon; a flash lights them up. Two draws. `LENS_DROPS` in weather.cpp turns
  them off; `make preview` draws a drop's life in `lens_drop_sequence.png`.
- **Lights** (game/lights.cpp): at dusk and night a halo on every light: the ruins' torches, the lighthouse lamp
  (and its two beams turning over the sea), the harbour town's lit windows and the wharf's lamps, the fortress's
  slits, lamps and the mooring mast's red lamp (`content::NightLightAt`, 89 lights), the planes' exhausts (by day
  too, faintly) and navigation lights, burning wrecks, rockets, and the zeppelin: her engines, fourteen amber
  gondola windows and a row of eighteen cabin windows along her keel, six floodlamps on the gondolas' roofs and
  eight on outriggers along her flanks with warm pools of light on the fabric (big soft additive sprites against the
  hull, not a lighting pass), four red and four green running lights down her flanks, a white tail light, a slow red
  beacon on her back and her searchlights' lenses; her lamps stutter more with each engine lost and die as
  she goes down. At dusk and night each supply crate carries a red strobe on its chute's apex (on the harness once
  landed): an 80 ms flash once a second with a big red halo kept at least 22 pixels big far off, lighting the canopy
  red for the moment, and a dim red lamp between flashes. A halo is sized by distance (at least a few pixels, so a far lamp is a point of
  light). All halos are one additive draw of the particle atlas's glow; the beams (the fortress's and the
  zeppelin's searchlights sweeping the sky, the lighthouse, rockets' glowing trails, lightning) one more
  (`render::DrawBeams`: tapered camera-facing ribbons with a colour at each end). At night flashes and big flames
  get a halo in the fire's own draw, the tracers' glow widens, a blast lights a wider radius, and the guns' muzzle
  flashes light the plane and what is near it (the frame's one point light).
- **The sky's reflection map** (planes' and the zeppelin's paint) is made again when the sky has changed by more
  than a little, 8 rows of one face a frame (a 48th of the whole map), so a changing sky costs little per frame.
- **Shadows:** planes and the zeppelin cast planar shadows: the mesh flattened along the sun onto the ground or sea
  below (Blend::SHADOW: blended, writing depth with GL_LESS, so overlapping triangles darken once). A plane's shadow
  off the screen is skipped, one beyond 320 m takes the silhouette mesh, and they fade out from 900 to 1200 m.
- **Explosions:** a flash that lights everything within its radius (render::SetFlash: one point light a frame in
  every program), glow, shock ring, turbulent fireball, dense dark smoke, embers, sparks, burning debris
  (game/effects.cpp).
- **Budget:** GPU model of seed 7's flight (§9, 2026-11-28): 38k triangles and 10 ms of GPU time a frame on
  average, 80k and 18 ms at the heaviest (the canyon run: terrain pixels and props); before the GPU work was cut
  78k / 17 ms on average and 164k / 34 ms at the heaviest. GPU heap about 26 MB after loading (vertices 13.4 MB,
  textures 10.2 MB: the terrain's island map and detail tiles are 2.1 MB of it), framebuffers 7 MB at 720p, 7.9 MB
  free. The
  time of day and the weather add at most about 7 draws (stars, moon, deck, rain, rain shafts, halos, beams; most
  only at night or in rain) and up to about 9k triangles (the rain's 4.8k, the stars' 2.2k, the deck's 2k).

## 6. Audio (src/audio/)

Interface: `audio/audio.h`. Everything is synthesised at start-up into 16-bit mono sample buffers (no sound files):
short bright effects at 32 kHz, the apes' calls, the kill sting and music at 22 kHz, explosions, splashes and engine
loops at 16 kHz; about 6 MB. `Init` opens the device and builds the bank on a background thread during the content
upload: the music's instruments and the title first, the menu sounds, then the rest (about 40 ms and 75 ms in all
on a PC); main.cpp calls `WaitUntilLoaded` before play. Synthesis uses no libm in its loops (table sine, decaying
phasors for modes, polynomial sin/cos/exp, SSE sqrt), and the explosions are one blast rendered once and replayed
at different speeds. The sound is a dark, brooding war: low and heavy, war drums and low brass, nothing comic, no
whistling tones (`make audio_render` searches every effect and track for held pure high tones).

**Where it plays (the APU and its DSP).** On the Xbox (`audio_xodk.cpp`, XODK's `xodk::audio::apu` and
`<xodk/audio/effects.hpp>`):
- The effects play on hardware voices: every variant of every effect gets static mono voices at start-up (one more
  than the effect may play at once, at least one per variant; 84 voices, 1100 of the driver's 2048 buffer pages),
  its buffer submitted once. Playing one is a few register writes: pitch, speaker gains (the rear speakers for
  sounds behind in matrix surround), the distance delay in the amplitude envelope's delay, the send, the start.
  Most effects send to the reverb, more when far away (the reverb falls off more slowly than the direct sound);
  the apes' calls and the radio squelch send to submix 1 instead, heard partly dry.
- The music and the engines are mixed in software (`mixer.cpp`) into two buses, each streamed through a stereo
  voice (two 32 ms buffers; the APU's callback only counts played buffers, a time-critical feeder thread mixes and
  queues them) that plays to the speakers and sends to the reverb, the music more, the engines a little. Every
  voice keeps its direct sound, so without the DSP's output everything still plays, dry.
- The DSP: the I3DL2 reverb set per scene (`SetScene`, from soundscape.cpp: a dark large hall for the title,
  briefing and results; sparse late echoes over the open sea; the jungle's short soft scatter over the island; quick
  hard reflections at the harbour; strong reflections and a long decay in the canyon, with an echo after the reverb
  there). Submix 1 (radio and calls): distortion (a driven 1.7 kHz band) and a +5 dB presence peak, a little of
  it into the reverb. Master: +2 dB at 55 Hz for the blasts' and drums' thump, then a compressor (-14 dB threshold,
  4:1, 4 ms attack, 220 ms release, +2 dB). The music's own low cut (-4 dB below 90 Hz, so the drums and drones
  leave the effects' thump its room) is a one-pole shelf in the mixer. The speaker mode is the console's (stereo,
  mono or matrix surround).
- DSP load, from the console's measured costs (88 800 cycles a frame): program 1 600, the radio's submix chain 520,
  reverb 26 000, distortion 4 700, two equalisers 4 600, compressor 1 400: 38 800 (44 %); 41 600 (47 %) with the
  canyon's echo (2 800). XODK's own estimate (`GetEffectStatistics`, from older per-effect figures) reads 25 600.
- The DSP is always on: the game has no switch for it, and the xemu rig runs with xemu's "Use DSP" on
  (`tools/xemu/run.py --no-dsp` only to diagnose). With it off the effects calls still succeed but only the voices'
  direct sound is heard, which is why no voice relies on a send: music, calls and effects still play, dry.
- Level: the APU mixes every voice 6 dB down and every mixbin 6 dB down again (XODK's headroom, with no make-up),
  which left the game 15-20 dB under the PC renders: the music sounded far away and only its brightest part (the
  horns) came through. Every voice now plays at gain 2 (+6 dB, XODK's most), the master compressor's make-up is
  +6 dB at a -20 dB threshold, and a measured 4 dB trim on top brings xemu's output to the render's level.
- Balance: the war drums drive the music. The big drums carry a mid-range body (a punch from six to three and a half
  times the head's pitch, the skin's slap near 900 Hz, the stick's crack) and are driven hard, so they hold on small
  speakers where their sub is lost; the sustained strings, choir, horns and drone sit under them. The sound check
  plays the combat and title music as stems (drums alone, tonal alone) to measure it: on the PC without the DSP the
  combat drums peak about 4 dB over the tonal instruments (6 dB in the 60-250 Hz band), the title's about 10 dB.
  The master compressor's attack is 25 ms, so it does not flatten the drums' strokes; its ratio is 3:1 from -16 dB,
  so it does not push the band down under its loudest part.
- In a fight the whole band is heard over the engines: the engines sit about 14 dB under the music (ENGINE_GAIN
  0.1), the fight's intensity never drops under 0.4 while a pirate is up (so the ENGAGED layer, with the high
  drums, toms and galloping ostinato, plays whenever there is a fight) and HEAVY comes in from 0.45. The audio logs
  one line every 2 s, `RedBaboon mix:`, with the estimated level in dB of the music, the engines, the effects, the
  calls and every music stem (each voice's gain times its sample's power), to check the balance in a real game.
- Sound check: `soundcheck=1` in autoplay.txt (`tools/xemu/run.py --autoplay --sky soundcheck=1`) plays a fixed
  sequence (audio/soundcheck.cpp: every effect in turn, then the title and the combat music) over a still title
  scene; `make audio_render` writes the same sequence as build/audio/soundcheck.wav, so a recording of the game can
  be compared band by band with the PC's render of it.
- The game thread and the feeder call the APU under one lock: the driver's voice writes are a sequence of register
  writes that another thread must not interleave.
- CPU: the mixer no longer mixes effects, and it mixes the music and the engines at 24 kHz (their samples hold
  nothing above 11 kHz) and interpolates up; on a PC a full fight costs the mixer 20.5 us per 60 Hz frame against
  26.4 before (music at full intensity 11.8, six engines 9.6; the effects it no longer mixes were 7.1).

**The parts.**
- `synth.cpp`: building blocks (band-limited oscillators, biquad/SVF filters, envelopes, Karplus-Strong strings,
  modal "struck object" synthesis, drum membranes whose pitch drops after the stroke, seamless loop cross-fades:
  power-keeping for noise, linear for periodic notes).
- `sfx.cpp`: the effects, 1-8 variants each (never the same twice in a row, pitch jitter): the gun (a heavy machine
  gun's report: a burst of low noise whose lowpass closes in 40 ms over a body thump and a sub kick, the round's crack,
  bolt and belt), rocket (igniter crack and bang, then a roar of rumble, turbulent band and crackle that darkens as it
  flies off), bullet hits (all noise, no pitched ring, over in about 100 ms: a snap with a randomly tilted top, a ragged
  tear of the skin, a dull thwack of the round going through, a gritty rattle of fragments; eight variants each with its
  own spectrum, two of them glancing off with a short dry zip), the player's plane hit (a round tearing through, bent
  metal, a low thump felt through the airframe), explosions (shock crack, a boom falling below 50 Hz, a 55-24 Hz sub
  punch, a roaring body, a long rolling tail, debris falling for two seconds), the zeppelin's long blast, splash (a
  patter of water falling back), an ammunition box and cocking lever for pickups, one deep toll of a bronze bell for
  rings, stunt swoosh, a cockpit buzzer, overheat hiss + clank, the canopy splitting, engine sputter, radio key click
  and static, cockpit crunch, typewriter-like menu clacks, and the kill sting, a low-brass D minor hit over timpani;
  thunder (a crack of broadband noise with aftershocks, then a rumble rolling in three to six surges over a deep low;
  only noise and gentle lowpasses, nothing resonant that could ping; two variants, played with the flash, lower for a
  far strike, with a big reverb send).
- Nothing in the effects rings with a pitch above about 800 Hz: debris, fragments, rattles, clacks and knocks are
  noise (grains of wide-band grit, one-pole-filtered noise thuds), never struck modes or resonant pings, so a patter
  of them cannot plink. `make audio_render` lists any short tonal blip (a narrow peak above 1 kHz held 20-300 ms)
  in every effect, track and scene, as well as long whistles.
- The rain: a looping engine type (`EngineType::RAIN`, its light and heavy 4 s layers cross-faded by the rain's
  amount) set at the listener, with no pan or Doppler, through the engine bus's reverb send. Each layer: a dense
  wash (noise from about 300 Hz to 5 kHz whose level and brightness swell and ebb as gusts pass, 6-7 dB over the
  loop), drops ticking on the airframe and canopy (250 a second in light rain, over 1300 in a downpour: noise
  grains of 2-9 ms through gentle one-pole filters of varied colour and level, never a resonant filter), heavier
  splats and runs of drops, and the low roar of rain on the sea and jungle below; the airflow over the canopy (the
  rushing-air loop) rises with the plane's speed.
- The apes' calls are formant voices of animals under stress: a sawtooth glottal source whose periods vary in
  length and strength and alternate (the rasp and growl of a strained throat), turbulence, four formants in a tract
  scaled to the animal, pitch contours, saturation with effort, a chest resonance, the gorillas' darker than Red's.
  Red, the baboon: the two-phase "wahoo" bark, threat barks, hard grunts, a short roar (MONKEY_CHEER: a kill, the
  mission's start); pained barks, a knocked-out grunt, a snarl, a strained cry (MONKEY_HURT); a raw scream that
  breaks and falls (BABOON_DOWN). The gorilla pirates: a hoot series climbing into a roar over speeding chest beats,
  chest beats into a roar, a deep roar, a growl bursting into a bark (ENEMY_TAUNT: waves engaging, the aces, the
  zeppelin); grunts and a snort (GORILLA_HURT); a roar of rage breaking into a scream, a roar falling away
  (GORILLA_DOWN). They are rationed (`audio.cpp`): never two at once, one start every 2.5 s at most, none while a
  radio line is on (`HoldCalls`); the game adds its own chance (15 % of hits on a pirate, 55 % of pirates going
  down).
- Engines: both radials. The pirates' worn 9-cylinder (45 Hz firing) is lumpy and gritty: uneven cylinders,
  timing scatter, misfires, valve clatter, backfire pops; the hero's twin-row 14-cylinder (70 Hz) is smooth and
  heavy. Idle and full-throttle loops cross-faded by throttle, pitch 0.8-1.35x, the supercharger's blower roar (a
  noise band with a weak rough impeller tone, not a whine) with boost, Doppler, distance lowpass, a wind "whoosh"
  for fly-bys within 45 m. Only the 6 loudest engines play.
- `music.cpp`: a low, heavy orchestra: cellos and basses (slow bow for pads and lines, spiccato for the
  ostinatos), low horns, trombones and tuba, a low male choir on "oh" (six singers through the vowel's formants),
  a sub drone, as detuned sawtooth sections with filter envelopes, a scoop and a bite, levelled so they do not
  beat; and war percussion: big barrel drums (a deep head with its pitch drop, the shell's ring, the air it pushes,
  driven), smaller high drums, a frame drum, a pitched log drum, a war tom, a deep field snare with slack snares, a
  sub boom (70 to 27 Hz), a struck iron plate (low inharmonic modes under a lowpass), a tam-tam, a noise riser, and
  the braam (massed low brass on the root, octave and twelfth, its filter tearing open and closing, driven hard). No
  trumpets, no high melodies. The tracks are in a compact note notation with chord symbols (including clusters with
  a minor second); chord layers, ostinatos and drum patterns are generated from the chords. Harmony: D minor with
  the Phrygian E-flat, tritone moves to A-flat, pedal drones under the clusters.
  - TITLE (62 bpm, brooding): the drone, the iron plate and a riser; the choir over a heartbeat on the big drum;
    the low horns' motto over the cellos and a slow pulse; then the motto in the low brass, the battery and braams.
  - BRIEFING (80 bpm, tense): log drums ticking like a clock over a staccato pulse, the drone and the choir; the
    horns climb a step at a time.
  - COMBAT (124 bpm) and BOSS (96 bpm, three-three-two) are written in three layers that follow the fight's
    intensity (`SetCombatIntensity`, set every step by soundscape.cpp from the pirates near the player, those on his
    tail, hits taken, his guns and the zeppelin): BASE (the drone, a pad, a pulse, the big drums, soft log drums)
    always; ENGAGED (a galloping three-three-two ostinato, toms and frame drums, the horns' riff) from intensity
    0.15-0.45; HEAVY (the riff in the low brass an octave down, the choir, braams, booms, the snare) from 0.55-0.85.
    The mixer fades a layer in over 1.5 s and out over 4 s, and starts no notes of a silent layer.
  - VICTORY (58 bpm, no triumph): the horns sink over the choir and the low brass, slow strokes of the big drum,
    an open fifth on D rings out; the title theme follows under the results. DEFEAT (54 bpm): the cellos fall over
    the choir and the drone; a boom, the iron plate, the tam-tam.
- `mixer.cpp`: three 16-bit stereo buses at 48 kHz (music, effects, radio; the device decides where each goes):
  24 effect voices with priority stealing (used where the device has no voices of its own: on a PC, and for the
  menu sounds before the bank is built), 32 engine slots, 48 music voices from a sample-accurate sequencer with two
  slots for cross-fades and the three layers, music ducking, a limiter and a soft clip on each bus. The music and
  engines are mixed at half the rate and interpolated up. Integer per-sample mixing.
- `audio.cpp`: the game-thread side (3D gain, pan, distance lowpass, distance/340 m/s delay for explosions,
  Doppler, the reverb and radio sends, the calls' ration, the scenes' reverbs). It never blocks: effects go to the
  device's voices or through a bounded lock-free queue to the mixer, everything else through atomics.
- Mix: engines and fight music sit low (engine -5 dB, combat/boss music -5 dB), boost adds +3 dB and the blower;
  explosions carry a crack over the boom and a sub punch; KILL_STING on kills; ZEPPELIN_DEATH (8 s: three blasts, a
  huge splash, 30-60 Hz rumble, creaking metal) is the loudest sound; kills, blasts and radio calls duck the music
  6 dB. Nothing is ever cut: every voice fades over at least 40 ms, a one-shot's last chord rings out over 2.5 s, a
  removed or silenced engine over 0.6 s; a new track fades in over 0.3 s (0.8 s after VICTORY) while the old one
  fades out; on a screen change (results, pause, title, restart) the game calls `FadeOutEffects` (0.6 s).
- Music flow: the title theme from the loading screen on; BRIEFING when the player presses Start (back to the title
  theme with B); COMBAT from the mission's start, BOSS with the zeppelin; VICTORY plays out, then the title theme
  follows under the results (`SetMusicNext`).
- The zeppelin's death: `EngineType::ZEPPELIN_FALL` is a looped sound bed (fire, sputtering engines, groans, then
  rushing air and a deep howl of wind through the frame), driven like an engine with throttle = progress of the
  fall and heard from far away; `Sfx::ZEPPELIN_DEATH` on impact.
- Sound is checked on the host: `make audio_render` writes WAV files of every effect, a montage of the effects,
  the calls alone, each music state (the fights' intensity rising and falling) and battle scenes to `build/audio/`,
  through a model of the DSP chain (tests/host/host_audio.cpp: the same scene reverbs as a feedback delay network,
  the equalisers, the radio's distortion, the compressor), with levels, the whistle search and the mixer's cost by
  part; `make audio_game` runs the game's audio through a whole mission.

## 7. Content (src/content/)

Interface: `content/content.h`. All meshes and textures are generated by code at start-up, with fixed seeds.
- The Captain's fighter: a heavy low-wing radial-engine fighter (11.2 m span) in weathered dark crimson with bone
  markings, finned cylinders behind the cowl ring, exhaust stacks, a 3-blade twisted propeller, spatted gear,
  bracing wires, guns; a scarred baboon aviator in leather helmet and goggles. Three levels of detail (about 8.8k,
  1.7k and 0.3k triangles).
- Pirate fighters: staggered biplanes with a ring-cowled bare radial, rust and gunmetal with crude war paint and
  patch plates; the aces near-black plum with oxblood paint and twin fins; gorilla aviators.
- Materials: 512 x 512 albedo and normal + gloss maps per livery (panel seams, rivets, fabric ribs, dents), a tiling
  damage map (soot, scorched paint, torn metal, in the order it appears).
- The zeppelin Silverback: a dark rigid war airship, soot-grey and oxblood fabric sagging over a 24-sided frame,
  riveted iron gondolas, turrets, four engine pods, banners and searchlights.
- The island (height field, 257 x 257 samples over 8 km, 8 x 8 tiles): dark jungle canopy, clearings, sand and surf,
  sedimentary canyon walls with scree, volcanic ash and basalt; ancient ape ruins (stepped temples, colossal idols in
  the canyon river, rock-cut cave fronts with torches), a weathered harbour town, an iron pirate fortress, palms and
  jungle trees; torch and mist points for the effects.
- Terrain material (render::DrawTerrain, lit per pixel by the environment's sun or moon, so it follows the time of
  day): the vertex colours are the albedo (dry yellow-green to wet dark green clearings with bare earth, canopy,
  sand, grey rock with ochre stains running down and moss on its ledges, ash, basalt). An island map (1024 x 1024
  over the 8 km, 7.8 m a texel) holds the world-space normal of the height field with relief finer than the mesh
  (canopy crowns, hummocks, gullies, faint ledges, lava ridges, and on cliffs blocks some 30 m across, each face
  turned its own way, with dark cracks between) shortened by the sky's occlusion (canyon floors, gullies, hollows),
  and where the ground is rock. Two detail tiles add normal and luminance close up: the ground (32 m: grass tufts,
  bare earth, pebbles, cracks) from above, turned off the axes; the rock (32 m across, 64 m up: angular blocks with
  their own tilt split by deep joints, chipped facets, faulted faint beds, streaks) from the side, projected along x
  and along z and blended by the face's direction, so walls are not smeared. Steep faces' vertices are pushed in and
  out by up to 4.5 m, so cliffs break into facets with a ragged outline.
- Textures: liveries and their maps, the terrain's island map and detail tiles, sea and wave normals, foam,
  particles (smoke, fire, sparks, flash, embers, debris), cumulus, cirrus, wisps, HUD atlas.
- `tools/preview` renders meshes and textures to PNG on the host so they can be checked without the Xbox
  (`make preview`: `build/preview/`). `PREVIEW_ONLY=terrain` draws the terrain views of `terrainviews=1` with the
  terrain's combiner arithmetic done per pixel in floating point (`level_terrain_*.png`), and the island map shaded
  (`tex_terrain_island_lit.png`, `..._low_sun.png`) and the detail tiles lit (`tex_terrain_*_lit.png`).

## 8. Game (src/game/, src/platform/, src/main.cpp)

- `main.cpp`: start-up (video, SDL, audio, content upload), the fixed-step loop, state machine (title, briefing,
  playing, paused, results).
- Flight model (`flight.cpp`): arcade. Speed 45-140 m/s (cruise 75, boost 120). Turn rate depends on speed (best
  around 70 m/s). Gravity trades speed in climbs and dives (energy), no real stall: below 45 m/s the nose drops.
  Automatic wing levelling when the stick is released. Stunts are scripted manoeuvres blended in.
- AI (`ai.cpp`): states Patrol, Attack (lead pursuit with aim error by skill), Evade (break turn / barrel roll when
  shot at or when the player is on its tail), Extend (fly away to gain distance), Avoid ground. Re-evaluates
  targets every few seconds; enemies sometimes attack the harbour instead of the player (wave 1).
- Autopilot (`autopilot.cpp`): the attract demo's and autoplay's pilot, giving pad input. It also goes after supply
  crates, so a demo shows the chutes and the pickups: a crate still 40 m or more over the ground, within 700 m and
  70 deg of the nose (95 deg once after it), nearer than its target by a fifth, with no pirate within 300 m (200 m
  once after it) and nothing on its tail, and not on the ring course; it lets go of one inside its turning circle
  (closer than 180 m and over 50 deg off) and, after 15 s on crates without taking one, leaves them be for 20 s.
  While the zeppelin comes in it stocks up from the supply drop: any crate within 1500 m, any way. On the fixed seed
  it takes 10-18 crates a mission (none before) and at least two of the supply drop's at every difficulty.
- Weapons (`weapons.cpp`): bullets are simulated points (speed 600 m/s + plane velocity, life 1.5 s) drawn as
  streaks; ray-sphere hits against planes (and engines/turrets); rockets with mild homing; flak bursts from the
  zeppelin turrets.
- Damage: health per plane; smoke below 50 %, fire below 25 %, explosion + debris at 0; hit flash; collisions
  with ground, sea and the zeppelin hull destroy the plane.
- Camera (`camera.cpp`): smooth chase camera with lag and a little shake on hits/boost; target view; look back;
  cinematic cameras for intro and victory.
- HUD (`hud.cpp`): health bar, boost meter, gun heat, rocket count, score, lives, a radar circle (top right;
  enemies, the rings, the zeppelin and green supply crates), target bracket with its health bar and a lead reticle, an arrow toward an off-screen target, objective line,
  radio messages with a portrait icon, hit markers, red screen flash on damage, low-health warning.
- Menus: title screen (logo over a slow fly-by of the island), pause, results, defeat, options (difficulty,
  resolution, effects, invert, volumes). The options are saved in the "Settings" save as `settings.bin`
  (`platform/settings_file.cpp`): "RBS1", the layout (4), then a byte per setting; a layout 3 file (from before the
  difficulty) still reads, as MEDIUM.
- The loading screen's status band (`loading_screen.cpp`): across the bottom, 84 % of the screen's width and
  centred, its foot 7.5 % of the height above the bottom edge (inside a TV's safe area). A dark strip (66 %, its ends
  fading out, brass hairlines along it) keeps it readable over the flickering portrait; on it the typewriter's status
  line ("SURVEYING ISLA PLATANO") in bone at font scale 2 (1.5 times the old line) with a blinking oxblood cursor, the
  percentage in oxblood at the right end, and under them a 12-unit progress bar the band's width: an oxblood fill
  with a lighter top edge on a near-black track in a brass frame, ticked every tenth, a bone notch at its head. The
  survey map grows down to the strip, which may cover the open sea at its foot (at most a tenth of its side): 404
  units square at 16:9, 333 at 4:3 (where the width limits it). At 4:3 the chapter card narrows to the title
  column (270 units) and its title's scale with it, so it stays on the screen and off the map.
- The loading screen's portrait (`intro_screen.cpp`, `content/portrait.cpp`, `tools/portrait/`): Captain Red Baboon,
  a dark head-and-shoulders portrait, faint over the whole loading screen (paper, survey map and all) as if a
  television on the fritz were bleeding through the reel; the title, the chapter card and the status band are drawn
  over it. The title screen and the menus do not show it.
  - The picture is made at build time by a host program, `tools/portrait/` (the Makefile runs it into
    `build/xodk/gen/portrait_data.h`, about 5 s on 16 cores, only when it or its source changes). With an image of
    your own at `assets/portrait.png` (README.md, "Your own portrait") it uses that: its middle square, scaled to
    512 x 512, its alpha (or, without one, its near-black background keyed out) as the matte. Otherwise it paints its
    own (`painting.cpp`): the Captain as a mandrill, face on, sculpted as a relief, every feature a height toward the
    viewer: the heavy brow shelf pressed down in a glare over close-set, deep-set amber eyes; the long muzzle
    foreshortened toward the viewer and wrinkled up in a snarl, its red stripe down the middle to the two-lobed red nose
    with big slanting
    nostrils, and on each side the swollen blue-white cheek ridges with deep grooves along them; dark skin with
    furrows across the forehead and between the brows, wrinkles under the eyes, folds down the muzzle's sides; a low
    growl, the jaws barely apart and the upper lip drawn up off the gum line over the long upper canines and the front
    teeth (each tooth its own rounded, yellowed shape), the lower teeth between them; the white whisker fringe, the dark olive-grey mane, the golden beard; the leather flying helmet with
    its seams, ear flaps and brass goggles pushed up; the jacket's shoulders and sheepskin collar, the red scarf
    knotted at the throat; scars across the brow and cheek and through the lip, a notch out of the ear. It is lit
    like a sculpture: normals from the heights, a cool key from above the front falling off as a spot on the face,
    shadows cast across the relief, occlusion from how deep each point lies, a red glow of light scattered in the
    skin near the shadow's edge, a catch-light in each eye; then about 290 000 hair strokes in three coats (mane,
    fringe, beard, fleece), and a grade: dark, desaturated, the red of the nose and scarf and the blue of the ridges
    kept. `PORTRAIT_CLAY=1` and `PORTRAIT_MATERIALS=1` in the environment paint the forms in grey or the materials in
    flat colours, for checking.
  - The header holds luma at 512 x 512, chroma and the sitter's soft-edged matte at 256 x 256 (448 KB in the XBE).
    `PrepareLoadingScreen` makes the textures before the loading starts (`MakePortraitTexture` takes about 6 ms on the
    console): the portrait as DXT5 with the matte in its alpha (256 KB), the snow (DXT1, 32 KB) and the scanlines;
    `ReleaseIntroArt` gives them back after the loading screen's last frame (`render::DestroyTexture`).
  - The broken set (`content::TvSignalAt`, the same sequence every time), timed from the end of the film leader:
    1.3 s of static while it tunes in, then clear spells of 1 to 2.6 s (light snow, jitter, now and then one band
    tearing for a frame) broken by bursts of tearing with a red-cyan bleed and heavy snow, drop-outs to snow or a dim
    black, and the picture rolling through once. Drawn in the overlay over the map and under the text: the picture,
    1.3 times the screen's height across the middle of the screen, in 40 alpha-blended bands at about 40 % (a sepia
    print; in a bleed a red and a cyan copy pulled apart), a dark bar drifting down, snow and faint scanlines over the
    whole screen. It fades with the reel's title card and dissolves with it into the island.
  - `make preview` (`PREVIEW_ONLY=intro`) writes the painting, its R5G6B5-dithered version and 24 frames of the
    portrait over a stand-in loading screen with a contact sheet (`intro_*.png`), simulated in software as the game
    draws them.

## 9. Build and test

- `make` builds `build/RedBaboon/default.xbe`; README.md lists every target. Everything a build writes goes under
  `build/`.
- `tools/xemu/screenshots.sh BIN_DIR OUT_DIR [WAIT] [SHOTS] [INTERVAL] [PAD_SCRIPT]` boots it in xemu on OXOS,
  takes screenshots, saves the serial log (DbgPrint) and stops; a lock makes concurrent runs take turns
  (docs/xemu.md). `make hardware` runs it on a real console (docs/hardware.md).
- Autoplay: a file `autoplay.txt` next to `default.xbe` (D:\) starts the autopilot instead of the title. Its lines
  are `key=value` (`#` starts a comment, unknown keys are ignored):

  | Line | Mission seed |
  |---|---|
  | none, or an empty file | the clock, new for every mission (as in normal play) |
  | `seed=fixed` | `5eed1234`: the same mission every run (test recordings) |
  | `seed=0x1234ABCD` or `seed=305441741` | that seed |
  | `weather=storm` | that weather for the whole mission: clear, scattered, broken, overcast, rain, storm, mist |
  | `time=90` | the time of day the mission starts at, in percent (22 golden hour, 42 sunset, 58 dusk, 76 night) |
  | `timelapse=110` | the time of day runs from its start to deep night in that many seconds, whatever the fight |
  | `view=sunset`, `view=moon`, `view=zeppelin` | a still camera toward the setting sun or the rising moon, or one beside the zeppelin once she is out; no HUD |
  | `difficulty=easy`, `medium` or `hard` | that difficulty (§2); without it autoplay and the attract demo fly HARD |
  | `terrainviews=1` | twelve still views of the ground and the water in turn, 6 s each (game/terrain_views.cpp: jungle, canyon wall close and with a low sun, canyon from mid-distance, volcano, an open plain with a low sun and without, the harbour shore, the shore toward a low sun, high altitude, the harbour from the bay, open sea); no HUD; each logged as `terrain view N NAME` |
  | `scenes=100,320` and `hold=600` | plays to each of these seconds of the mission and holds the picture there for that many seconds (12), for measuring and screenshots of the same frame |
  | `swap=60` | during a hold, turns the occlusion (or `trial=`) on and off every that many seconds, logged as `swap: on/off` |
  | `occlusion=0` | draws what the island hides too |
  | `trial=N` | a change being tried (render::SetTrial): 1 leaves the bloom out |

  Each mission logs its `seed XXXXXXXX` and its weather on the serial port.
- `make trace` builds a trace build, `build/RedBaboonTrace/default.xbe` (its objects in `build/xodk_trace/`;
  `TRACE=1` with `iso` or `xemu` does the same): its first line says `(trace build)`, it logs XODK's frame statistics
  (§5), and everything it prints to the debug output also goes to `log.txt` in its folder of saves
  (`E:\UDATA\<title ID>\log.txt`, beside the dashboard's saves but not one itself; the latest run, up to 4 MB (about three hours of autoplay),
  flushed after each line, made anew at each start, so it never takes more of the disk), to fetch over FTP after a run
  on a console with no debugger attached. A release build (`make`) writes no file and keeps no frame statistics.
- `make profile_build` builds `build/RedBaboonProfile/default.xbe`, for XODK's profiler (`xodk profile capture`): the
  frame statistics of a trace build, and no file written on the console.
- Play-testing (XODK's `xodk pad`): the game prints `RedBaboon: ready, on the ... screen` once it reads the controller
  after the loading reel, and `RedBaboon: screen: NAME` at each screen change, so a script can wait for them
  (`xodk log --until "RedBaboon: ready"`).
- `make gpu_model [ARGS=...]` plays the autoplay mission on the host through the real renderer over a model of the
  NV2A's GL (tools/gpu_model): triangles in and out of view, back-facing and tiny, indices, vertices through the
  post-transform cache, vertex program length, pixels shaded and passed, and the GPU ms each stage costs (vertex
  units at 233 MHz, four pixel pipelines whose clocks per pixel are set by the textures and combiner stages, memory
  bandwidth), averaged and for the heaviest frame. ARGS: `--seed N`, `--sky KEY=VALUE` (autoplay.txt lines:
  `weather=storm`, `time=90`, `terrainviews=1`), `--every N`, `--from S`, `--seconds S`, `--csv FILE`. Before the cuts
  its heaviest frame came close to the 1.6's heaviest stage times (props 11.9 ms against 12.9, terrain 9.0 against
  8.8, reflection 4.5 against 5.6, sea 3.3 against 3.8); it is a guide, not a measurement.
- `make test` builds and runs the host tests (flight model, headless mission simulation, supply crates, seed parser,
  difficulty levels, settings file, what the island hides)
  with the null renderer and null audio device; `make preview` and `make audio_render` export the content and the
  sound for checking by eye and ear.
- C++ style: docs/cpp_style.md.
