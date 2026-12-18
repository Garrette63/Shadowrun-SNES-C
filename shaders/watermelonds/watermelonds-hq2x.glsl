#version 130
// Adapted for the Shadowrun SNES port from WatermelonDS / melonDS Android
// ShaderProgramSource.kt (HQ2x filter).
#if defined(VERTEX)
in vec4 VertexCoord;
in vec4 TexCoord;
uniform mat4 MVPMatrix;
out vec2 vUv;
void main() {
    gl_Position = MVPMatrix * VertexCoord;
    vUv = TexCoord.xy;
}
#elif defined(FRAGMENT)
in vec2 vUv;
uniform sampler2D Texture;
uniform vec2 TextureSize;
out vec4 FragColor;
const float mx = 0.325;
const float k = -0.250;
const float max_w = 0.25;
const float min_w = -0.05;
const float lum_add = 0.25;
void main() {
    vec2 texel = 1.0 / TextureSize;
    vec2 dg1 = 0.5 * texel;
    vec2 dg2 = vec2(-dg1.x, dg1.y);
    vec2 dx = vec2(dg1.x, 0.0);
    vec2 dy = vec2(0.0, dg1.y);
    vec3 c00 = texture(Texture, vUv - dg1).rgb;
    vec3 c10 = texture(Texture, vUv - dy).rgb;
    vec3 c20 = texture(Texture, vUv - dg2).rgb;
    vec3 c01 = texture(Texture, vUv - dx).rgb;
    vec3 c11 = texture(Texture, vUv).rgb;
    vec3 c21 = texture(Texture, vUv + dx).rgb;
    vec3 c02 = texture(Texture, vUv + dg2).rgb;
    vec3 c12 = texture(Texture, vUv + dy).rgb;
    vec3 c22 = texture(Texture, vUv + dg1).rgb;
    vec3 dt = vec3(1.0, 1.0, 1.0);
    float md1 = dot(abs(c00 - c22), dt);
    float md2 = dot(abs(c02 - c20), dt);
    float w1 = dot(abs(c22 - c11), dt) * md2;
    float w2 = dot(abs(c02 - c11), dt) * md1;
    float w3 = dot(abs(c00 - c11), dt) * md2;
    float w4 = dot(abs(c20 - c11), dt) * md1;
    float t1 = w1 + w3;
    float t2 = w2 + w4;
    float ww = max(t1, t2) + 0.001;
    c11 = (w1 * c00 + w2 * c20 + w3 * c22 + w4 * c02 + ww * c11) /
          (t1 + t2 + ww);
    float lc1 = k / (0.12 * dot(c10 + c12 + c11, dt) + lum_add);
    float lc2 = k / (0.12 * dot(c01 + c21 + c11, dt) + lum_add);
    w1 = clamp(lc1 * dot(abs(c11 - c10), dt) + mx, min_w, max_w);
    w2 = clamp(lc2 * dot(abs(c11 - c21), dt) + mx, min_w, max_w);
    w3 = clamp(lc1 * dot(abs(c11 - c12), dt) + mx, min_w, max_w);
    w4 = clamp(lc2 * dot(abs(c11 - c01), dt) + mx, min_w, max_w);
    vec3 result = w1 * c10 + w2 * c21 + w3 * c12 + w4 * c01 +
                  (1.0 - w1 - w2 - w3 - w4) * c11;
    FragColor = vec4(result, 1.0);
}
#endif
