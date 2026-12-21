#version 440

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec4 inColor;

layout(std140, binding = 0) uniform SceneUniforms {
    mat4 mvp;
    mat4 modelView;
    vec4 params; // x = pointSize, y = lightingEnabled, z = opacity, w = isSurface
    vec4 pointSpriteStep; // xy: half extents in NDC, zero for point or mesh primitives
} ubuf;

layout(location = 0) out vec3 vNormalView;
layout(location = 1) out vec4 vColor;

void main()
{
    gl_Position = ubuf.mvp * vec4(inPosition, 1.0);
    if (ubuf.pointSpriteStep.x > 0.0) {
        // Match point clipping: a center already outside the viewport does
        // not draw a partial sprite into it. The original depth is unchanged.
        if (gl_Position.w <= 0.0 || any(greaterThan(abs(gl_Position.xy), vec2(gl_Position.w)))) {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        } else {
            // Four vertices per instance, in triangle-strip order.
            vec2 corner = vec2(float((gl_VertexIndex & 1) * 2 - 1),
                               float((gl_VertexIndex & 2) - 1));
            gl_Position.xy += corner * ubuf.pointSpriteStep.xy * gl_Position.w;
        }
    }
    gl_PointSize = ubuf.params.x;
    vNormalView = mat3(ubuf.modelView) * inNormal;
    vColor = inColor;
}
