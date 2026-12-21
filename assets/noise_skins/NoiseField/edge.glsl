#version 100
precision highp float;
varying highp vec2 uv;

uniform highp sampler2D composeRT;
uniform vec2 composeRTSize;

// Two outline cells per camera texel. The last allocated row or column
// can be padding when the drawable dimension is not divisible by eight.
void main() {
    vec2 pixel = floor(gl_FragCoord.xy);
    vec2 center = floor(pixel * 0.5);
    vec2 other = clamp(center + mod(pixel, 2.0) * 2.0 - 1.0, vec2(0.0), composeRTSize - 1.0);
    vec2 a = (center + 0.5) / composeRTSize;
    vec2 b = (other + 0.5) / composeRTSize;
    float c = texture2D(composeRT, a).r;
    float x = texture2D(composeRT, vec2(b.x, a.y)).r;
    float y = texture2D(composeRT, vec2(a.x, b.y)).r;
    float xy = texture2D(composeRT, b).r;
    gl_FragColor = vec4(max(max(x, y), max(c, xy)) - c, 0.0, 0.0, 1.0);
}
