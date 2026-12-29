// Procedural content: every mesh and texture of the game is generated at start-up from code (no art files).
// Platform independent, so meshes and textures can be previewed on the host (tools/preview). docs/design.md §7.
//
// Which texture goes with which mesh (and how to blend) is listed in each section. All meshes are counter-clockwise
// from outside and can be drawn with back-face culling (double-sided parts carry both faces).
#pragma once

#include "core/geometry.h"
#include "core/vmath.h"

namespace content {

// --- Planes. Each plane is built nose toward -Z, centre of mass at the origin, in metres.
// The player's plane: a heavy low-wing fighter, wingspan 11.2 m, length 9.5 m: a nine-cylinder radial in a closed
// cowling, fixed spatted gear, wire bracing, an open cockpit with a framed windscreen. The pirates fly a staggered
// biplane (a Townend ring over a bare radial, struts, wires, V-strut gear) built 115 % larger (wingspan ~12.9 m) so it
// reads at range; the aces' version has twin fins on the tailplane tips.
// Materials: MakePlaneTexture(livery) (albedo), MakePlaneNormalMap(livery) (normal + gloss, same UVs) and
// MakeDamageTexture() (sampled with the same UVs); OPAQUE. Every triangle has proper UVs for tangents.

enum class Livery {
    PLAYER_RED,      // Captain Red Baboon: weathered dark crimson and oxblood, bone trim, the ape-made crest
    PIRATE_GREEN,    // sky pirate fighters: crude gunmetal and rust, olive war paint, riveted patch plates
    PIRATE_PURPLE,   // pirate aces: near-black plum, oxblood war paint, twin fins
};

// Levels of detail: lod 0 is the full plane (5000-9000 triangles), lod 1 the mid distance (~1500), lod 2 the
// silhouette (~300). Each includes fuselage, wings, tail, cowling, gear and (lods 0-1) the pilot; no propeller.
constexpr int PLANE_LODS = 3;
MeshData MakePlane(Livery livery, int lod);
// The same as MakePlane(livery, 0).
MeshData MakePlane(Livery livery);
// Windscreen glass (both faces), drawn after the plane with Blend::ALPHA and the plane texture (its alpha ~0.35).
MeshData MakeCanopyGlass(Livery livery);
// Point (in plane-local metres) where the propeller hub sits: the player's plane, and per livery.
Vec3 PropellerHub();
Vec3 PropellerHub(Livery livery);
// Propeller blades and spinner (spinning, drawn rotated around Z at PropellerHub), centred on the origin.
// The player's has 3 metal blades of radius 1.4 m; MakePropeller(livery) gives the pirates' 2-blade 1.6 m propeller.
// Texture: the plane's own textures, OPAQUE.
MeshData MakePropeller();
MeshData MakePropeller(Livery livery);
// Translucent disc drawn instead of the blades at high rpm (motion blur): MakePropellerTexture, Blend::ALPHA,
// no culling needed (both faces are in the mesh). Radius matches MakePropeller(livery).
MeshData MakePropellerDisc();
MeshData MakePropellerDisc(Livery livery);
// Gun muzzle points (plane-local), two guns: index 0 left (-X), 1 right. The player's are in the wings, the
// pirates' in the gun pods under their lower wings.
Vec3 GunMuzzle(int index);
Vec3 GunMuzzle(Livery livery, int index);
// Exhaust outlets (plane-local), for exhaust smoke and heat shimmer, and the direction the gas leaves them (unit,
// plane-local; add the airflow).
int ExhaustCount(Livery livery);
Vec3 ExhaustPoint(Livery livery, int index);
Vec3 ExhaustDirection(Livery livery);

// The pilot's red scarf (player plane only): a ribbon of ScarfSegmentCount() segments trailing back (+Z) from
// ScarfAnchor() (plane-local). MakeScarf() is the whole ribbon at rest, already placed in plane-local space.
// For a flutter, draw MakeScarfSegment(i) instead: segment i has its pivot at its local origin (its front edge) and
// extends ScarfSegmentLength() along +Z; chain them from the anchor, each rotated a little (sine wave) relative to
// the previous one. Texture: MakePlaneTexture(PLAYER_RED), OPAQUE (both faces are in the mesh).
int ScarfSegmentCount();
float ScarfSegmentLength();
Vec3 ScarfAnchor();
MeshData MakeScarf();
MeshData MakeScarfSegment(int index);

// --- Zeppelin boss "the Silverback": 180 m long, hull radius 21 m, nose toward -Z, centre at the origin. A rigid war
// airship: dark doped fabric over a 24-sided girder frame, riveted iron gondolas, armoured turrets, four engine pods.
// Every zeppelin mesh uses MakeZeppelinTexture + MakeZeppelinNormalMap, OPAQUE; every triangle has proper UVs.

// The whole airship, intact: hull, fins, gondolas, sponsons, engine struts, banners, searchlights (no engine pods,
// no turrets).
MeshData MakeZeppelin();
// The same without the hull skin: fins, gondola and struts. Draw it with the hull sections that are still there.
MeshData MakeZeppelinBody();
// The hull skin cut into sections from nose to tail, so burnt sections can be hidden to show the frame.
int ZeppelinHullSectionCount();
MeshData MakeZeppelinHullSection(int index);
Vec3 ZeppelinHullSectionCenter(int index);
// The girder skeleton inside the hull (rings and stringers), for the burning-apart sequence.
MeshData MakeZeppelinFrame();
// Turret on a flank sponson (yaws around +Y), twin barrels pointing -Z, pivot at the origin; ~5 m across.
MeshData MakeTurret();
// Local positions of the turrets and the four engine pods (the targets that bring it down).
int ZeppelinTurretCount();
Vec3 ZeppelinTurret(int index);
int ZeppelinEngineCount();
Vec3 ZeppelinEngine(int index);
// An engine pod (nacelle with a pusher propeller at +Z), centred on the origin, 14 m long, radius 3 m.
MeshData MakeZeppelinEngine();
// Searchlights (part of MakeZeppelinBody): the lens centres (hull-local) and the unit directions they shine in, for
// light cones and glare sprites. Two in the control gondola's bow, one under the tail.
int ZeppelinSearchlightCount();
Vec3 ZeppelinSearchlight(int index);
Vec3 ZeppelinSearchlightDirection(int index);

// --- Weapons and pickups ("banana" is only the weapons' name). Texture: MakePropsTexture (swatches tinted by vertex
// colours, its planks), OPAQUE. Nose toward -Z.

MeshData MakeBanana();       // the "banana" guns' round: a copper slug with a glowing tracer base, 0.55 m (enlarged to
                             // read; mostly drawn as a streak)
MeshData MakeBananaRocket(); // a 1930s finned rocket: warhead, motor tube, four fins on a ring, nozzle at +Z; 1.5 m
MeshData MakeCrate();        // a wooden supply crate with iron corners, rope handles and stencils, 2 m
// The crate's parachute: a canopy of bone and oxblood gores, its rim CRATE_CHUTE_HEIGHT above the origin, where the
// shroud lines meet (put the origin on the crate's top). Both sides of the canopy show: draw it without culling.
constexpr float CRATE_CHUTE_RADIUS = 3.4f;
constexpr float CRATE_CHUTE_HEIGHT = 5.5f;
MeshData MakeCrateChute();
MeshData MakeRing();         // a stunt ring, radius 15 m, tube radius 1 m, red/yellow/cream bands; axis along Z

// --- Terrain: the island of the level. Height field over [-SIZE/2, SIZE/2] in X and Z (north is -Z, east +X).
// Tiles: vertex colours are the ground's albedo (not lit: the renderer lights the terrain per pixel, render::
// DrawTerrain) with the jungle weight in alpha; their UVs (world position / 400 m, along the wall on steep ground) are
// not used by the terrain's material, which takes its coordinates from the position. Textures: MakeTerrainIslandMap,
// MakeTerrainGroundDetail and MakeTerrainRockDetail, see Textures. OPAQUE.

struct Terrain {
    float size = 0.0f;        // world extent in metres
    int resolution = 0;       // samples per side
    std::vector<float> heights;

    // Height at a world position (bilinear). Below 0 is under the sea.
    float HeightAt(float x, float z) const;
    // Unit surface normal at a world position.
    Vec3 NormalAt(float x, float z) const;
};

// The farthest a tile's vertex stands aside of its place in the height field (steep faces only), in metres.
constexpr float TERRAIN_CLIFF_PUSH = 4.5f;

const Terrain& BuildTerrain();
// The terrain as several meshes (tiles), so the renderer can draw what the camera sees.
int TerrainTileCount();
MeshData MakeTerrainTile(int index);
// World-space bounding sphere of each tile (for culling).
Vec3 TerrainTileCenter(int index);
float TerrainTileRadius(int index);

// Sea at y = 0 covering the map and far beyond (fine grid near the island, coarse far away). UVs tile the water
// texture every 32 m; vertex colours (deep, mid, lagoon) and alpha come from the (smoothed) depth below. The mesh
// ends with the shore foam: a strip 11 m wide along the smoothed coastline, 0.12 m above the water, white fading out
// to sea (drawn after the water, same material). MakeSeaTexture, Blend::ALPHA.
MeshData MakeSea();

// Stunt rings along the canyon (game: +250 points each): centre and rotation (the ring's axis, local Z, runs along
// the canyon, west to east).
int RingCount();
Vec3 RingPosition(int index);
Quat RingRotation(int index);
// Landmarks: the harbour bay (sea level, centre of the bay), the pirate rock tower's top deck, the volcano's crater
// (centre of the lava, for the smoke plume) and the lighthouse lamp (for a glow sprite; the lighthouse stands at
// the end of a stone mole in the bay's mouth).
Vec3 HarbourPosition();
Vec3 PirateBasePosition();
Vec3 VolcanoCraterPosition();
Vec3 LighthouseLampPosition();
// The middle of the harbour village (ground level, 60 m in from the waterfront). For the intro: start behind it,
// looking out over the roofs, the wharf, the steamer and the pier toward the mole and the lighthouse.
Vec3 HarbourVillagePosition();
// The boss's arrival shot: a camera on the island side of the tower looking up at the keep, and a path for the
// zeppelin (4 points, nose along the path, at the mast's height) that starts hidden behind the tower, slides out
// past its side and heads on toward the volcano; about 1.2 km, so cover the first two points in the 2 s cut.
void PirateTowerShot(Vec3& eye, Vec3& target);
int ZeppelinEmergePathCount();
Vec3 ZeppelinEmergePathPoint(int index);
// The middle of the wharf's deck. A good intro opening: eye = wharf + (-110, 30, -10) looking at wharf + (80, -5, 35)
// (east along the waterfront: the village fills the lower left third, the wharf, cranes and steamer the middle).
Vec3 HarbourWharfPosition();
// The natural rock arch over the canyon (between rings 4 and 5): the centre of the opening under it. The opening
// spans the canyon (about 200 m wide) from the river (y -8) up to the arch's underside at about y 100.
Vec3 CanyonArchPosition();

// Lights that show at dusk and at night (game/lights.cpp draws a glow for each): the harbour town's lit windows and
// lamps, the wharf's lamps, the lighthouse keeper's cottage, the pirate fortress's lamps and its mooring mast's red
// lamp. World positions, an ARGB colour and the glow's size in metres.
struct NightLight {
    Vec3 position;
    uint32_t color;
    float size;
};
int NightLightCount();
NightLight NightLightAt(int index);
// The fortress's four searchlights on its battlements: the lamps (world) and the way each faces (unit, level).
constexpr int FORTRESS_SEARCHLIGHTS = 4;
Vec3 FortressSearchlight(int index);
Vec3 FortressSearchlightFacing(int index);

// Fire points of the ruins (torches beside temple and cave doors, braziers before the canyon's ape idols), in world
// space: the centre of each flame. For fire billboards (particle frames 4-7, about 1.2 m, flickering), a glow
// (frame 11) and a warm point light within ~40 m. About 30.
int TorchCount();
Vec3 TorchPosition(int index);
// Points where mist rises (over the canyon river, from jungle hollows and around the temples), world space at the
// level the mist starts. For slow, large, pale smoke puffs or cloud wisps drifting up and fading (about 20 points).
int MistSourceCount();
Vec3 MistSource(int index);

// Level props, positioned in world space already: jungle trees, the harbour town, rocks, the lighthouse, docks,
// boats, the canyon's rock beds and arch, the ruins (temples, ape idols, rock-cut cave fronts, walls, colonnades)
// and the pirate base. MakePropsTexture (512x512), Blend::ALPHA_TEST (foliage, creepers and banners are cut-outs;
// everything else is opaque), back-face culling on. Split into groups on a grid over the map, for culling.
int PropGroupCount();
MeshData MakePropGroup(int index);
Vec3 PropGroupCenter(int index);
float PropGroupRadius(int index);
// A group's props in layers, so the game draws each at the distances it shows at (docs/design.md §7): small props
// (banana plants, washing, boats), medium ones (houses, walls, colonnades, the ship, small rocks), the jungle trees'
// trunks and crowns, and the landmarks (temples, idols, caves, the fortress, the lighthouse, the arch, the wharf, the
// mole, big rocks); MEDIUM_FAR and LANDMARKS_FAR are their distant versions: tiled faces in tiles four times larger,
// curves with half their segments, temple stairs in fewer steps, pieces under 2.5 m across or thinner than 2.5 m
// (area over length: beams, poles, lattices) left out. Together SMALL, MEDIUM, TRUNKS, CROWNS and LANDMARKS are
// MakePropGroup.
enum class PropLayer {
    SMALL,
    MEDIUM,
    MEDIUM_FAR,
    TRUNKS,
    CROWNS,
    LANDMARKS,
    LANDMARKS_FAR,
    COUNT,
};
MeshData MakePropLayer(int index, PropLayer layer);

// Palms (review 4 §2), in clusters of 4-12. Up close (within ~150 m) draw a cluster's mesh: MakePalmCluster, the
// props texture, ALPHA_TEST, baked light like the prop groups. Farther out draw each palm as one camera-facing
// billboard: MakePalmImpostorTexture (1 x 1 atlas, ALPHA_TEST), centre = (base + top) / 2 + up * 0.15 * height,
// size = 1.3 * height. Beyond ~600 m draw none: the terrain is darker under each cluster.
struct PalmInstance {
    Vec3 base;    // foot of the trunk
    Vec3 top;     // top of the (leaning) trunk, the crown's centre
    float height; // trunk height, 10-15 m
};

int PalmCount();
PalmInstance Palm(int index);
int PalmClusterCount();
MeshData MakePalmCluster(int index);
Vec3 PalmClusterCenter(int index);
float PalmClusterRadius(int index);
// The palms of cluster i are Palm(PalmClusterFirst(i)) .. Palm(PalmClusterFirst(i) + PalmClusterSize(i) - 1).
int PalmClusterFirst(int index);
int PalmClusterSize(int index);
ImageData MakePalmImpostorTexture(); // a whole palm from the side: thin trunk, arching pinnate fronds; 128x128

// Sky dome hemisphere (unit radius, the renderer may supply its own), vertex colours from zenith to horizon.
MeshData MakeSkyDome();

// --- Textures

// The terrain's per-pixel material (render::TerrainMaterial): an island-wide map and two tiling detail textures.
// The island map covers the whole height field (Terrain::size), 1024 x 1024 (7.8 m a texel), u east (+x), v south
// (+z), clamped: rgb = the world-space normal (x east, y up, z south) x 0.5 + 0.5, with finer relief than the mesh
// (canopy crowns, hummocks, gullies, the cliffs' ledges, lava ridges), shortened by the sky's occlusion (canyon floors,
// gullies and hollows; its length is the ambient light); alpha = rock (1 on cliff faces, 0 on the ground). Built from
// the terrain on the loading thread, about 1 s on the console.
ImageData MakeTerrainIslandMap();
// The two detail tiles, 512 x 512, wrap, mipmapped: rgb = a tangent-space normal (flat 0x8080FF, x along +u, y along
// +v), alpha = luminance (0x80 neutral, averaging it). The ground is 32 x 32 m seen from above (u east, v south):
// grass tufts, bare earth in patches, pebbles, stones, cracks. The rock is a cliff face 32 m across and 64 m high
// seen from the side (u along it, v up): sedimentary beds standing out and recessed, joints splitting the firm ones,
// rough fractures and bulges, broken-out stretches, water stains below the ledges, lichen.
ImageData MakeTerrainGroundDetail();
ImageData MakeTerrainRockDetail();
// Sea on the 2x detail path: Material.texture = MakeSeaTexture() (the ripples on mid grey, alpha as the water; the
// sea mesh UVs tile it every 32 m), Material.detail = MakeSeaDetailTexture() with detailScale {0.2, 0.2} (160 m
// swells), scroll detailOffset slower than uvOffset and in another direction.
ImageData MakeSeaTexture();
ImageData MakeSeaDetailTexture(); // long swells, wind streaks, crests, mid grey +-12 %, 256x256
// Wind waves for per-pixel sun glints on the sea: tangent-space normal map (flat 0x8080FF, x along +u, y along +v)
// matching MakeSeaTexture's 32 m tile, waves running mostly along +u. 256x256, wrap; scroll it like the ripples.
ImageData MakeSeaNormalMap();
// Foam and whitecaps: white, foam in alpha (lacy bubble network in patches, dense cores), wrapping, 256x256.
// For the shore foam strip and wave crests (Blend::ALPHA, tile every ~20 m, alpha times the strip's vertex alpha).
ImageData MakeFoamTexture();
// Particle atlas, 4x4 frames of 64x64, 256x256:
//   0-3   billowing smoke puffs, self-shadowed (lit top, darker base), white-grey: tint them (white steam, grey
//         dust, black oil smoke); Blend::ALPHA
//   4-7   fire, young to old: 4 a dense white-hot turbulent ball ... 7 a larger, red, broken fireball (animate
//         4 -> 7 over a fire particle's life); Blend::ADDITIVE
//   8     spark: hot point with a short streak (ADDITIVE; stretch it along the velocity)
//   9     flash: blinding core with a ragged star of rays (muzzle and explosion flash, ADDITIVE)
//   10    ember cluster: glowing specks (ADDITIVE)
//   11    soft glow dot, white (ADDITIVE; lamps, torches' halo)
//   12-13 jagged torn sheet-metal debris (painted olive / oxblood, chipped, a rivet line); ALPHA_TEST or ALPHA
//   14    small grey metal shard; 15 wood splinter (ALPHA_TEST or ALPHA)
ImageData MakeParticleAtlas();
// Cumulus puffs, 2x2 frames of 128x128: heaped billows on a flat base, frayed edges, sunlit tops and grey-blue
// undersides (self-shadowed), a warm rim on thin edges. Blend::ALPHA, 256x256.
ImageData MakeCloudTexture();
// High cirrus: fine combed, hooked ice streaks along +u in drifts, white with alpha, wrapping. For a high sky layer
// (a big plane or dome band scrolled slowly). Blend::ALPHA, 256x256.
ImageData MakeCirrusTexture();
// One soft streak of vapour, long along u (a frayed lens fading at the ends), white-grey with alpha, 128x128. For
// cloud wisps rushing past at canopy height (stretched billboards along the flight direction). Blend::ALPHA.
ImageData MakeCloudWispTexture();
// A cloud deck's underside (overcast, rain and storm skies): heavy rolls and billows on a wrapping tile, light grey
// gaps and darker bases, the cloud's density in alpha (mostly dense, a few thin rifts). Blend::ALPHA, 256x256; tile
// it about every 1.5 km on a big flat mesh.
ImageData MakeOvercastTexture();
// Rain falling far off under a cloud (a rain shaft): fine vertical streaks in drifts, white, alpha fading in below
// the top and out toward the bottom. For tall camera-facing ribbons (render::Beam). Blend::ALPHA, 64x128.
ImageData MakeRainCurtainTexture();
// A raindrop on a lens (render::DrawLensDrops), along u down the drop and v across: a resting bead a little
// flattened below (u 0..0.25, square), and a running teardrop twice as long as wide with its round head at the
// bottom and its tail tapering up (u 0.25..0.75). Mostly clear (the frame behind shows through the whole drop, in
// the detail combiner's neutral grey 0x40, a little brighter), with a darker lower edge and a faint lighter upper
// edge; no tint. Blend::ALPHA, 256x64.
ImageData MakeLensDropTexture();
// Plane materials, 512x512 each, for MakePlane's UVs (all lods, the propeller and the scarf share them):
// MakePlaneTexture: albedo (weathered paint, chips, exhaust streaks, markings); alpha 1 except the windscreen glass
// (~0.3). MakePlaneNormalMap: tangent-space normal in RGB (x = +u, y = +v, z out; flat = 0x8080FF: seams, rivets,
// fabric ribs and stitching, cylinder fins, dents), gloss in alpha (0 matte .. 255 polished). Both come from one
// painting: call them one after the other for the same livery (either order) and the second is free; the other map
// is kept (1 MB) until it is asked for or the next livery is painted.
ImageData MakePlaneTexture(Livery livery);
ImageData MakePlaneNormalMap(Livery livery);
// Damage, 256x256, tiling, sampled with the planes' UVs (or scaled): RGB the colour damage leaves (soot, scorched
// blistered paint, torn bare metal, holes), alpha the order it appears in: show texels whose alpha < damage (0..1);
// the values spread evenly, starting at the bullet holes.
ImageData MakeDamageTexture();
ImageData MakePropellerTexture(); // the spinning disc: faint translucent blur with a dull tip ring, 128x128
ImageData MakeZeppelinTexture();  // hull fabric panels, frame, markings, gondolas, fins; 512x512
// Normal map (RGB) and gloss (alpha) for MakeZeppelinTexture's UVs, same convention (and pairing) as
// MakePlaneNormalMap; 256x256.
ImageData MakeZeppelinNormalMap();
ImageData MakeHudTexture();       // HUD atlas (see the HUD_* rectangles below), 256x256, Blend::ALPHA
ImageData MakeTitleTexture();     // "RED BABOON" title logo, 512x128, Blend::ALPHA
ImageData MakePropsTexture();     // atlas for the prop groups' (and the pickups') UVs, 512x512
ImageData MakeShadowTexture();    // soft dark blob shadow (ellipse, alpha), 64x64, Blend::ALPHA
// --- The loading screen's portrait on a television on the fritz (portrait.cpp, docs/design.md §8)

// Captain Red Baboon, the picture tools/portrait makes at build time (its own painting, or assets/portrait.png):
// 512x512, the sitter's soft-edged matte in alpha (the background clear), Blend::ALPHA.
ImageData MakePortraitTexture();
ImageData MakeStaticTexture();      // the set's snow: grey grains, some lines brighter, 256x256, opaque; wraps
ImageData MakeScanlineTexture();    // one dark scanline in four rows of alpha, 4x4; wraps

// Horizontal bands the picture is torn into.
constexpr int TV_STRIPS = 40;

// What the broken set shows at one moment.
struct TvFrame {
    float picture;           // how much of the portrait comes through, 0..1
    float noise;             // snow over it, 0..1
    float black;             // the screen going black, 0..1
    float roll;              // vertical hold: the picture rolled down by this share of its height, 0..1
    float bar;               // where the bright rolling bar is, 0..1 from the top
    float chroma;            // red and cyan pulled apart by this share of the width
    float shift[TV_STRIPS];  // each band's sideways tear, as a share of the width
    uint32_t seed;           // changes every frame (where the snow is)
};

// The signal `seconds` after the set starts tuning in: static while it tunes in (1.3 s), then clear spells of 1.0 to
// 2.6 s broken by bursts of tearing, drop-outs to snow or black, and the picture rolling through. The same sequence
// every time.
TvFrame TvSignalAt(float seconds);

// Deco bitmap font: white glyphs (A-Z, 0-9, punctuation; lower case drawn as upper case) on alpha, 8x8 cells for ASCII
// 32..127 in a 16 x 6 grid (cell of code c at x = (c - 32) % 16 * 8, y = (c - 32) / 16 * 8), 128x64.
ImageData MakeFontTexture();

// --- HUD atlas layout: pixel rectangles in MakeHudTexture (white and cream art tints well with DrawImage colour).

struct AtlasRect {
    int x;
    int y;
    int w;
    int h;
};

constexpr AtlasRect HUD_RETICLE = {0, 0, 64, 64};             // gun reticle: ring, ticks, centre dot
constexpr AtlasRect HUD_LEAD = {64, 0, 32, 32};               // lead pipper
constexpr AtlasRect HUD_HIT_MARKER = {96, 0, 32, 32};         // hit marker: four diagonal ticks
constexpr AtlasRect HUD_ARROW = {64, 32, 32, 32};             // off-screen target arrow, pointing up
constexpr AtlasRect HUD_BRACKET = {96, 32, 32, 32};           // target bracket corner (top-left; mirror the others)
constexpr AtlasRect HUD_NEEDLE = {0, 64, 16, 64};             // dial needle pointing up, pivot at pixel (8, 56)
constexpr AtlasRect HUD_RADAR_BLIP = {16, 64, 16, 16};        // radar blip: dot with a glow
constexpr AtlasRect HUD_RADAR_PLAYER = {16, 80, 16, 16};      // radar player marker: chevron pointing up
constexpr AtlasRect HUD_HEAT_ARC = {32, 64, 96, 32};          // gun heat arc (lower half ring, centre at top middle)
constexpr AtlasRect HUD_BAR_FRAME = {32, 96, 96, 16};         // brass bar frame (fill inset 3 px)
constexpr AtlasRect HUD_BAR_FILL = {32, 112, 96, 8};          // bar fill: white with a soft highlight
constexpr AtlasRect HUD_DIAL = {128, 0, 128, 128};            // brass dial gauge: face, ticks, red zone at the low end
constexpr AtlasRect HUD_RADAR = {0, 128, 128, 128};           // radar: brass ring around a dark glass face
constexpr AtlasRect HUD_BANANA = {128, 128, 32, 32};          // icons: banana (also the menu cursor)
constexpr AtlasRect HUD_ROCKET = {160, 128, 32, 32};          //        banana rocket
constexpr AtlasRect HUD_HEART = {192, 128, 32, 32};           //        heart (lives)
constexpr AtlasRect HUD_SKULL = {224, 128, 32, 32};           //        gorilla skull (kills)
constexpr AtlasRect HUD_PORTRAIT_BABOON = {128, 160, 48, 48}; // radio portraits: Red Baboon
constexpr AtlasRect HUD_PORTRAIT_GORILLA = {176, 160, 48, 48}; //                 a pirate gorilla
constexpr AtlasRect HUD_CRATE = {224, 160, 32, 32};           // supply crate icon
constexpr AtlasRect HUD_STAMP_FRAME = {128, 208, 128, 48};    // rank stamp frame (crimson ink); print the rank inside

} // namespace content
