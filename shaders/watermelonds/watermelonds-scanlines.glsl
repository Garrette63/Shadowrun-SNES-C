#version 130
// Adapted for the Shadowrun SNES port from WatermelonDS / melonDS Android
// ShaderProgramSource.kt. Original author: Themaister. Public domain.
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
    vOmega = vec2(3.141592654 * TextureSize.x, 6.283185307 * TextureSize.y);
}
#elif defined(FRAGMENT)
in vec2 vUv;
in vec2 vOmega;
uniform sampler2D Texture;
out vec4 FragColor;
const float base_brightness = 0.95;
const vec2 sine_comp = vec2(0.05, 0.15);
void main() {
    vec4 color = vec4(texture(Texture, vUv).rgb, 1.0);
    vec4 scanline = color * (base_brightness + dot(sine_comp * sin(vUv * vOmega), vec2(1.0)));
    FragColor = clamp(scanline, 0.0, 1.0);
}
#endif
