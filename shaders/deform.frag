#version 400

in vec2 vUv;
layout(location = 0) out float outHeight;

uniform sampler2D uHeightRead;
uniform sampler2D uRestHeight;

uniform float uDoStamp;
uniform vec2 uSphereXZ;
uniform float uRestH;
uniform float uRadius;
uniform float uSink;
uniform float uSoft3D;
uniform float uRimInner;
uniform float uRimOuter;
uniform float uConserveRatio;
uniform float uMaxRimLift;
uniform float uExcavatedVolume; // world m^3 from CPU dry-run (or 0)
uniform float uRimWeightSum;   // sum of rim weights over texels
uniform float uSnowRate;
uniform float uDt;
uniform float uSnowFillSoft;
uniform float uMinSnowHeight;
uniform float uMaxSnowHeight;
uniform float uWorldSize;
uniform float uTexelSize; // 1/resolution
// plan/14 Step B — must match src/main.cpp
uniform float uLipJitterAmp;
uniform float uRimNoiseMin;
uniform float uRimNoiseMax;
uniform float uDebrisAmp;
uniform float uDebrisThresh;

// Integer hash matching CPU hash2d (signed multiply wrap → uint).
float hash2d(int x, int z)
{
    int s = x * 374761393 + z * 668265263;
    uint n = uint(s);
    n = (n ^ (n >> 13u)) * 1274126177u;
    return float(n & 0xFFFFu) / 65535.0;
}

float smoothNoise(float x, float z)
{
    int x0 = int(floor(x));
    int z0 = int(floor(z));
    float fx = x - float(x0);
    float fz = z - float(z0);
    float ux = fx * fx * (3.0 - 2.0 * fx);
    float uz = fz * fz * (3.0 - 2.0 * fz);

    float a = hash2d(x0, z0);
    float b = hash2d(x0 + 1, z0);
    float c = hash2d(x0, z0 + 1);
    float d = hash2d(x0 + 1, z0 + 1);
    float ab = a + (b - a) * ux;
    float cd = c + (d - c) * ux;
    return ab + (cd - ab) * uz;
}

float rimNoiseFactor(float wx, float wz)
{
    float n = smoothNoise(wx * 1.6, wz * 1.6) * 0.60
            + smoothNoise(wx * 4.2 + 17.0, wz * 4.2 + 9.0) * 0.40;
    return uRimNoiseMin + (uRimNoiseMax - uRimNoiseMin) * n;
}

float lipJitter(float wx, float wz, float d, float radius, float soft3D)
{
    if (uLipJitterAmp <= 1e-6 || soft3D <= 1e-6)
    {
        return 0.0;
    }
    float edgeDist = radius - d;
    float band = 1.0 - clamp(edgeDist / (soft3D * 3.0), 0.0, 1.0);
    float bandS = band * band * (3.0 - 2.0 * band);
    float n = smoothNoise(wx * 6.0, wz * 6.0) * 2.0 - 1.0;
    return n * uLipJitterAmp * bandS;
}

float debrisBump(float wx, float wz, float d, float rContact, float h, float restH)
{
    if (uDebrisAmp <= 1e-6 || d >= rContact || h >= restH - 0.01)
    {
        return 0.0;
    }
    float n = smoothNoise(wx * 8.0 + 2.3, wz * 8.0 + 5.1);
    if (n < uDebrisThresh)
    {
        return 0.0;
    }
    float t = (n - uDebrisThresh) / max(1e-3, 1.0 - uDebrisThresh);
    float edgeFade = 1.0 - clamp(d / max(rContact, 1e-3), 0.0, 1.0);
    float bump = t * t * uDebrisAmp * edgeFade;
    float room = restH - 0.008 - h;
    return max(0.0, min(bump, room));
}

float rimWeight(float d, float rInner, float rOuter, float wx, float wz)
{
    if (d <= rInner || d >= rOuter || rOuter <= rInner)
    {
        return 0.0;
    }
    float t = (d - rInner) / (rOuter - rInner);
    // Outer-biased soft hump (plan/14 Step A) + world-XZ crumb (Step B).
    float rise = t * t * (3.0 - 2.0 * t);
    float hump = rise * (1.0 - rise) * 4.0;
    float outerBias = 0.65 + 0.35 * t;
    float base = hump * outerBias * 0.85;
    return base * rimNoiseFactor(wx, wz);
}

// Narrow lip soft only — not a 2D disk margin outside the sphere.
float carveSphereTarget(float oldH, float ySurf, float d, float radius, float soft3D,
                        float wx, float wz)
{
    ySurf += lipJitter(wx, wz, d, radius, soft3D);
    float hard = max(uMinSnowHeight, ySurf);
    if (soft3D <= 1e-6 || d <= radius - soft3D)
    {
        return hard;
    }
    float t = clamp((radius - d) / soft3D, 0.0, 1.0);
    float soft = t * t * (3.0 - 2.0 * t);
    return oldH + (hard - oldH) * soft;
}

void main()
{
    float h = texture(uHeightRead, vUv).r;
    float restH = texture(uRestHeight, vUv).r;

    vec2 worldXZ = (vUv - vec2(0.5)) * uWorldSize;
    float texelWorld = uWorldSize * uTexelSize;
    float texelArea = texelWorld * texelWorld;

    // --- Sphere lower-surface CSG + rim outside R_contact ---
    if (uDoStamp > 0.5)
    {
        float dx = worldXZ.x - uSphereXZ.x;
        float dz = worldXZ.y - uSphereXZ.y;
        float d2 = dx * dx + dz * dz;
        float d = sqrt(d2);
        float r = uRadius;
        float sphereCenterY = uRestH + uRadius - uSink;

        // Pass 1: bowl CSG (only inside horizontal disk of radius r).
        if (d2 < r * r)
        {
            float ySurf = sphereCenterY - sqrt(r * r - d2);
            float blended = carveSphereTarget(h, ySurf, d, r, uSoft3D, worldXZ.x, worldXZ.y);
            h = min(h, blended);
        }

        // Pass 2: pile conserved volume onto rim using CPU-integrated V / W.
        float wgt = rimWeight(d, uRimInner, uRimOuter, worldXZ.x, worldXZ.y);
        if (wgt > 0.0 && uRimWeightSum > 1e-8 && uExcavatedVolume > 1e-12 && texelArea > 1e-12)
        {
            // Skip already-carved pits from neighboring stamps.
            if (h >= restH - 0.03)
            {
                float lift = (uExcavatedVolume * uConserveRatio * wgt / uRimWeightSum) / texelArea;
                lift = min(lift, uMaxRimLift);
                float cap = restH + uMaxRimLift;
                h = min(uMaxSnowHeight, min(cap, h + lift));
            }
        }

        // Pass 3: sparse debris crumbs inside R_contact.
        h += debrisBump(worldXZ.x, worldXZ.y, d, uRimInner, h, restH);
        h = min(uMaxSnowHeight, h);
    }

    // --- Snow accumulation (prefer filling pits vs rest) ---
    if (uDt > 0.0 && uSnowRate > 0.0)
    {
        float deficit = restH - h;
        float fillWeight = 0.15;
        if (deficit > 0.0)
        {
            float t = clamp(deficit / max(uSnowFillSoft, 1e-4), 0.0, 1.0);
            fillWeight = max(fillWeight, t * t * (3.0 - 2.0 * t));
        }
        h = min(uMaxSnowHeight, h + uSnowRate * uDt * fillWeight);
    }

    outHeight = clamp(h, uMinSnowHeight, uMaxSnowHeight);
}
