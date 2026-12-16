// particles.c - [Display] ScaleParticles: particle sprites at their intended size when the real backbuffer is bigger
// than the game's size (output scaling, supersampling, widescreen).
//
// Particles.act's FastParticleGenerator (smoke, wake foam, spray, splashes) draws point sprites through its vertex
// program "ParticlesProgram". The program writes the sprite size in pixels:
//     oPts = c7.w / z * size        c7.w = (camera viewport width in game pixels) * projection x scale * 0.354
// The viewport width is the game's (1920), but the point is rasterised in real pixels, so on a 2x/4x supersampled or
// upscaled backbuffer every sprite is that many times too small: smoke columns break up into separate puffs and the
// spray shrinks to hard white specks. This module recognises the program by its bytecode (it writes oPts and reads
// c7.w) and multiplies c7.w of its constant block by the real/game ratio of the viewport the device has at that moment
// (pt_scale: read from the device, because the game also changes render target and viewport in ways the SetViewport
// hook never sees). D3DRS_POINTSIZE_MIN/MAX (game pixels as well) get the same scale, capped at the device's
// MaxPointSize, and are rewritten at every particle upload.
// The game uploads the block (registers 0..43, one call) both after and before it sets the program; a block that comes
// first is kept and its c7 rescaled when the program is set. Missing that case left about half of the smoke at 1/scale
// size (GWX, 2026-12-14: uniform small puffs that came and went with the camera at Supersample 4).
#include "sh3fix.h"

#define PT_MAX_SHADERS 8
#define PT_REGS 44            /* c0..c43, the particle program's constant block */
static IDirect3DVertexShader9 *g_ptShaders[PT_MAX_SHADERS];   /* the particle programs created on the game device */
static int g_ptShaderCount;
static float g_ptGameMax = 64.0f, g_ptGameMin = 1.0f;   /* POINTSIZE_MAX/MIN as the game last set them (or defaults) */
static float g_ptCapsMax;                  /* device MaxPointSize (0 = unknown) */
static float g_ptPeakWanted;               /* biggest point size limit wanted, for the exit log line */
static int g_ptLoggedCap, g_ptLoggedScale;
static float g_ptPendingC7[4];             /* c7 of a block uploaded before the particle program was set */
static int g_ptPending;
static unsigned g_ptLateBlocks;            /* such blocks, rescaled at SetVertexShader */

static HRESULT (WINAPI *o_CreateVertexShader)(IDirect3DDevice9 *, const DWORD *, IDirect3DVertexShader9 **);
static HRESULT (WINAPI *o_SetVertexShader)(IDirect3DDevice9 *, IDirect3DVertexShader9 *);
static HRESULT (WINAPI *o_SetVertexShaderConstantF)(IDirect3DDevice9 *, UINT, const float *, UINT);
static HRESULT (WINAPI *o_PtSetRenderState)(IDirect3DDevice9 *, D3DRENDERSTATETYPE, DWORD);

static float pt_f(DWORD v) { float f; memcpy(&f, &v, 4); return f; }
static DWORD pt_dw(float f) { DWORD v; memcpy(&v, &f, 4); return v; }

/* Shader parameter token: register type (split over bits 28-30 and 11-12) and number (bits 0-10). */
static int pt_regtype(DWORD t) { return (int)(((t & 0x70000000u) >> 28) | ((t & 0x00001800u) >> 8)); }
#define PT_REG_CONST  2
#define PT_REG_RASTOUT 4      /* oPos 0, oFog 1, oPts 2 */

/* Is this vertex shader bytecode the particle program? vs_1_x bytecode has no instruction lengths, so the tokens are
   scanned as a whole: a parameter token (bit 31 set) for the destination oPts and one for the source c7.wwww, plus
   the end token. Comment blocks (their data could look like anything) are skipped. */
int pt_is_particle_shader(const DWORD *fn) {
    if (!fn || (fn[0] & 0xffff0000u) != 0xfffe0000u) return 0;   /* not a vertex shader */
    int pts = 0, c7w = 0;
    for (int i = 1; i < 65536; i++) {
        DWORD t = fn[i];
        if (t == 0x0000ffffu) return pts && c7w;                 /* end token */
        if (!(t & 0x80000000u)) {
            if ((t & 0xffffu) == 0xfffeu) i += (int)((t >> 16) & 0x7fffu);   /* comment: skip its data */
            continue;
        }
        int type = pt_regtype(t), num = (int)(t & 0x7ffu);
        if (type == PT_REG_RASTOUT && num == 2) pts = 1;
        if (type == PT_REG_CONST && num == 7 && ((t >> 16) & 0xffu) == 0xffu && !(t & 0x2000u)) c7w = 1;   /* .wwww, no a0 */
    }
    return 0;
}

/* Past our own CreateVertexShader hook (softpart.c's translated program). */
HRESULT particles_create_shader(IDirect3DDevice9 *dev, const DWORD *fn, IDirect3DVertexShader9 **out) {
    return o_CreateVertexShader ? o_CreateVertexShader(dev, fn, out) : IDirect3DDevice9_CreateVertexShader(dev, fn, out);
}

static int pt_known(IDirect3DVertexShader9 *s) {
    for (int i = 0; i < g_ptShaderCount; i++) if (g_ptShaders[i] == s) return 1;
    return 0;
}

/* Scale of the viewport the device has now, read from the device itself (render target 0 and viewport), not from the
   tracked SetViewport/SetRenderTarget calls: state the game restores another way (state blocks, the implicit viewport
   reset of SetRenderTarget) is seen too. Backbuffer: a viewport covering the whole real backbuffer is the full game
   viewport (realW/gameW; widescreen widens it), any other is mapped uniformly (realH/gameH, ws_map_viewport).
   Another render target: the game's own size, 1. */
static float pt_scale(IDirect3DDevice9 *dev) {
    if (!ws_on() || g_bbW <= 0 || g_bbH <= 0) return 1.0f;
    IDirect3DSurface9 *rt = NULL;
    int bb = 0;
    if (SUCCEEDED(IDirect3DDevice9_GetRenderTarget(dev, 0, &rt)) && rt) {
        bb = (rt == g_bbSurf);
        IDirect3DSurface9_Release(rt);
    }
    if (!bb) return 1.0f;
    D3DVIEWPORT9 vp;
    if (FAILED(IDirect3DDevice9_GetViewport(dev, &vp))) return g_vpScale;
    if (vp.X == 0 && vp.Y == 0 && (LONG)vp.Width == g_realW && (LONG)vp.Height == g_realH) return (float)g_realW / (float)g_bbW;
    return (float)g_realH / (float)g_bbH;
}

/* Is a particle program the device's current vertex shader? */
static int pt_current(IDirect3DDevice9 *dev) {
    IDirect3DVertexShader9 *vs = NULL;
    if (FAILED(IDirect3DDevice9_GetVertexShader(dev, &vs)) || !vs) return 0;
    int r = pt_known(vs);
    IDirect3DVertexShader9_Release(vs);
    return r;
}

/* Point size limits (game pixels) for a scale, written every time: a cached "already written" value goes stale when
   the state changes outside SetRenderState (state blocks). */
static void pt_apply_limits(IDirect3DDevice9 *dev, float scale) {
    if (!o_PtSetRenderState) return;
    float mx = g_ptGameMax * scale, mn = g_ptGameMin * scale;
    if (mx > g_ptPeakWanted) g_ptPeakWanted = mx;
    if (g_ptCapsMax > 0.0f && mx > g_ptCapsMax) {
        if (!g_ptLoggedCap++)
            slog("ScaleParticles: point size limit %.0f wanted, the device allows %.0f (largest sprites stay smaller)", mx, g_ptCapsMax);
        mx = g_ptCapsMax;
    }
    if (mn > mx) mn = mx;
    o_PtSetRenderState(dev, D3DRS_POINTSIZE_MAX, pt_dw(mx));
    o_PtSetRenderState(dev, D3DRS_POINTSIZE_MIN, pt_dw(mn));
}

static void pt_log_scale(float scale) {
    static float seen[8];
    if (seen_first(seen, &g_ptLoggedScale, 8, &scale, sizeof scale))
        slog("ScaleParticles: particle sprites scaled by %.3f (real/game viewport width)", scale);
}

static HRESULT WINAPI h_CreateVertexShader(IDirect3DDevice9 *dev, const DWORD *fn, IDirect3DVertexShader9 **out) {
    int replaced;
    HRESULT hr = shaders_create_vs(dev, fn, out, &replaced);   /* [Shaders]: maybe a file's shader (shaders.c) */
    if (dev == g_dev && SUCCEEDED(hr) && out && *out && pt_is_particle_shader(fn) && g_ptShaderCount < PT_MAX_SHADERS) {
        g_ptShaders[g_ptShaderCount++] = *out;
        slog("ScaleParticles: particle vertex program recognised (%p, %d so far)", (void *)*out, g_ptShaderCount);
        if (!replaced) soft_program_created(dev, fn, *out);
        else if (cfg.pp_soft > 0.0f) slog("SoftParticles: not used, the particle program comes from the [Shaders] folder");
    }
    return hr;
}

/* A block that came while another shader was current belongs to the next shader set: rescaled if that is the particle
   program, dropped otherwise. */
static HRESULT WINAPI h_SetVertexShader(IDirect3DDevice9 *dev, IDirect3DVertexShader9 *s) {
    HRESULT hr = o_SetVertexShader(dev, s);
    if (dev != g_dev || !g_ptPending || g_inRuntimePresent) return hr;   /* post.c's own passes don't count */
    g_ptPending = 0;
    if (!s || !pt_known(s)) return hr;
    float scale = pt_scale(dev);
    pt_apply_limits(dev, scale);
    if (scale > 1.001f || scale < 0.999f) {
        float c7[4] = { g_ptPendingC7[0], g_ptPendingC7[1], g_ptPendingC7[2], g_ptPendingC7[3] * scale };
        o_SetVertexShaderConstantF(dev, 7, c7, 1);
        pt_log_scale(scale);
    }
    if (!g_ptLateBlocks++)
        slog("ScaleParticles: particle constants uploaded before their program; c7 rescaled when the program was set");
    return hr;
}

static HRESULT WINAPI h_SetVertexShaderConstantF(IDirect3DDevice9 *dev, UINT start, const float *data, UINT count) {
    /* FastParticleGenerator::Render uploads its constants in one call: registers 0..43. Anything else (another
       component setting constants) passes through. */
    if (dev != g_dev || !data || start != 0 || count != PT_REGS || !g_ptShaderCount)
        return o_SetVertexShaderConstantF(dev, start, data, count);
    if (!pt_current(dev)) {
        memcpy(g_ptPendingC7, data + 7 * 4, sizeof g_ptPendingC7);
        g_ptPending = 1;
        return o_SetVertexShaderConstantF(dev, start, data, count);
    }
    g_ptPending = 0;
    float scale = pt_scale(dev);
    pt_apply_limits(dev, scale);
    if (!(scale > 1.001f || scale < 0.999f)) return o_SetVertexShaderConstantF(dev, start, data, count);
    float buf[PT_REGS * 4];
    memcpy(buf, data, sizeof buf);
    buf[7 * 4 + 3] *= scale;
    pt_log_scale(scale);
    return o_SetVertexShaderConstantF(dev, start, buf, count);
}

/* The game's own point size limits (Kernel sets them per point-sprite mesh, after the particles' constants): kept in
   game pixels, passed on scaled for the viewport the device has now. */
static HRESULT WINAPI h_PtSetRenderState(IDirect3DDevice9 *dev, D3DRENDERSTATETYPE st, DWORD v) {
    if (dev == g_dev && (st == D3DRS_POINTSIZE_MAX || st == D3DRS_POINTSIZE_MIN)) {
        if (st == D3DRS_POINTSIZE_MAX) g_ptGameMax = pt_f(v); else g_ptGameMin = pt_f(v);
        pt_apply_limits(dev, pt_scale(dev));
        return D3D_OK;
    }
    return o_PtSetRenderState(dev, st, v);
}

/* After CreateDevice and Reset (render states back at their defaults): read the defaults and the device's limit. */
void particles_device_reset(IDirect3DDevice9 *dev) {
    if (!cfg.scale_particles || !o_PtSetRenderState || !dev) return;
    DWORD v;
    if (SUCCEEDED(IDirect3DDevice9_GetRenderState(dev, D3DRS_POINTSIZE_MAX, &v))) g_ptGameMax = pt_f(v);
    if (SUCCEEDED(IDirect3DDevice9_GetRenderState(dev, D3DRS_POINTSIZE_MIN, &v))) g_ptGameMin = pt_f(v);
    g_ptPending = 0;
    D3DCAPS9 caps;
    if (SUCCEEDED(IDirect3DDevice9_GetDeviceCaps(dev, &caps))) g_ptCapsMax = caps.MaxPointSize;
    slog("ScaleParticles: device MaxPointSize %.0f, POINTSIZE_MIN/MAX defaults %.1f / %.1f", g_ptCapsMax, g_ptGameMin, g_ptGameMax);
}

/* Device method hooks (called once from device.c's CreateDevice hook, before MH_EnableHook). The shaders are created
   while the game loads Particles.act, after the device exists. */
void particles_hook_device(void **vt) {
    if (!cfg.scale_particles) {
        slog("ScaleParticles: off");
        if (cfg.pp_soft > 0.0f || shaders_on()) MH_CreateHook(vt[91], (void *)h_CreateVertexShader, (void **)&o_CreateVertexShader);
        return;
    }
    MH_STATUS a = MH_CreateHook(vt[91], (void *)h_CreateVertexShader, (void **)&o_CreateVertexShader);
    MH_STATUS b = MH_CreateHook(vt[92], (void *)h_SetVertexShader, (void **)&o_SetVertexShader);
    MH_STATUS c = MH_CreateHook(vt[94], (void *)h_SetVertexShaderConstantF, (void **)&o_SetVertexShaderConstantF);
    MH_STATUS d = MH_CreateHook(vt[57], (void *)h_PtSetRenderState, (void **)&o_PtSetRenderState);
    slog("ScaleParticles: hooks %s / %s / %s / %s", MH_StatusToString(a), MH_StatusToString(b), MH_StatusToString(c),
         MH_StatusToString(d));
}

void particles_report(void) {
    if (cfg.scale_particles && g_ptPeakWanted > 0.0f)
        slog("ScaleParticles: %d particle program(s), largest point size limit wanted %.0f (device %.0f); %u constant "
             "block(s) came before their program", g_ptShaderCount, g_ptPeakWanted, g_ptCapsMax, g_ptLateBlocks);
}
