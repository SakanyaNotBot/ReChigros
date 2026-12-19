#version 100
// Block pre-passes: compose (both layers) and edge dilation.
//   mode 0  compose -> enabled, disabled, ready, subtract fade at screen/8, Point
//   mode 2  edge    -> effectRT.R at full resolution (one dilate iteration)
// Precision follows the shipped shaders: the displacement path is mediump.
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif

varying vec2 uv;

uniform sampler2D displaceMap;   // BlockNoise1
uniform sampler2D maskA;         // R active-normal | G active-subtract
                                 // B disabled/ready-normal | A disabled/ready-subtract fade
uniform sampler2D maskB;         // R disabled/ready-subtract | G ready-normal
                                 // B ready-subtract | A touch-hover
uniform sampler2D readyMask;     // R ready-subtract count | G ready-subtract fade
uniform sampler2D composeRT;     // edge input
uniform int   passMode;
uniform vec2  dilateTexel;       // 1 / effectRT size

uniform float time;              // t / 20
uniform vec2  displaceDirection;
uniform vec4  composeParams;     // _DisplaceMap_ST.xy, speed, strength

// Two scrolled BlockNoise1 samples combined as dir*(n1-0.5)+perp*(n2-0.5).
vec2 composeOffset(vec2 p) {
    mediump vec2 dir = normalize(displaceDirection);
    highp float s = time * composeParams.z;
    vec2 st = p * composeParams.xy;
    mediump float n1 = texture2D(displaceMap, st + dir * s).r;
    mediump float n2 = texture2D(displaceMap, st + vec2(-dir.y, dir.x) * s).r;
    return dir * (n1 - 0.5) + vec2(-dir.y, dir.x) * (n2 - 0.5);
}

// Unlit/SubtractBlockBlender pass 0 (SubtractBlockBlender.mat _ClampThresholdLow
// 0.09 / _ClampThresholdHigh 0.12, applied to the subtract camera RT by
// SubtractBlockPostProcessor.OnRenderImage): (v>=low?1:0) + (v>=high?-1:0).
// One sprite writes 0.1 -> 1; overlapping sprites reach the high threshold -> 0.
float gate(float v) {
    return step(0.09, v) - step(0.12, v);
}

vec2 disabledSubtract(vec2 value) {
    float p = clamp((0.2 - value.y) * 10.0, 0.0, 1.0);
    float coverage = gate(value.x) + p * p * (3.0 - 2.0 * p);
    return clamp(vec2(coverage, value.y * coverage * 10.0), 0.0, 1.0);
}

float activeCoverage(vec2 p) {
    // maskA is full resolution for the edge pass. Reapply the active subtract gate
    // here instead of deriving the outline from the screen/8 compose target.
    vec4 value = texture2D(maskA, p);
    return abs(value.r - gate(value.g));
}

/** max of the 8 neighbours of p (the caller already holds the center texel). */
float max8(vec2 p) {
    vec2 e = dilateTexel;
    float m = activeCoverage(p + vec2(e.x, 0.0));
    m = max(m, activeCoverage(p + vec2(0.0, e.y)));
    m = max(m, activeCoverage(p + vec2(-e.x, 0.0)));
    m = max(m, activeCoverage(p + vec2(0.0, -e.y)));
    m = max(m, activeCoverage(p + vec2(-e.x, e.y)));
    m = max(m, activeCoverage(p + vec2(e.x, -e.y)));
    m = max(m, activeCoverage(p + vec2(e.x, e.y)));
    m = max(m, activeCoverage(p + vec2(-e.x, -e.y)));
    return m;
}

void main() {
    if (passMode == 0) {
        vec2 p = uv + composeOffset(uv) * composeParams.w;
        vec4 maP = texture2D(maskA, p);
        float enabled = abs(maP.r - gate(maP.g));
        // Disabled and ready layers use the undisplaced sprite coverage.
        vec4 ma = texture2D(maskA, uv);
        vec4 mb = texture2D(maskB, uv);
        vec2 subtract = disabledSubtract(vec2(mb.r, ma.a));
        float disabled = abs(ma.b - subtract.x * subtract.y);
        vec2 readySubtract = disabledSubtract(texture2D(readyMask, uv).rg);
        float ready = abs(readySubtract.x * readySubtract.y - mb.g);
        gl_FragColor = vec4(enabled, disabled, ready, subtract.y);
        return;
    }
    // Follow the same displacement as the reduced compose body, but keep the coverage
    // itself at full resolution. The alpha channel is consumed by the final composite
    // to prevent the body silhouette from inheriting the screen/8 staircase.
    vec2 p = uv + composeOffset(uv) * composeParams.w;
    float c = activeCoverage(p);
    float m = max(c, max8(p));
    gl_FragColor = vec4(clamp(m - c, 0.0, 1.0), 0.0, 0.0, c);
}
