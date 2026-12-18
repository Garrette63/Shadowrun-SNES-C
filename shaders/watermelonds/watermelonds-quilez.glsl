#version 130
// Adapted for the Shadowrun SNES port from WatermelonDS / melonDS Android
// ShaderProgramSource.kt. Based on "Improved texture interpolation" by Inigo Quilez.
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
vec4 getTexel(vec2 p) {
    p = p * TextureSize + vec2(0.5);
    vec2 i = floor(p);
    vec2 f = p - i;
    f = f * f * f * (f * (f * 6.0 - vec2(15.0)) + vec2(10.0));
    p = i + f;
    p = (p - vec2(0.5)) / TextureSize;
    return texture(Texture, p);
}
void main() {
    FragColor = vec4(getTexel(vUv).rgb, 1.0);
}
#endif
