// softpart.c - [PostProcess] SoftParticles: smoke, spray and foam sprites fade out where they come close to what is
// behind them, instead of being cut off in a hard line by the depth test.
//
// Particles.act draws its sprites as points through its vertex program (particles.c recognises it) and the fixed pixel
// pipeline. Fading needs a pixel shader that knows the pixel's position (VPOS: shader model 3 only) and the sprite's own
// depth, and a ps_3_0 needs a vs_3_0 in front of it. So the game's vs_1_1 program is translated, instruction by
// instruction, when the game creates it: same arithmetic, but position, size and fog go to free registers first and are
// copied to the outputs at the end, with one extra output (COLOR1: view depth, size in pixels, fog) for ps_soft.
// Each particle draw then uses that pair when its state is one ps_soft reproduces (see soft_state); any other draw stays
// as the game made it, and the reason is logged once.
#include "sh3fix.h"
#include "post_shaders.h"

/* ---------- vs_1_1 -> vs_3_0 ---------- */
#define SP_TEMP_POS 12        /* vs_1_1 has r0..r11; these are free */
#define SP_TEMP_PTS 13
#define SP_TEMP_FOG 14
#define SP_TEMP_ADDR 15
#define SP_OUT(n, mask)  (0xe0000000u | (DWORD)(mask) << 16 | (DWORD)(n))     /* output register o<n> */
#define SP_TMPD(n, mask) (0x80000000u | (DWORD)(mask) << 16 | (DWORD)(n))     /* temp as destination */
#define SP_TMPS(n, sw)   (0x80000000u | (DWORD)(sw) << 16 | (DWORD)(n))       /* temp as source, swizzle */
#define SP_NEG 0x01000000u    /* source modifier: negate */
#define SP_INS(op, len) ((DWORD)(op) | (DWORD)(len) << 24)
static int sp_regtype(DWORD t) { return (int)(((t & 0x70000000u) >> 28) | ((t & 0x00001800u) >> 8)); }
static DWORD sp_retype(DWORD t, int type, int num) {
    return (t & ~(0x70000000u | 0x00001800u | 0x7ffu)) | (DWORD)(type & 7) << 28 | (DWORD)(type & 0x18) << 8 | (DWORD)num;
}
/* Parameters (destination and sources) of a vs_1_1 instruction, -1 = not handled. */
static int sp_params(DWORD op) {
    switch (op) {
    case 0: return 0;                                             /* nop */
    case 1: case 6: case 7: case 14: case 15: case 16: case 19: case 78: case 79: return 2; /* mov rcp rsq exp log lit frc expp logp */
    case 2: case 3: case 5: case 8: case 9: case 10: case 11: case 12: case 13: case 17: return 3; /* add sub mul dp3 dp4 min max slt sge dst */
    case 20: case 21: case 22: case 23: case 24: return 3;        /* m4x4 .. m3x2 */
    case 4: return 4;                                             /* mad */
    default: return -1;
    }
}
/* Returns the number of tokens written to out, 0 when the program has something this doesn't handle. */
int soft_translate(const DWORD *fn, DWORD *out, int cap) {
    if (!fn || fn[0] != 0xfffe0101u) return 0;
    int n = 0, wrote = 0;
#define PUT(v) do { if (n >= cap) return 0; out[n++] = (v); } while (0)
    PUT(0xfffe0300u);
    static const DWORD outs[4][2] = {{0x80000000u, 0}, {0x8000000au, 1}, {0x8001000au, 2}, {0x80000004u, 3}};   /* position, color0, color1, psize */
    for (int i = 0; i < 4; i++) { PUT(SP_INS(31, 2)); PUT(outs[i][0]); PUT(SP_OUT(outs[i][1], 15)); }   /* psize is a scalar, declared and written unmasked */
    for (int i = 1; i < 4096;) {
        DWORD t = fn[i++], op = t & 0xffffu;
        if (t == 0x0000ffffu) {                                   /* end: the gathered outputs */
            if (wrote != 15) return 0;
            PUT(SP_INS(1, 2)); PUT(SP_OUT(0, 15)); PUT(SP_TMPS(SP_TEMP_POS, 0xe4));
            PUT(SP_INS(1, 2)); PUT(SP_OUT(2, 9));  PUT(SP_TMPS(SP_TEMP_POS, 0xff));   /* .xw = view depth */
            PUT(SP_INS(1, 2)); PUT(SP_OUT(2, 2));  PUT(SP_TMPS(SP_TEMP_PTS, 0x00));   /* .y = size in pixels */
            PUT(SP_INS(1, 2)); PUT(SP_OUT(2, 4));  PUT(SP_TMPS(SP_TEMP_FOG, 0x00));   /* .z = fog */
            PUT(SP_INS(1, 2)); PUT(SP_OUT(3, 15)); PUT(SP_TMPS(SP_TEMP_PTS, 0x00));
            PUT(0x0000ffffu);
            return n;
        }
        if (op == 0xfffeu) { i += (int)((t >> 16) & 0x7fffu); continue; }              /* comment */
        if (op == 31) { PUT(SP_INS(31, 2)); PUT(fn[i]); PUT(fn[i + 1]); i += 2; continue; }   /* dcl: an input */
        if (op == 81) { PUT(SP_INS(81, 5)); for (int k = 0; k < 5; k++) PUT(fn[i + k]); i += 5; continue; }   /* def */
        int np = sp_params(op);
        if (np < 0) return 0;
        if (op == 1 && (fn[i] & 0x80000000u) && sp_regtype(fn[i]) == 3) {
            /* mov a0.x, src rounds down in vs_1_1; mova rounds to the nearest: floor(src) = src - frc(src) first */
            DWORD src = fn[i + 1];
            if (!(src & 0x80000000u) || (src & 0x2000u)) return 0;
            PUT(SP_INS(19, 2)); PUT(SP_TMPD(SP_TEMP_ADDR, 1)); PUT(src);
            PUT(SP_INS(2, 3));  PUT(SP_TMPD(SP_TEMP_ADDR, 1)); PUT(src); PUT(SP_TMPS(SP_TEMP_ADDR, 0x00) | SP_NEG);
            PUT(SP_INS(46, 2)); PUT(0xb0010000u); PUT(SP_TMPS(SP_TEMP_ADDR, 0x00));
            i += 2;
            continue;
        }
        int at = n;
        PUT(0);
        for (int k = 0; k < np; k++) {
            DWORD p = fn[i++];
            if (!(p & 0x80000000u)) return 0;
            int type = sp_regtype(p), num = (int)(p & 0x7ffu);
            if (k == 0) {
                DWORD full = p;
                if (type == 4 && num == 0) { p = sp_retype(p, 0, SP_TEMP_POS); wrote |= 1; }
                else if (type == 4 && num == 1) { p = (sp_retype(full, 0, SP_TEMP_FOG) & ~0xf0000u) | 0x10000u; wrote |= 2; }
                else if (type == 4 && num == 2) { p = (sp_retype(full, 0, SP_TEMP_PTS) & ~0xf0000u) | 0x10000u; wrote |= 4; }
                else if (type == 5 && num == 0) { p = sp_retype(p, 6, 1); wrote |= 8; }
                else if (type != 0) return 0;                                           /* texture coordinates, oD1 */
                PUT(p);
            } else {
                if (op == 3 && k == 2) {                                                /* sub isn't accepted any more: add the negated source */
                    if ((p & 0x0f000000u) > SP_NEG) return 0;
                    p ^= SP_NEG;
                }
                PUT(p);
                if (p & 0x2000u) PUT(0xb0000000u);                                      /* relative: by a0.x, its own token now */
            }
        }
        out[at] = SP_INS(op == 3 ? 2 : op, n - at - 1);
    }
    return 0;
#undef PUT
}

/* ---------- the translated programs ---------- */
#define SP_MAX 8
static struct { IDirect3DVertexShader9 *game, *soft; } g_sp[SP_MAX];
static int g_spCount;
static IDirect3DPixelShader9 *g_spPixel;
static unsigned g_spDraws, g_spLeft;

/* particles.c: the game created a particle program. */
void soft_program_created(IDirect3DDevice9 *dev, const DWORD *fn, IDirect3DVertexShader9 *game) {
    if (!(cfg.pp_soft > 0.0f) || g_spCount >= SP_MAX) return;
    static DWORD code[4096];
    IDirect3DVertexShader9 *vs = NULL;
    int n = soft_translate(fn, code, 4096);
    HRESULT hr = n ? particles_create_shader(dev, code, &vs) : E_FAIL;
    if (SUCCEEDED(hr) && !g_spPixel) hr = IDirect3DDevice9_CreatePixelShader(dev, k_ps_soft, &g_spPixel);
    if (FAILED(hr)) {
        slog("SoftParticles: the particle program wasn't taken over (%d tokens, 0x%lx), its sprites stay as they are", n, hr);
        if (vs) IDirect3DVertexShader9_Release(vs);
        return;
    }
    g_sp[g_spCount].game = game; g_sp[g_spCount++].soft = vs;
    slog("SoftParticles: particle program translated to shader model 3 (%d tokens)", n);
}

void soft_device_gone(void) {
    for (int i = 0; i < g_spCount; i++) IDirect3DVertexShader9_Release(g_sp[i].soft);
    g_spCount = 0;
    if (g_spPixel) IDirect3DPixelShader9_Release(g_spPixel);
    g_spPixel = NULL;
}

/* ---------- drawing ---------- */
static DWORD sp_rs(IDirect3DDevice9 *d, D3DRENDERSTATETYPE s) { DWORD v = 0; IDirect3DDevice9_GetRenderState(d, s, &v); return v; }
static DWORD sp_ts(IDirect3DDevice9 *d, DWORD st, D3DTEXTURESTAGESTATETYPE s) { DWORD v = 0; IDirect3DDevice9_GetTextureStageState(d, st, s, &v); return v; }

/* How the blend mode fades out: constants for ps_soft's cMode (alpha, colour to black, colour to white). 0 = unknown. */
int soft_blend_mode(DWORD src, DWORD dst, float m[3]) {
    m[0] = m[1] = m[2] = 0.0f;
    if (src == D3DBLEND_SRCALPHA && (dst == D3DBLEND_INVSRCALPHA || dst == D3DBLEND_ONE)) { m[0] = 1; return 1; }
    if (src == D3DBLEND_ONE && dst == D3DBLEND_INVSRCALPHA) { m[0] = m[1] = 1; return 1; }
    if (src == D3DBLEND_ONE && (dst == D3DBLEND_ONE || dst == D3DBLEND_INVSRCCOLOR)) { m[1] = 1; return 1; }
    if (src == D3DBLEND_INVDESTCOLOR && dst == D3DBLEND_ONE) { m[1] = 1; return 1; }
    if ((src == D3DBLEND_DESTCOLOR && dst == D3DBLEND_ZERO) || (src == D3DBLEND_ZERO && dst == D3DBLEND_SRCCOLOR)) { m[2] = 1; return 1; }
    return 0;
}

/* Does ps_soft draw the same as the fixed pipeline with the current state? NULL = yes, else what is in the way. */
static const char *soft_state(IDirect3DDevice9 *d, float fade[4], float fog[4], float mode[4], char *buf, int cap) {
    if (!sp_rs(d, D3DRS_ZENABLE)) return "no depth test";
    if (sp_rs(d, D3DRS_ZWRITEENABLE)) return "the sprites write depth";
    if (!sp_rs(d, D3DRS_ALPHABLENDENABLE)) return "no blending";
    if (!sp_rs(d, D3DRS_POINTSPRITEENABLE)) return "points without a texture";
    IDirect3DPixelShader9 *ps = NULL;
    IDirect3DDevice9_GetPixelShader(d, &ps);
    if (ps) { IDirect3DPixelShader9_Release(ps); return "the game uses a pixel shader"; }
    DWORD src = sp_rs(d, D3DRS_SRCBLEND), dst = sp_rs(d, D3DRS_DESTBLEND);
    if (!soft_blend_mode(src, dst, mode)) { snprintf(buf, cap, "blend %lu/%lu", src, dst); return buf; }
    DWORD cop = sp_ts(d, 0, D3DTSS_COLOROP), ca1 = sp_ts(d, 0, D3DTSS_COLORARG1), ca2 = sp_ts(d, 0, D3DTSS_COLORARG2);
    DWORD aop = sp_ts(d, 0, D3DTSS_ALPHAOP), aa1 = sp_ts(d, 0, D3DTSS_ALPHAARG1), aa2 = sp_ts(d, 0, D3DTSS_ALPHAARG2);
    aa1 &= ~(DWORD)D3DTA_ALPHAREPLICATE; aa2 &= ~(DWORD)D3DTA_ALPHAREPLICATE;   /* Kernel sets it; it changes nothing in an alpha stage */
    DWORD next = sp_ts(d, 1, D3DTSS_COLOROP);
#define SP_PAIR(a, b) (((a) == D3DTA_TEXTURE && ((b) == D3DTA_DIFFUSE || (b) == D3DTA_CURRENT)) || \
                       ((b) == D3DTA_TEXTURE && ((a) == D3DTA_DIFFUSE || (a) == D3DTA_CURRENT)))
    int colourOk = cop >= D3DTOP_MODULATE && cop <= D3DTOP_MODULATE4X && SP_PAIR(ca1, ca2);
    int alphaTex = aop == D3DTOP_MODULATE && SP_PAIR(aa1, aa2);
    int alphaDif = (aop == D3DTOP_SELECTARG1 && (aa1 == D3DTA_DIFFUSE || aa1 == D3DTA_CURRENT)) ||
                   (aop == D3DTOP_SELECTARG2 && (aa2 == D3DTA_DIFFUSE || aa2 == D3DTA_CURRENT));
    if (!colourOk || !(alphaTex || alphaDif) || next != D3DTOP_DISABLE) {
        snprintf(buf, cap, "texture stage colour %lu(%lu,%lu) alpha %lu(%lu,%lu) next %lu", cop, ca1, ca2, aop, aa1, aa2, next);
        return buf;
    }
    fade[3] = cop == D3DTOP_MODULATE ? 1.0f : cop == D3DTOP_MODULATE2X ? 2.0f : 4.0f;
    mode[3] = alphaTex ? 1.0f : 0.0f;
    DWORD fc = sp_rs(d, D3DRS_FOGCOLOR), on = sp_rs(d, D3DRS_FOGENABLE);
    if (on && sp_rs(d, D3DRS_FOGTABLEMODE) != D3DFOG_NONE) return "pixel fog";
    fog[0] = ((fc >> 16) & 255) / 255.0f; fog[1] = ((fc >> 8) & 255) / 255.0f; fog[2] = (fc & 255) / 255.0f; fog[3] = on ? 1.0f : 0.0f;
    DWORD mx = sp_rs(d, D3DRS_POINTSIZE_MAX);
    memcpy(&fade[2], &mx, 4);
    return NULL;
}

static HRESULT (WINAPI *o_SpDrawPrimitive)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT);
static HRESULT soft_draw(IDirect3DDevice9 *d, IDirect3DVertexShader9 *game, IDirect3DVertexShader9 *soft, UINT start, UINT count) {
    float c[9][4] = {{0}}, keep[9][4];
    char buf[128];
    const char *why = NULL;
    D3DVIEWPORT9 vp; D3DMATRIX proj; D3DSURFACE_DESC dd;
    IDirect3DSurface9 *rt = NULL, *ds = NULL;
    IDirect3DDevice9_GetRenderTarget(d, 0, &rt);
    IDirect3DDevice9_GetDepthStencilSurface(d, &ds);
    int here = rt && rt == g_bbSurf && ds && ds == g_poDepthSurf;
    if (rt) { IDirect3DSurface9_GetDesc(rt, &dd); IDirect3DSurface9_Release(rt); }
    if (ds) IDirect3DSurface9_Release(ds);
    if (!here) return o_SpDrawPrimitive(d, D3DPT_POINTLIST, start, count);   /* reflections and other textures */
    IDirect3DDevice9_GetViewport(d, &vp);
    IDirect3DDevice9_GetTransform(d, D3DTS_PROJECTION, &proj);
    if (proj._34 != 1.0f || vp.MinZ != 0.0f || vp.MaxZ != 1.0f || !vp.Width || !vp.Height) why = "unusual projection or depth range";
    else why = soft_state(d, c[6], c[7], c[8], buf, sizeof buf);
    if (why) {
        static char seen[16][128]; static int nseen;
        char key[128]; memset(key, 0, sizeof key); snprintf(key, sizeof key, "%s", why);
        if (seen_first(seen, &nseen, 16, key, sizeof key)) slog("SoftParticles: some sprites stay as they are: %s", key);
        g_spLeft++;
        return o_SpDrawPrimitive(d, D3DPT_POINTLIST, start, count);
    }
    c[0][0] = 1.0f / dd.Width; c[0][1] = 1.0f / dd.Height;
    c[1][0] = (float)vp.X; c[1][1] = (float)vp.Y; c[1][2] = (float)(vp.X + vp.Width - 1); c[1][3] = (float)(vp.Y + vp.Height - 1);
    post_depth_constants(&proj, c[2], NULL);
    c[6][0] = cfg.pp_soft;
    c[6][1] = 2.0f / vp.Width * c[2][2];
    g_inRuntimePresent++;                                    /* our own hooks pass these calls through */
    IDirect3DDevice9_GetPixelShaderConstantF(d, 0, &keep[0][0], 9);
    IDirect3DDevice9_SetPixelShaderConstantF(d, 0, &c[0][0], 9);
    IDirect3DDevice9_SetSamplerState(d, 13, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetSamplerState(d, 13, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetSamplerState(d, 13, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(d, 13, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetTexture(d, 13, (IDirect3DBaseTexture9 *)g_poDepthTex);   /* depth stays bound too: tested, not written */
    IDirect3DDevice9_SetVertexShader(d, soft);
    IDirect3DDevice9_SetPixelShader(d, g_spPixel);
    HRESULT hr = o_SpDrawPrimitive(d, D3DPT_POINTLIST, start, count);
    IDirect3DDevice9_SetPixelShader(d, NULL);
    IDirect3DDevice9_SetVertexShader(d, game);
    IDirect3DDevice9_SetTexture(d, 13, NULL);
    IDirect3DDevice9_SetPixelShaderConstantF(d, 0, &keep[0][0], 9);
    g_inRuntimePresent--;
    g_spDraws++;
    return hr;
}
static HRESULT WINAPI h_SpDrawPrimitive(IDirect3DDevice9 *d, D3DPRIMITIVETYPE type, UINT start, UINT count) {
    if (type == D3DPT_POINTLIST && d == g_dev && g_spCount && g_poDepthTex && !g_inRuntimePresent) {
        IDirect3DVertexShader9 *vs = NULL;
        IDirect3DDevice9_GetVertexShader(d, &vs);
        if (vs) {
            IDirect3DVertexShader9_Release(vs);
            for (int i = 0; i < g_spCount; i++) if (g_sp[i].game == vs) return soft_draw(d, vs, g_sp[i].soft, start, count);
        }
    }
    return o_SpDrawPrimitive(d, type, start, count);
}
void soft_hook_device(void **vt) {
    if (!(cfg.pp_soft > 0.0f)) return;
    slog("SoftParticles: DrawPrimitive hook %s", MH_StatusToString(MH_CreateHook(vt[81], (void *)h_SpDrawPrimitive, (void **)&o_SpDrawPrimitive)));
}
void soft_report(void) {
    if (cfg.pp_soft > 0.0f) slog("SoftParticles: %d program(s), %u draws faded, %u left as they were", g_spCount, g_spDraws, g_spLeft);
}
