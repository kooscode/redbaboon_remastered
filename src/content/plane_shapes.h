// Shapes shared by the plane meshes (planes.cpp) and their texture painter (plane_textures.cpp): the airframes'
// fuselage, wing, cowling and part positions as functions and tables, and the texture atlas layout, so the painter
// can find the 3D point behind each texel. Internal to src/content (docs/design.md §7).
#pragma once

#include "content/content.h"
#include "content/fast_math.h"
#include "content/mesh_builder.h"
#include "core/vmath.h"

namespace content {

// --- Airframes

enum class Airframe {
    HERO,       // the Red Baboon's heavy low-wing fighter: closed radial cowling, spatted gear, wire bracing
    PIRATE,     // the sky pirates' biplane: Townend ring over a bare radial, struts and wires, V-strut gear
    PIRATE_ACE, // the same biplane with twin fins on the tailplane tips
};

inline Airframe AirframeOf(Livery livery)
{
    if (livery == Livery::PLAYER_RED)
        return Airframe::HERO;
    return livery == Livery::PIRATE_PURPLE ? Airframe::PIRATE_ACE : Airframe::PIRATE;
}

inline bool IsPirate(Airframe a)
{
    return a != Airframe::HERO;
}

// Scale of the finished pirate meshes (built at the hero's scale, then enlarged to read at range).
constexpr float PIRATE_SCALE = 1.15f;

inline float AirframeScale(Airframe a)
{
    return IsPirate(a) ? PIRATE_SCALE : 1.0f;
}

// --- Texture atlas layout (512 x 512). The pirates' two liveries share one layout (and so one normal map).

constexpr int PLANE_TEX = 512;

struct PlaneAtlas {
    // Fuselage: u along the body (front to tail, linear in z), v around it (0 at the belly, 0.25 the left side,
    // 0.5 the spine, 0.75 the right side).
    AtlasRect fuselage;
    // Wings: u from root to tip (linear in span), v from the leading edge to the trailing edge (linear in chord).
    AtlasRect wingTop;
    AtlasRect wingBottom;
    // The pirates' upper wing (zero size on the hero).
    AtlasRect upperTop;
    AtlasRect upperBottom;
    AtlasRect tailTop;
    AtlasRect tailBottom;
    // Fins: u along the chord (leading edge first), v from the tip down to the root; both faces share it.
    AtlasRect fin;
    // Cowling: u around (from the top toward +X), v along its profile (back of the outer skin, lip, inside).
    AtlasRect cowl;
    // Streamlined pods (the hero's wheel spats, the pirates' gun pods): u around, v from nose to tail.
    AtlasRect pod;
    // One engine cylinder: u around, v from the crankcase out; the barrel uses v 0..0.5, the head 0.5..1.
    AtlasRect cylinder;
    // Propeller blade: u from root to tip, v around the section (0..0.5 the front face, 0.5..1 the back).
    AtlasRect blade;
    // Spinner: u around, v from the tip back to the base.
    AtlasRect spinner;
    // Windscreen glass: alpha ~0.35 with a reflection streak and grime at the frame.
    AtlasRect glass;
    // Scarf cloth: u across, v along the ribbon (fringe at v = 1).
    AtlasRect scarf;
    // Struts and gear legs in the livery's paint: u around, v along.
    AtlasRect strut;
};

constexpr PlaneAtlas HERO_ATLAS = {
    {0, 0, 512, 192},     {0, 192, 256, 128},   {256, 192, 256, 128}, {0, 0, 0, 0},       {0, 0, 0, 0},
    {0, 320, 128, 64},    {128, 320, 128, 64},  {0, 384, 128, 64},    {256, 320, 256, 64}, {128, 384, 128, 64},
    {256, 384, 64, 64},   {320, 384, 64, 64},   {384, 384, 64, 64},   {448, 384, 64, 64},  {0, 448, 64, 64},
    {64, 448, 64, 64},
};

constexpr PlaneAtlas PIRATE_ATLAS = {
    {0, 0, 512, 192},     {0, 192, 256, 64},    {256, 192, 256, 64},  {0, 256, 256, 64},   {256, 256, 256, 64},
    {0, 320, 128, 64},    {128, 320, 128, 64},  {0, 384, 128, 64},    {256, 320, 256, 64}, {128, 384, 128, 64},
    {256, 384, 64, 64},   {320, 384, 64, 64},   {384, 384, 64, 64},   {448, 384, 64, 64},  {0, 448, 64, 64},
    {64, 448, 64, 64},
};

inline const PlaneAtlas& AtlasOf(Airframe a)
{
    return IsPirate(a) ? PIRATE_ATLAS : HERO_ATLAS;
}

inline UvRect PlaneRect(const AtlasRect& r)
{
    return AtlasUv(r.x, r.y, r.w, r.h, PLANE_TEX);
}

// Material patches: 32 x 32 texel squares of one material (with its grain), 12 x 2 of them at (128, 448). Small
// parts are mapped onto a patch inset by 3 texels, so they get real UVs (for normal mapping) without bleeding.
enum PlaneMaterial {
    PM_DARK_METAL, // blued gun steel, engine castings
    PM_STEEL,      // bare worn steel: fittings, hub, axles
    PM_RUBBER,     // tyres
    PM_LEATHER,    // helmets, jackets, coaming padding
    PM_FUR,        // ape fur (tinted by the vertex colour)
    PM_SKIN,       // bare face skin (tinted)
    PM_BRASS,      // goggle rims, fittings
    PM_LENS,       // goggle lenses
    PM_EXHAUST,    // burnt rusty exhaust iron
    PM_COCKPIT,    // cockpit interior paint
    PM_PAINT,      // the livery's main paint
    PM_TRIM,       // the livery's trim paint
    PM_WIRE,       // tinned bracing wire
    PM_BLACK,      // soot black, anti-glare
    PM_WHITE,      // neutral light grey: the vertex colour shows
    PM_CLOTH,      // wool and canvas (scarf collar, kerchief)
    PM_RUST,       // rusted iron plate (the pirates' fittings)
    PM_COUNT,
};

constexpr int PM_X = 128;
constexpr int PM_Y = 448;
constexpr int PM_SIZE = 32;
constexpr int PM_COLUMNS = 12;

inline AtlasRect MaterialRect(int material)
{
    return AtlasRect{PM_X + (material % PM_COLUMNS) * PM_SIZE, PM_Y + (material / PM_COLUMNS) * PM_SIZE, PM_SIZE,
                     PM_SIZE};
}

inline UvRect MaterialUv(int material)
{
    AtlasRect r = MaterialRect(material);
    return AtlasUv(r.x + 3, r.y + 3, r.w - 6, r.h - 6, PLANE_TEX);
}

// --- Fuselage: superellipse cross-sections interpolated between keys along Z, with a cockpit tub cut into the top

struct FuselageKey {
    float z;
    float halfWidth;
    float top;
    float bottom;
};

struct Cockpit {
    float z;          // centre of the opening
    float halfLength; // along Z
    float halfWidth;
    float floorY;     // the tub's floor
};

struct FuselageDesc {
    const FuselageKey* keys;
    int count;
    float exponent; // superellipse exponent of the cross-section (2 = ellipse, higher = boxier)
    Cockpit cockpit;
};

constexpr FuselageKey HERO_KEYS[] = {
    {-3.30f, 0.710f, 0.710f, -0.710f}, {-2.60f, 0.700f, 0.730f, -0.700f}, {-1.40f, 0.650f, 0.720f, -0.680f},
    {-0.20f, 0.580f, 0.680f, -0.620f}, {1.00f, 0.490f, 0.620f, -0.520f},  {2.20f, 0.370f, 0.540f, -0.380f},
    {3.30f, 0.250f, 0.460f, -0.220f},  {4.20f, 0.130f, 0.400f, -0.050f},  {4.65f, 0.030f, 0.360f, 0.080f},
};

constexpr FuselageKey PIRATE_KEYS[] = {
    {-2.80f, 0.620f, 0.640f, -0.640f}, {-2.10f, 0.620f, 0.660f, -0.660f}, {-0.90f, 0.580f, 0.640f, -0.640f},
    {0.30f, 0.500f, 0.600f, -0.560f},  {1.50f, 0.400f, 0.540f, -0.440f},  {2.70f, 0.270f, 0.460f, -0.280f},
    {3.60f, 0.140f, 0.400f, -0.100f},  {4.05f, 0.040f, 0.360f, 0.040f},
};

inline FuselageDesc FuselageOf(Airframe a)
{
    if (a == Airframe::HERO)
        return FuselageDesc{HERO_KEYS, static_cast<int>(sizeof(HERO_KEYS) / sizeof(HERO_KEYS[0])), 2.0f,
                            Cockpit{0.38f, 0.56f, 0.32f, 0.02f}};
    return FuselageDesc{PIRATE_KEYS, static_cast<int>(sizeof(PIRATE_KEYS) / sizeof(PIRATE_KEYS[0])), 2.8f,
                        Cockpit{0.50f, 0.56f, 0.33f, 0.02f}};
}

inline float FuselageFront(const FuselageDesc& d)
{
    return d.keys[0].z;
}

inline float FuselageBack(const FuselageDesc& d)
{
    return d.keys[d.count - 1].z;
}

// Cross-section at z, Catmull-Rom between keys.
inline FuselageKey FuselageSection(const FuselageDesc& d, float zIn)
{
    float z = Clamp(zIn, FuselageFront(d), FuselageBack(d));
    int i = 0;
    while (i < d.count - 2 && z > d.keys[i + 1].z)
        i++;
    const FuselageKey& k1 = d.keys[i];
    const FuselageKey& k2 = d.keys[i + 1];
    const FuselageKey& k0 = d.keys[i > 0 ? i - 1 : i];
    const FuselageKey& k3 = d.keys[i + 2 < d.count ? i + 2 : i + 1];
    float t = Clamp((z - k1.z) / (k2.z - k1.z), 0.0f, 1.0f);
    float t2 = t * t;
    float t3 = t2 * t;
    float w0 = -0.5f * t3 + t2 - 0.5f * t;
    float w1 = 1.5f * t3 - 2.5f * t2 + 1.0f;
    float w2 = -1.5f * t3 + 2.0f * t2 + 0.5f * t;
    float w3 = 0.5f * t3 - 0.5f * t2;
    FuselageKey r;
    r.z = z;
    r.halfWidth = k0.halfWidth * w0 + k1.halfWidth * w1 + k2.halfWidth * w2 + k3.halfWidth * w3;
    r.top = k0.top * w0 + k1.top * w1 + k2.top * w2 + k3.top * w3;
    r.bottom = k0.bottom * w0 + k1.bottom * w1 + k2.bottom * w2 + k3.bottom * w3;
    return r;
}

// Signed power for superellipses.
inline float SignedPow(float v, float e)
{
    return v < 0.0f ? -FastPow(-v, e) : FastPow(v, e);
}

// How far inside the cockpit opening a point (x, z) is: 0 outside, 1 well inside (a steep wall at the rim).
inline float CockpitDepth(const Cockpit& c, float x, float z)
{
    float ex = x / c.halfWidth;
    float ez = (z - c.z) / c.halfLength;
    float e = ex * ex + ez * ez;
    if (e >= 1.0f)
        return 0.0f;
    float k = Clamp((1.0f - e) / 0.3f, 0.0f, 1.0f);
    return k * k * (3.0f - 2.0f * k);
}

// Point on the fuselage at z and angle theta (0 = top, PI/2 = right side (+X), +-PI = bottom), from a section and
// the superellipse terms of theta (split so the painter can cache them).
inline Vec3 FuselagePointFrom(const FuselageDesc& d, const FuselageKey& k, float cosTerm, float sinTerm)
{
    float mid = (k.top + k.bottom) * 0.5f;
    float half = (k.top - k.bottom) * 0.5f;
    Vec3 p(k.halfWidth * sinTerm, mid + half * cosTerm, k.z);
    if (cosTerm > 0.0f) {
        float depth = CockpitDepth(d.cockpit, p.x, p.z);
        if (depth > 0.0f) {
            p.y = Lerp(p.y, d.cockpit.floorY, depth);
            p.x *= 1.0f - 0.08f * depth;
        }
    }
    return p;
}

inline Vec3 FuselagePoint(const FuselageDesc& d, float z, float theta)
{
    float e = 2.0f / d.exponent;
    return FuselagePointFrom(d, FuselageSection(d, z), SignedPow(FastCos(theta), e), SignedPow(FastSin(theta), e));
}

// Texture v of an angle and back (seam at the belly).
inline float FuselageThetaOfV(float v)
{
    return (v - 0.5f) * 2.0f * PI;
}

// --- Wings (also tailplanes and fins): span along +X from rootX, chord along +Z, thickness along Y

struct WingDesc {
    float rootX;      // span start (inside the fuselage, or 0 for a wing that meets its mirror)
    float semiSpan;   // tip position
    float rootChord;
    float tipChord;   // chord where the rounded tip starts (taper)
    float ellipse;    // 1 = elliptical planform, 0 = straight taper with a rounded tip
    float lineZ;      // the chord point at lineFrac lies at z = lineZ + sweep * x
    float lineFrac;
    float sweep;
    float rootY;
    float dihedralIn;  // radians, from the root to breakX
    float dihedralOut; // radians, outboard of breakX
    float breakX;
    float thickRoot;   // thickness / chord at the root and tip
    float thickTip;
};

inline float WingSpanX(const WingDesc& w, float t)
{
    return w.rootX + (w.semiSpan - w.rootX) * FastSin(t * PI * 0.5f);
}

// Texture u of a span parameter t (linear in span, so the texel size is even), and back.
inline float WingSpanU(float t)
{
    return FastSin(t * PI * 0.5f);
}

inline float WingSpanT(float u)
{
    float c = Clamp(u, 0.0f, 1.0f);
    return FastAtan2(c, Sqrt(Max(1.0f - c * c, 0.0f))) * 2.0f / PI;
}

inline float WingChord(const WingDesc& w, float x)
{
    float u = Clamp(x / w.semiSpan, 0.0f, 1.0f);
    float elliptic = w.rootChord * Sqrt(Max(1.0f - u * u, 0.0f));
    float roundR = Min(w.tipChord * 0.7f, w.semiSpan * 0.3f);
    float taperEnd = w.semiSpan - roundR;
    float k = Clamp(x / taperEnd, 0.0f, 1.0f);
    float tapered = Lerp(w.rootChord, w.tipChord, k);
    if (x > taperEnd) {
        float q = (x - taperEnd) / roundR;
        tapered = w.tipChord * Sqrt(Max(1.0f - q * q, 0.0f));
    }
    return Max(Lerp(tapered, elliptic, w.ellipse), 0.002f);
}

// Leading edge z at span x.
inline float WingLeadZ(const WingDesc& w, float x)
{
    return w.lineZ + w.sweep * x - w.lineFrac * WingChord(w, x);
}

// Height of the chord plane at span x (dihedral, with a smooth break).
inline float WingY(const WingDesc& w, float x)
{
    float blend = 0.35f;
    float inner = x * tanf(w.dihedralIn);
    float atBreak = w.breakX * tanf(w.dihedralIn);
    float outer = atBreak + (x - w.breakX) * tanf(w.dihedralOut);
    float k = Clamp((x - (w.breakX - blend)) / (2.0f * blend), 0.0f, 1.0f);
    k = k * k * (3.0f - 2.0f * k);
    return w.rootY + Lerp(inner, outer, k);
}

// Point on the wing surface at span x, chord fraction cf (0 LE, 1 TE), top or bottom.
inline Vec3 WingPointAt(const WingDesc& w, float x, float cf, bool top)
{
    float chord = WingChord(w, x);
    float lead = w.lineZ + w.sweep * x - w.lineFrac * chord;
    float th = Lerp(w.thickRoot, w.thickTip, Clamp(x / w.semiSpan, 0.0f, 1.0f));
    float c = Clamp(cf, 0.0f, 1.0f);
    float yt = 5.0f * th * chord *
               (0.2969f * Sqrt(c) - 0.1260f * c - 0.3516f * c * c + 0.2843f * c * c * c - 0.1036f * c * c * c * c);
    float camber = 0.02f * chord * 4.0f * c * (1.0f - c);
    float y = WingY(w, x) + camber + (top ? yt : -yt);
    return Vec3(x, y, lead + c * chord);
}

// Point on the wing surface: span parameter t (0 root, 1 tip).
inline Vec3 WingPoint(const WingDesc& w, float t, float cf, bool top)
{
    return WingPointAt(w, WingSpanX(w, t), cf, top);
}

// Chord fraction from a surface parameter (cosine spacing: fine at both edges).
inline float WingChordFrac(float s)
{
    return (1.0f - FastCos(s * PI)) * 0.5f;
}

// The hero: a low wing, slightly elliptical, 5 degrees of dihedral; a braced tailplane; a rounded fin.
constexpr WingDesc HERO_WING = {0.45f, 5.60f, 2.25f, 1.35f, 0.30f, -0.55f, 0.30f, 0.03f, -0.42f,
                                5.0f * DEG, 5.0f * DEG, 2.0f, 0.15f, 0.10f};
constexpr WingDesc HERO_TAIL = {0.15f, 1.90f, 1.15f, 0.75f, 0.40f, 3.85f, 0.30f, 0.08f, 0.24f,
                                0.0f, 0.0f, 1.0f, 0.10f, 0.08f};
constexpr WingDesc HERO_FIN = {0.0f, 1.45f, 1.30f, 0.70f, 0.50f, 3.95f, 0.40f, 0.25f, 0.0f,
                               0.0f, 0.0f, 1.0f, 0.10f, 0.08f};
// The pirates: a staggered biplane, the upper wing on cabane struts, the lower one through the fuselage.
constexpr WingDesc PIRATE_LOWER = {0.40f, 5.00f, 1.55f, 1.45f, 0.0f, -0.55f, 0.30f, 0.0f, -0.50f,
                                   3.0f * DEG, 3.0f * DEG, 1.0f, 0.11f, 0.10f};
constexpr WingDesc PIRATE_UPPER = {0.0f, 5.60f, 1.65f, 1.55f, 0.0f, -0.95f, 0.30f, 0.04f, 1.30f,
                                   2.0f * DEG, 2.0f * DEG, 1.0f, 0.12f, 0.10f};
constexpr WingDesc PIRATE_TAIL = {0.12f, 1.90f, 1.15f, 1.00f, 0.0f, 3.40f, 0.30f, 0.05f, 0.30f,
                                  0.0f, 0.0f, 1.0f, 0.10f, 0.08f};
constexpr WingDesc PIRATE_FIN = {0.0f, 1.35f, 1.40f, 0.95f, 0.30f, 3.45f, 0.40f, 0.30f, 0.0f,
                                 0.0f, 0.0f, 1.0f, 0.10f, 0.08f};
// The aces' twin fins stand on the tailplane at ACE_FIN_X, reaching ACE_FIN_BELOW under it.
constexpr WingDesc ACE_FIN = {0.0f, 1.20f, 1.05f, 0.70f, 0.30f, 3.55f, 0.40f, 0.22f, 0.0f,
                              0.0f, 0.0f, 1.0f, 0.10f, 0.08f};
constexpr float ACE_FIN_X = 1.55f;
constexpr float ACE_FIN_BELOW = 0.30f;

// The wing used for each atlas region.
inline const WingDesc& MainWingOf(Airframe a)
{
    return IsPirate(a) ? PIRATE_LOWER : HERO_WING;
}

inline const WingDesc& TailOf(Airframe a)
{
    return IsPirate(a) ? PIRATE_TAIL : HERO_TAIL;
}

inline const WingDesc& FinOf(Airframe a)
{
    if (a == Airframe::PIRATE_ACE)
        return ACE_FIN;
    return a == Airframe::PIRATE ? PIRATE_FIN : HERO_FIN;
}

// Control surfaces (doped fabric over ribs): chord fraction where the hinge line runs, and the aileron's span.
constexpr float AILERON_HINGE = 0.74f;
constexpr float ELEVATOR_HINGE = 0.62f;
constexpr float RUDDER_HINGE = 0.60f;

inline float AileronStart(Airframe a)
{
    return IsPirate(a) ? 2.9f : 3.1f;
}

// --- Engine: cowling profile, cylinders, hub (before the pirate scale)

constexpr int CYLINDERS = 9;

struct EngineDesc {
    float cylinderZ;     // plane of the cylinders
    float cylinderBase;  // radius where the barrels leave the crankcase
    float cylinderTop;   // radius of the head tops
    float barrelRadius;
    float headRadius;
    float baffleZ;       // the dark baffle (or firewall) behind the cylinders
    float baffleRadius;
    float hubZ;          // propeller hub
};

constexpr EngineDesc HERO_ENGINE = {-3.95f, 0.22f, 0.575f, 0.062f, 0.080f, -3.78f, 0.62f, -4.45f};
constexpr EngineDesc PIRATE_ENGINE = {-3.22f, 0.24f, 0.680f, 0.066f, 0.086f, -2.80f, 0.63f, -3.58f};

inline const EngineDesc& EngineOf(Airframe a)
{
    return IsPirate(a) ? PIRATE_ENGINE : HERO_ENGINE;
}

// Cowling profiles: (radius, z) from the back of the outer skin, over the lip, back along the inside.
constexpr Vec2 HERO_COWL[] = {{0.712f, -3.26f}, {0.745f, -3.40f}, {0.775f, -3.62f}, {0.786f, -3.85f},
                              {0.776f, -4.05f}, {0.746f, -4.18f}, {0.702f, -4.26f}, {0.655f, -4.27f},
                              {0.622f, -4.21f}, {0.606f, -4.08f}, {0.600f, -3.88f}};
constexpr Vec2 PIRATE_COWL[] = {{0.730f, -2.98f}, {0.795f, -3.05f}, {0.828f, -3.18f}, {0.826f, -3.32f},
                                {0.800f, -3.42f}, {0.752f, -3.47f}, {0.712f, -3.44f}, {0.696f, -3.33f},
                                {0.700f, -3.14f}, {0.716f, -3.02f}};

// --- Pilot, cockpit, windscreen (before the pirate scale)

inline Vec3 PilotHead(Airframe a)
{
    return IsPirate(a) ? Vec3(0.0f, 0.91f, 0.55f) : Vec3(0.0f, 0.93f, 0.44f);
}

struct WindscreenDesc {
    float z;         // base of the front pane
    float baseY;
    float halfWidth; // at the base
    float height;
    float rake;      // how far the top leans back (metres)
    bool threePanes; // a framed three-pane screen (else one curved pane)
};

inline WindscreenDesc WindscreenOf(Airframe a)
{
    if (IsPirate(a))
        return WindscreenDesc{-0.10f, 0.60f, 0.24f, 0.24f, 0.10f, false};
    return WindscreenDesc{-0.30f, 0.66f, 0.30f, 0.30f, 0.16f, true};
}

} // namespace content
