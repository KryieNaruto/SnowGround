#version 400

in vec3 vWorldPos;
in vec2 vTexCoord;
in vec2 vHeightUV;

out vec4 fragColor;

uniform vec3 uLightDir;
uniform vec3 uCameraPos;
uniform vec3 uLightColor;
uniform vec3 uSkyColor;
uniform vec3 uGroundColor;
uniform vec3 uAlbedo;
uniform float uRoughness;
uniform float uMetallic;
uniform float uAo;
uniform float uContactAoStrength;
uniform float uContactAoRange;
uniform float uSssStrength;
uniform float uSparkleStrength;
uniform float uGrainStrength;
uniform float uContactShadeStrength;
uniform vec2 uSphereXZ;
uniform float uSphereRadius;
uniform float uUseAlbedoMap;
uniform float uUseRoughMap;
uniform float uUseNormalMap;
uniform float uNormalStrength;
uniform float uWorldSize;
uniform float uTexelSize;
uniform float uWallFadeStart;
uniform float uWallFadeEnd;
uniform float uWallNormalBlend;
uniform float uUseTriplanar;
uniform float uTriSharpness;
uniform float uTriScale;
// plan/14 Step C + shiny fix
uniform float uCompactStrength;
uniform float uLooseRoughBoost;
uniform float uCompactSinkRef;

uniform sampler2D uAlbedoMap;
uniform sampler2D uRoughnessMap;
uniform sampler2D uNormalMap;
uniform sampler2D uHeightMap;
uniform sampler2D uRestHeight;

const float PI = 3.14159265359;

float DistributionGGX(vec3 N, vec3 H, float roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float NdotH2 = NdotH * NdotH;

    float denom = NdotH2 * (a2 - 1.0) + 1.0;
    denom = PI * denom * denom;
    return a2 / max(denom, 1e-7);
}

float GeometrySchlickGGX(float NdotX, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotX / max(NdotX * (1.0 - k) + k, 1e-7);
}

float GeometrySmith(vec3 N, vec3 V, vec3 L, float roughness)
{
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    return GeometrySchlickGGX(NdotV, roughness) * GeometrySchlickGGX(NdotL, roughness);
}

vec3 FresnelSchlick(float cosTheta, vec3 F0)
{
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

vec3 toneMapReinhard(vec3 color)
{
    return color / (color + vec3(1.0));
}

float sampleHeight(vec2 uv)
{
    return textureLod(uHeightMap, uv, 0.0).r;
}

float sampleRestHeight(vec2 uv)
{
    return textureLod(uRestHeight, uv, 0.0).r;
}

float hash21(vec2 p)
{
    return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}

float hash21b(vec2 p)
{
    return fract(sin(dot(p, vec2(269.5, 183.3))) * 43758.5453);
}

// Smooth per-pixel N from float height (avoids flat-shaded tess facets from dFdx).
// span in UV; steeper walls use a wider span (Step B) to reduce contour banding.
vec3 normalFromHeightSpan(vec2 uv, float span, out float slopeMag)
{
    float texelMeters = uWorldSize * span;
    float hL = sampleHeight(uv - vec2(span, 0.0));
    float hR = sampleHeight(uv + vec2(span, 0.0));
    float hD = sampleHeight(uv - vec2(0.0, span));
    float hU = sampleHeight(uv + vec2(0.0, span));
    float dhdx = (hR - hL) / max(texelMeters, 1e-6);
    float dhdz = (hU - hD) / max(texelMeters, 1e-6);
    slopeMag = length(vec2(dhdx, dhdz));
    return normalize(vec3(-dhdx, 1.0, -dhdz));
}

void buildTBN(vec3 N, out vec3 T, out vec3 B)
{
    T = normalize(cross(N, vec3(0.0, 0.0, 1.0)));
    if (dot(T, T) < 1e-4)
    {
        T = vec3(1.0, 0.0, 0.0);
    }
    T = normalize(T - N * dot(N, T));
    B = normalize(cross(N, T));
}

// Macro N from height + micro detail from tangent-space normal map.
// Step A: removed floor(uv*N) procedural grain (source of moiré / netting).
vec3 applyNormalDetail(vec3 N, vec2 uv)
{
    vec3 T, B;
    buildTBN(N, T, B);
    mat3 TBN = mat3(T, B, N);

    vec3 nTS = vec3(0.0, 0.0, 1.0);
    if (uUseNormalMap > 0.5)
    {
        nTS = texture(uNormalMap, uv).xyz * 2.0 - 1.0;
        nTS.xy *= uNormalStrength;
    }

    nTS = normalize(nTS);
    return normalize(TBN * nTS);
}

// Step C: world-space triplanar (XZ/XY/YZ) — restores grain on steep walls without vertical stretch.
vec3 triplanarWeights(vec3 Nmacro)
{
    float sharp = max(uTriSharpness, 1.0);
    vec3 w = pow(abs(Nmacro), vec3(sharp));
    float s = w.x + w.y + w.z;
    return w / max(s, 1e-6);
}

void triplanarUVs(vec3 p, vec3 Nmacro, out vec2 uvX, out vec2 uvY, out vec2 uvZ)
{
    float s = max(uTriScale, 1e-6);
    uvX = p.zy * s;
    uvY = p.xz * s;
    uvZ = p.xy * s;
    // Mirror U so negative-facing sides don't reverse grain.
    if (Nmacro.x < 0.0) uvX.x = -uvX.x;
    if (Nmacro.y < 0.0) uvY.x = -uvY.x;
    if (Nmacro.z < 0.0) uvZ.x = -uvZ.x;
}

vec3 sampleAlbedoLinear(vec2 uv)
{
    vec3 srgb = texture(uAlbedoMap, uv).rgb;
    return pow(srgb, vec3(2.2));
}

// Whiteout-blend triplanar normals with axis-aligned TBNs (stable + readable grain).
vec3 applyTriplanarNormal(vec3 Nmacro, vec3 w, vec2 uvX, vec2 uvY, vec2 uvZ)
{
    if (uUseNormalMap < 0.5)
    {
        return Nmacro;
    }

    // Slightly stronger micro-relief on walls — counters soft macro N after Step B.
    float nStr = uNormalStrength * 1.35;

    vec3 tx = texture(uNormalMap, uvX).xyz * 2.0 - 1.0;
    vec3 ty = texture(uNormalMap, uvY).xyz * 2.0 - 1.0;
    vec3 tz = texture(uNormalMap, uvZ).xyz * 2.0 - 1.0;
    tx.xy *= nStr;
    ty.xy *= nStr;
    tz.xy *= nStr;
    tx = normalize(tx);
    ty = normalize(ty);
    tz = normalize(tz);

    // Axis-aligned tangent frames for each projection plane.
    float sx = sign(Nmacro.x); if (abs(sx) < 1e-3) sx = 1.0;
    float sy = sign(Nmacro.y); if (abs(sy) < 1e-3) sy = 1.0;
    float sz = sign(Nmacro.z); if (abs(sz) < 1e-3) sz = 1.0;

    // UV X = zy → T along +Z, B along +Y, N along ±X
    vec3 nx = normalize(tx.x * vec3(0.0, 0.0, sx) + tx.y * vec3(0.0, 1.0, 0.0) + tx.z * vec3(sx, 0.0, 0.0));
    // UV Y = xz → T along +X, B along +Z, N along ±Y
    vec3 ny = normalize(ty.x * vec3(1.0, 0.0, 0.0) + ty.y * vec3(0.0, 0.0, 1.0) + ty.z * vec3(0.0, sy, 0.0));
    // UV Z = xy → T along +X, B along +Y, N along ±Z
    vec3 nz = normalize(tz.x * vec3(1.0, 0.0, 0.0) + tz.y * vec3(0.0, 1.0, 0.0) + tz.z * vec3(0.0, 0.0, sz));

    return normalize(nx * w.x + ny * w.y + nz * w.z);
}

void sampleTriplanarMaps(vec3 Nmacro, out vec3 albedoLin, out float rough, out vec3 Ndetail)
{
    vec3 w = triplanarWeights(Nmacro);
    vec2 uvX, uvY, uvZ;
    triplanarUVs(vWorldPos, Nmacro, uvX, uvY, uvZ);

    if (uUseAlbedoMap > 0.5)
    {
        albedoLin = sampleAlbedoLinear(uvX) * w.x
                  + sampleAlbedoLinear(uvY) * w.y
                  + sampleAlbedoLinear(uvZ) * w.z;
    }
    else
    {
        albedoLin = vec3(1.0);
    }

    rough = clamp(uRoughness, 0.04, 1.0);
    if (uUseRoughMap > 0.5)
    {
        rough = texture(uRoughnessMap, uvX).r * w.x
              + texture(uRoughnessMap, uvY).r * w.y
              + texture(uRoughnessMap, uvZ).r * w.z;
        rough = clamp(rough, 0.04, 1.0);
    }

    Ndetail = applyTriplanarNormal(Nmacro, w, uvX, uvY, uvZ);
}

// Depression AO from rest vs current height + light neighborhood enclosure.
float contactAO(vec2 uv, float h, float restH, out float hAvg)
{
    float depression = max(restH - h, 0.0);
    float aoDepth = 1.0 - smoothstep(0.0, max(uContactAoRange, 1e-4), depression);

    float span = 3.0 * uTexelSize;
    hAvg = 0.25 * (
        sampleHeight(uv + vec2(span, 0.0)) +
        sampleHeight(uv - vec2(span, 0.0)) +
        sampleHeight(uv + vec2(0.0, span)) +
        sampleHeight(uv - vec2(0.0, span)));
    float enclosed = clamp((hAvg - h) / max(uContactAoRange * 0.75, 1e-4), 0.0, 1.0);
    float aoNeigh = 1.0 - 0.45 * enclosed;

    float ao = min(aoDepth, aoNeigh);
    return mix(1.0, ao, clamp(uContactAoStrength, 0.0, 1.0));
}

// Step C: sparse crystal glints in world XZ (not UV floor cells — avoids moiré netting).
// Density is fixed in meters; distance / fwidth only gate visibility (no crawling dens).
float sparkleWorldXZ(vec2 xz, float NdotH, float NdotL, float dist)
{
    vec2 c0 = floor(xz * 3.0);
    vec2 c1 = floor(xz * 7.0 + vec2(3.7, 1.1));
    float m0 = step(0.986, hash21(c0));
    float m1 = step(0.993, hash21b(c1));
    float tilt = (hash21(c0 + vec2(19.0, 7.0)) - 0.5) * 0.22;
    float nh = clamp(NdotH + tilt, 0.0, 1.0);

    float g0 = pow(nh, 320.0) * m0;
    float g1 = pow(NdotH, 700.0) * m1;

    float fw = max(fwidth(xz.x), fwidth(xz.y));
    float screenKeep = 1.0 - smoothstep(0.015, 0.085, fw);
    float nearBoost = mix(0.35, 1.0, 1.0 - smoothstep(1.2, 7.0, dist));
    float distKeep = (1.0 - smoothstep(5.0, 14.0, dist)) * nearBoost;

    return min((g0 * 0.55 + g1 * 0.95) * NdotL * screenKeep * distKeep, 0.8);
}

void main()
{
    // Step A+B: slope-aware wall factor shared by detail fade + macro normal stabilize.
    float slopeMag = 0.0;
    float spanSharp = 1.5 * uTexelSize;
    vec3 Nsharp = normalFromHeightSpan(vHeightUV, spanSharp, slopeMag);

    float fadeStart = max(uWallFadeStart, 0.0);
    float fadeEnd = max(uWallFadeEnd, fadeStart + 1e-3);
    float wall = smoothstep(fadeStart, fadeEnd, slopeMag);

    vec3 Nmacro = Nsharp;
    if (wall > 0.01)
    {
        float slopeWide = 0.0;
        float spanWide = 3.5 * uTexelSize;
        vec3 Nwide = normalFromHeightSpan(vHeightUV, spanWide, slopeWide);
        float blend = clamp(uWallNormalBlend, 0.0, 1.0);
        Nmacro = normalize(mix(Nsharp, Nwide, wall * blend));
    }

    // Planar path (flat snow). On walls A fades this; C replaces bare macro with triplanar grain.
    vec3 Nplanar = applyNormalDetail(Nmacro, vTexCoord);

    float roughness = clamp(uRoughness, 0.04, 1.0);
    if (uUseRoughMap > 0.5)
    {
        roughness = clamp(texture(uRoughnessMap, vTexCoord).r, 0.04, 1.0);
    }
    // Powder floor — Snow006 has shiny low-rough patches that read as wet ice.
    roughness = max(roughness, 0.58);

    vec3 albedo = uAlbedo;
    if (uUseAlbedoMap > 0.5)
    {
        albedo = sampleAlbedoLinear(vTexCoord) * uAlbedo;
    }

    vec3 N = Nplanar;
    if (uUseTriplanar > 0.5 && wall > 0.05)
    {
        vec3 albedoTriLin;
        float roughTri;
        vec3 Ntri;
        sampleTriplanarMaps(Nmacro, albedoTriLin, roughTri, Ntri);

        vec3 albedoTri = albedoTriLin * uAlbedo;
        // Restore a bit of albedo contrast lost when A faded stretched maps.
        float lum = dot(albedoTri, vec3(0.299, 0.587, 0.114));
        albedoTri = mix(vec3(lum), albedoTri, 1.2);
        // Kill stretched planar first, then bring in correct-scale wall grain.
        vec3 Nsafe = normalize(mix(Nplanar, Nmacro, wall));
        N = normalize(mix(Nsafe, Ntri, wall));
        albedo = mix(albedo, albedoTri, wall);
        roughness = mix(roughness, max(roughTri, 0.58), wall);
    }
    else
    {
        // Step A fallback when triplanar off: fade stretched planar detail → macro.
        N = normalize(mix(Nplanar, Nmacro, wall));
    }

    vec3 V = normalize(uCameraPos - vWorldPos);
    vec3 L = normalize(-uLightDir);
    vec3 H = normalize(V + L);

    // Steeper walls slightly rougher; rim crest (|∇h| mid) keeps tighter specular.
    float slopeT = smoothstep(0.15, 1.8, slopeMag);
    roughness = clamp(mix(roughness, min(roughness + 0.12, 0.95), slopeT * 0.55), 0.04, 1.0);
    // Extra matte on walls — kills the slippery plastic highlight after A faded detail.
    roughness = clamp(roughness + wall * 0.10, 0.04, 0.98);

    float metallic = clamp(uMetallic, 0.0, 1.0);

    float h = sampleHeight(vHeightUV);
    float restH = sampleRestHeight(vHeightUV);
    float hAvg = h;
    float aoContact = contactAO(vHeightUV, h, restH, hAvg);
    float ao = clamp(uAo * aoContact, 0.0, 1.0);

    // --- plan/14 Step C: compact (carved) vs loose (rest / berm) ---
    float compactStr = clamp(uCompactStrength, 0.0, 1.0);
    float depression = max(restH - h, 0.0);
    float sinkRef = max(uCompactSinkRef, 1e-3);
    float compact = smoothstep(0.02, sinkRef * 0.85, depression);
    float crestLoose = clamp((h - restH) / 0.10, 0.0, 1.0);
    if (compactStr > 1e-4)
    {
        // Packed track: slightly darker, still matte (not ice).
        albedo *= mix(1.0, 0.90, compact * compactStr);
        roughness = clamp(roughness + 0.05 * compact * compactStr, 0.04, 0.98);
        // Undisturbed / berm powder: more matte, tiny crest brighten via SSS later.
        float loose = max(1.0 - compact, crestLoose);
        roughness = clamp(roughness + uLooseRoughBoost * loose * compactStr, 0.04, 0.98);
        // Soften specular on powder slopes that catch grazing sun.
        roughness = clamp(roughness + 0.04 * (1.0 - compact) * compactStr, 0.04, 0.98);
    }

    vec3 F0 = mix(vec3(0.04), albedo, metallic);

    float NdotL = max(dot(N, L), 0.0);
    float NdotV = max(dot(N, V), 0.0);
    float NdotH = max(dot(N, H), 0.0);

    // --- Thickness-inspired SSS (no full BSSRDF) ---
    float thickCarve = clamp(depression / max(uContactAoRange, 1e-4), 0.0, 1.0);
    // Berm / lip crest: higher than neighbors → optically thinner snow.
    float crest = clamp((h - hAvg) / 0.07, 0.0, 1.0);
    float thickness = clamp(max(thickCarve * 0.55, crest), 0.0, 1.0);
    // Step C: loose berm gets a touch more wax SSS.
    thickness = clamp(thickness + crestLoose * 0.18 * compactStr, 0.0, 1.0);

    float sssAmt = clamp(uSssStrength, 0.0, 1.5);
    float wrap = clamp((dot(N, L) + sssAmt) / (1.0 + sssAmt), 0.0, 1.0);
    float diffuseNdotL = mix(NdotL, wrap, clamp(sssAmt, 0.0, 1.0));

    // Soft transmission + berm-lip wax (Step C: flatter field quieter; crest readable).
    float wrapNeg = clamp((-dot(N, L) + 0.65) / 1.65, 0.0, 1.0);
    float rimTx = pow(clamp(1.0 - NdotV, 0.0, 1.0), 3.0);
    float lip = rimTx * crest; // berm / thin rim only
    vec3 sssTint = vec3(0.88, 0.94, 1.0); // cooler, lower sat — avoid gel glow
    vec3 sss = sssTint * uLightColor * (
        wrapNeg * thickness * 0.32 +
        rimTx * thickness * NdotL * 0.40 +
        lip * NdotL * 0.95 +
        lip * 0.38) * sssAmt;
    sss = min(sss, vec3(0.42));

    float D = DistributionGGX(N, H, roughness);
    float G = GeometrySmith(N, V, L, roughness);
    vec3 F = FresnelSchlick(max(dot(H, V), 0.0), F0);

    vec3 numerator = D * G * F;
    float denominator = 4.0 * NdotV * NdotL + 1e-4;
    vec3 specular = numerator / denominator;
    // Powder snow: tame broad specular lobes that read as wet plastic.
    specular *= mix(0.55, 0.85, compact);

    vec3 kd = (vec3(1.0) - F) * (1.0 - metallic);
    vec3 diffuse = kd * albedo / PI;

    vec3 Lo = (diffuse * diffuseNdotL + specular * NdotL) * uLightColor + sss * albedo;

    // Hemisphere ambient: cool sky vs warm ground; contact AO on indirect only.
    float hemi = N.y * 0.5 + 0.5;
    vec3 ambientIrradiance = mix(uGroundColor, uSkyColor, hemi);
    // Cooler shadow tint in deep pits (reference: blue-gray cavities).
    ambientIrradiance = mix(ambientIrradiance, ambientIrradiance * vec3(0.82, 0.90, 1.08),
                            (1.0 - aoContact) * 0.65);
    vec3 ambient = ambientIrradiance * albedo * ao;

    // Ball contact darkening — weld sphere into the pit without a shadow map.
    if (uContactShadeStrength > 1e-4 && uSphereRadius > 1e-4)
    {
        float dXZ = length(vWorldPos.xz - uSphereXZ);
        float softW = max(uSphereRadius * 0.9, 0.25);
        float contact = 1.0 - smoothstep(uSphereRadius * 0.85, uSphereRadius + softW, dXZ);
        ambient *= mix(1.0, 0.42, contact * clamp(uContactShadeStrength, 0.0, 1.0));
    }

    // Sparse crystal glints (quiet) — not a wet sheen across the whole field.
    float sparkle = 0.0;
    if (uSparkleStrength > 1e-4)
    {
        float dist = length(uCameraPos - vWorldPos);
        sparkle = sparkleWorldXZ(vWorldPos.xz, NdotH, NdotL, dist) * uSparkleStrength;
        sparkle = min(sparkle, 0.28);
    }

    vec3 color = ambient + Lo + vec3(sparkle);

    color *= 1.12;
    color = toneMapReinhard(color);
    color = pow(max(color, vec3(0.0)), vec3(1.0 / 2.2));

    fragColor = vec4(color, 1.0);
}
