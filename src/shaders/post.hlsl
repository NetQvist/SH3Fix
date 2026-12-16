// post.hlsl - SH3Fix's pixel shaders ([PostProcess], src/Sh3Fix/post.c and softpart.c). Compiled by build_shaders.ps1
// into ../Sh3Fix/post_shaders.h, which is committed: building SH3Fix doesn't need fxc.
// Full-screen passes draw a pre-transformed quad; every position comes from VPOS (pixel coordinates).

sampler2D sImage : register(s0);      // the picture (or the sprite's texture)
#ifdef SOFT                           // drawn between the game's own draws: a sampler the game doesn't use
sampler2D sDepth : register(s13);
#else
sampler2D sDepth : register(s1);      // INTZ depth, point sampled
#endif
sampler2D sAo    : register(s2);      // raw ambient occlusion

float4 cSize  : register(c0);         // 1/width, 1/height of the target; sharpen strength; sharpen/AO sample step in pixels
float4 cRect  : register(c1);         // the view in pixels: left, top, right - 1, bottom - 1 (samples stay inside it)
float4 cProj  : register(c2);         // view z = cProj.y / (depth - cProj.x); cProj.zw = 1/_11, 1/_22
float4 cAo    : register(c3);         // radius (world units), strength, fade start, fade end (view z)
float4 cView  : register(c4);         // view left, top, 2/width, 2/height (pixels)
float4 cCentre : register(c5);        // projection _31, _32

float2 uv(float2 p) { return (clamp(p, cRect.xy, cRect.zw) + 0.5) * cSize.xy; }
float3 image(float2 p) { return tex2Dlod(sImage, float4(uv(p), 0, 0)).rgb; }
float3 imageLinear(float2 p) { return tex2Dlod(sImage, float4(uv(p), 0, 0)).rgb; }
float luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
float lumaAt(float2 p) { return luma(image(p)); }

// ---------------- edge smoothing ----------------
// Find the edge through this pixel from the luma around it, follow it both ways to its ends, and blend with the
// neighbour across the edge by how far along the step this pixel lies. Thin features (rigging) get a low-pass blend.
static const float kStep[8] = { 1.0, 1.0, 1.5, 2.0, 2.0, 3.0, 4.0, 8.0 };

float4 ps_smooth(float2 p : VPOS) : COLOR {
    float3 c = image(p);
    float m = luma(c);
    float n = lumaAt(p + float2(0, -1)), s = lumaAt(p + float2(0, 1));
    float w = lumaAt(p + float2(-1, 0)), e = lumaAt(p + float2(1, 0));
    float hi = max(m, max(max(n, s), max(w, e))), lo = min(m, min(min(n, s), min(w, e)));
    float range = hi - lo;
    [branch] if (range < max(0.04, hi * 0.125)) return float4(c, 1);

    float nw = lumaAt(p + float2(-1, -1)), ne = lumaAt(p + float2(1, -1));
    float sw = lumaAt(p + float2(-1, 1)), se = lumaAt(p + float2(1, 1));

    // low-pass amount for single-pixel detail
    float avg = (2 * (n + s + w + e) + nw + ne + sw + se) / 12;
    float thin = saturate(abs(avg - m) / range);
    thin = smoothstep(0, 1, thin);
    thin = thin * thin * 0.75;

    float edgeH = abs(nw + sw - 2 * w) + 2 * abs(n + s - 2 * m) + abs(ne + se - 2 * e);
    float edgeV = abs(nw + ne - 2 * n) + 2 * abs(w + e - 2 * m) + abs(sw + se - 2 * s);
    bool horizontal = edgeH >= edgeV;
    float a = horizontal ? n : w, b = horizontal ? s : e;
    float da = abs(a - m), db = abs(b - m);
    float side = da >= db ? -1 : 1;
    float edgeLuma = 0.5 * (m + (da >= db ? a : b));
    float slope = 0.25 * max(da, db);
    float2 across = horizontal ? float2(0, side) : float2(side, 0);
    float2 along = horizontal ? float2(1, 0) : float2(0, 1);

    float2 base = p + across * 0.5;
    float2 p1 = base, p2 = base;
    float d1 = 0, d2 = 0, e1 = 0, e2 = 0;
    bool done1 = false, done2 = false;
    for (int i = 0; i < 8; i++) {
        if (!done1) { d1 += kStep[i]; e1 = luma(imageLinear(base - along * d1)) - edgeLuma; done1 = abs(e1) >= slope; }
        if (!done2) { d2 += kStep[i]; e2 = luma(imageLinear(base + along * d2)) - edgeLuma; done2 = abs(e2) >= slope; }
    }
    float nearest = min(d1, d2);
    float endDelta = d1 < d2 ? e1 : e2;
    // only the side of the step whose end goes the other way than this pixel moves
    float shift = ((endDelta < 0) != (m - edgeLuma < 0)) ? 0.5 - nearest / (d1 + d2) : 0;
    shift = max(shift, thin);
    return float4(imageLinear(p + across * shift), 1);
}

// ---------------- sharpening ----------------
// Sharpens by the local contrast room left: strong edges and near-black/near-white pixels get less, so no halos.
float4 ps_sharpen(float2 p : VPOS) : COLOR {
    float st = cSize.w;
    float3 c = image(p);
    float3 n = image(p + float2(0, -st)), s = image(p + float2(0, st));
    float3 w = image(p + float2(-st, 0)), e = image(p + float2(st, 0));
    float3 lo = min(c, min(min(n, s), min(w, e))), hi = max(c, max(max(n, s), max(w, e)));
    float3 room = sqrt(saturate(min(lo, 1 - hi) / max(hi, 1e-4)));
    float3 k = room * (-0.2 * cSize.z);                  // weight of each neighbour, at most -0.2
    float3 r = (c + (n + s + w + e) * k) / (1 + 4 * k);
    return float4(saturate(r), 1);
}

// ---------------- ambient occlusion ----------------
float viewZ(float2 p) {
    float d = tex2Dlod(sDepth, float4(uv(p), 0, 0)).r;
    return d >= 0.999999 ? 1e6 : cProj.y / min(d - cProj.x, -1e-7);
}
float3 viewPos(float2 p, float z) {
    float2 ndc = (p + 0.5 - cView.xy) * cView.zw - 1;
    return float3((ndc.x - cCentre.x) * cProj.z, (-ndc.y - cCentre.y) * cProj.w, 1) * z;
}

// p = pixel of the half-size target; cSize.w = full-size pixels per target pixel
float4 ps_ao(float2 hp : VPOS) : COLOR {
    float2 p = floor(hp) * cSize.w;
    float z = viewZ(p);
    [branch] if (z >= cAo.w) return 1;
    float3 o = viewPos(p, z);
    // normal from the nearer neighbour on each axis (no false normals across silhouettes)
    float3 r = viewPos(p + float2(1, 0), viewZ(p + float2(1, 0))) - o;
    float3 l = o - viewPos(p - float2(1, 0), viewZ(p - float2(1, 0)));
    float3 d = viewPos(p + float2(0, 1), viewZ(p + float2(0, 1))) - o;
    float3 u = o - viewPos(p - float2(0, 1), viewZ(p - float2(0, 1)));
    float3 dx = abs(r.z) < abs(l.z) ? r : l, dy = abs(d.z) < abs(u.z) ? d : u;
    float3 nrm = normalize(cross(dy, dx));
    if (dot(nrm, o) > 0) nrm = -nrm;

    float pixels = clamp(cAo.x / (z * cProj.z * cView.z), 3, 160);       // the radius on screen
    float2 cell = fmod(floor(hp), 4);                                      // 4x4 pattern, removed by ps_aoblend's 4x4 average
    float turn = (cell.x * 4 + cell.y * 9 + floor(cell.x * cell.y * 0.5)) * 0.3927;
    float sum = 0;
    for (int i = 0; i < 12; i++) {
        float a = turn + i * 2.39996;
        float2 q = p + float2(cos(a), sin(a)) * pixels * (i + 0.5) / 12;
        float2 inside = step(cRect.xy, q) * step(q, cRect.zw);
        q = floor(q + 0.5);
        float3 v = viewPos(q, viewZ(q)) - o;
        float len2 = dot(v, v);
        float fall = saturate(1 - len2 / (cAo.x * cAo.x));
        // the bias grows with distance: depth steps and flat water must not shade themselves
        sum += inside.x * inside.y * fall * saturate(dot(v, nrm) / sqrt(len2 + 1e-9) - 0.12 - 0.0004 * z / cAo.x);
    }
    float ao = saturate(1 - sum * cAo.y * 2 / 12);
    return lerp(ao, 1, saturate((z - cAo.z) / (cAo.w - cAo.z)));
}

// 4x4 average of the raw values at about this depth; drawn with a multiplying blend.
float4 ps_aoblend(float2 p : VPOS) : COLOR {
    float z = viewZ(p);
    [branch] if (z >= cAo.w) return 1;
    float2 h = floor(p / cSize.w);
    float sum = 0, weight = 0;
    for (int y = -2; y < 2; y++)
        for (int x = -2; x < 2; x++) {
            float2 q = h + float2(x, y);
            float zq = viewZ(q * cSize.w);
            float k = saturate(1 - abs(zq - z) / (cAo.x * 0.5 + 0.02 * z)) + 1e-4;
            sum += k * tex2Dlod(sAo, float4((clamp(q * cSize.w, cRect.xy, cRect.zw) + 0.5 * cSize.w) * cSize.xy, 0, 0)).r;
            weight += k;
        }
    float ao = sum / weight;
    return float4(ao, ao, ao, 1);
}

// ---------------- soft particles ----------------
// The fixed pipeline's result (texture * colour, fog) faded where the sprite comes close to what is behind it.
float4 cFade   : register(c6);        // fade distance as a share of the sprite's size, world size per pixel at z = 1,
                                      // largest sprite in pixels, colour scale (MODULATE 1, MODULATE2X 2, 4X 4)
float4 cFog    : register(c7);        // fog colour, a = 1 when fog is on
float4 cMode   : register(c8);        // x: fade alpha, y: fade colour to black, z: fade colour to white, w: 1 = alpha from the texture too

float4 ps_soft(float2 t : TEXCOORD0, float4 colour : COLOR0, float4 data : COLOR1, float2 p : VPOS) : COLOR {
    float4 tex = tex2D(sImage, t);
    colour = saturate(colour);
    float4 c = float4(saturate(tex.rgb * colour.rgb * cFade.w), cMode.w > 0.5 ? tex.a * colour.a : colour.a);
    c.rgb = lerp(c.rgb, cFog.rgb, cFog.a * (1 - saturate(data.z)));
    float z = data.x;                                        // the sprite's view depth; data.y its size in pixels
    float size = min(data.y, cFade.z) * cFade.y * z;         // its size in the world
    float k = saturate((viewZ(p) - z) / max(size * cFade.x, 1e-4));
    k = k * k * (3 - 2 * k);
    c.a *= lerp(1, k, cMode.x);
    c.rgb *= lerp(1, k, cMode.y);
    c.rgb = lerp(1, c.rgb, lerp(1, k, cMode.z));
    return c;
}
