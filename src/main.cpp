#include <osg/Camera>
#include <osg/CopyOp>
#include <osg/Geode>
#include <osg/Geometry>
#include <osg/GraphicsContext>
#include <osg/Group>
#include <osg/Image>
#include <osg/Math>
#include <osg/MatrixTransform>
#include <osg/Notify>
#include <osg/PatchParameter>
#include <osg/Program>
#include <osg/Shader>
#include <osg/Texture2D>
#include <osg/Uniform>
#include <osg/Vec2>
#include <osg/Vec3>
#include <osg/Vec4>
#include <osg/Viewport>
#include <osgDB/ReadFile>
#include <osgDB/WriteFile>
#include <osgGA/GUIEventHandler>
#include <osgGA/TrackballManipulator>
#include <osgUtil/CullVisitor>
#include <osgViewer/Viewer>
#include <osgViewer/ViewerEventHandlers>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#ifndef SNOWGROUND_ROOT
#error SNOWGROUND_ROOT must be defined by CMake
#endif

namespace {

const char* kRoot = SNOWGROUND_ROOT;

// Phase 7 light rig — low sun for pit-wall / berm readability.
constexpr float kSunElevationDeg = 24.0f; // degrees above horizon (grazing)
constexpr float kSunAzimuthDeg = 210.0f;  // from +Z toward +X
const osg::Vec3 kLightColor(3.55f, 3.30f, 2.95f);   // slightly warm
const osg::Vec3 kSkyColor(0.20f, 0.24f, 0.32f);     // cool skylight
const osg::Vec3 kGroundColor(0.11f, 0.10f, 0.08f);  // warm ground bounce

osg::Vec3 makeSunDir(float elevDeg, float azimDeg)
{
    const float elev = osg::DegreesToRadians(elevDeg);
    const float azim = osg::DegreesToRadians(azimDeg);
    const float ch = std::cos(elev);
    // Sunlight travel direction (into the scene); FS uses L = normalize(-uLightDir).
    return osg::Vec3(ch * std::sin(azim), -std::sin(elev), ch * std::cos(azim));
}

const osg::Vec3 kLightDirWorld = makeSunDir(kSunElevationDeg, kSunAzimuthDeg);

constexpr float kWorldSize = 20.0f;
constexpr float kHalfExtent = 10.0f;
constexpr int kPatchCount = 96;
constexpr int kHeightMapRes = 1024;
constexpr float kBaseSnowHeight = 0.50f;
constexpr float kNoiseAmp = 0.10f;     // low-freq hills (plan/14 Step B)
constexpr float kNoiseAmpMid = 0.045f; // mid clumps ~0.2–0.4 m (plan/14 Step B)
constexpr float kMaxSnowHeight = 1.50f;
constexpr float kSphereRadius = 0.5f;
constexpr float kUvScale = 5.0f; // Step B: less tiling stretch on 2K Snow006

// Phase 5 — ball support + height stamp
// plan/14 Step A: slightly deeper sink + softer lip for powder feel
constexpr float kSphereSink = 0.25f;   // imprint depth (m); visible spherical cap
constexpr float kMinSnowHeight = 0.02f;
constexpr float kStampStep = kSphereRadius * 0.15f;
constexpr float kPenetrationEps = 1e-3f;
// Optional narrow soft at the sphere lip (world m). Not a 2D disk margin.
constexpr float kSoft3D = 0.038f;
// plan/14 Step B: lip height jitter (m), world-XZ noise
constexpr float kLipJitterAmp = 0.012f;

// Phase 6 — volume-conserving rim + snowfall + GPU deform
// Rim is bound to geometric contact radius R_contact = sqrt(2*r*sink - sink^2).
// plan/14 Step A: wider/shorter powder berm + compaction loss
constexpr float kBermWidth = 0.50f;          // rim ring width outside R_contact
constexpr float kConserveRatio = 0.82f;
constexpr float kMaxRimLift = 0.14f; // shorter berm — avoid molded clay ridge
constexpr float kSnowRate = 0.002f;          // m/s toward rest pits
constexpr float kSnowFillSoft = 0.12f;       // m; smoothstep width for fill weight
// plan/14 Step B: rim height multiply range via world-XZ noise
constexpr float kRimNoiseMin = 0.55f;
constexpr float kRimNoiseMax = 1.35f;
// plan/14 Step C: sparse debris bumps inside carved bowl (world m)
constexpr float kDebrisAmp = 0.018f;
constexpr float kDebrisThresh = 0.84f; // higher = sparser

float contactRadius(float radius, float sink)
{
    const float s = std::min(std::max(sink, 0.0f), radius * 2.0f - 1e-6f);
    return std::sqrt(std::max(0.0f, 2.0f * radius * s - s * s));
}

// Sphere lower surface Y at (wx,wz). Returns false when outside the horizontal disk.
bool sphereLowerY(float wx, float wz, float cx, float cy, float cz, float radius, float& outY)
{
    const float dx = wx - cx;
    const float dz = wz - cz;
    const float d2 = dx * dx + dz * dz;
    const float r2 = radius * radius;
    if (d2 >= r2)
    {
        return false;
    }
    outY = cy - std::sqrt(r2 - d2);
    return true;
}

// CSG carve blend target (caller still takes min with oldH). Narrow lip soft only.
// wx/wz: world XZ for lip irregularity (plan/14 Step B). Defined after lipJitter().
float carveSphereTarget(float oldH, float ySurf, float d, float radius, float wx, float wz);

std::string shaderPath(const char* fileName)
{
    return std::string(kRoot) + "/shaders/" + fileName;
}

std::string texturePath(const char* fileName)
{
    return std::string(kRoot) + "/assets/textures/" + fileName;
}

std::string readTextFile(const std::string& path)
{
    std::ifstream in(path.c_str(), std::ios::in | std::ios::binary);
    if (!in)
    {
        return {};
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

osg::ref_ptr<osg::Program> loadPbrProgram()
{
    const std::string vertPath = shaderPath("pbr.vert");
    const std::string fragPath = shaderPath("pbr.frag");
    const std::string vertSrc = readTextFile(vertPath);
    const std::string fragSrc = readTextFile(fragPath);

    if (vertSrc.empty() || fragSrc.empty())
    {
        std::cerr << "Failed to load shaders:\n  " << vertPath << "\n  " << fragPath << std::endl;
        return {};
    }

    osg::ref_ptr<osg::Program> program = new osg::Program;
    program->setName("PBR");
    program->addShader(new osg::Shader(osg::Shader::VERTEX, vertSrc));
    program->addShader(new osg::Shader(osg::Shader::FRAGMENT, fragSrc));
    return program;
}

osg::ref_ptr<osg::Program> loadSnowProgram()
{
    const std::string vertPath = shaderPath("snow.vert");
    const std::string tescPath = shaderPath("snow.tesc");
    const std::string tesePath = shaderPath("snow.tese");
    const std::string fragPath = shaderPath("snow.frag");

    const std::string vertSrc = readTextFile(vertPath);
    const std::string tescSrc = readTextFile(tescPath);
    const std::string teseSrc = readTextFile(tesePath);
    const std::string fragSrc = readTextFile(fragPath);

    if (vertSrc.empty() || tescSrc.empty() || teseSrc.empty() || fragSrc.empty())
    {
        std::cerr << "Failed to load snow shaders:\n  " << vertPath << "\n  " << tescPath
                  << "\n  " << tesePath << "\n  " << fragPath << std::endl;
        return {};
    }

    osg::ref_ptr<osg::Program> program = new osg::Program;
    program->setName("SnowTessPBR");
    program->addShader(new osg::Shader(osg::Shader::VERTEX, vertSrc));
    program->addShader(new osg::Shader(osg::Shader::TESSCONTROL, tescSrc));
    program->addShader(new osg::Shader(osg::Shader::TESSEVALUATION, teseSrc));
    program->addShader(new osg::Shader(osg::Shader::FRAGMENT, fragSrc));
    return program;
}

osg::ref_ptr<osg::Texture2D> loadTexture2D(const std::string& path)
{
    osg::ref_ptr<osg::Image> image = osgDB::readRefImageFile(path);
    if (!image)
    {
        std::cerr << "Failed to load texture: " << path << std::endl;
        return {};
    }

    osg::ref_ptr<osg::Texture2D> tex = new osg::Texture2D(image.get());
    tex->setWrap(osg::Texture::WRAP_S, osg::Texture::REPEAT);
    tex->setWrap(osg::Texture::WRAP_T, osg::Texture::REPEAT);
    tex->setFilter(osg::Texture::MIN_FILTER, osg::Texture::LINEAR_MIPMAP_LINEAR);
    tex->setFilter(osg::Texture::MAG_FILTER, osg::Texture::LINEAR);
    tex->setMaxAnisotropy(8.0f);
    tex->setResizeNonPowerOfTwoHint(false);
    return tex;
}

float hash2d(int x, int z)
{
    unsigned n = static_cast<unsigned>(x * 374761393 + z * 668265263);
    n = (n ^ (n >> 13)) * 1274126177u;
    return static_cast<float>(n & 0xFFFFu) / 65535.0f;
}

float smoothNoise(float x, float z)
{
    const int x0 = static_cast<int>(std::floor(x));
    const int z0 = static_cast<int>(std::floor(z));
    const float fx = x - static_cast<float>(x0);
    const float fz = z - static_cast<float>(z0);
    const float ux = fx * fx * (3.0f - 2.0f * fx);
    const float uz = fz * fz * (3.0f - 2.0f * fz);

    const float a = hash2d(x0, z0);
    const float b = hash2d(x0 + 1, z0);
    const float c = hash2d(x0, z0 + 1);
    const float d = hash2d(x0 + 1, z0 + 1);
    const float ab = a + (b - a) * ux;
    const float cd = c + (d - c) * ux;
    return ab + (cd - ab) * uz;
}

float lowFreqNoise(float x, float z)
{
    // Multi-octave value noise in roughly [-1, 1]; keep low frequencies for visible hills.
    float n = 0.0f;
    n += smoothNoise(x * 0.05f, z * 0.05f) * 1.00f;
    n += smoothNoise(x * 0.12f, z * 0.12f) * 0.50f;
    n += smoothNoise(x * 0.28f, z * 0.28f) * 0.25f;
    n = n / (1.00f + 0.50f + 0.25f);
    return n * 2.0f - 1.0f;
}

float midFreqNoise(float x, float z)
{
    // Centimeter-to-decimeter clumps for loose rest snow (plan/14 Step B).
    float n = 0.0f;
    n += smoothNoise(x * 2.5f, z * 2.5f) * 1.00f;
    n += smoothNoise(x * 5.0f + 3.1f, z * 5.0f + 1.7f) * 0.50f;
    n = n / (1.00f + 0.50f);
    return n * 2.0f - 1.0f;
}

// World-XZ factor in [kRimNoiseMin, kRimNoiseMax] — must match deform.frag.
float rimNoiseFactor(float wx, float wz)
{
    const float n = smoothNoise(wx * 1.6f, wz * 1.6f) * 0.60f
                  + smoothNoise(wx * 4.2f + 17.0f, wz * 4.2f + 9.0f) * 0.40f;
    return kRimNoiseMin + (kRimNoiseMax - kRimNoiseMin) * n;
}

float lipJitter(float wx, float wz, float d, float radius)
{
    if (kLipJitterAmp <= 1e-6f || kSoft3D <= 1e-6f)
    {
        return 0.0f;
    }
    const float edgeDist = radius - d;
    // Strongest at the lip, fades toward bowl center.
    const float band = 1.0f - osg::clampTo(edgeDist / (kSoft3D * 3.0f), 0.0f, 1.0f);
    const float bandS = band * band * (3.0f - 2.0f * band);
    const float n = smoothNoise(wx * 6.0f, wz * 6.0f) * 2.0f - 1.0f;
    return n * kLipJitterAmp * bandS;
}

// Sparse crumb bumps inside the contact disk (plan/14 Step C). Returns added height.
float debrisBump(float wx, float wz, float d, float rContact, float h, float restH)
{
    if (kDebrisAmp <= 1e-6f || d >= rContact || h >= restH - 0.01f)
    {
        return 0.0f;
    }
    const float n = smoothNoise(wx * 8.0f + 2.3f, wz * 8.0f + 5.1f);
    if (n < kDebrisThresh)
    {
        return 0.0f;
    }
    const float t = (n - kDebrisThresh) / std::max(1e-3f, 1.0f - kDebrisThresh);
    // Fade near contact circle so crumbs don't form a hard ring.
    const float edgeFade = 1.0f - osg::clampTo(d / std::max(rContact, 1e-3f), 0.0f, 1.0f);
    const float bump = t * t * kDebrisAmp * edgeFade;
    const float room = restH - 0.008f - h;
    return std::max(0.0f, std::min(bump, room));
}

float carveSphereTarget(float oldH, float ySurf, float d, float radius, float wx, float wz)
{
    ySurf += lipJitter(wx, wz, d, radius);
    const float hard = std::max(kMinSnowHeight, ySurf);
    if (kSoft3D <= 1e-6f || d <= radius - kSoft3D)
    {
        return hard;
    }
    // d in (radius - soft, radius): blend toward hard so the lip is not a cliff texel.
    const float t = std::max(0.0f, std::min(1.0f, (radius - d) / kSoft3D));
    const float soft = t * t * (3.0f - 2.0f * t);
    return oldH + (hard - oldH) * soft;
}

float snowHeightAt(float wx, float wz)
{
    // Initial fill only; runtime support/stamp reads the height image.
    float h = kBaseSnowHeight;
    h += 0.45f * std::sin(wx * 0.70f);
    h += 0.35f * std::cos(wz * 0.65f);
    h += 0.15f * std::sin(wx * 1.40f + wz * 1.10f);
    h += kNoiseAmp * lowFreqNoise(wx, wz);
    h += kNoiseAmpMid * midFreqNoise(wx, wz);
    return osg::clampTo(h, 0.05f, kMaxSnowHeight);
}

osg::Vec2 worldToUv(float wx, float wz)
{
    return osg::Vec2(wx / kWorldSize + 0.5f, wz / kWorldSize + 0.5f);
}

float sampleHeightBilinear(const osg::Image* image, float wx, float wz)
{
    if (!image || !image->data())
    {
        return kBaseSnowHeight;
    }

    const int w = image->s();
    const int h = image->t();
    if (w < 1 || h < 1)
    {
        return kBaseSnowHeight;
    }

    const osg::Vec2 uv = worldToUv(wx, wz);
    const float fx = osg::clampTo(uv.x(), 0.0f, 1.0f) * static_cast<float>(w) - 0.5f;
    const float fy = osg::clampTo(uv.y(), 0.0f, 1.0f) * static_cast<float>(h) - 0.5f;

    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const int x1 = x0 + 1;
    const int y1 = y0 + 1;
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const auto clampIndex = [](int v, int maxExclusive) {
        return std::max(0, std::min(v, maxExclusive - 1));
    };
    const int ix0 = clampIndex(x0, w);
    const int ix1 = clampIndex(x1, w);
    const int iy0 = clampIndex(y0, h);
    const int iy1 = clampIndex(y1, h);

    const float* data = reinterpret_cast<const float*>(image->data());
    const float a = data[iy0 * w + ix0];
    const float b = data[iy0 * w + ix1];
    const float c = data[iy1 * w + ix0];
    const float d = data[iy1 * w + ix1];
    const float ab = a + (b - a) * tx;
    const float cd = c + (d - c) * tx;
    return ab + (cd - ab) * ty;
}

float rimWeight(float d, float rInner, float rOuter, float wx, float wz)
{
    if (d <= rInner || d >= rOuter || rOuter <= rInner)
    {
        return 0.0f;
    }
    const float t = (d - rInner) / (rOuter - rInner);
    // Smooth hump; outerBias shifts mass toward the outer powder pile (plan/14 Step A).
    const float rise = t * t * (3.0f - 2.0f * t);
    const float hump = rise * (1.0f - rise) * 4.0f;
    const float outerBias = 0.65f + 0.35f * t;
    // Slightly lower peak vs old mid-ring spike — shorter berm profile.
    const float base = hump * outerBias * 0.85f;
    return base * rimNoiseFactor(wx, wz);
}

void stampHeightConserve(osg::Image* image,
                         osg::Image* restImage,
                         osg::Texture2D* texture,
                         float cx,
                         float cz,
                         float radius);

// Swept-sphere CSG along segment (p0→p1): each texel uses the nearest sphere on the path.
void stampHeightConserveSwept(osg::Image* image,
                              osg::Image* restImage,
                              osg::Texture2D* texture,
                              float x0,
                              float z0,
                              float x1,
                              float z1,
                              float radius)
{
    if (!image || !image->data())
    {
        return;
    }

    const int w = image->s();
    const int h = image->t();
    if (w < 1 || h < 1)
    {
        return;
    }

    const float segDx = x1 - x0;
    const float segDz = z1 - z0;
    const float segLen2 = segDx * segDx + segDz * segDz;
    if (segLen2 < 1e-12f)
    {
        stampHeightConserve(image, restImage, texture, x1, z1, radius);
        return;
    }

    const float rContact = contactRadius(radius, kSphereSink);
    const float rInner = rContact;
    const float rOuter = rContact + kBermWidth;
    const float aabbPad = std::max(radius, rOuter);
    const float minX = std::min(x0, x1) - aabbPad;
    const float maxX = std::max(x0, x1) + aabbPad;
    const float minZ = std::min(z0, z1) - aabbPad;
    const float maxZ = std::max(z0, z1) + aabbPad;
    const float texelArea = (kWorldSize / static_cast<float>(w)) * (kWorldSize / static_cast<float>(h));

    const osg::Vec2 uvMin = worldToUv(minX, minZ);
    const osg::Vec2 uvMax = worldToUv(maxX, maxZ);
    int ix0 = static_cast<int>(std::floor(uvMin.x() * static_cast<float>(w)));
    int ix1 = static_cast<int>(std::ceil(uvMax.x() * static_cast<float>(w)));
    int iz0 = static_cast<int>(std::floor(uvMin.y() * static_cast<float>(h)));
    int iz1 = static_cast<int>(std::ceil(uvMax.y() * static_cast<float>(h)));
    ix0 = std::max(0, ix0);
    iz0 = std::max(0, iz0);
    ix1 = std::min(w - 1, ix1);
    iz1 = std::min(h - 1, iz1);

    float* data = reinterpret_cast<float*>(image->data());
    float excavated = 0.0f;
    bool wrote = false;

    auto closestOnSeg = [&](float wx, float wz, float& cx, float& cz, float& dist) {
        const float t = std::max(0.0f, std::min(1.0f,
            ((wx - x0) * segDx + (wz - z0) * segDz) / segLen2));
        cx = x0 + segDx * t;
        cz = z0 + segDz * t;
        const float ddx = wx - cx;
        const float ddz = wz - cz;
        dist = std::sqrt(ddx * ddx + ddz * ddz);
    };

    // Pass 1: swept sphere CSG.
    for (int z = iz0; z <= iz1; ++z)
    {
        const float v = (static_cast<float>(z) + 0.5f) / static_cast<float>(h);
        const float wz = (v - 0.5f) * kWorldSize;
        for (int x = ix0; x <= ix1; ++x)
        {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
            const float wx = (u - 0.5f) * kWorldSize;
            float cx = 0.0f;
            float cz = 0.0f;
            float d = 0.0f;
            closestOnSeg(wx, wz, cx, cz, d);
            if (d >= radius)
            {
                continue;
            }

            const float restH = sampleHeightBilinear(restImage ? restImage : image, cx, cz);
            const float sphereCenterY = restH + radius - kSphereSink;
            float ySurf = 0.0f;
            if (!sphereLowerY(wx, wz, cx, sphereCenterY, cz, radius, ySurf))
            {
                continue;
            }

            const float oldH = data[z * w + x];
            const float blended = carveSphereTarget(oldH, ySurf, d, radius, wx, wz);
            const float newH = std::min(oldH, blended);
            const float deltaMinus = oldH - newH;
            if (deltaMinus > 0.0f)
            {
                data[z * w + x] = newH;
                excavated += deltaMinus * texelArea;
                wrote = true;
            }
        }
    }

    // Pass 2: rim along the capsule corridor outside R_contact.
    const float volumeToPile = excavated * kConserveRatio;
    if (volumeToPile > 1e-8f)
    {
        float weightSum = 0.0f;
        for (int z = iz0; z <= iz1; ++z)
        {
            const float v = (static_cast<float>(z) + 0.5f) / static_cast<float>(h);
            const float wz = (v - 0.5f) * kWorldSize;
            for (int x = ix0; x <= ix1; ++x)
            {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
                const float wx = (u - 0.5f) * kWorldSize;
                float cx = 0.0f;
                float cz = 0.0f;
                float d = 0.0f;
                closestOnSeg(wx, wz, cx, cz, d);
                weightSum += rimWeight(d, rInner, rOuter, wx, wz);
            }
        }

        if (weightSum > 1e-8f)
        {
            for (int z = iz0; z <= iz1; ++z)
            {
                const float v = (static_cast<float>(z) + 0.5f) / static_cast<float>(h);
                const float wz = (v - 0.5f) * kWorldSize;
                for (int x = ix0; x <= ix1; ++x)
                {
                    const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
                    const float wx = (u - 0.5f) * kWorldSize;
                    float cx = 0.0f;
                    float cz = 0.0f;
                    float d = 0.0f;
                    closestOnSeg(wx, wz, cx, cz, d);
                    const float wgt = rimWeight(d, rInner, rOuter, wx, wz);
                    if (wgt <= 0.0f)
                    {
                        continue;
                    }
                    const float oldH = data[z * w + x];
                    float restHere = oldH;
                    if (restImage && restImage->data() &&
                        restImage->s() == w && restImage->t() == h)
                    {
                        restHere = reinterpret_cast<const float*>(restImage->data())[z * w + x];
                    }
                    if (oldH < restHere - 0.03f)
                    {
                        continue;
                    }
                    float lift = (volumeToPile * wgt / weightSum) / texelArea;
                    lift = std::min(lift, kMaxRimLift);
                    const float cap = restHere + kMaxRimLift;
                    const float newH = std::min(kMaxSnowHeight, std::min(cap, oldH + lift));
                    if (newH > oldH)
                    {
                        data[z * w + x] = newH;
                        wrote = true;
                    }
                }
            }
        }
    }

    // Pass 3: sparse debris crumbs inside R_contact (plan/14 Step C).
    for (int z = iz0; z <= iz1; ++z)
    {
        const float v = (static_cast<float>(z) + 0.5f) / static_cast<float>(h);
        const float wz = (v - 0.5f) * kWorldSize;
        for (int x = ix0; x <= ix1; ++x)
        {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
            const float wx = (u - 0.5f) * kWorldSize;
            float scx = 0.0f;
            float scz = 0.0f;
            float d = 0.0f;
            closestOnSeg(wx, wz, scx, scz, d);
            float restHere = data[z * w + x];
            if (restImage && restImage->data() &&
                restImage->s() == w && restImage->t() == h)
            {
                restHere = reinterpret_cast<const float*>(restImage->data())[z * w + x];
            }
            const float bump = debrisBump(wx, wz, d, rContact, data[z * w + x], restHere);
            if (bump > 1e-6f)
            {
                data[z * w + x] = std::min(kMaxSnowHeight, data[z * w + x] + bump);
                wrote = true;
            }
        }
    }

    if (wrote)
    {
        image->dirty();
        if (texture)
        {
            texture->dirtyTextureObject();
        }
    }
}

void stampHeightConserve(osg::Image* image,
                         osg::Image* restImage,
                         osg::Texture2D* texture,
                         float cx,
                         float cz,
                         float radius)
{
    if (!image || !image->data())
    {
        return;
    }

    const int w = image->s();
    const int h = image->t();
    if (w < 1 || h < 1)
    {
        return;
    }

    // CSG depth anchored to undeformed rest so overlapping sweeps do not dig to bedrock.
    const float restH = sampleHeightBilinear(restImage ? restImage : image, cx, cz);
    const float sphereCenterY = restH + radius - kSphereSink;
    const float rContact = contactRadius(radius, kSphereSink);
    const float rInner = rContact;
    const float rOuter = rContact + kBermWidth;
    const float texelArea = (kWorldSize / static_cast<float>(w)) * (kWorldSize / static_cast<float>(h));

    // AABB covering sphere disk + rim ring.
    const float aabbR = std::max(radius, rOuter);
    const osg::Vec2 uvMin = worldToUv(cx - aabbR, cz - aabbR);
    const osg::Vec2 uvMax = worldToUv(cx + aabbR, cz + aabbR);
    int x0 = static_cast<int>(std::floor(uvMin.x() * static_cast<float>(w)));
    int x1 = static_cast<int>(std::ceil(uvMax.x() * static_cast<float>(w)));
    int z0 = static_cast<int>(std::floor(uvMin.y() * static_cast<float>(h)));
    int z1 = static_cast<int>(std::ceil(uvMax.y() * static_cast<float>(h)));
    x0 = std::max(0, x0);
    z0 = std::max(0, z0);
    x1 = std::min(w - 1, x1);
    z1 = std::min(h - 1, z1);

    float* data = reinterpret_cast<float*>(image->data());
    float excavated = 0.0f;
    bool wrote = false;

    // Pass 1: sphere lower-surface CSG and integrate excavated volume.
    for (int z = z0; z <= z1; ++z)
    {
        const float v = (static_cast<float>(z) + 0.5f) / static_cast<float>(h);
        const float wz = (v - 0.5f) * kWorldSize;
        for (int x = x0; x <= x1; ++x)
        {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
            const float wx = (u - 0.5f) * kWorldSize;
            float ySurf = 0.0f;
            if (!sphereLowerY(wx, wz, cx, sphereCenterY, cz, radius, ySurf))
            {
                continue;
            }

            const float dx = wx - cx;
            const float dz = wz - cz;
            const float d = std::sqrt(dx * dx + dz * dz);
            const float oldH = data[z * w + x];
            const float blended = carveSphereTarget(oldH, ySurf, d, radius, wx, wz);
            const float newH = std::min(oldH, blended);
            const float deltaMinus = oldH - newH;
            if (deltaMinus > 0.0f)
            {
                data[z * w + x] = newH;
                excavated += deltaMinus * texelArea;
                wrote = true;
            }
        }
    }

    // Pass 2: distribute conserved volume onto the rim outside R_contact.
    const float volumeToPile = excavated * kConserveRatio;
    if (volumeToPile > 1e-8f)
    {
        float weightSum = 0.0f;
        for (int z = z0; z <= z1; ++z)
        {
            const float v = (static_cast<float>(z) + 0.5f) / static_cast<float>(h);
            const float wz = (v - 0.5f) * kWorldSize;
            for (int x = x0; x <= x1; ++x)
            {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
                const float wx = (u - 0.5f) * kWorldSize;
                const float dx = wx - cx;
                const float dz = wz - cz;
                const float d = std::sqrt(dx * dx + dz * dz);
                weightSum += rimWeight(d, rInner, rOuter, wx, wz);
            }
        }

        if (weightSum > 1e-8f)
        {
            for (int z = z0; z <= z1; ++z)
            {
                const float v = (static_cast<float>(z) + 0.5f) / static_cast<float>(h);
                const float wz = (v - 0.5f) * kWorldSize;
                for (int x = x0; x <= x1; ++x)
                {
                    const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
                    const float wx = (u - 0.5f) * kWorldSize;
                    const float dx = wx - cx;
                    const float dz = wz - cz;
                    const float d = std::sqrt(dx * dx + dz * dz);
                    const float wgt = rimWeight(d, rInner, rOuter, wx, wz);
                    if (wgt <= 0.0f)
                    {
                        continue;
                    }
                    const float oldH = data[z * w + x];
                    float restHere = oldH;
                    if (restImage && restImage->data() &&
                        restImage->s() == w && restImage->t() == h)
                    {
                        restHere = reinterpret_cast<const float*>(restImage->data())[z * w + x];
                    }
                    // Do not dump berm into already-carved pits from neighboring stamps.
                    if (oldH < restHere - 0.03f)
                    {
                        continue;
                    }
                    float lift = (volumeToPile * wgt / weightSum) / texelArea;
                    lift = std::min(lift, kMaxRimLift);
                    const float cap = restHere + kMaxRimLift;
                    const float newH = std::min(kMaxSnowHeight, std::min(cap, oldH + lift));
                    if (newH > oldH)
                    {
                        data[z * w + x] = newH;
                        wrote = true;
                    }
                }
            }
        }
    }

    // Pass 3: sparse debris crumbs inside R_contact (plan/14 Step C).
    for (int z = z0; z <= z1; ++z)
    {
        const float v = (static_cast<float>(z) + 0.5f) / static_cast<float>(h);
        const float wz = (v - 0.5f) * kWorldSize;
        for (int x = x0; x <= x1; ++x)
        {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
            const float wx = (u - 0.5f) * kWorldSize;
            const float dx = wx - cx;
            const float dz = wz - cz;
            const float d = std::sqrt(dx * dx + dz * dz);
            float restHere = data[z * w + x];
            if (restImage && restImage->data() &&
                restImage->s() == w && restImage->t() == h)
            {
                restHere = reinterpret_cast<const float*>(restImage->data())[z * w + x];
            }
            const float bump = debrisBump(wx, wz, d, rContact, data[z * w + x], restHere);
            if (bump > 1e-6f)
            {
                data[z * w + x] = std::min(kMaxSnowHeight, data[z * w + x] + bump);
                wrote = true;
            }
        }
    }

    if (wrote)
    {
        image->dirty();
        if (texture)
        {
            texture->dirtyTextureObject();
        }
    }
}

void accumulateSnow(osg::Image* image,
                    osg::Image* restImage,
                    osg::Texture2D* texture,
                    float dt)
{
    if (!image || !image->data() || dt <= 0.0f || kSnowRate <= 0.0f)
    {
        return;
    }

    const int w = image->s();
    const int h = image->t();
    if (w < 1 || h < 1)
    {
        return;
    }

    float* data = reinterpret_cast<float*>(image->data());
    const float* rest = restImage && restImage->data()
                            ? reinterpret_cast<const float*>(restImage->data())
                            : data;
    const float soft = std::max(1e-4f, kSnowFillSoft);
    bool wrote = false;

    for (int i = 0; i < w * h; ++i)
    {
        const float oldH = data[i];
        const float restH = rest[i];
        const float deficit = restH - oldH;
        float fillWeight = 0.0f;
        if (deficit > 0.0f)
        {
            const float t = osg::clampTo(deficit / soft, 0.0f, 1.0f);
            fillWeight = t * t * (3.0f - 2.0f * t);
        }
        // Slight baseline snowfall everywhere so flat snow also grows slowly.
        fillWeight = std::max(fillWeight, 0.15f);
        const float add = kSnowRate * dt * fillWeight;
        const float newH = std::min(kMaxSnowHeight, oldH + add);
        if (newH > oldH)
        {
            data[i] = newH;
            wrote = true;
        }
    }

    if (wrote)
    {
        image->dirty();
        if (texture)
        {
            texture->dirtyTextureObject();
        }
    }
}

osg::ref_ptr<osg::Texture2D> createHeightMapTexture()
{
#ifndef GL_R32F
#define GL_R32F 0x822E
#endif
    // R32F meters — 8-bit RGB was causing Minecraft-like contour bands in lighting.
    osg::ref_ptr<osg::Image> image = new osg::Image;
    image->allocateImage(kHeightMapRes, kHeightMapRes, 1, GL_RED, GL_FLOAT);
    image->setInternalTextureFormat(GL_R32F);

    float* data = reinterpret_cast<float*>(image->data());
    float hMin = 1e9f;
    float hMax = -1e9f;
    for (int z = 0; z < kHeightMapRes; ++z)
    {
        for (int x = 0; x < kHeightMapRes; ++x)
        {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kHeightMapRes);
            const float v = (static_cast<float>(z) + 0.5f) / static_cast<float>(kHeightMapRes);
            const float wx = (u - 0.5f) * kWorldSize;
            const float wz = (v - 0.5f) * kWorldSize;

            const float h = snowHeightAt(wx, wz);
            hMin = std::min(hMin, h);
            hMax = std::max(hMax, h);
            data[z * kHeightMapRes + x] = h;
        }
    }

    std::cout << "Height map R32F " << kHeightMapRes << "x" << kHeightMapRes
              << " range: " << hMin << " .. " << hMax << " m" << std::endl;

    osg::ref_ptr<osg::Texture2D> tex = new osg::Texture2D(image.get());
    tex->setInternalFormatMode(osg::Texture::USE_USER_DEFINED_FORMAT);
    tex->setInternalFormat(GL_R32F);
    tex->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
    tex->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);
    tex->setFilter(osg::Texture::MIN_FILTER, osg::Texture::LINEAR);
    tex->setFilter(osg::Texture::MAG_FILTER, osg::Texture::LINEAR);
    tex->setResizeNonPowerOfTwoHint(false);
    tex->setUnRefImageDataAfterApply(false);
    return tex;
}

void applySharedLightRig(osg::StateSet* ss)
{
    ss->addUniform(new osg::Uniform("uLightDir", kLightDirWorld));
    ss->addUniform(new osg::Uniform("uCameraPos", osg::Vec3(5.0f, 3.5f, 5.0f)));
    ss->addUniform(new osg::Uniform("uLightColor", kLightColor));
    ss->addUniform(new osg::Uniform("uSkyColor", kSkyColor));
    ss->addUniform(new osg::Uniform("uGroundColor", kGroundColor));
}

void applyPbr(osg::StateSet* ss,
              osg::Program* program,
              const osg::Vec3& albedo,
              float roughness,
              bool useTextures,
              osg::Texture2D* albedoMap,
              osg::Texture2D* roughnessMap)
{
    ss->setAttributeAndModes(program, osg::StateAttribute::ON);
    ss->setMode(GL_CULL_FACE, osg::StateAttribute::OFF);

    applySharedLightRig(ss);
    ss->addUniform(new osg::Uniform("uAlbedo", albedo));
    ss->addUniform(new osg::Uniform("uRoughness", roughness));
    ss->addUniform(new osg::Uniform("uMetallic", 0.0f));
    ss->addUniform(new osg::Uniform("uAo", 1.0f));

    const bool haveMaps = useTextures && albedoMap && roughnessMap;
    ss->addUniform(new osg::Uniform("uUseAlbedoMap", haveMaps ? 1.0f : 0.0f));
    ss->addUniform(new osg::Uniform("uUseRoughMap", haveMaps ? 1.0f : 0.0f));
    ss->addUniform(new osg::Uniform("uUseNormalMap", 0.0f));

    ss->addUniform(new osg::Uniform("uAlbedoMap", 0));
    ss->addUniform(new osg::Uniform("uRoughnessMap", 1));
    ss->addUniform(new osg::Uniform("uNormalMap", 2));

    if (haveMaps)
    {
        ss->setTextureAttributeAndModes(0, albedoMap, osg::StateAttribute::ON);
        ss->setTextureAttributeAndModes(1, roughnessMap, osg::StateAttribute::ON);
    }
}

void applySnowPbr(osg::StateSet* ss,
                  osg::Program* program,
                  osg::Texture2D* heightMap,
                  osg::Texture2D* restHeightMap,
                  osg::Texture2D* albedoMap,
                  osg::Texture2D* roughnessMap,
                  osg::Texture2D* normalMap)
{
    ss->setAttributeAndModes(program, osg::StateAttribute::ON);
    ss->setAttribute(new osg::PatchParameter(4));
    ss->setMode(GL_CULL_FACE, osg::StateAttribute::OFF);

    applySharedLightRig(ss);
    ss->addUniform(new osg::Uniform("uAlbedo", osg::Vec3(1.0f, 1.0f, 1.0f)));
    // Powder base: higher roughness = less wet-ice sheen (plan/14 shiny fix).
    ss->addUniform(new osg::Uniform("uRoughness", 0.74f));
    ss->addUniform(new osg::Uniform("uMetallic", 0.0f));
    ss->addUniform(new osg::Uniform("uAo", 1.0f));
    ss->addUniform(new osg::Uniform("uContactAoStrength", 0.72f));
    ss->addUniform(new osg::Uniform("uContactAoRange", 0.18f)); // meters of depression
    ss->addUniform(new osg::Uniform("uSssStrength", 0.42f));
    // Crystal glints kept sparse/quiet — was reading as wet plastic at 0.35.
    ss->addUniform(new osg::Uniform("uSparkleStrength", 0.12f));
    ss->addUniform(new osg::Uniform("uGrainStrength", 0.0f));
    ss->addUniform(new osg::Uniform("uContactShadeStrength", 0.65f));
    // plan/14 Step C: compact/loose shading (0 = off)
    ss->addUniform(new osg::Uniform("uCompactStrength", 1.0f));
    ss->addUniform(new osg::Uniform("uLooseRoughBoost", 0.10f));
    ss->addUniform(new osg::Uniform("uCompactSinkRef", kSphereSink));
    ss->addUniform(new osg::Uniform("uSphereXZ", osg::Vec2(0.0f, 0.0f)));
    ss->addUniform(new osg::Uniform("uSphereRadius", kSphereRadius));
    ss->addUniform(new osg::Uniform("uUseAlbedoMap", 1.0f));
    ss->addUniform(new osg::Uniform("uUseRoughMap", 1.0f));
    ss->addUniform(new osg::Uniform("uUseNormalMap", normalMap ? 1.0f : 0.0f));
    ss->addUniform(new osg::Uniform("uNormalStrength", 0.85f));
    ss->addUniform(new osg::Uniform("uWorldSize", kWorldSize));
    ss->addUniform(new osg::Uniform("uTexelSize", 1.0f / static_cast<float>(kHeightMapRes)));
    ss->addUniform(new osg::Uniform("uUvScale", kUvScale));
    // Step 10 A+B: wall-fade detail + steep macro-normal stabilize (shared slope thresholds).
    ss->addUniform(new osg::Uniform("uWallFadeStart", 0.7f));
    ss->addUniform(new osg::Uniform("uWallFadeEnd", 2.8f));
    ss->addUniform(new osg::Uniform("uWallNormalBlend", 0.65f));
    // Step 10 C: triplanar grain on steep walls (fixes plastic bare-macro look after A).
    ss->addUniform(new osg::Uniform("uUseTriplanar", 1.0f));
    ss->addUniform(new osg::Uniform("uTriSharpness", 6.0f));
    // Denser wall tiling so side grain reads clearly (planar stays on vTexCoord / kUvScale).
    ss->addUniform(new osg::Uniform("uTriScale", (kUvScale / kWorldSize) * 2.0f));

    ss->addUniform(new osg::Uniform("uAlbedoMap", 0));
    ss->addUniform(new osg::Uniform("uRoughnessMap", 1));
    ss->addUniform(new osg::Uniform("uNormalMap", 2));
    ss->addUniform(new osg::Uniform("uHeightMap", 3));
    ss->addUniform(new osg::Uniform("uRestHeight", 4));

    ss->setTextureAttributeAndModes(0, albedoMap, osg::StateAttribute::ON);
    ss->setTextureAttributeAndModes(1, roughnessMap, osg::StateAttribute::ON);
    if (normalMap)
    {
        ss->setTextureAttributeAndModes(2, normalMap, osg::StateAttribute::ON);
    }
    ss->setTextureAttributeAndModes(3, heightMap, osg::StateAttribute::ON);
    if (restHeightMap)
    {
        ss->setTextureAttributeAndModes(4, restHeightMap, osg::StateAttribute::ON);
    }
}

class SnowPatchBoundCallback : public osg::Drawable::ComputeBoundingBoxCallback
{
public:
    osg::BoundingBox computeBound(const osg::Drawable&) const override
    {
        return osg::BoundingBox(-kHalfExtent, 0.0f, -kHalfExtent,
                                kHalfExtent, kMaxSnowHeight, kHalfExtent);
    }
};

// 20m x 20m, 64x64 quad patches, Y=0; height comes from TES.
osg::ref_ptr<osg::Geode> createSnowPatches()
{
    osg::ref_ptr<osg::Vec3Array> positions = new osg::Vec3Array;
    osg::ref_ptr<osg::Vec2Array> texcoords = new osg::Vec2Array;

    const int n = kPatchCount;
    positions->reserve(static_cast<unsigned>((n * n) * 4));
    texcoords->reserve(static_cast<unsigned>((n * n) * 4));

    for (int iz = 0; iz < n; ++iz)
    {
        for (int ix = 0; ix < n; ++ix)
        {
            const float u0 = static_cast<float>(ix) / static_cast<float>(n);
            const float u1 = static_cast<float>(ix + 1) / static_cast<float>(n);
            const float v0 = static_cast<float>(iz) / static_cast<float>(n);
            const float v1 = static_cast<float>(iz + 1) / static_cast<float>(n);

            const float x0 = (u0 - 0.5f) * kWorldSize;
            const float x1 = (u1 - 0.5f) * kWorldSize;
            const float z0 = (v0 - 0.5f) * kWorldSize;
            const float z1 = (v1 - 0.5f) * kWorldSize;

            // Quad winding: 0-1 / 3-2 (ccw when viewed from +Y).
            positions->push_back(osg::Vec3(x0, 0.0f, z0));
            positions->push_back(osg::Vec3(x1, 0.0f, z0));
            positions->push_back(osg::Vec3(x1, 0.0f, z1));
            positions->push_back(osg::Vec3(x0, 0.0f, z1));

            texcoords->push_back(osg::Vec2(u0, v0));
            texcoords->push_back(osg::Vec2(u1, v0));
            texcoords->push_back(osg::Vec2(u1, v1));
            texcoords->push_back(osg::Vec2(u0, v1));
        }
    }

    osg::ref_ptr<osg::Vec4Array> colors = new osg::Vec4Array;
    colors->push_back(osg::Vec4(1.0f, 1.0f, 1.0f, 1.0f));

    osg::ref_ptr<osg::Geometry> geometry = new osg::Geometry;
    geometry->setVertexArray(positions.get());
    geometry->setTexCoordArray(0, texcoords.get());
    geometry->setColorArray(colors.get(), osg::Array::BIND_OVERALL);
    geometry->addPrimitiveSet(
        new osg::DrawArrays(osg::PrimitiveSet::PATCHES, 0, static_cast<GLsizei>(positions->size())));
    geometry->setUseDisplayList(false);
    geometry->setUseVertexBufferObjects(true);
    geometry->setComputeBoundingBoxCallback(new SnowPatchBoundCallback);
    geometry->setInitialBound(osg::BoundingBox(-kHalfExtent, 0.0f, -kHalfExtent,
                                                 kHalfExtent, kMaxSnowHeight, kHalfExtent));

    osg::ref_ptr<osg::Geode> geode = new osg::Geode;
    geode->addDrawable(geometry.get());
    geode->setName("SnowPatches");
    return geode;
}

// Sphere radius 0.5 m, center at local origin (world pose via MatrixTransform).
osg::ref_ptr<osg::Geode> createSphere()
{
    const float radius = kSphereRadius;
    const unsigned stacks = 32;
    const unsigned slices = 48;

    osg::ref_ptr<osg::Vec3Array> positions = new osg::Vec3Array;
    osg::ref_ptr<osg::Vec3Array> normals = new osg::Vec3Array;
    osg::ref_ptr<osg::Vec2Array> texcoords = new osg::Vec2Array;
    osg::ref_ptr<osg::DrawElementsUInt> indices =
        new osg::DrawElementsUInt(osg::PrimitiveSet::TRIANGLES);

    for (unsigned i = 0; i <= stacks; ++i)
    {
        const float v = static_cast<float>(i) / static_cast<float>(stacks);
        const float phi = v * static_cast<float>(osg::PI);
        const float y = std::cos(phi);
        const float r = std::sin(phi);
        for (unsigned j = 0; j <= slices; ++j)
        {
            const float u = static_cast<float>(j) / static_cast<float>(slices);
            const float theta = u * 2.0f * static_cast<float>(osg::PI);
            const float x = r * std::cos(theta);
            const float z = r * std::sin(theta);
            const osg::Vec3 n(x, y, z);
            normals->push_back(n);
            positions->push_back(n * radius);
            texcoords->push_back(osg::Vec2(u, v));
        }
    }

    const unsigned ring = slices + 1;
    for (unsigned i = 0; i < stacks; ++i)
    {
        for (unsigned j = 0; j < slices; ++j)
        {
            const unsigned a = i * ring + j;
            const unsigned b = a + ring;
            indices->push_back(a);
            indices->push_back(b);
            indices->push_back(a + 1);
            indices->push_back(a + 1);
            indices->push_back(b);
            indices->push_back(b + 1);
        }
    }

    osg::ref_ptr<osg::Vec4Array> colors = new osg::Vec4Array;
    colors->push_back(osg::Vec4(1.0f, 1.0f, 1.0f, 1.0f));

    osg::ref_ptr<osg::Geometry> geometry = new osg::Geometry;
    geometry->setVertexArray(positions.get());
    normals->setBinding(osg::Array::BIND_PER_VERTEX);
    geometry->setNormalArray(normals.get());
    geometry->setTexCoordArray(0, texcoords.get());
    geometry->setColorArray(colors.get(), osg::Array::BIND_OVERALL);
    geometry->addPrimitiveSet(indices.get());
    geometry->setUseDisplayList(false);
    geometry->setUseVertexBufferObjects(true);

    osg::ref_ptr<osg::Geode> geode = new osg::Geode;
    geode->addDrawable(geometry.get());
    geode->setName("SnowSphere");
    return geode;
}

bool computeWorldRay(osg::View* view, float mx, float my, osg::Vec3d& nearW, osg::Vec3d& farW)
{
    if (!view)
    {
        return false;
    }
    osg::Camera* cam = view->getCamera();
    if (!cam || !cam->getViewport())
    {
        return false;
    }

    const osg::Matrixd inv = osg::Matrixd::inverse(
        cam->getViewMatrix() * cam->getProjectionMatrix() * cam->getViewport()->computeWindowMatrix());
    nearW = osg::Vec3d(mx, my, 0.0) * inv;
    farW = osg::Vec3d(mx, my, 1.0) * inv;
    return true;
}

bool raySphereIntersect(const osg::Vec3d& origin,
                        const osg::Vec3d& dir,
                        const osg::Vec3d& center,
                        double radius,
                        double& tHit)
{
    const osg::Vec3d oc = origin - center;
    const double b = oc * dir;
    const double c = (oc * oc) - radius * radius;
    const double disc = b * b - c;
    if (disc < 0.0)
    {
        return false;
    }
    const double s = std::sqrt(disc);
    const double t0 = -b - s;
    const double t1 = -b + s;
    if (t0 > 1e-5)
    {
        tHit = t0;
        return true;
    }
    if (t1 > 1e-5)
    {
        tHit = t1;
        return true;
    }
    return false;
}

bool rayPlaneY(const osg::Vec3d& origin, const osg::Vec3d& dir, double planeY, osg::Vec3d& hit)
{
    if (std::abs(dir.y()) < 1e-8)
    {
        return false;
    }
    const double t = (planeY - origin.y()) / dir.y();
    if (t < 0.0)
    {
        return false;
    }
    hit = origin + dir * t;
    return true;
}

// Dry-run: excavated volume (m^3) + rim weight sum for GPU uniforms (no writes).
void computeStampExcavation(const osg::Image* image,
                            const osg::Image* restImage,
                            float cx,
                            float cz,
                            float radius,
                            float& outVolume,
                            float& outWeightSum,
                            float& outRestH)
{
    outVolume = 0.0f;
    outWeightSum = 0.0f;
    outRestH = kBaseSnowHeight;
    if (!image || !image->data())
    {
        return;
    }

    const int w = image->s();
    const int h = image->t();
    if (w < 1 || h < 1)
    {
        return;
    }

    outRestH = sampleHeightBilinear(restImage ? restImage : image, cx, cz);
    const float sphereCenterY = outRestH + radius - kSphereSink;
    const float rContact = contactRadius(radius, kSphereSink);
    const float rInner = rContact;
    const float rOuter = rContact + kBermWidth;
    const float texelArea = (kWorldSize / static_cast<float>(w)) * (kWorldSize / static_cast<float>(h));

    const float aabbR = std::max(radius, rOuter);
    const osg::Vec2 uvMin = worldToUv(cx - aabbR, cz - aabbR);
    const osg::Vec2 uvMax = worldToUv(cx + aabbR, cz + aabbR);
    int x0 = static_cast<int>(std::floor(uvMin.x() * static_cast<float>(w)));
    int x1 = static_cast<int>(std::ceil(uvMax.x() * static_cast<float>(w)));
    int z0 = static_cast<int>(std::floor(uvMin.y() * static_cast<float>(h)));
    int z1 = static_cast<int>(std::ceil(uvMax.y() * static_cast<float>(h)));
    x0 = std::max(0, x0);
    z0 = std::max(0, z0);
    x1 = std::min(w - 1, x1);
    z1 = std::min(h - 1, z1);

    const float* data = reinterpret_cast<const float*>(image->data());
    for (int z = z0; z <= z1; ++z)
    {
        const float v = (static_cast<float>(z) + 0.5f) / static_cast<float>(h);
        const float wz = (v - 0.5f) * kWorldSize;
        for (int x = x0; x <= x1; ++x)
        {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
            const float wx = (u - 0.5f) * kWorldSize;
            const float dx = wx - cx;
            const float dz = wz - cz;
            const float d = std::sqrt(dx * dx + dz * dz);

            outWeightSum += rimWeight(d, rInner, rOuter, wx, wz);

            float ySurf = 0.0f;
            if (!sphereLowerY(wx, wz, cx, sphereCenterY, cz, radius, ySurf))
            {
                continue;
            }

            const float oldH = data[z * w + x];
            const float blended = carveSphereTarget(oldH, ySurf, d, radius, wx, wz);
            const float newH = std::min(oldH, blended);
            outVolume += (oldH - newH) * texelArea;
        }
    }
}

osg::ref_ptr<osg::Texture2D> createR32fTextureFromImage(osg::Image* image)
{
#ifndef GL_R32F
#define GL_R32F 0x822E
#endif
    osg::ref_ptr<osg::Texture2D> tex = new osg::Texture2D(image);
    tex->setInternalFormatMode(osg::Texture::USE_USER_DEFINED_FORMAT);
    tex->setInternalFormat(GL_R32F);
    tex->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
    tex->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);
    tex->setFilter(osg::Texture::MIN_FILTER, osg::Texture::LINEAR);
    tex->setFilter(osg::Texture::MAG_FILTER, osg::Texture::LINEAR);
    tex->setResizeNonPowerOfTwoHint(false);
    tex->setUnRefImageDataAfterApply(false);
    return tex;
}

osg::ref_ptr<osg::Program> loadDeformProgram()
{
    const std::string vertSrc = readTextFile(shaderPath("deform.vert"));
    const std::string fragSrc = readTextFile(shaderPath("deform.frag"));
    if (vertSrc.empty() || fragSrc.empty())
    {
        std::cerr << "Failed to load deform shaders" << std::endl;
        return {};
    }
    osg::ref_ptr<osg::Program> program = new osg::Program;
    program->setName("HeightDeform");
    program->addShader(new osg::Shader(osg::Shader::VERTEX, vertSrc));
    program->addShader(new osg::Shader(osg::Shader::FRAGMENT, fragSrc));
    return program;
}

osg::ref_ptr<osg::Geode> createFullscreenQuad()
{
    osg::ref_ptr<osg::Geometry> geom = new osg::Geometry;
    osg::ref_ptr<osg::Vec3Array> verts = new osg::Vec3Array;
    verts->push_back(osg::Vec3(-1.0f, -1.0f, 0.0f));
    verts->push_back(osg::Vec3(1.0f, -1.0f, 0.0f));
    verts->push_back(osg::Vec3(-1.0f, 1.0f, 0.0f));
    verts->push_back(osg::Vec3(1.0f, 1.0f, 0.0f));
    geom->setVertexArray(verts.get());
    geom->addPrimitiveSet(new osg::DrawArrays(osg::PrimitiveSet::TRIANGLE_STRIP, 0, 4));
    geom->setUseDisplayList(false);
    geom->setUseVertexBufferObjects(true);

    osg::ref_ptr<osg::Geode> geode = new osg::Geode;
    geode->addDrawable(geom.get());
    return geode;
}

// GPU height evolution: PRE_RENDER FBO ping-pong (read A → write B, swap).
class HeightDeformPass
{
public:
    HeightDeformPass(osg::Texture2D* heightA,
                     osg::Texture2D* heightB,
                     osg::Texture2D* restTex,
                     osg::StateSet* terrainStateSet)
        : _texA(heightA)
        , _texB(heightB)
        , _restTex(restTex)
        , _terrainSS(terrainStateSet)
        , _readIsA(true)
        , _pendingStamp(false)
        , _stampX(0.0f)
        , _stampZ(0.0f)
        , _stampRadius(kSphereRadius)
        , _excavated(0.0f)
        , _weightSum(0.0f)
        , _restH(kBaseSnowHeight)
        , _dt(1.0f / 60.0f)
    {
        _program = loadDeformProgram();
        _camera = new osg::Camera;
        _camera->setName("HeightDeformPass");
        _camera->setReferenceFrame(osg::Transform::ABSOLUTE_RF);
        _camera->setRenderOrder(osg::Camera::PRE_RENDER);
        _camera->setClearMask(0); // fullscreen pass overwrites every texel; do not clear to 0
        _camera->setViewMatrix(osg::Matrix::identity());
        _camera->setProjectionMatrixAsOrtho2D(-1.0, 1.0, -1.0, 1.0);
        _camera->setViewport(0, 0, kHeightMapRes, kHeightMapRes);
        _camera->setRenderTargetImplementation(osg::Camera::FRAME_BUFFER_OBJECT);
        _camera->setAllowEventFocus(false);
        _camera->setCullingActive(false);

        _quad = createFullscreenQuad();
        _camera->addChild(_quad.get());

        osg::StateSet* ss = _quad->getOrCreateStateSet();
        ss->setAttributeAndModes(_program.get(), osg::StateAttribute::ON);
        ss->setMode(GL_DEPTH_TEST, osg::StateAttribute::OFF);
        ss->setMode(GL_BLEND, osg::StateAttribute::OFF);
        ss->setMode(GL_LIGHTING, osg::StateAttribute::OFF);

        _uDoStamp = new osg::Uniform("uDoStamp", 0.0f);
        _uSphereXZ = new osg::Uniform("uSphereXZ", osg::Vec2(0.0f, 0.0f));
        _uRestH = new osg::Uniform("uRestH", kBaseSnowHeight);
        _uRadius = new osg::Uniform("uRadius", kSphereRadius);
        _uSink = new osg::Uniform("uSink", kSphereSink);
        _uSoft3D = new osg::Uniform("uSoft3D", kSoft3D);
        {
            const float rContact = contactRadius(kSphereRadius, kSphereSink);
            _uRimInner = new osg::Uniform("uRimInner", rContact);
            _uRimOuter = new osg::Uniform("uRimOuter", rContact + kBermWidth);
        }
        _uConserveRatio = new osg::Uniform("uConserveRatio", kConserveRatio);
        _uMaxRimLift = new osg::Uniform("uMaxRimLift", kMaxRimLift);
        _uExcavatedVolume = new osg::Uniform("uExcavatedVolume", 0.0f);
        _uRimWeightSum = new osg::Uniform("uRimWeightSum", 0.0f);
        _uSnowRate = new osg::Uniform("uSnowRate", kSnowRate);
        _uDt = new osg::Uniform("uDt", 0.0f);
        _uSnowFillSoft = new osg::Uniform("uSnowFillSoft", kSnowFillSoft);
        _uMinSnowHeight = new osg::Uniform("uMinSnowHeight", kMinSnowHeight);
        _uMaxSnowHeight = new osg::Uniform("uMaxSnowHeight", kMaxSnowHeight);
        _uWorldSize = new osg::Uniform("uWorldSize", kWorldSize);
        _uTexelSize = new osg::Uniform("uTexelSize", 1.0f / static_cast<float>(kHeightMapRes));
        _uLipJitterAmp = new osg::Uniform("uLipJitterAmp", kLipJitterAmp);
        _uRimNoiseMin = new osg::Uniform("uRimNoiseMin", kRimNoiseMin);
        _uRimNoiseMax = new osg::Uniform("uRimNoiseMax", kRimNoiseMax);
        _uDebrisAmp = new osg::Uniform("uDebrisAmp", kDebrisAmp);
        _uDebrisThresh = new osg::Uniform("uDebrisThresh", kDebrisThresh);

        ss->addUniform(_uDoStamp.get());
        ss->addUniform(_uSphereXZ.get());
        ss->addUniform(_uRestH.get());
        ss->addUniform(_uRadius.get());
        ss->addUniform(_uSink.get());
        ss->addUniform(_uSoft3D.get());
        ss->addUniform(_uRimInner.get());
        ss->addUniform(_uRimOuter.get());
        ss->addUniform(_uConserveRatio.get());
        ss->addUniform(_uMaxRimLift.get());
        ss->addUniform(_uExcavatedVolume.get());
        ss->addUniform(_uRimWeightSum.get());
        ss->addUniform(_uSnowRate.get());
        ss->addUniform(_uDt.get());
        ss->addUniform(_uSnowFillSoft.get());
        ss->addUniform(_uMinSnowHeight.get());
        ss->addUniform(_uMaxSnowHeight.get());
        ss->addUniform(_uWorldSize.get());
        ss->addUniform(_uTexelSize.get());
        ss->addUniform(_uLipJitterAmp.get());
        ss->addUniform(_uRimNoiseMin.get());
        ss->addUniform(_uRimNoiseMax.get());
        ss->addUniform(_uDebrisAmp.get());
        ss->addUniform(_uDebrisThresh.get());
        ss->addUniform(new osg::Uniform("uHeightRead", 0));
        ss->addUniform(new osg::Uniform("uRestHeight", 1));

        ss->setTextureAttributeAndModes(1, _restTex.get(), osg::StateAttribute::ON);

        bindTargets();
        // Terrain samples the texture that will hold post-deform results this frame (write).
        if (_terrainSS.valid())
        {
            _terrainSS->setTextureAttributeAndModes(3, writeTex(), osg::StateAttribute::ON);
        }
    }

    osg::Camera* camera() { return _camera.get(); }
    osg::Texture2D* authoritativeTex() { return writeTex(); }

    void setDt(float dt) { _dt = dt; }

    void requestStamp(float cx, float cz, float radius,
                      float excavated, float weightSum, float restH)
    {
        _pendingStamp = true;
        _stampX = cx;
        _stampZ = cz;
        _stampRadius = radius;
        _excavated = excavated;
        _weightSum = weightSum;
        _restH = restH;
    }

    // Call once per frame before cull/draw (from FRAME handler).
    void beginFrame()
    {
        const float rContact = contactRadius(_stampRadius, kSphereSink);
        _uRimInner->set(rContact);
        _uRimOuter->set(rContact + kBermWidth);
        _uDt->set(_dt);

        if (_pendingStamp)
        {
            _uDoStamp->set(1.0f);
            _uSphereXZ->set(osg::Vec2(_stampX, _stampZ));
            _uRestH->set(_restH);
            _uRadius->set(_stampRadius);
            _uExcavatedVolume->set(_excavated);
            _uRimWeightSum->set(_weightSum);
            _pendingStamp = false;
        }
        else
        {
            _uDoStamp->set(0.0f);
            _uExcavatedVolume->set(0.0f);
        }

        bindTargets();
        if (_terrainSS.valid())
        {
            // After PRE_RENDER, writeTex holds new heights — terrain must sample it.
            _terrainSS->setTextureAttributeAndModes(3, writeTex(), osg::StateAttribute::ON);
        }
    }

    // Call after the frame finishes drawing to flip ping-pong for next frame.
    void endFrameSwap()
    {
        _readIsA = !_readIsA;
    }

    void syncBothFromImage(osg::Image* image)
    {
        if (!image || !image->data() || !_texA.valid() || !_texB.valid())
        {
            return;
        }
        osg::Image* imgA = _texA->getImage();
        osg::Image* imgB = _texB->getImage();
        if (!imgA || !imgB || !imgA->data() || !imgB->data())
        {
            return;
        }
        const size_t bytes = static_cast<size_t>(image->getTotalSizeInBytes());
        if (imgA->getTotalSizeInBytes() != static_cast<int>(bytes) ||
            imgB->getTotalSizeInBytes() != static_cast<int>(bytes))
        {
            return;
        }
        std::memcpy(imgA->data(), image->data(), bytes);
        std::memcpy(imgB->data(), image->data(), bytes);
        imgA->dirty();
        imgB->dirty();
        _texA->dirtyTextureObject();
        _texB->dirtyTextureObject();
        _readIsA = true;
        bindTargets();
        if (_terrainSS.valid())
        {
            _terrainSS->setTextureAttributeAndModes(3, writeTex(), osg::StateAttribute::ON);
        }
    }

private:
    osg::Texture2D* readTex() { return _readIsA ? _texA.get() : _texB.get(); }
    osg::Texture2D* writeTex() { return _readIsA ? _texB.get() : _texA.get(); }

    void bindTargets()
    {
        _camera->detach(osg::Camera::COLOR_BUFFER0);
        _camera->attach(osg::Camera::COLOR_BUFFER0, writeTex());
        osg::StateSet* ss = _quad->getOrCreateStateSet();
        ss->setTextureAttributeAndModes(0, readTex(), osg::StateAttribute::ON);
    }

    osg::ref_ptr<osg::Texture2D> _texA;
    osg::ref_ptr<osg::Texture2D> _texB;
    osg::ref_ptr<osg::Texture2D> _restTex;
    osg::ref_ptr<osg::StateSet> _terrainSS;
    osg::ref_ptr<osg::Program> _program;
    osg::ref_ptr<osg::Camera> _camera;
    osg::ref_ptr<osg::Geode> _quad;
    bool _readIsA;

    osg::ref_ptr<osg::Uniform> _uDoStamp;
    osg::ref_ptr<osg::Uniform> _uSphereXZ;
    osg::ref_ptr<osg::Uniform> _uRestH;
    osg::ref_ptr<osg::Uniform> _uRadius;
    osg::ref_ptr<osg::Uniform> _uSink;
    osg::ref_ptr<osg::Uniform> _uSoft3D;
    osg::ref_ptr<osg::Uniform> _uRimInner;
    osg::ref_ptr<osg::Uniform> _uRimOuter;
    osg::ref_ptr<osg::Uniform> _uConserveRatio;
    osg::ref_ptr<osg::Uniform> _uMaxRimLift;
    osg::ref_ptr<osg::Uniform> _uExcavatedVolume;
    osg::ref_ptr<osg::Uniform> _uRimWeightSum;
    osg::ref_ptr<osg::Uniform> _uSnowRate;
    osg::ref_ptr<osg::Uniform> _uDt;
    osg::ref_ptr<osg::Uniform> _uSnowFillSoft;
    osg::ref_ptr<osg::Uniform> _uMinSnowHeight;
    osg::ref_ptr<osg::Uniform> _uMaxSnowHeight;
    osg::ref_ptr<osg::Uniform> _uWorldSize;
    osg::ref_ptr<osg::Uniform> _uTexelSize;
    osg::ref_ptr<osg::Uniform> _uLipJitterAmp;
    osg::ref_ptr<osg::Uniform> _uRimNoiseMin;
    osg::ref_ptr<osg::Uniform> _uRimNoiseMax;
    osg::ref_ptr<osg::Uniform> _uDebrisAmp;
    osg::ref_ptr<osg::Uniform> _uDebrisThresh;

    bool _pendingStamp;
    float _stampX;
    float _stampZ;
    float _stampRadius;
    float _excavated;
    float _weightSum;
    float _restH;
    float _dt;
};

class SphereDragHandler : public osgGA::GUIEventHandler
{
public:
    SphereDragHandler(osg::MatrixTransform* xform,
                      float radius,
                      float halfExtent,
                      osg::Image* heightImage,
                      osg::Image* restHeightImage,
                      osg::Texture2D* heightTexture)
        : _xform(xform)
        , _radius(radius)
        , _halfExtent(halfExtent)
        , _heightImage(heightImage)
        , _restHeightImage(restHeightImage)
        , _heightTexture(heightTexture)
        , _dragging(false)
        , _hasLastStamp(false)
        , _lastStampX(0.0)
        , _lastStampZ(0.0)
        , _hasLastTime(false)
        , _lastTimeSec(0.0)
        , _gpuDeform(nullptr)
        , _cpuWriteEnabled(true)
        , _needsGpuSync(false)
    {
    }

    void setGpuDeform(HeightDeformPass* deform) { _gpuDeform = deform; }
    void setCpuWriteEnabled(bool enabled) { _cpuWriteEnabled = enabled; }

    bool handle(const osgGA::GUIEventAdapter& ea, osgGA::GUIActionAdapter& aa) override
    {
        osgViewer::View* view = dynamic_cast<osgViewer::View*>(&aa);
        if (!view || !_xform.valid())
        {
            return false;
        }

        switch (ea.getEventType())
        {
        case osgGA::GUIEventAdapter::PUSH:
        {
            if (ea.getButton() != osgGA::GUIEventAdapter::LEFT_MOUSE_BUTTON)
            {
                return false;
            }

            osg::Vec3d nearW, farW;
            if (!computeWorldRay(view, ea.getX(), ea.getY(), nearW, farW))
            {
                return false;
            }
            osg::Vec3d dir = farW - nearW;
            const double len = dir.length();
            if (len < 1e-8)
            {
                return false;
            }
            dir /= len;

            const osg::Vec3d center = _xform->getMatrix().getTrans();
            double tHit = 0.0;
            if (!raySphereIntersect(nearW, dir, center, _radius, tHit))
            {
                return false;
            }

            _dragging = true;
            return true;
        }
        case osgGA::GUIEventAdapter::DRAG:
        {
            if (!_dragging)
            {
                return false;
            }

            osg::Vec3d nearW, farW;
            if (!computeWorldRay(view, ea.getX(), ea.getY(), nearW, farW))
            {
                return true;
            }
            osg::Vec3d dir = farW - nearW;
            const double len = dir.length();
            if (len < 1e-8)
            {
                return true;
            }
            dir /= len;

            const osg::Vec3d cur = _xform->getMatrix().getTrans();
            osg::Vec3d hit;
            if (!rayPlaneY(nearW, dir, cur.y(), hit))
            {
                return true;
            }

            const double maxXZ = static_cast<double>(_halfExtent - _radius);
            const double x = osg::clampTo(hit.x(), -maxXZ, maxXZ);
            const double z = osg::clampTo(hit.z(), -maxXZ, maxXZ);

            osg::Matrixd m = _xform->getMatrix();
            m.setTrans(x, cur.y(), z);
            _xform->setMatrix(m);

            supportAndStamp();
            return true;
        }
        case osgGA::GUIEventAdapter::RELEASE:
        {
            if (_dragging && ea.getButton() == osgGA::GUIEventAdapter::LEFT_MOUSE_BUTTON)
            {
                _dragging = false;
                return true;
            }
            return false;
        }
        case osgGA::GUIEventAdapter::FRAME:
        {
            const double t = ea.getTime();
            float dt = 1.0f / 60.0f;
            if (_hasLastTime)
            {
                dt = static_cast<float>(std::max(0.0, std::min(0.1, t - _lastTimeSec)));
            }
            _lastTimeSec = t;
            _hasLastTime = true;

            supportAndStamp();
            accumulateFrame(dt);
            return false;
        }
        default:
            return false;
        }
    }

private:
    float supportY(float wx, float wz) const
    {
        // Rest on the *current* (possibly carved) surface; sink is baked into the stamp.
        const float h = sampleHeightBilinear(_heightImage.get(), wx, wz);
        return h + _radius;
    }

    float penetrationAt(float wx, float wz) const
    {
        // How far the rest surface still sits above the carved target under the ball.
        const float h = sampleHeightBilinear(_heightImage.get(), wx, wz);
        const float restH = sampleHeightBilinear(
            _restHeightImage.valid() ? _restHeightImage.get() : _heightImage.get(), wx, wz);
        return h - (restH - kSphereSink);
    }

    void stampAt(float wx, float wz);
    void stampAt(float wx, float wz, bool batchGpuUpload);
    void stampSweep(float x0, float z0, float x1, float z1, float penetration);
    void supportAndStamp();
    void accumulateFrame(float dt);

    osg::ref_ptr<osg::MatrixTransform> _xform;
    float _radius;
    float _halfExtent;
    osg::ref_ptr<osg::Image> _heightImage;
    osg::ref_ptr<osg::Image> _restHeightImage;
    osg::ref_ptr<osg::Texture2D> _heightTexture;
    bool _dragging;
    bool _hasLastStamp;
    double _lastStampX;
    double _lastStampZ;
    bool _hasLastTime;
    double _lastTimeSec;
    HeightDeformPass* _gpuDeform;
    bool _cpuWriteEnabled;
    bool _needsGpuSync;
};

void SphereDragHandler::stampAt(float wx, float wz)
{
    stampAt(wx, wz, false);
}

void SphereDragHandler::stampAt(float wx, float wz, bool batchGpuUpload)
{
    float excavated = 0.0f;
    float weightSum = 0.0f;
    float restH = kBaseSnowHeight;
    computeStampExcavation(_heightImage.get(), _restHeightImage.get(),
                           wx, wz, _radius, excavated, weightSum, restH);

    // Collision mirror always updated; render texture only when CPU is sole writer.
    osg::Texture2D* uploadTex = (_gpuDeform || !_cpuWriteEnabled) ? nullptr : _heightTexture.get();
    stampHeightConserve(_heightImage.get(), _restHeightImage.get(), uploadTex,
                        wx, wz, _radius);

    if (_gpuDeform)
    {
        if (batchGpuUpload)
        {
            _needsGpuSync = true;
        }
        else
        {
            _gpuDeform->requestStamp(wx, wz, _radius, excavated, weightSum, restH);
        }
    }

    _lastStampX = wx;
    _lastStampZ = wz;
    _hasLastStamp = true;
}

void SphereDragHandler::stampSweep(float x0, float z0, float x1, float z1, float penetration)
{
    if (penetration <= kPenetrationEps || !_heightImage.valid())
    {
        return;
    }

    const float dx = x1 - x0;
    const float dz = z1 - z0;
    const float dist = std::sqrt(dx * dx + dz * dz);
    if (!_hasLastStamp || dist < 1e-6f)
    {
        stampAt(x1, z1, false);
        return;
    }

    // Continuous swept-sphere CSG (capsule projection) instead of discrete disk stamps.
    osg::Texture2D* uploadTex = (_gpuDeform || !_cpuWriteEnabled) ? nullptr : _heightTexture.get();
    stampHeightConserveSwept(_heightImage.get(), _restHeightImage.get(), uploadTex,
                             x0, z0, x1, z1, _radius);

    if (_gpuDeform)
    {
        // GPU deform is point-stamp based; sync the CPU swept result into both buffers.
        _needsGpuSync = true;
    }

    _lastStampX = x1;
    _lastStampZ = z1;
    _hasLastStamp = true;
}

void SphereDragHandler::supportAndStamp()
{
    if (!_heightImage.valid())
    {
        return;
    }

    osg::Matrixd m = _xform->getMatrix();
    const osg::Vec3d cur = m.getTrans();
    const float wx = static_cast<float>(cur.x());
    const float wz = static_cast<float>(cur.z());
    const float y = supportY(wx, wz);
    m.setTrans(cur.x(), y, cur.z());
    _xform->setMatrix(m);

    const float pen = penetrationAt(wx, wz);
    if (pen <= kPenetrationEps)
    {
        return;
    }

    if (!_hasLastStamp)
    {
        stampAt(wx, wz, false);
        return;
    }

    const float dx = wx - static_cast<float>(_lastStampX);
    const float dz = wz - static_cast<float>(_lastStampZ);
    const float dist = std::sqrt(dx * dx + dz * dz);
    if (dist >= kStampStep)
    {
        stampSweep(static_cast<float>(_lastStampX), static_cast<float>(_lastStampZ),
                   wx, wz, pen);
    }
}

void SphereDragHandler::accumulateFrame(float dt)
{
    if (_gpuDeform)
    {
        if (_needsGpuSync)
        {
            _gpuDeform->syncBothFromImage(_heightImage.get());
            _needsGpuSync = false;
        }
        // Keep collision mirror evolving with snowfall (GPU does the render path).
        accumulateSnow(_heightImage.get(), _restHeightImage.get(), nullptr, dt);
        _gpuDeform->setDt(dt);
        _gpuDeform->beginFrame();
    }
    else if (_heightImage.valid())
    {
        accumulateSnow(_heightImage.get(), _restHeightImage.get(),
                       _cpuWriteEnabled ? _heightTexture.get() : nullptr, dt);
    }
}

class DeformSwapCallback : public osg::Camera::DrawCallback
{
public:
    explicit DeformSwapCallback(HeightDeformPass* pass)
        : _pass(pass)
    {
    }

    void operator()(osg::RenderInfo& /*renderInfo*/) const override
    {
        if (_pass)
        {
            _pass->endFrameSwap();
        }
    }

private:
    HeightDeformPass* _pass;
};

void applyFixedDefaultCamera(osgViewer::Viewer& viewer, osgGA::TrackballManipulator* manip)
{
    // Low side light / grazing angle to reveal pit walls and berm highlights.
    const osg::Vec3d eye(6.5, 2.2, 4.0);
    const osg::Vec3d center(0.5, 0.55, 0.0);
    const osg::Vec3d up(0.0, 1.0, 0.0);
    if (manip)
    {
        manip->setHomePosition(eye, center, up);
        manip->home(0.0);
    }
    viewer.getCamera()->setViewMatrixAsLookAt(eye, center, up);
    viewer.getCamera()->setProjectionMatrixAsPerspective(
        40.0,
        viewer.getCamera()->getViewport()
            ? static_cast<double>(viewer.getCamera()->getViewport()->aspectRatio())
            : (1280.0 / 720.0),
        0.1,
        500.0);
}

// Pit-rim close-up for material optics acceptance (vs reference macro photo).
// Keep eye above berm (~1.05m) so the camera is not buried in the snow mesh.
void applyCloseupOpticsCamera(osgViewer::Viewer& viewer, osgGA::TrackballManipulator* manip)
{
    const osg::Vec3d eye(2.4, 1.45, 1.65);
    const osg::Vec3d center(0.35, 0.48, 0.0);
    const osg::Vec3d up(0.0, 1.0, 0.0);
    if (manip)
    {
        manip->setHomePosition(eye, center, up);
        manip->home(0.0);
    }
    viewer.getCamera()->setViewMatrixAsLookAt(eye, center, up);
    viewer.getCamera()->setProjectionMatrixAsPerspective(
        34.0,
        viewer.getCamera()->getViewport()
            ? static_cast<double>(viewer.getCamera()->getViewport()->aspectRatio())
            : (1280.0 / 720.0),
        0.08,
        200.0);
}

bool captureFramebuffer(osgViewer::Viewer& viewer, const std::string& path)
{
    namespace fs = std::filesystem;
    const fs::path outPath(path);
    std::error_code ec;
    if (outPath.has_parent_path())
    {
        fs::create_directories(outPath.parent_path(), ec);
        if (ec)
        {
            std::cerr << "captureFramebuffer: failed to create directory "
                      << outPath.parent_path().string() << " (" << ec.message() << ")" << std::endl;
            return false;
        }
    }

    const std::string stem = outPath.stem().string();
    const std::string ext = outPath.extension().empty() ? std::string("png")
                                                        : outPath.extension().string().substr(1);
    const fs::path dir = outPath.has_parent_path() ? outPath.parent_path() : fs::path(".");
    const fs::path writeBase = dir / stem;

    osg::ref_ptr<osgViewer::ScreenCaptureHandler::WriteToFile> writer =
        new osgViewer::ScreenCaptureHandler::WriteToFile(
            writeBase.string(),
            ext,
            osgViewer::ScreenCaptureHandler::WriteToFile::OVERWRITE);

    osg::ref_ptr<osgViewer::ScreenCaptureHandler> handler =
        new osgViewer::ScreenCaptureHandler(writer.get(), 1);
    handler->setKeyEventTakeScreenShot(-1);
    viewer.addEventHandler(handler.get());
    handler->captureNextFrame(viewer);
    viewer.frame();
    viewer.frame();

    const fs::path candidateA = dir / (stem + "." + ext);
    const fs::path candidateB = dir / (stem + "_0." + ext);
    const fs::path candidateC = dir / (stem + "_1." + ext);

    // Remove a stale destination so we don't prefer an old file over a fresh "_0" write.
    if (fs::exists(outPath))
    {
        fs::remove(outPath, ec);
    }

    fs::path produced;
    // Prefer numbered outputs from ScreenCaptureHandler (written this run), then bare name.
    if (fs::exists(candidateB))
    {
        produced = candidateB;
    }
    else if (fs::exists(candidateC))
    {
        produced = candidateC;
    }
    else if (fs::exists(candidateA))
    {
        produced = candidateA;
    }

    if (produced.empty())
    {
        std::cerr << "captureFramebuffer: ScreenCaptureHandler did not produce a file near "
                  << writeBase.string() << std::endl;
        return false;
    }

    if (produced != outPath)
    {
        fs::rename(produced, outPath, ec);
        if (ec)
        {
            fs::copy_file(produced, outPath, fs::copy_options::overwrite_existing, ec);
            if (ec)
            {
                std::cerr << "captureFramebuffer: failed to move capture to " << path
                          << " (" << ec.message() << ")" << std::endl;
                return false;
            }
            fs::remove(produced, ec);
        }
    }

    std::cout << "Wrote capture: " << path << std::endl;
    return true;
}

std::string makeInteractiveCapturePath()
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::path(kRoot) / "out" / "captures";
    std::error_code ec;
    fs::create_directories(dir, ec);

    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch())
                        .count();
    std::ostringstream name;
    name << "frame_" << ms << ".png";
    return (dir / name.str()).string();
}

class CaptureKeyHandler : public osgGA::GUIEventHandler
{
public:
    explicit CaptureKeyHandler(osgViewer::Viewer* viewer)
        : _viewer(viewer)
    {
    }

    bool handle(const osgGA::GUIEventAdapter& ea, osgGA::GUIActionAdapter&) override
    {
        if (ea.getEventType() != osgGA::GUIEventAdapter::KEYDOWN)
        {
            return false;
        }
        if (ea.getKey() == osgGA::GUIEventAdapter::KEY_F2)
        {
            captureFramebuffer(*_viewer, makeInteractiveCapturePath());
            return true;
        }
        return false;
    }

private:
    osgViewer::Viewer* _viewer;
};

// Push sphere XZ into snow FS for contact darkening (updated each cull).
class SphereContactCullCallback : public osg::NodeCallback
{
public:
    SphereContactCullCallback(osg::MatrixTransform* sphereXform,
                              osg::Uniform* sphereXZ,
                              osg::Uniform* sphereRadius)
        : _sphereXform(sphereXform)
        , _sphereXZ(sphereXZ)
        , _sphereRadius(sphereRadius)
    {
    }

    void operator()(osg::Node* node, osg::NodeVisitor* nv) override
    {
        if (_sphereXform.valid() && _sphereXZ.valid())
        {
            const osg::Vec3d t = _sphereXform->getMatrix().getTrans();
            _sphereXZ->set(osg::Vec2(static_cast<float>(t.x()), static_cast<float>(t.z())));
        }
        if (_sphereRadius.valid())
        {
            _sphereRadius->set(kSphereRadius);
        }
        traverse(node, nv);
    }

private:
    osg::ref_ptr<osg::MatrixTransform> _sphereXform;
    osg::ref_ptr<osg::Uniform> _sphereXZ;
    osg::ref_ptr<osg::Uniform> _sphereRadius;
};

class CameraPosCullCallback : public osg::NodeCallback
{
public:
    CameraPosCullCallback(const std::vector<osg::ref_ptr<osg::Uniform>>& cameraUniforms)
        : _cameraUniforms(cameraUniforms)
    {
    }

    void operator()(osg::Node* node, osg::NodeVisitor* nv) override
    {
        if (nv && nv->getVisitorType() == osg::NodeVisitor::CULL_VISITOR)
        {
            osgUtil::CullVisitor* cv = dynamic_cast<osgUtil::CullVisitor*>(nv);
            if (cv)
            {
                const osg::Vec3 eye = cv->getEyePoint();
                for (const auto& u : _cameraUniforms)
                {
                    if (u.valid())
                    {
                        u->set(eye);
                    }
                }
            }
        }
        traverse(node, nv);
    }

private:
    std::vector<osg::ref_ptr<osg::Uniform>> _cameraUniforms;
};

struct CliOptions
{
    bool capture = false;
    bool captureClose = false;
    std::string capturePath;
};

CliOptions parseArgs(int argc, char** argv)
{
    CliOptions opt;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--capture")
        {
            if (i + 1 >= argc)
            {
                std::cerr << "Usage: SnowGround [--capture <path.png>] [--capture-close]"
                          << std::endl;
                std::exit(1);
            }
            opt.capture = true;
            opt.capturePath = argv[++i];
        }
        else if (arg == "--capture-close")
        {
            opt.captureClose = true;
            if (!opt.capture)
            {
                opt.capture = true;
                opt.capturePath = "out/captures/step11c_compact_zones.png";
            }
        }
        else if (arg == "--help" || arg == "-h")
        {
            std::cout << "Usage: SnowGround [--capture <path.png>] [--capture-close]"
                      << std::endl;
            std::exit(0);
        }
    }
    return opt;
}

bool setupGL4Window(osgViewer::Viewer& viewer, int x, int y, int w, int h)
{
    // WGL_CONTEXT_CORE_PROFILE_BIT_ARB — required for RenderDoc (CreateContextAttribs + no legacy FF).
    const unsigned int kCoreProfileBit = 0x00000001u;

    osg::ref_ptr<osg::GraphicsContext::Traits> traits = new osg::GraphicsContext::Traits;
    traits->x = x;
    traits->y = y;
    traits->width = w;
    traits->height = h;
    traits->windowDecoration = true;
    traits->doubleBuffer = true;
    traits->sharedContext = 0;
    traits->glContextVersion = "4.6";
    traits->glContextProfileMask = kCoreProfileBit;

    osg::ref_ptr<osg::GraphicsContext> gc = osg::GraphicsContext::createGraphicsContext(traits.get());
    if (!gc.valid() || !gc->valid())
    {
        // Fallback for older drivers.
        traits->glContextVersion = "4.0";
        gc = osg::GraphicsContext::createGraphicsContext(traits.get());
    }
    if (!gc.valid() || !gc->valid())
    {
        std::cerr << "Failed to create OpenGL 4.x CORE graphics context via CreateContextAttribs.\n"
                     "Rebuild OSG with OPENGL_PROFILE=GL3 and ensure a GL4 driver is available.\n"
                     "RenderDoc requires this path (legacy wglCreateContext is rejected)."
                  << std::endl;
        return false;
    }

    osg::Camera* camera = viewer.getCamera();
    camera->setGraphicsContext(gc.get());
    camera->setViewport(new osg::Viewport(0, 0, traits->width, traits->height));
    camera->setProjectionMatrixAsPerspective(
        40.0,
        static_cast<double>(traits->width) / static_cast<double>(traits->height),
        0.1,
        500.0);
    GLenum buffer = traits->doubleBuffer ? GL_BACK : GL_FRONT;
    camera->setDrawBuffer(buffer);
    camera->setReadBuffer(buffer);
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    const CliOptions opt = parseArgs(argc, argv);

    osg::setNotifyLevel(osg::WARN);

    osg::ref_ptr<osg::Program> pbrProgram = loadPbrProgram();
    if (!pbrProgram)
    {
        return 1;
    }
    osg::ref_ptr<osg::Program> snowProgram = loadSnowProgram();
    if (!snowProgram)
    {
        return 1;
    }

    osg::ref_ptr<osg::Texture2D> albedoMap = loadTexture2D(texturePath("snow_albedo.png"));
    osg::ref_ptr<osg::Texture2D> roughnessMap = loadTexture2D(texturePath("snow_roughness.png"));
    osg::ref_ptr<osg::Texture2D> normalMap = loadTexture2D(texturePath("snow_normal.png"));
    if (!albedoMap)
    {
        albedoMap = loadTexture2D(texturePath("snow_albedo.jpg"));
    }
    if (!roughnessMap)
    {
        roughnessMap = loadTexture2D(texturePath("snow_roughness.jpg"));
    }
    if (!normalMap)
    {
        normalMap = loadTexture2D(texturePath("snow_normal.jpg"));
    }
    if (!albedoMap || !roughnessMap)
    {
        std::cerr << "Snow test textures missing under assets/textures/ "
                     "(need snow_albedo.png/.jpg + snow_roughness.png/.jpg)."
                  << std::endl;
        return 1;
    }
    std::cout << "Loaded snow textures: albedo + roughness"
              << (normalMap.valid() ? " + normal" : "")
              << " (ambientCG Snow006 2K)" << std::endl;

    osg::ref_ptr<osg::Texture2D> heightMapA = createHeightMapTexture();
    osg::Image* seedImage = heightMapA->getImage();
    // Collision / CPU mirror — separate from FBO ping-pong images.
    osg::ref_ptr<osg::Image> heightImage =
        static_cast<osg::Image*>(seedImage->clone(osg::CopyOp::DEEP_COPY_ALL));
    // Immutable rest copy — stamp depth is measured from undeformed snow.
    osg::ref_ptr<osg::Image> restHeightImage =
        static_cast<osg::Image*>(seedImage->clone(osg::CopyOp::DEEP_COPY_ALL));
    osg::ref_ptr<osg::Image> heightImageB =
        static_cast<osg::Image*>(seedImage->clone(osg::CopyOp::DEEP_COPY_ALL));
    osg::ref_ptr<osg::Texture2D> heightMapB = createR32fTextureFromImage(heightImageB.get());
    osg::ref_ptr<osg::Texture2D> restHeightTex = createR32fTextureFromImage(restHeightImage.get());

    osg::ref_ptr<osg::Geode> terrain = createSnowPatches();
    applySnowPbr(terrain->getOrCreateStateSet(), snowProgram.get(),
                 heightMapA.get(), restHeightTex.get(),
                 albedoMap.get(), roughnessMap.get(), normalMap.get());

    osg::ref_ptr<osg::Geode> sphere = createSphere();
    applyPbr(sphere->getOrCreateStateSet(), pbrProgram.get(),
             osg::Vec3(0.70f, 0.78f, 0.95f), 0.45f,
             false, nullptr, nullptr);

    const float sphereY0 = sampleHeightBilinear(heightImage.get(), 0.0f, 0.0f) + kSphereRadius;
    osg::ref_ptr<osg::MatrixTransform> sphereXform = new osg::MatrixTransform;
    sphereXform->setMatrix(osg::Matrix::translate(0.0, sphereY0, 0.0));
    sphereXform->addChild(sphere.get());
    sphereXform->setName("SphereXform");

    std::unique_ptr<HeightDeformPass> deformPass(
        new HeightDeformPass(heightMapA.get(), heightMapB.get(), restHeightTex.get(),
                             terrain->getOrCreateStateSet()));

    osg::ref_ptr<osg::Group> root = new osg::Group;
    root->addChild(deformPass->camera()); // PRE_RENDER height evolution
    root->addChild(terrain.get());
    root->addChild(sphereXform.get());

    std::vector<osg::ref_ptr<osg::Uniform>> cameraUniforms;
    cameraUniforms.push_back(terrain->getOrCreateStateSet()->getUniform("uCameraPos"));
    cameraUniforms.push_back(sphere->getOrCreateStateSet()->getUniform("uCameraPos"));
    root->setCullCallback(new CameraPosCullCallback(cameraUniforms));

    osg::Uniform* snowSphereXZ = terrain->getOrCreateStateSet()->getUniform("uSphereXZ");
    osg::Uniform* snowSphereRadius = terrain->getOrCreateStateSet()->getUniform("uSphereRadius");
    terrain->setCullCallback(
        new SphereContactCullCallback(sphereXform.get(), snowSphereXZ, snowSphereRadius));

    osgViewer::Viewer viewer;
    viewer.setThreadingModel(osgViewer::Viewer::SingleThreaded);
    viewer.setSceneData(root.get());
    viewer.getCamera()->setClearColor(osg::Vec4(0.42f, 0.50f, 0.58f, 1.0f));
    viewer.getCamera()->setPostDrawCallback(new DeformSwapCallback(deformPass.get()));

    if (!setupGL4Window(viewer, 100, 100, 1280, 720))
    {
        return 1;
    }

    osg::ref_ptr<osgGA::TrackballManipulator> manip = new osgGA::TrackballManipulator;
    manip->setAllowThrow(false); // stop orbit the instant the mouse is released
    viewer.setCameraManipulator(manip.get());

    // Drag handler before Trackball so PUSH/DRAG on the sphere swallow camera events.
    osg::ref_ptr<SphereDragHandler> dragHandler =
        new SphereDragHandler(sphereXform.get(), kSphereRadius, kHalfExtent,
                              heightImage.get(), restHeightImage.get(), heightMapA.get());
    dragHandler->setGpuDeform(deformPass.get());
    dragHandler->setCpuWriteEnabled(false);
    viewer.addEventHandler(dragHandler.get());
    viewer.addEventHandler(new CaptureKeyHandler(&viewer));

    viewer.realize();
    if (!viewer.isRealized())
    {
        std::cerr << "Failed to realize OSG viewer" << std::endl;
        return 1;
    }

    // Required for #version 400 snow/pbr shaders: osg_Vertex / osg_*Matrix uniforms.
    {
        osgViewer::Viewer::Windows windows;
        viewer.getWindows(windows);
        for (osgViewer::Viewer::Windows::iterator it = windows.begin(); it != windows.end(); ++it)
        {
            osg::State* state = (*it)->getState();
            state->setUseModelViewAndProjectionUniforms(true);
            state->setUseVertexAttributeAliasing(true);
        }
        if (!windows.empty() && windows.front()->getState())
        {
            windows.front()->makeCurrent();
            const char* ver = reinterpret_cast<const char*>(glGetString(GL_VERSION));
            const char* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
            std::cout << "OpenGL context: " << (ver ? ver : "?")
                      << " (" << (vendor ? vendor : "?") << ")" << std::endl;
        }
    }

    applyFixedDefaultCamera(viewer, manip.get());
    viewer.home();

    std::cout << "SnowGround step11c: compact/loose + debris; quieter sparkle. "
                 "Sun elev=" << kSunElevationDeg << " deg, azim=" << kSunAzimuthDeg
              << " deg. Drag sphere; F2 = capture; --capture-close for pit-rim shot."
              << std::endl;

    if (opt.capture)
    {
        // Non-interactive acceptance: carve across a thick-snow ridge (z≈0) then capture.
        const float zTrail = 0.0f;
        float carvedMin = 1e9f;
        float restAtCenter = sampleHeightBilinear(restHeightImage.get(), 0.0f, zTrail);
        stampHeightConserveSwept(heightImage.get(), restHeightImage.get(), nullptr,
                                 -3.0f, zTrail, 3.0f, zTrail, kSphereRadius);
        for (float x = -3.0f; x <= 3.0f; x += kStampStep)
        {
            carvedMin = std::min(carvedMin, sampleHeightBilinear(heightImage.get(), x, zTrail));
        }
        deformPass->syncBothFromImage(heightImage.get());
        std::cout << "Capture trail carve: rest(0,0)=" << restAtCenter
                  << " carvedMin=" << carvedMin
                  << " delta=" << (restAtCenter - sampleHeightBilinear(heightImage.get(), 0.0f, zTrail))
                  << " m" << std::endl;

        // Sample rim lift near the trail for a quick volume-conservation sanity check.
        const float rContact = contactRadius(kSphereRadius, kSphereSink);
        const float pitH = sampleHeightBilinear(heightImage.get(), 0.0f, zTrail);
        const float rimZ = zTrail + rContact + kBermWidth * 0.5f;
        const float rimH = sampleHeightBilinear(heightImage.get(), 0.0f, rimZ);
        const float rimRest = sampleHeightBilinear(restHeightImage.get(), 0.0f, rimZ);
        std::cout << "Rim check: R_contact=" << rContact
                  << " pit=" << pitH << " rim=" << rimH
                  << " rimRest=" << rimRest << " lift=" << (rimH - rimRest)
                  << " berm=" << (rimH - pitH) << " m" << std::endl;

        // Place sphere at mid-trail for close-up contact shade; trail-end for wide shot.
        if (opt.captureClose)
        {
            const float midH = sampleHeightBilinear(heightImage.get(), 0.4f, zTrail);
            sphereXform->setMatrix(osg::Matrix::translate(0.4, midH + kSphereRadius, zTrail));
        }
        else
        {
            const float endH = sampleHeightBilinear(heightImage.get(), 3.0f, zTrail);
            sphereXform->setMatrix(osg::Matrix::translate(3.0, endH + kSphereRadius, zTrail));
        }

        viewer.setCameraManipulator(nullptr);
        if (opt.captureClose)
        {
            applyCloseupOpticsCamera(viewer, nullptr);
        }
        else
        {
            applyFixedDefaultCamera(viewer, nullptr);
        }
        for (int i = 0; i < 5; ++i)
        {
            viewer.frame();
        }
        const bool ok = captureFramebuffer(viewer, opt.capturePath);
        return ok ? 0 : 2;
    }

    return viewer.run();
}
