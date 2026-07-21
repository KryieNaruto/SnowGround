#version 400

in vec4 osg_Vertex;
in vec4 osg_MultiTexCoord0;

out vec2 vUV;
out vec2 vXZ;

void main()
{
    vXZ = osg_Vertex.xz;
    vUV = osg_MultiTexCoord0.xy;
    gl_Position = osg_Vertex;
}
