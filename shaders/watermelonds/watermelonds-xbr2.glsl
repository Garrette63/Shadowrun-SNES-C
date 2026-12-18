#version 130
// Adapted for the Shadowrun SNES port from WatermelonDS / melonDS Android
// ShaderProgramSource.kt. Original is Hyllian's 2xBR shader.
// Copyright (C) 2011 Hyllian/Jararaca. GPLv2 or later.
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
const vec3 dtt = vec3(65536.0, 255.0, 1.0);
float reduce(vec3 color) { return dot(color, dtt); }
void main() {
    vec2 texel = 1.0 / TextureSize;
    vec2 fp = fract(vUv * TextureSize);
    vec2 g1 = vec2(0.0, -texel.y) * (step(0.5, fp.x) + step(0.5, fp.y) - 1.0) +
              vec2(-texel.x, 0.0) * (step(0.5, fp.x) - step(0.5, fp.y));
    vec2 g2 = vec2(0.0, -texel.y) * (step(0.5, fp.y) - step(0.5, fp.x)) +
              vec2(-texel.x, 0.0) * (step(0.5, fp.x) + step(0.5, fp.y) - 1.0);
    vec3 B = texture(Texture, vUv + g1).rgb;
    vec3 C = texture(Texture, vUv + g1 - g2).rgb;
    vec3 D = texture(Texture, vUv + g2).rgb;
    vec3 E = texture(Texture, vUv).rgb;
    vec3 F = texture(Texture, vUv - g2).rgb;
    vec3 G = texture(Texture, vUv - g1 + g2).rgb;
    vec3 H = texture(Texture, vUv - g1).rgb;
    vec3 I = texture(Texture, vUv - g1 - g2).rgb;
    float b = reduce(B), c = reduce(C), d = reduce(D), e = reduce(E);
    float f = reduce(F), g = reduce(G), h = reduce(H), i = reduce(I);
    vec3 result = E;
    if (h == f && h != e && ((e == g && (h == i || e == d)) ||
                             (e == c && (h == i || e == b))))
        result = mix(E, F, 0.5);
    FragColor = vec4(result, 1.0);
}
#endif
