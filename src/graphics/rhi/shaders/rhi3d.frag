#version 440

layout(location = 0) in vec3 vNormalView;
layout(location = 1) in vec4 vColor;

layout(std140, binding = 0) uniform SceneUniforms {
    mat4 mvp;
    mat4 modelView;
    vec4 params; // x = pointSize, y = lightingEnabled, z = opacity, w = isSurface
    vec4 pointSpriteStep;
} ubuf;

layout(location = 0) out vec4 fragColor;

void main()
{
    vec3 baseColor = vColor.rgb;
    float alpha = clamp(vColor.a * ubuf.params.z, 0.0, 1.0);

    if (ubuf.params.y > 0.5) {
        float nLen = length(vNormalView);
        vec3 N = (nLen > 1e-5) ? (vNormalView / nLen) : vec3(0.0, 0.0, 1.0);
        // Two-sided key + fill studio lighting in view space so surfaces stay legible from any angle.
        vec3 keyDir = normalize(vec3(0.35, 0.55, 0.75));
        vec3 fillDir = normalize(vec3(-0.6, -0.3, 0.45));
        float keyDiff = abs(dot(N, keyDir));
        float fillDiff = abs(dot(N, fillDir));
        vec3 halfVec = normalize(keyDir + vec3(0.0, 0.0, 1.0));
        float spec = pow(abs(dot(N, halfVec)), 32.0) * 0.18;
        float shade = 0.24 + 0.62 * keyDiff + 0.18 * fillDiff;
        baseColor = clamp(baseColor * shade + vec3(spec), 0.0, 1.0);
    }

    fragColor = vec4(baseColor, alpha);
}
