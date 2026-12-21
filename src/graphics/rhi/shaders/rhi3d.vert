#version 440

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec4 inColor;

layout(std140, binding = 0) uniform SceneUniforms {
    mat4 mvp;
    mat4 modelView;
    vec4 params; // x = pointSize, y = lightingEnabled, z = opacity, w = isSurface
} ubuf;

layout(location = 0) out vec3 vNormalView;
layout(location = 1) out vec4 vColor;

void main()
{
    gl_Position = ubuf.mvp * vec4(inPosition, 1.0);
    gl_PointSize = ubuf.params.x;
    vNormalView = mat3(ubuf.modelView) * inNormal;
    vColor = inColor;
}
