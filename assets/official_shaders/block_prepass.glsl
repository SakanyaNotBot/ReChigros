#version 300 es
precision highp float;
precision highp int;

uniform highp sampler2D displaceMap;
uniform highp sampler2D maskA;      // active normal/subtract, disabled normal/subtract fade
uniform highp sampler2D maskB;      // disabled subtract count, ready normal, unused, hover
uniform highp sampler2D readyMask;  // ready subtract count/fade, or four packed fade channels
uniform highp sampler2D composeRT;
uniform int passMode;
uniform bool packedMask;
uniform bool hasFades;
uniform float time;                // t / 20
uniform vec4 composeParams;        // map scale, speed, strength

// BlockCompose uses two point samples moving on perpendicular diagonals.
vec2 composeOffset(vec2 p) {
    const vec2 dir = vec2(0.7071067811865476);
    const vec2 perp = vec2(-dir.y, dir.x);
    vec2 st = p * composeParams.xy;
    float scroll = time * composeParams.z;
    float a = texture(displaceMap, st + dir * scroll).r;
    float b = texture(displaceMap, st + (perp * scroll) * 0.83).r;
    return (dir * (a - 0.5) + perp * (b - 0.5)) * composeParams.w;
}

float gate(float count) {
    return step(0.09, count) - step(0.12, count);
}

// The stencil has already applied the layer's inversion rule to packed counts.
float maskBit(int word, int bitIndex) {
    return float((word >> bitIndex) & 1);
}

int maskWord(ivec2 cell) {
    return int(texelFetch(maskA, cell, 0).r * 255.0 + 0.5);
}

// SubtractBlockBlender writes two independently saturated UNORM8 channels.
// Its fade weight uses the coverage before saturation.
vec2 subtractMask(float single, float fade) {
    float p = clamp((0.2 - fade) * 10.0, 0.0, 1.0);
    float coverage = single + p * p * (3.0 - 2.0 * p);
    vec2 value = clamp(vec2(coverage, fade * coverage * 10.0), 0.0, 1.0);
    return floor(value * 255.0 + 0.5) / 255.0;
}

// Disabled includes all warnings. Ready has its own normal and subtract cameras.
vec2 warningCoverage(ivec2 cell) {
    vec4 fades;
    vec2 single;
    if (packedMask) {
        int word = maskWord(cell);
        single = vec2(maskBit(word, 3), maskBit(word, 5));
        if (!hasFades) return abs(vec2(maskBit(word, 2), maskBit(word, 4)) - single);
        fades = texelFetch(readyMask, cell, 0);
    } else {
        vec4 a = texelFetch(maskA, cell, 0);
        vec2 b = texelFetch(maskB, cell, 0).rg;
        vec2 ready = texelFetch(readyMask, cell, 0).rg;
        single = vec2(gate(b.r), gate(ready.r));
        fades = vec4(a.ba, b.g, ready.g);
    }
    vec2 sub = subtractMask(single.x, fades.g);
    vec2 readySub = subtractMask(single.y, fades.a);
    return abs(vec2(fades.r, fades.b) - vec2(sub.x * sub.y, readySub.y));
}

vec3 compose() {
    ivec2 grid = textureSize(maskB, 0);
    ivec2 size = textureSize(maskA, 0);
    ivec2 padding = (size - grid) / 2;
    vec2 offset = composeOffset(gl_FragCoord.xy / vec2(grid));
    ivec2 cell = ivec2(floor(gl_FragCoord.xy + offset * vec2(grid))) + padding;
    cell = clamp(cell, ivec2(0), size - 1);
    float coverage;
    if (packedMask) {
        int word = maskWord(cell);
        coverage = abs(maskBit(word, 0) - maskBit(word, 1));
    } else {
        vec2 activePair = texelFetch(maskA, cell, 0).rg;
        coverage = abs(activePair.r - gate(activePair.g));
    }
    return vec3(coverage, warningCoverage(ivec2(gl_FragCoord.xy) + padding));
}

// On the exact 2x grid a 3x3 point-sampled dilation hits four distinct texels.
// The low bit selects which neighbour lies across the current cell boundary.
float outline() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    ivec2 center = pixel / 2;
    ivec2 stepToNext = (pixel % 2) * 2 - 1;
    ivec2 other = clamp(center + stepToNext, ivec2(0), textureSize(composeRT, 0) - 1);
    float c = texelFetch(composeRT, center, 0).r;
    float x = texelFetch(composeRT, ivec2(other.x, center.y), 0).r;
    float y = texelFetch(composeRT, ivec2(center.x, other.y), 0).r;
    float xy = texelFetch(composeRT, other, 0).r;
    return max(max(x, y), max(c, xy)) - c;
}

void main() {
    if (passMode == 0) gl_FragColor = vec4(compose(), 1.0);
    else gl_FragColor = vec4(outline(), 0.0, 0.0, 0.0);
}
