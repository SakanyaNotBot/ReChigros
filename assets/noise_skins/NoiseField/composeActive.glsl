#version 100
precision highp float;
varying highp vec2 uv;

uniform highp sampler2D blockMask;
uniform highp sampler2D blockNoise;
// @texture tex/BlockNoise1.png wrap=mirror filter=nearest colorspace=linear alphaMode=straight
uniform float time;
const float composeDisplaceSpeed = 2.5899999141693115;
const float composeDisplaceStrength = 0.10000000149011612;
const vec2 composeDisplaceDirection = vec2(0.5,0.5);
const vec2 composeDisplaceMapST = vec2(2.13,1.02);

void main() {
    vec2 dir = normalize(composeDisplaceDirection);
    vec2 perp = vec2(-dir.y, dir.x);
    float t = (time / 20.0) * composeDisplaceSpeed;
    vec2 duv = uv * composeDisplaceMapST;
    float d1 = texture2D(blockNoise, duv + dir * t).r - 0.5;
    float d2 = texture2D(blockNoise, duv + (perp * t) * 0.83).r - 0.5;
    vec2 disp = dir * d1 + perp * d2;
    vec2 maskUV = uv + disp * composeDisplaceStrength;
    float word = floor(texture2D(blockMask, maskUV).r * 255.0 + 0.5);
    float n = mod(word, 2.0);
    float s = mod(floor(word * 0.5), 2.0);
    gl_FragColor = vec4(abs(s - n), 0.0, 0.0, 1.0);
}
