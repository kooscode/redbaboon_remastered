// Host-side software rasteriser for previewing the procedural content, and a minimal PNG writer.
#include "raster.h"

#include <math.h>
#include <stdio.h>

#include <algorithm>

namespace preview {

// --- Set-up

Raster::Raster(int width, int height)
    : bufferWidth(width), bufferHeight(height), colors(static_cast<size_t>(width) * height),
      depths(colors.size(), 1e30f)
{
    view = MatIdentity();
    proj = MatIdentity();
}

void Raster::SetCamera(const Vec3& eye, const Quat& rotation, float fovY, float nearZ, float farZ)
{
    eyePos = eye;
    view = MatView(eye, rotation);
    float f = 1.0f / tanf(fovY * 0.5f);
    pixelAngle = fovY / bufferHeight;
    float aspect = static_cast<float>(bufferWidth) / bufferHeight;
    Mat4 p = {};
    p.m[0][0] = f / aspect;
    p.m[1][1] = f;
    p.m[2][2] = farZ / (nearZ - farZ);
    p.m[2][3] = -1.0f;
    p.m[3][2] = nearZ * farZ / (nearZ - farZ);
    proj = p;
}

void Raster::SetLight(const Light& l)
{
    light = l;
}

void Raster::ClearSky(const Vec3& zenith, const Vec3& horizon)
{
    for (int y = 0; y < bufferHeight; y++) {
        float k = static_cast<float>(y) / bufferHeight;
        Vec3 c = Lerp(zenith, horizon, powf(k, 0.7f));
        for (int x = 0; x < bufferWidth; x++)
            colors[static_cast<size_t>(y) * bufferWidth + x] = c;
    }
    for (float& d : depths)
        d = 1e30f;
}

void Raster::Clear(const Vec3& color)
{
    for (Vec3& c : colors)
        c = color;
    for (float& d : depths)
        d = 1e30f;
}

// --- Drawing

static Vec3 Unpack(uint32_t c)
{
    return Vec3(((c >> 16) & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, (c & 0xFF) / 255.0f);
}

static Vec4 SampleTexture(const ImageData& img, float u, float v)
{
    float x = u * img.width - 0.5f;
    float y = v * img.height - 0.5f;
    int x0 = static_cast<int>(floorf(x));
    int y0 = static_cast<int>(floorf(y));
    float fx = x - x0;
    float fy = y - y0;
    Vec4 r = {0, 0, 0, 0};
    for (int j = 0; j < 2; j++) {
        for (int i = 0; i < 2; i++) {
            int xi = ((x0 + i) % img.width + img.width) % img.width;
            int yi = ((y0 + j) % img.height + img.height) % img.height;
            uint32_t p = img.pixels[static_cast<size_t>(yi) * img.width + xi];
            float w = (i ? fx : 1.0f - fx) * (j ? fy : 1.0f - fy);
            r.x += ((p >> 16) & 0xFF) / 255.0f * w;
            r.y += ((p >> 8) & 0xFF) / 255.0f * w;
            r.z += (p & 0xFF) / 255.0f * w;
            r.w += ((p >> 24) & 0xFF) / 255.0f * w;
        }
    }
    return r;
}

MipImage MakeMips(const ImageData& image)
{
    MipImage mips;
    mips.levels.push_back(image);
    while (mips.levels.back().width > 1 && mips.levels.back().height > 1) {
        const ImageData& a = mips.levels.back();
        ImageData b;
        b.width = a.width / 2;
        b.height = a.height / 2;
        b.pixels.resize(static_cast<size_t>(b.width) * b.height);
        for (int y = 0; y < b.height; y++) {
            for (int x = 0; x < b.width; x++) {
                uint32_t sum[4] = {0, 0, 0, 0};
                for (int k = 0; k < 4; k++) {
                    uint32_t p = a.pixels[static_cast<size_t>(y * 2 + (k >> 1)) * a.width + x * 2 + (k & 1)];
                    for (int ch = 0; ch < 4; ch++)
                        sum[ch] += (p >> (ch * 8)) & 0xFF;
                }
                uint32_t out = 0;
                for (int ch = 0; ch < 4; ch++)
                    out |= ((sum[ch] + 2) / 4) << (ch * 8);
                b.pixels[static_cast<size_t>(y) * b.width + x] = out;
            }
        }
        mips.levels.push_back(std::move(b));
    }
    return mips;
}

// Samples a mip chain where a texel of level 0 is `texel` metres and a pixel spans `footprint` metres.
static Vec4 SampleMips(const MipImage& mips, float u, float v, float footprint, float texel, bool wrap)
{
    float level = log2f(fmaxf(footprint / texel, 1.0f));
    int index = std::min(static_cast<int>(level + 0.5f), static_cast<int>(mips.levels.size()) - 1);
    if (!wrap) {
        u = Clamp(u, 0.0f, 0.9999f);
        v = Clamp(v, 0.0f, 0.9999f);
    }
    return SampleTexture(mips.levels[index], u, v);
}

static Vec3 Expand(const Vec4& t)
{
    return Vec3(t.x * 2.0f - 1.0f, t.y * 2.0f - 1.0f, t.z * 2.0f - 1.0f);
}

// The terrain's combiners (render_xodk.cpp SetTerrainStages), in floating point with their clamps.
Vec3 Raster::ShadeTerrain(const TerrainShading& t, const Vec3& albedo, float weightX, const Vec3& world) const
{
    constexpr float GROUND_ANGLE = 0.52f;
    constexpr float BED_DIP = 0.06f;
    float distance = Length(world - eyePos);
    float footprint = distance * pixelAngle;
    const Vec3& l = t.sunDir;
    Vec4 island = SampleMips(*t.island, world.x / t.islandSize + 0.5f, world.z / t.islandSize + 0.5f, footprint,
                             t.islandSize / t.island->levels[0].width, false);
    float c = cosf(GROUND_ANGLE);
    float s = sinf(GROUND_ANGLE);
    float groundTexel = t.groundTile / t.ground->levels[0].width;
    Vec4 ground = SampleMips(*t.ground, (world.x * c + world.z * s) / t.groundTile,
                             (-world.x * s + world.z * c) / t.groundTile, footprint, groundTexel, true);
    float rockTexel = t.rockWidth / t.rock->levels[0].width;
    float bedV = (world.y + BED_DIP * world.x) / t.rockHeight;
    Vec4 rockX = SampleMips(*t.rock, world.x / t.rockWidth, bedV, footprint, rockTexel, true);
    Vec4 rockZ = SampleMips(*t.rock, world.z / t.rockWidth, bedV, footprint, rockTexel, true);
    Vec3 n = Expand(island);
    float rock = island.w;
    float nl = Dot(n, l);
    Vec3 g = Expand(ground);
    float groundBump = g.x * (l.x * c + l.z * s) + g.y * (-l.x * s + l.z * c);
    Vec3 rx = Expand(rockX);
    Vec3 rz = Expand(rockZ);
    float rockBump = (rx.x * l.x + rx.y * l.y) * weightX + (rz.x * l.z + rz.y * l.y) * (1.0f - weightX);
    float lumRock = rockX.w * weightX + rockZ.w * (1.0f - weightX);
    float lum = ground.w * (1.0f - rock) + lumRock * rock;
    float bump = Clamp((groundBump * (1.0f - rock) + rockBump * rock) * 2.0f, -1.0f, 1.0f);
    float relief = Clamp(t.relief * 0.5f, 0.0f, 1.0f);
    float lit = Clamp(nl + bump * relief, -1.0f, 1.0f);
    Vec3 ambient = Lerp(t.groundAmbient, t.ambient, 0.85f) * 1.25f * 0.5f;
    Vec3 sun = t.sunColor * 0.5f;
    Vec3 light = sun * fmaxf(lit, 0.0f) + ambient * Dot(n, n);
    Vec3 out;
    for (int i = 0; i < 3; i++) {
        float v = fminf((&light.x)[i], 1.0f);
        v = fminf(v * lum * 2.0f, 1.0f);
        (&out.x)[i] = fminf(v * (&albedo.x)[i] * 0.5f * 4.0f, 1.0f);
    }
    return out;
}

void Raster::Draw(const MeshData& mesh, const Mat4& model, const DrawOptions& o)
{
    Mat4 mvp = model * view * proj;
    Vec3 tint = Unpack(o.tint);
    float tintA = ((o.tint >> 24) & 0xFF) / 255.0f;
    std::vector<ClipVertex> cv(mesh.vertices.size());
    for (size_t i = 0; i < mesh.vertices.size(); i++) {
        const Vertex& v = mesh.vertices[i];
        Vec3 p(v.px, v.py, v.pz);
        Vec3 wp = TransformPoint(model, p);
        Vec3 n = Normalize(TransformDir(model, Vec3(v.nx, v.ny, v.nz)));
        Vec3 vc = Mul(Unpack(v.color), tint);
        float alpha = ((v.color >> 24) & 0xFF) / 255.0f * tintA;
        Vec3 lit = vc;
        if (o.terrain) {
            // The weight of the rock's projection along x (faces looking along z), as the vertex program has it.
            alpha = n.z * n.z / (n.x * n.x + n.z * n.z + 1e-4f);
        } else if (!o.unlit) {
            float diff = fmaxf(Dot(n, light.sunDir), 0.0f);
            float hemi = n.y * 0.5f + 0.5f;
            Vec3 amb = Lerp(light.groundAmbient, light.skyAmbient, hemi);
            Vec3 viewDir = Normalize(eyePos - wp);
            Vec3 half = Normalize(viewDir + light.sunDir);
            float spec = diff > 0.0f ? powf(fmaxf(Dot(n, half), 0.0f), o.shininess) * o.specular : 0.0f;
            float rim = powf(1.0f - fmaxf(Dot(n, viewDir), 0.0f), 3.0f) * 0.25f;
            lit = Mul(vc, amb + light.sunColor * diff) + light.sunColor * spec + light.skyAmbient * rim * 0.6f;
        }
        Vec4 c;
        c.x = p.x * mvp.m[0][0] + p.y * mvp.m[1][0] + p.z * mvp.m[2][0] + mvp.m[3][0];
        c.y = p.x * mvp.m[0][1] + p.y * mvp.m[1][1] + p.z * mvp.m[2][1] + mvp.m[3][1];
        c.z = p.x * mvp.m[0][2] + p.y * mvp.m[1][2] + p.z * mvp.m[2][2] + mvp.m[3][2];
        c.w = p.x * mvp.m[0][3] + p.y * mvp.m[1][3] + p.z * mvp.m[2][3] + mvp.m[3][3];
        float dist = Length(wp - eyePos);
        cv[i].clip = c;
        cv[i].u = v.u;
        cv[i].v = v.v;
        cv[i].color = lit;
        cv[i].alpha = alpha;
        cv[i].fog = o.fog ? Clamp((dist - light.fogStart) / (light.fogEnd - light.fogStart), 0.0f, 1.0f) : 0.0f;
        cv[i].world = wp;
    }
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
        DrawTriangle(cv[mesh.indices[i]], cv[mesh.indices[i + 1]], cv[mesh.indices[i + 2]], o);
}

void Raster::DrawTriangle(const ClipVertex& a, const ClipVertex& b, const ClipVertex& c, const DrawOptions& o)
{
    // Clip against a plane just in front of the eye (w > 0.01).
    const ClipVertex* in[3] = {&a, &b, &c};
    ClipVertex out[4];
    int count = 0;
    for (int i = 0; i < 3; i++) {
        const ClipVertex& p = *in[i];
        const ClipVertex& q = *in[(i + 1) % 3];
        float dp = p.clip.w - 0.01f;
        float dq = q.clip.w - 0.01f;
        if (dp >= 0.0f)
            out[count++] = p;
        if ((dp >= 0.0f) != (dq >= 0.0f)) {
            float t = dp / (dp - dq);
            ClipVertex r;
            r.clip = Vec4{Lerp(p.clip.x, q.clip.x, t), Lerp(p.clip.y, q.clip.y, t), Lerp(p.clip.z, q.clip.z, t),
                          Lerp(p.clip.w, q.clip.w, t)};
            r.u = Lerp(p.u, q.u, t);
            r.v = Lerp(p.v, q.v, t);
            r.color = Lerp(p.color, q.color, t);
            r.alpha = Lerp(p.alpha, q.alpha, t);
            r.fog = Lerp(p.fog, q.fog, t);
            r.world = Lerp(p.world, q.world, t);
            out[count++] = r;
        }
    }
    if (count < 3)
        return;
    Raster3(out[0], out[1], out[2], o);
    if (count == 4)
        Raster3(out[0], out[2], out[3], o);
}

void Raster::Raster3(const ClipVertex& a, const ClipVertex& b, const ClipVertex& c, const DrawOptions& o)
{
    const ClipVertex* v[3] = {&a, &b, &c};
    float sx[3];
    float sy[3];
    float iw[3];
    for (int i = 0; i < 3; i++) {
        iw[i] = 1.0f / v[i]->clip.w;
        sx[i] = (v[i]->clip.x * iw[i] * 0.5f + 0.5f) * bufferWidth;
        sy[i] = (0.5f - v[i]->clip.y * iw[i] * 0.5f) * bufferHeight;
    }
    float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
    if (fabsf(area) < 1e-9f)
        return;
    // Screen y points down, so counter-clockwise in world gives negative area here.
    if (o.cull && area > 0.0f)
        return;
    int minX = static_cast<int>(fmaxf(floorf(fminf(sx[0], fminf(sx[1], sx[2]))), 0.0f));
    int maxX = static_cast<int>(fminf(ceilf(fmaxf(sx[0], fmaxf(sx[1], sx[2]))), bufferWidth - 1.0f));
    int minY = static_cast<int>(fmaxf(floorf(fminf(sy[0], fminf(sy[1], sy[2]))), 0.0f));
    int maxY = static_cast<int>(fminf(ceilf(fmaxf(sy[0], fmaxf(sy[1], sy[2]))), bufferHeight - 1.0f));
    float inv = 1.0f / area;
    for (int y = minY; y <= maxY; y++) {
        float py = y + 0.5f;
        for (int x = minX; x <= maxX; x++) {
            float px = x + 0.5f;
            float w0 = ((sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py)) * inv;
            float w1 = ((sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py)) * inv;
            float w2 = 1.0f - w0 - w1;
            if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f)
                continue;
            float pw = w0 * iw[0] + w1 * iw[1] + w2 * iw[2];
            float depth = 1.0f / pw;
            size_t idx = static_cast<size_t>(y) * bufferWidth + x;
            if (depth >= depths[idx])
                continue;
            float k0 = w0 * iw[0] * depth;
            float k1 = w1 * iw[1] * depth;
            float k2 = w2 * iw[2] * depth;
            Vec3 col = v[0]->color * k0 + v[1]->color * k1 + v[2]->color * k2;
            float alpha = v[0]->alpha * k0 + v[1]->alpha * k1 + v[2]->alpha * k2;
            float fog = v[0]->fog * k0 + v[1]->fog * k1 + v[2]->fog * k2;
            if (o.terrain) {
                Vec3 world = v[0]->world * k0 + v[1]->world * k1 + v[2]->world * k2;
                col = ShadeTerrain(*o.terrain, col, alpha, world);
                alpha = 1.0f;
            } else if (o.texture) {
                float u = v[0]->u * k0 + v[1]->u * k1 + v[2]->u * k2;
                float tv = v[0]->v * k0 + v[1]->v * k1 + v[2]->v * k2;
                Vec4 t = SampleTexture(*o.texture, u, tv);
                col = Mul(col, Vec3(t.x, t.y, t.z));
                alpha *= t.w;
                if (o.detail) {
                    Vec4 d = SampleTexture(*o.detail, u * o.detailScale, tv * o.detailScale);
                    col = Mul(col, Vec3(d.x, d.y, d.z)) * 4.0f;
                }
            }
            if (o.blend == Blend::ALPHA_TEST && alpha < 0.5f)
                continue;
            col = Lerp(col, light.fogColor, fog);
            if (o.blend == Blend::ALPHA) {
                colors[idx] = Lerp(colors[idx], col, Clamp(alpha, 0.0f, 1.0f));
            } else if (o.blend == Blend::ADDITIVE) {
                colors[idx] = colors[idx] + col * alpha;
            } else {
                colors[idx] = col;
                depths[idx] = depth;
            }
        }
    }
}

std::vector<uint8_t> Raster::Resolve(int& outWidth, int& outHeight) const
{
    outWidth = bufferWidth / 2;
    outHeight = bufferHeight / 2;
    std::vector<uint8_t> out(static_cast<size_t>(outWidth) * outHeight * 3);
    for (int y = 0; y < outHeight; y++) {
        for (int x = 0; x < outWidth; x++) {
            Vec3 s = colors[(y * 2) * bufferWidth + x * 2] + colors[(y * 2) * bufferWidth + x * 2 + 1] +
                     colors[(y * 2 + 1) * bufferWidth + x * 2] + colors[(y * 2 + 1) * bufferWidth + x * 2 + 1];
            s = s * 0.25f;
            uint8_t* p = &out[(static_cast<size_t>(y) * outWidth + x) * 3];
            p[0] = static_cast<uint8_t>(Clamp(s.x, 0, 1) * 255.0f + 0.5f);
            p[1] = static_cast<uint8_t>(Clamp(s.y, 0, 1) * 255.0f + 0.5f);
            p[2] = static_cast<uint8_t>(Clamp(s.z, 0, 1) * 255.0f + 0.5f);
        }
    }
    return out;
}

// --- PNG writer

static uint32_t Crc(const uint8_t* data, size_t len, uint32_t crc)
{
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t c = n;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[n] = c;
        }
        ready = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < len; i++)
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

static void Put32(std::vector<uint8_t>& v, uint32_t x)
{
    v.push_back(static_cast<uint8_t>(x >> 24));
    v.push_back(static_cast<uint8_t>(x >> 16));
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x));
}

static void Chunk(FILE* f, const char* type, const std::vector<uint8_t>& data)
{
    std::vector<uint8_t> buf;
    Put32(buf, static_cast<uint32_t>(data.size()));
    buf.insert(buf.end(), type, type + 4);
    buf.insert(buf.end(), data.begin(), data.end());
    uint32_t crc = Crc(buf.data() + 4, buf.size() - 4, 0);
    Put32(buf, crc);
    fwrite(buf.data(), 1, buf.size(), f);
}

bool WritePng(const char* path, int width, int height, const uint8_t* pixels, int channels)
{
    FILE* f = fopen(path, "wb");
    if (!f)
        return false;
    static const uint8_t SIG[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    fwrite(SIG, 1, 8, f);
    std::vector<uint8_t> ihdr;
    Put32(ihdr, static_cast<uint32_t>(width));
    Put32(ihdr, static_cast<uint32_t>(height));
    ihdr.push_back(8);
    ihdr.push_back(channels == 4 ? 6 : 2);
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    Chunk(f, "IHDR", ihdr);
    std::vector<uint8_t> raw;
    size_t row = static_cast<size_t>(width) * channels;
    for (int y = 0; y < height; y++) {
        raw.push_back(0);
        raw.insert(raw.end(), pixels + y * row, pixels + (y + 1) * row);
    }
    std::vector<uint8_t> z;
    z.push_back(0x78);
    z.push_back(0x01);
    size_t pos = 0;
    uint32_t a = 1;
    uint32_t b = 0;
    for (uint8_t byte : raw) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    while (pos < raw.size() || pos == 0) {
        size_t n = raw.size() - pos;
        if (n > 65535)
            n = 65535;
        bool last = pos + n >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(static_cast<uint8_t>(n));
        z.push_back(static_cast<uint8_t>(n >> 8));
        z.push_back(static_cast<uint8_t>(~n));
        z.push_back(static_cast<uint8_t>(~n >> 8));
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
        pos += n;
        if (last)
            break;
    }
    Put32(z, (b << 16) | a);
    Chunk(f, "IDAT", z);
    Chunk(f, "IEND", std::vector<uint8_t>());
    fclose(f);
    return true;
}

} // namespace preview
