#version 440

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec4 inColor; // a = 0: the sample has no valid position
layout(location = 3) in float inScalar; // only read when the color source is Scalar

layout(std140, binding = 0) uniform SceneUniforms {
    mat4 mvp;
    mat4 modelView;
    vec4 point; // xy = sprite half extents in NDC, 0 without sprites; z = point size; w = 1 if NDC y is up, else -1
    vec4 style; // x = color source, y = lighting, z = opacity
    vec4 range; // x = scale, y = scaled minimum, z = 1 / scaled extent, w = larger scalars are invalid
    vec4 rangeLow; // x = rest of the scaled minimum that y cannot hold, divided by the scaled extent
    vec4 solidColor;
} ubuf;

layout(location = 0) out vec3 vNormalView;
layout(location = 1) out vec3 vColor;
layout(location = 2) out vec3 vOffsetView; // Position without the eye translation, for the face normal.
layout(location = 3) out vec2 vLight;      // x = diffuse factor, y = highlight, of vertex lighting
layout(location = 4) out vec2 vCorner;     // Position in the point sprite, -1..1, y up.

// The same light as in rhi3d.frag.
vec2 light(vec3 normal)
{
    float size = length(normal);
    vec3 N = (size > 1e-5) ? (normal / size) : vec3(0.0, 0.0, 1.0);
    vec3 keyDir = normalize(vec3(0.35, 0.55, 0.75));
    vec3 fillDir = normalize(vec3(-0.6, -0.3, 0.45));
    vec3 halfVec = normalize(keyDir + vec3(0.0, 0.0, 1.0));
    return vec2(0.24 + 0.62 * abs(dot(N, keyDir)) + 0.18 * abs(dot(N, fillDir)),
                pow(abs(dot(N, halfVec)), 32.0) * 0.18);
}

// sampleRainbow() of GraphicsRenderOptions.h: hue 240 degrees at 0, 0 degrees at 1.
vec3 rainbow(float value)
{
    float hue = (1.0 - clamp(value, 0.0, 1.0)) * 4.0;
    return clamp(vec3(abs(hue - 3.0) - 1.0, 2.0 - abs(hue - 2.0), 2.0 - abs(hue - 4.0)), 0.0, 1.0);
}

// A color per vertex, so a triangle blends mapped colors, not values.
vec3 mappedColor()
{
    if (ubuf.style.x < 0.5) return inColor.rgb;
    if (ubuf.style.x > 2.5) return ubuf.solidColor.rgb;
    if (ubuf.style.x < 1.5) {
        // Auxiliary scalars store their position in the color table; values
        // outside [0, 1] mark a missing or invalid measurement.
        if (!(inScalar >= 0.0 && inScalar <= 1.0)) return ubuf.solidColor.rgb;
        return rainbow(inScalar);
    }
    return rainbow((inPosition.z * ubuf.range.x - ubuf.range.y) * ubuf.range.z - ubuf.rangeLow.x);
}

void main()
{
    gl_Position = ubuf.mvp * vec4(inPosition, 1.0);
    vCorner = vec2(0.0);
    if (inColor.a == 0.0) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    } else if (ubuf.point.x > 0.0) {
        // Match point clipping: a center already outside the viewport does
        // not draw a partial sprite into it. The original depth is unchanged.
        if (gl_Position.w <= 0.0 || any(greaterThan(abs(gl_Position.xy), vec2(gl_Position.w)))) {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        } else {
            // Four vertices per instance, in triangle-strip order.
            vec2 corner = vec2(float((gl_VertexIndex & 1) * 2 - 1),
                               float((gl_VertexIndex & 2) - 1));
            gl_Position.xy += corner * ubuf.point.xy * gl_Position.w;
            vCorner = vec2(corner.x, corner.y * ubuf.point.w);
        }
    }
    gl_PointSize = ubuf.point.z;
    vNormalView = mat3(ubuf.modelView) * inNormal;
    vOffsetView = mat3(ubuf.modelView) * inPosition;
    vColor = mappedColor();
    vLight = light(vNormalView);
}
