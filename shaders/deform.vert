#version 400

in vec4 osg_Vertex;
out vec2 vUv;

void main()
{
    vUv = osg_Vertex.xy * 0.5 + 0.5;
    gl_Position = vec4(osg_Vertex.xy, 0.0, 1.0);
}
