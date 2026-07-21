#version 400

in vec4 osg_Vertex;
in vec3 osg_Normal;
in vec4 osg_MultiTexCoord0;

uniform mat4 osg_ModelViewMatrix;
uniform mat4 osg_ModelViewProjectionMatrix;
uniform mat3 osg_NormalMatrix;
uniform mat4 osg_ViewMatrixInverse;

out vec3 vWorldPos;
out vec3 vWorldNormal;
out vec2 vTexCoord;

void main()
{
    vec4 eyePos = osg_ModelViewMatrix * osg_Vertex;
    vWorldPos = (osg_ViewMatrixInverse * eyePos).xyz;

    vec3 eyeN = normalize(osg_NormalMatrix * osg_Normal);
    vWorldNormal = normalize(mat3(osg_ViewMatrixInverse) * eyeN);

    vTexCoord = osg_MultiTexCoord0.xy;
    gl_Position = osg_ModelViewProjectionMatrix * osg_Vertex;
}
