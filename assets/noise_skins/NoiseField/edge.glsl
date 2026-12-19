#version 100
precision highp float;
varying highp vec2 uv;

// The body compositor intentionally remains screen/8. The outline is reconstructed from
// the full-resolution packed geometry mask so its boundary does not inherit that grid.
uniform sampler2D blockMask;
uniform sampler2D blockNoise;
// @texture tex/BlockNoise1.png wrap=mirror filter=nearest colorspace=linear alphaMode=straight
uniform vec2 screenSize;
uniform float time;
uniform vec2 targetTexelSize;

const float composeDisplaceSpeed = 2.5899999141693115;
const float composeDisplaceStrength = 0.10000000149011612;
const vec2 composeDisplaceDirection = vec2(0.5, 0.5);
const vec2 composeDisplaceMapST = vec2(2.13, 1.02);

float nfBit(float value, float position) {
    return mod(floor(value / exp2(position)), 2.0);
}

float activeCoverage(vec2 p) {
    float maskWord = floor(texture2D(blockMask, p).r * 255.0 + 0.5);
    float normal = nfBit(maskWord, 0.0);
    float subtract = nfBit(maskWord, 1.0);
    return abs(subtract - normal);
}

float max8(vec2 p) {
    vec2 e = targetTexelSize;
    float m = activeCoverage(p + vec2(e.x, 0.0));
    m = max(m, activeCoverage(p + vec2(0.0, e.y)));
    m = max(m, activeCoverage(p + vec2(-e.x, 0.0)));
    m = max(m, activeCoverage(p + vec2(0.0, -e.y)));
    m = max(m, activeCoverage(p + vec2(e.x, e.y)));
    m = max(m, activeCoverage(p + vec2(-e.x, e.y)));
    m = max(m, activeCoverage(p + vec2(e.x, -e.y)));
    m = max(m, activeCoverage(p + vec2(-e.x, -e.y)));
    return m;
}

void main() {
    vec2 dir = normalize(composeDisplaceDirection);
    vec2 perp = vec2(-dir.y, dir.x);
    float t = (time / 20.0) * composeDisplaceSpeed;
    vec2 duv = uv * composeDisplaceMapST;
    float d1 = texture2D(blockNoise, duv + dir * t).r - 0.5;
    float d2 = texture2D(blockNoise, duv + perp * t).r - 0.5;
    vec2 disp = dir * d1 + perp * d2;
    vec2 maskUV = uv + disp * composeDisplaceStrength;
    float c = activeCoverage(maskUV);
    float m = max(c, max8(maskUV));
    // R is the one-pixel outline; A is the full-resolution body coverage. The latter lets
    // main.glsl keep the material's reduced body sampling without a reduced silhouette.
    gl_FragColor = vec4(clamp(m - c, 0.0, 1.0), 0.0, 0.0, c);
}
