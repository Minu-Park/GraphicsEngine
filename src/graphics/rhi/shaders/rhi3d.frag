#version 440

// Built twice: with ROUND_POINTS a point sprite is cut to a disc and lit as a
// sphere. That variant is separate because `discard` costs the early depth test.

layout(location = 0) in vec3 vNormalView;
layout(location = 1) in vec3 vColor;
layout(location = 2) in vec3 vOffsetView;
layout(location = 3) in vec2 vLight;
layout(location = 4) in vec2 vCorner;

layout(std140, binding = 0) uniform SceneUniforms {
    mat4 mvp;
    mat4 modelView;
    vec4 point;
    vec4 style; // x = color source, y = lighting: 0 none, 1 vertex, 2 smooth, 3 face, 4 point; z = opacity
    vec4 range;
    vec4 rangeLow;
    vec4 solidColor;
} ubuf;

layout(location = 0) out vec4 fragColor;

// Two-sided key + fill studio lighting in view space so surfaces stay legible from any angle.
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

// A length of 1 nm per screen is 1e-9 per pixel; its square would underflow.
vec3 unitScaled(vec3 v)
{
    float largest = max(max(abs(v.x), abs(v.y)), abs(v.z));
    return largest > 0.0 ? v / largest : v;
}

void main()
{
    vec3 pointNormal = vec3(0.0, 0.0, 1.0);
#ifdef ROUND_POINTS
    float radius = dot(vCorner, vCorner);
    if (radius > 1.0) discard;
    pointNormal = vec3(vCorner, sqrt(1.0 - radius));
#endif

    vec3 color = vColor;
    if (ubuf.style.y > 0.5) {
        vec2 shade = vLight;
        if (ubuf.style.y > 3.5) shade = light(pointNormal);
        else if (ubuf.style.y > 2.5)
            shade = light(unitScaled(cross(unitScaled(dFdx(vOffsetView)), unitScaled(dFdy(vOffsetView)))));
        else if (ubuf.style.y > 1.5) shade = light(vNormalView);
        color = clamp(color * shade.x + vec3(shade.y), 0.0, 1.0);
    }
    fragColor = vec4(color, ubuf.style.z);
}
