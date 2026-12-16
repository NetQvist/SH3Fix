// water.h - SH3Fix's replacement sea surface for Silent Hunter III, used through [Shaders] Custom=1.
// Shared by the four files beside it (two vertex and two pixel programs; which game shader each replaces is in its name).
// They belong together: copy the whole folder's files or none.
//
// Against the game's own sea:
//   - four layers of ripples in four sizes and directions instead of one, as steep as on a real sea for the wind (the
//     game's are about a tenth of that); no visible repetition and no breaks at the edges of the sea's tiles
//   - each ripple mirrors more or less of the sky by its slope, so water near the camera has structure
//   - sunlight glitters on the waves (direction and colour are the game's sunlight, passed on by SH3Fix)
//   - ripples smaller than a pixel fade out and count as roughness: no crawling in the distance
//   - reflections are drawn out towards the viewer, as on real water, and smoothed (5 samples)
//   - foam mixes two sizes of its pattern and of its mask
// The water's colours, the wind and the fog stay the game's.

// ---- to taste ----
#define RIPPLES       1.0      // steepness of the ripples: 1 = about a real sea's, 0 = only the game's big waves
#define GLITTER       0.35     // sunlight on the waves, 0 = none
#define STREAK        0.35     // how far ripples pull reflections towards the viewer
#define SWAY          0.12     // and sideways
#define SOFTEN        0.0035   // smoothing of the reflection close by
#define SOFTEN_FAR    0.010    // extra smoothing where ripples are too small to see
#define WAVE_LIGHT    0.8      // water colour: lighter on slopes facing the viewer, darker on the others
#define FOAM          1.15     // amount of foam (1 = about the game's)

// ---- ripple layers: whole numbers only, (a, b) turns and shrinks the 64x64 wave picture without a seam ----
#define LAYER1 float2(3, -2)       // 3.6 times across a tile of the sea
#define LAYER2 float2(10, 3)       // 10.4
#define LAYER3 float2(17, -11)     // 20.2
#define LAYER4 float2(37, 26)      // 45.2
#define WEIGHTS float4(0.50, 0.50, 0.50, 0.45)

struct WaterLink {
    float4 foam   : COLOR0;        // foam colour, amount
    float4 ripA   : TEXCOORD0;     // layer 1, layer 2
    float4 mirror : TEXCOORD1;     // reflection, projected
    float4 ripB   : TEXCOORD2;     // layer 3, layer 4
    float4 view   : TEXCOORD3;     // to the camera in tiles, pixel angle
    float4 normal : TEXCOORD4;     // of the waves; 1, or 2 under water and in the game's mirror pass
    float4 foamUv : TEXCOORD5;     // foam mask, foam pattern
    float4 more   : TEXCOORD6;     // second foam pattern, Fresnel exponent, steepness of the ripples by wind
};

#ifdef WATER_VERTEX
// the game's constants
float4 cPatch    : register(c0);   // tile position, 0.5 / earth radius
float4 cScale    : register(c1);
float4 cViewProj[4] : register(c2);
float4 cFog      : register(c6);   // scale, offset, 0.5, 1 + under water
float4 cFresnel  : register(c8);   // z = exponent
float4 cCamera   : register(c9);
float4 cBump     : register(c10);  // z = normal amplitude
float4 cScroll   : register(c11);  // wraps by whole numbers
float4 cFoam     : register(c12);  // mask scale x, z, scroll, pattern tiles

float2 turn(float2 uv, float2 m) { return float2(uv.x * m.x + uv.y * m.y, uv.y * m.x - uv.x * m.y); }

void main(float4 pos : POSITION, float3 normal : NORMAL, float4 colour : COLOR0, float4 tile : COLOR1,
          out float4 oPos : POSITION, out float oFog : FOG, out WaterLink o) {
    float2 uv = floor(tile.xy * 64 + 0.5) / 64;      // the game stores 64ths as truncated bytes
    float3 world = pos.xyz * cScale.xyz + cPatch.xyz;
    o.foamUv.xy = world.xz * cFoam.xy + cFoam.zz;
    float2 away = world.xz - cCamera.xz;
    world.y += dot(away, away) * cPatch.w;
    float4 w1 = float4(world, 1);
    float4 clip = float4(dot(w1, cViewProj[0]), dot(w1, cViewProj[1]), dot(w1, cViewProj[2]), dot(w1, cViewProj[3]));
    oPos = clip;
    oFog = cFog.y - clip.w * cFog.x;
    o.mirror = float4((clip.x + clip.w) * 0.5, (clip.w - clip.y) * 0.5, clip.w, clip.w);
    o.view = float4((cCamera.xyz - world) / (3 * cScale.x), 0.0008 / length(cViewProj[0].xyz));
    o.normal = float4(normalize(normal * float3(1, cBump.z, 1)), cFog.w);
    o.foam = colour;
    o.ripA = float4(turn(uv, LAYER1), turn(uv, LAYER2) + cScroll.xy);
    o.ripB = float4(turn(uv, LAYER3) + cScroll.xy, turn(uv, LAYER4) - cScroll.yx);
    o.foamUv.zw = tile.xy * cFoam.w + cScroll.xy;
    o.more.xy = turn(uv, float2(13, 9)) - cScroll.xy;
    o.more.z = cFresnel.z;
    o.more.w = 20 * cBump.z * cScale.y / cScale.x;   // how steep the wave picture is at this wind (0.11 at 5 m/s)
}
#endif

#ifdef WATER_PIXEL
float4 cColourA : register(c0);    // looking straight down; a = reflection strength
float4 cColourB : register(c1);    // at a flat angle; a = added to the reflection
float4 cSun     : register(c20);   // SH3Fix: direction to the sun, 1 (0 = not known)
float4 cSunlight : register(c21);  // SH3Fix: its colour
sampler2D sWaves   : register(s0); // slopes x and z times ten, signed
sampler2D sMirror  : register(s1);
sampler2D sFoamMask : register(s2);
sampler2D sFoam    : register(s3);

// A layer's slopes, turned back into the sea's directions.
float2 ripple(float2 uv, float2 m) {
    float2 s = tex2D(sWaves, uv).xy;
    return float2(s.x * m.x - s.y * m.y, s.x * m.y + s.y * m.x) / length(m);
}

float4 main(WaterLink i) : COLOR0 {
    float dist = length(i.view.xyz);
    float3 V = i.view.xyz / dist;
    float above = saturate(2 - i.normal.w);

    // tiles of sea one pixel covers, along the line of sight; a layer is gone at a sixth of its picture per pixel
    float cover = dist * i.view.w / max(abs(V.y), 0.004) * 12;
    float4 seen = saturate(2 - cover * float4(length(LAYER1), length(LAYER2), length(LAYER3), length(LAYER4)));
    float4 weight = WEIGHTS * seen;
    float2 slope = ripple(i.ripA.xy, LAYER1) * weight.x + ripple(i.ripA.zw, LAYER2) * weight.y
                 + ripple(i.ripB.xy, LAYER3) * weight.z + ripple(i.ripB.zw, LAYER4) * weight.w;
    slope *= RIPPLES / (1 + 1.6 * length(slope));                  // a storm's don't turn over
    float lost = 1 - dot(seen, 0.25);

    float3 N0 = normalize(i.normal.xyz);
    float3 N = normalize(N0 + float3(slope.x, 0, slope.y));
    float facing = dot(N, V);
    float lit = lerp(facing, (facing + sqrt(facing * facing + 0.004)) * 0.5, above);
    float strength = min(2 * pow(max(i.normal.w + lit, 0.05), -i.more.z), 8);
    float reflection = strength / pow(1 + strength * strength * strength, 0.3333);   // reaches 1 softly, no hard edges

    float2 ahead = V.xz / max(length(V.xz), 0.001);
    float toward = dot(slope, ahead), side = slope.x * ahead.y - slope.y * ahead.x;
    float2 at = i.mirror.xy / i.mirror.w + float2(side * SWAY, toward * STREAK);
    float2 near = float2(0.0015 + 0.003 * lost, SOFTEN + SOFTEN_FAR * lost), far = near * float2(-1.5, 2.2);
    float3 mirror = tex2D(sMirror, at).rgb * 0.30
                  + (tex2D(sMirror, at + near).rgb + tex2D(sMirror, at - near).rgb) * 0.22
                  + (tex2D(sMirror, at + far).rgb + tex2D(sMirror, at - far).rgb) * 0.13;
    mirror = saturate(mirror * cColourA.a + cColourB.a);

    float3 body = lerp(cColourB.rgb, cColourA.rgb, saturate(facing));
    body *= clamp(1 + toward * WAVE_LIGHT * above, 0.7, 1.5);
    float3 colour = lerp(body, mirror, reflection);

    // the sun in the waves: the share of slopes that mirror it to the eye, ripples below a pixel as roughness
    float3 H = normalize(V + cSun.xyz + float3(0, 0.0001, 0));
    float2 off = H.xz / max(H.y, 0.05) - N.xz / max(N.y, 0.05);
    float rough = 0.0025 + lost * i.more.w * i.more.w * 1.5 * RIPPLES * RIPPLES;
    float d2 = dot(off, off);                                      // a narrow core and a wide, faint skirt
    float share = (exp(-d2 / (2 * rough)) * 0.75 + exp(-d2 / (10 * rough)) * 0.05) / (6.2832 * rough);
    float bounce = 0.02 + 0.98 * pow(1 - saturate(dot(V, H)), 5);
    float sun = GLITTER * share * bounce / (4 * max(V.y, 0.12)) * saturate(cSun.y * 12) * cSun.w * above;
    // a faint sheen where the ripples are too small to see, near white where a wave one can see mirrors the sun itself
    float peak = max(cSunlight.r, max(cSunlight.g, cSunlight.b));
    float far_gain = lerp(7, 0.8, saturate(V.y * 6));              // seen flat, the far glitter runs together into a bright path
    sun *= lerp(6, far_gain, saturate(lost * 1.5)) * saturate(0.25 + peak);
    float3 tint = lerp(cSunlight.rgb / max(peak, 0.01), 1, 0.6) * sqrt(peak);
    colour = lerp(colour, max(tint * 0.45 + mirror * 0.6, colour), sun / (3 + sun));
    colour += tint * (sun * sun / (60 + sun * sun)) * 0.85;

#ifdef WATER_FOAM
    float mask = tex2D(sFoamMask, i.foamUv.xy).a * (0.7 + 0.8 * tex2D(sFoamMask, i.foamUv.xy * 3 + 0.37).a);
    float4 f = lerp(tex2D(sFoam, i.foamUv.zw), tex2D(sFoam, i.more.xy), 0.35);
    float amount = f.a * mask * i.foam.a;
    amount = saturate(amount * (0.75 + 1.5 * amount) * FOAM);      // thin foam thinner, thick foam thicker
    colour = lerp(colour, f.rgb * i.foam.rgb, amount);
#endif
    return float4(colour, 1);
}
#endif
