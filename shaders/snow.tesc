#version 400

layout(vertices = 4) out;

in vec2 vUV[];
in vec2 vXZ[];

out vec2 tcUV[];
out vec2 tcXZ[];

uniform vec3 uCameraPos;

float tessLevel(float dist)
{
    if (dist < 2.0)
        return 28.0;
    if (dist < 5.0)
        return 20.0;
    if (dist < 10.0)
        return 12.0;
    if (dist < 16.0)
        return 10.0;
    if (dist < 24.0)
        return 8.0;
    return 6.0;
}

void main()
{
    if (gl_InvocationID == 0)
    {
        const float approxY = 0.50;
        vec3 p0 = vec3(vXZ[0].x, approxY, vXZ[0].y);
        vec3 p1 = vec3(vXZ[1].x, approxY, vXZ[1].y);
        vec3 p2 = vec3(vXZ[2].x, approxY, vXZ[2].y);
        vec3 p3 = vec3(vXZ[3].x, approxY, vXZ[3].y);

        float d0 = distance(uCameraPos, 0.5 * (p3 + p0));
        float d1 = distance(uCameraPos, 0.5 * (p0 + p1));
        float d2 = distance(uCameraPos, 0.5 * (p1 + p2));
        float d3 = distance(uCameraPos, 0.5 * (p2 + p3));
        float dC = distance(uCameraPos, 0.25 * (p0 + p1 + p2 + p3));

        gl_TessLevelOuter[0] = tessLevel(d0);
        gl_TessLevelOuter[1] = tessLevel(d1);
        gl_TessLevelOuter[2] = tessLevel(d2);
        gl_TessLevelOuter[3] = tessLevel(d3);
        gl_TessLevelInner[0] = tessLevel(dC);
        gl_TessLevelInner[1] = tessLevel(dC);
    }

    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
    tcUV[gl_InvocationID] = vUV[gl_InvocationID];
    tcXZ[gl_InvocationID] = vXZ[gl_InvocationID];
}
