#version 100
precision highp float;
varying highp vec2 uv;

uniform highp sampler2D blockMask;
uniform highp sampler2D warningFadeRT;
uniform bool warningFadeEnabled;

void main() {
    float word = floor(texture2D(blockMask, uv).r * 255.0 + 0.5);
    float normal = mod(floor(word / 4.0), 2.0);
    float subtract = mod(floor(word / 8.0), 2.0);
    float weight = subtract;
    if (warningFadeEnabled) {
        vec2 fades = texture2D(warningFadeRT, uv).rg;
        normal = fades.x;
        float p = clamp((0.2 - fades.y) * 10.0, 0.0, 1.0);
        float coverage = subtract + p * p * (3.0 - 2.0 * p);
        weight = clamp(fades.y * coverage * 10.0, 0.0, 1.0);
        subtract = clamp(coverage, 0.0, 1.0);
    }
    gl_FragColor = vec4(abs(subtract * weight - normal), weight, 0.0, 1.0);
}
