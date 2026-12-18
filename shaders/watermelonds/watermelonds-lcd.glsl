#version 130
// Adapted for the Shadowrun SNES port from WatermelonDS / melonDS Android
// ShaderProgramSource.kt. Original author: Gigaherz. License: Public domain.
#if defined(VERTEX)
in vec4 VertexCoord;
in vec4 TexCoord;
uniform mat4 MVPMatrix;
uniform vec2 TextureSize;
out vec2 vUv;
out vec2 vOmega;
void main() {
    gl_Position = MVPMatrix * VertexCoord;
    vUv = TexCoord.xy;
    vOmega = 6.283185307179586 * TextureSize;
}
#elif defined(FRAGMENT)
in vec2 vUv;
in vec2 vOmega;
uniform sampler2D Texture;
out vec4 FragColor;
const float brighten_scanlines = 16.0;
const float brighten_lcd = 4.0;
const vec3 offsets = 3.141592654 * vec3(1.0/2.0, 1.0/2.0 - 2.0/3.0, 1.0/2.0 - 4.0/3.0);
void main() {
    vec2 angle = vUv * vOmega;
    float yfactor = (brighten_scanlines + sin(angle.y)) / (brighten_scanlines + 1.0);
    vec3 xfactors = (brighten_lcd + sin(angle.x + offsets)) / (brighten_lcd + 1.0);
    FragColor = vec4(yfactor * xfactors * texture(Texture, vUv).rgb, 1.0);
}
#endif
