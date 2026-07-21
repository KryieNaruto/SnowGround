#version 400



in vec3 vWorldPos;

in vec3 vWorldNormal;

in vec2 vTexCoord;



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

uniform float uUseAlbedoMap;

uniform float uUseRoughMap;

uniform float uUseNormalMap;

uniform sampler2D uAlbedoMap;

uniform sampler2D uRoughnessMap;

uniform sampler2D uNormalMap;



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



vec3 applyNormalMap(vec3 N, vec2 uv)

{

    vec3 tangent = vec3(1.0, 0.0, 0.0);

    tangent = normalize(tangent - N * dot(N, tangent));

    if (dot(tangent, tangent) < 1e-4)

    {

        tangent = normalize(cross(N, vec3(0.0, 0.0, 1.0)));

    }

    vec3 bitangent = normalize(cross(N, tangent));

    mat3 TBN = mat3(tangent, bitangent, N);



    vec3 nTS = texture(uNormalMap, uv).xyz * 2.0 - 1.0;

    return normalize(TBN * nTS);

}



void main()

{

    vec3 N = normalize(vWorldNormal);

    float nLen2 = dot(N, N);

    if (nLen2 < 1e-8 || nLen2 != nLen2)

    {

        N = vec3(0.0, 1.0, 0.0);

    }

    if (uUseNormalMap > 0.5)

    {

        N = applyNormalMap(N, vTexCoord);

    }



    vec3 V = normalize(uCameraPos - vWorldPos);

    vec3 L = normalize(-uLightDir);

    vec3 H = normalize(V + L);



    float roughness = clamp(uRoughness, 0.04, 1.0);

    if (uUseRoughMap > 0.5)

    {

        roughness = clamp(texture(uRoughnessMap, vTexCoord).r, 0.04, 1.0);

    }



    float metallic = clamp(uMetallic, 0.0, 1.0);



    vec3 albedo = uAlbedo;

    if (uUseAlbedoMap > 0.5)

    {

        vec3 srgb = texture(uAlbedoMap, vTexCoord).rgb;

        albedo = pow(srgb, vec3(2.2)) * uAlbedo;

    }



    vec3 F0 = mix(vec3(0.04), albedo, metallic);



    float NdotL = max(dot(N, L), 0.0);

    float NdotV = max(dot(N, V), 0.0);



    float D = DistributionGGX(N, H, roughness);

    float G = GeometrySmith(N, V, L, roughness);

    vec3 F = FresnelSchlick(max(dot(H, V), 0.0), F0);



    vec3 numerator = D * G * F;

    float denominator = 4.0 * NdotV * NdotL + 1e-4;

    vec3 specular = numerator / denominator;



    vec3 kd = (vec3(1.0) - F) * (1.0 - metallic);

    vec3 diffuse = kd * albedo / PI;



    vec3 Lo = (diffuse + specular) * uLightColor * NdotL;



    float hemi = N.y * 0.5 + 0.5;

    vec3 ambientIrradiance = mix(uGroundColor, uSkyColor, hemi);

    vec3 ambient = ambientIrradiance * albedo * uAo;

    vec3 color = ambient + Lo;



    color *= 1.25;

    color = toneMapReinhard(color);

    color = pow(max(color, vec3(0.0)), vec3(1.0 / 2.2));



    fragColor = vec4(color, 1.0);

}


