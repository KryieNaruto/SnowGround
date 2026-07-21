#version 400

layout(quads, equal_spacing, ccw) in;

in vec2 tcUV[];
in vec2 tcXZ[];

out vec3 vWorldPos;
out vec2 vTexCoord;
out vec2 vHeightUV;

uniform sampler2D uHeightMap;
uniform float uUvScale;
uniform mat4 osg_ModelViewProjectionMatrix;

void main()
{
    float u = gl_TessCoord.x;
    float v = gl_TessCoord.y;

    vec2 xz01 = mix(tcXZ[0], tcXZ[1], u);
    vec2 xz32 = mix(tcXZ[3], tcXZ[2], u);
    vec2 xz = mix(xz01, xz32, v);

    vec2 uv01 = mix(tcUV[0], tcUV[1], u);
    vec2 uv32 = mix(tcUV[3], tcUV[2], u);
    vec2 heightUV = mix(uv01, uv32, v);

    // R32F height map stores meters directly.
    float h = textureLod(uHeightMap, heightUV, 0.0).r;
    vec3 worldPos = vec3(xz.x, h, xz.y);

    vWorldPos = worldPos;
    vHeightUV = heightUV;
    vTexCoord = heightUV * uUvScale;

    gl_Position = osg_ModelViewProjectionMatrix * vec4(worldPos, 1.0);
}
