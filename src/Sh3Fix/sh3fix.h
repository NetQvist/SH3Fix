// Sh3Fix - display fixes for Silent Hunter 3 on modern Windows, built as d3d9.dll in place of SH3 Enhancer.
// Shared declarations:
//   main.c       DllMain, config (sh3fix.ini), log, hook helpers, crash log
//   window.c     game window (borderless), mode-change blocking, cursor clip, mouse remap, low-level hook relay
//   focus.c      AlwaysActive, BackgroundAudio, NoPowerThrottling
//   device.c     system d3d9 hooks: CreateDevice/Reset sizes, Present, viewports, side clearing, supersampling
//   widescreen.c Hor+: camera widening (sCamera::SetParameters), pillarbox cameras, scene render-target effects
//   interface.c  2D layer in widescreen: interface clip, overlays, damage sprites, left-edge slide-outs
//   sun.c        sun halo, alpha marker, glare probe copy and count
//   particles.c  ScaleParticles: particle point sprites sized for the real backbuffer
//   post.c       [PostProcess]: edge smoothing, sharpening, contact shading; readable depth buffer
//   softpart.c   SoftParticles: smoke and spray fade where they meet water and hulls
//   gamesize.c   game object size, menu layout file, event camera view, centred message box
//   loadscreen.c loading-screen refit
//   loading.c    faster loading: loading-screen frame limit, no CPU texture compression, fast DXT, fast late binding
//   uifilter.c   UiFilter: linear filtering for fonts and menu bitmaps when the interface is scaled
//   screenshot.c Print Screen: the shown frame saved as a PNG (WIC on a worker thread) in [Screenshot] Folder, a tick
//   dxt.c        DXT1/3/5 block encoder, source conversion and box-filter mips for FastTextureCompression
//   loadfast.c   faster Kernel loading code with identical results: vertex-cache optimiser, TGA RLE reader, pixel writer
//   memory.c     [Memory]: allocation owners, mesh arrays, low-fragmentation heap, DXT1 for 16-bit textures, shared duplicates
//   proxy.c      Direct3DCreate9 export, runtime selection, build/profile string
// Game addresses and object layouts used here are documented in docs/sh3fix.md, docs/display.md and docs/binaries/.
#ifndef SH3FIX_H
#define SH3FIX_H
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "MinHook.h"

/* ---------- config (sh3fix.ini) ---------- */
typedef struct {
    /* [Display] */
    int enabled, block_mode_changes, borderless, pillarbox, clip_cursor, dpi_aware;
    int out_w, out_h, supersample;            /* output size (0 = game size, -1 = largest fit), supersampling factor */
    int anisotropic_filtering;               /* 0 = off, 2–16 = requested maximum anisotropy */
    int game_w, game_h, fix_event_camera;     /* GameWidth/GameHeight: 0 = backbuffer size, -1 = off */
    int fix_dialog_cursor, no_dialog_warp;
    char monitor[64];                         /* Monitor: "0"/empty = primary, N = DISPLAYN, or a device name */
    int fix_sun_probe, sun_count_scale;
    int scale_particles;                      /* ScaleParticles: particle sprite sizes follow the real backbuffer (particles.c) */
    int ui_filter;                            /* UiFilter: 0 = game's, 1 = linear UI textures when scaled, 2 = always (uifilter.c) */
    float sun_halo_strength;                  /* SunHaloStrength: halo brightness multiplier, 1 = the game's */
    int ship_reflections;                     /* ShipReflections: every ship's water reflection visible at normal distances (widescreen.c) */
    /* [PostProcess] (post.c, softpart.c); 0 = off */
    int pp_aa;                                /* Antialiasing: edge smoothing of the 3D view */
    float pp_sharpen;                         /* Sharpen: 0..1 */
    float pp_ao, pp_ao_radius;                /* AmbientOcclusion: strength 0..2; AmbientOcclusionRadius: metres */
    float pp_soft;                            /* SoftParticles: fade distance as a share of the sprite's size, 0..2 */
    /* [Widescreen] */
    int widescreen, correct_aspect, widen_scene_effects, clip_interface, widen_overlays, slideouts_to_edge, parked_to_edge;
    int hide_damage_sprites, fix_sun_halo;
    /* [System] */
    int relay_ll_hooks, always_active, background_audio, no_power_throttling;
    int d3d9ex;                               /* D3D9Ex: 9Ex device, managed -> default pool; 1 = static textures + staging, 2 = dynamic textures */
    int flip_model, frame_latency;            /* FlipModel, MaxFrameLatency (9Ex device only; device.c) */
    char d3d9_dll[MAX_PATH];                  /* D3D9Dll resolved to a full path; System32's d3d9.dll when not set */
    char reshade_dll[MAX_PATH];               /* ReShadeDll resolved to a full path for the native renderer */
    /* [Startup] */
    int skip_intro;
    /* [Resolution]: game backbuffer size (DisplayWidth/Height); 0 = the game's own 1024x768 */
    int disp_w, disp_h;
    /* [Loading] */
    int ld_max_fps, ld_no_tex_compression, ld_fast_binding, ld_fast_dxt;
    int ld_fast_mesh, ld_fast_upload;         /* FastMeshOptimizer (2 = check mode), FastTextureUpload (loadfast.c) */
    int ld_fast_loader;                       /* FastLoaderLookup: index for the model loader's FindByID (2 = check mode) */
    int ld_fast_weld;                         /* FastVertexWeld: CreateDrawList's vertex welding (loadfast.c, 2 = check mode) */
    int ld_skip_frame_draw;                   /* SkipLoadingFrameDraw: skipped loading-screen frames not drawn either */
    /* [Memory] (memory.c) */
    int mem_owners;                           /* Owners: log who allocated the process's private memory after each load */
    int mem_mesh_data;                        /* MeshData: log the CPU-side mesh arrays of the meshes given draw lists */
    int mem_lfh;                              /* LowFragmentationHeap: switch every heap to the low-fragmentation heap */
    int mem_compress_plain;                   /* CompressPlainTextures: mipmapped 16-bit R5G6B5 textures as DXT1 */
    int mem_share_textures;                   /* ShareDuplicateTextures: identical textures share one device texture */
    /* [LoadScreens] */
    int ls_enabled, ls_maxscale;
    float ls_tx, ls_ty, ls_sx, ls_sy;
    /* [Screenshot] */
    int shot_enabled;                         /* Print Screen saves a PNG (screenshot.c); 0 = the game's own CTRL+F11 BMP */
    int shot_sound;                           /* Sound: a short tick when a shot is taken */
    int shot_winshifts;                       /* WinShiftS: Win+Shift+S also takes a shot (and is kept from Windows) */
    char shot_folder[MAX_PATH];               /* Folder: relative to the game folder, or a full path */
    /* [Debug] */
    int debug_log;
} Config;
extern Config cfg;
void load_config(HINSTANCE self);

/* ---------- log ---------- */
extern CRITICAL_SECTION g_lock;
extern FILE *g_log;
extern LARGE_INTEGER g_qpf, g_t0;
void slog(const char *fmt, ...);
/* Diagnostic log lines (distinct camera parameters, viewports, overlays, widescreen side clears): only with [Debug] Log=1. */
#define dlog(...) do { if (cfg.debug_log) slog(__VA_ARGS__); } while (0)
/* Distinct-value logging: returns 1 (and remembers the key) the first time a key is seen, while the table has room. */
int seen_first(void *table, int *n, int cap, const void *key, size_t size);

/* ---------- game addresses and object layouts ---------- */
#define FIELD(p, off, T) (*(T *)((BYTE *)(p) + (off)))
/* sh3.exe (ImageBase 0x00400000, no relocations; GWX-KC and OAE builds) */
#define SH3_READ_INPUT      0x004013d0   /* per-frame keyboard/mouse read, thiscall(1 arg) */
#define SH3_PLAY_INTRO_CALL 0x0040211f   /* WinMain's indirect call to Intro.dll!PlayIntro */
#define SH3_GAME_INIT       0x00408d50   /* game object init(w, h, hwnd) */
#define SH3_EVENT_CAM_AREA  0x0044d630   /* event camera "Cam Area" rect -> viewport fractions */
#define SH3_MAIN_VIEW       0x004d90f0   /* draws the main 3D view (scene, sun, fade), before the interface; thiscall(view) */
#define SH3_SUN_HALO        0x00503940  /* sun halo draw, thiscall(glare, sCamera *) */
#define SH3_SCENE_BLIT      0x00504170   /* draws GameRenderTarget back over the view, fastcall(view) */
#define SH3_MSGPAGE_PTR     0x0054499c   /* global: the "Page message" menu item */
#define SH3_FOCUS_WARP_Y    0x004cb7d9   /* menu item focus, cursor warp: mov ecx,0x300 (768 - y flip), 5 bytes */
#define SH3_FOCUS_WARP      0x004cb7e0   /* ... its push, mouse-position stores and call 0x00401270, 20 bytes */
#define SH3_LOADSCREEN_CALL1 0x004930fb  /* loading screens' call [0x0051d580] (Kernel BufferSwap), 6 bytes */
#define SH3_LOADSCREEN_CALL2 0x00493544
/* EnvSim.act (RVA) */
#define ENVSIM_SUN_MARKER   0x12200      /* sun alpha marker, thiscall(sun, sCamera *, 2 unused) */
/* SH3Controllers.act (RVA; same file in stock, GWX and OAE) */
#define CONTROLLERS_REFL_RENDER 0x13540  /* WaterReflection::Render, thiscall(sCamera *, transform, bool) */
#define REFL_MINVIS         0x54         /* WaterReflection: MinVisDim, MaxVisDim, 1 / (max - min) (floats) */
#define REFL_MAXVIS         0x58
#define REFL_INVRANGE       0x5c
/* Kernel.dll (RVA, ImageBase 0x10000000) */
#define KERNEL_PP_GLOBAL    0x685c4      /* D3DPRESENT_PARAMETERS global: W at +0, H at +4, Windowed at +0x20 */
#define KERNEL_STEXTURE_VT  0x568c8      /* sTexture vtable */
#define KERNEL_D3DX_LOADSURF 0x2053b    /* static D3DX: D3DXLoadSurfaceFromMemory, stdcall 10 args (ret 0x28 at +0xe2) */
#define KERNEL_D3DX_FILTERTEX 0x2098a   /* static D3DX: D3DXFilterTexture, stdcall 4 args (ret 0x10 at +0x2ed) */
#define KERNEL_TEX_FORMATS  0x6958c      /* texture loader's format table: 2 rows x 22 D3DFORMATs (uncompressed, DXT) */
#define KERNEL_TEX_CREATE   0x19910      /* texture loader: creates and fills an sTexture's device texture (sTexture in EDI, bool in AL) */
/* sCamera */
#define CAM_POS_X           0x90         /* position x, y, z (floats) */
#define CAM_POS_Z           0x98
#define CAM_VP_X0           0xc4         /* viewport left, pixels (int) */
#define CAM_VP_X1           0xcc         /* viewport right, pixels (int) */
#define CAM_TANX            0xe4         /* stored tanX (float; the game reads it back) */
#define CAM_PIXASPECT       0xec         /* stored pixel aspect (float) */
#define CAM_INVTANX         0xf0         /* 1 / the tanX in use (float) */
/* sh3.exe sun glare object (this of SH3_SUN_HALO) */
#define GLARE_STRENGTH      0xb4         /* float halo strength 0..1, eased each frame by sh3.exe!0x00503ce0 */
#define CAM_MATERIAL        0x1d0        /* 2D material; its texture at MAT_TEXTURE */
#define MAT_TEXTURE         0x50
/* sTexture */
#define TEX_NAME            0x1c         /* char * */
#define TEX_W               0x28
#define TEX_H               0x2c
/* sOcclusionQuery */
#define QUERY_OBJ           0x28         /* IDirect3DQuery9 * */
#define QUERY_COUNT         0x2c         /* stored pixel count, -1 = not ready */
/* sh3.exe menu items and objects */
#define ITEM_X              0x78         /* float, left */
#define ITEM_Y              0x7c         /* float, top (y up) */
#define ITEM_HSLIDE         0xd0         /* float HorizSlide */
#define GAME_FINDITEM_VT    0x54         /* game object vtable slot: FindItem thiscall(id, 0, quiet) */
#define EVENTCAM_RECT       0x114        /* 4 floats: viewport fractions */

/* ---------- hook helpers ---------- */
int readable(const void *p, size_t n);   /* committed, readable memory */
extern int g_altD3d9;                    /* [System] D3D9Dll in use, e.g. DXVK (main.c) */
const char *real_d3d9_path(void);       /* the runtime the game draws with and device.c hooks: D3D9Dll or System32's (main.c) */
const char *system_d3d9_path(void);     /* Windows' d3d9.dll, by absolute path (main.c) */
void *pe_export(void *module, const char *name); /* a module's export, read from its export table, not GetProcAddress (main.c) */
int monitor_matches(const char *want, const char *dev);   /* [Display] Monitor vs a device name (main.c) */
int pick_monitor(const char *want, RECT *r, char *dev, size_t devSize);   /* 1 = found, else primary */
void log_memory(const char *when);       /* process memory and 32-bit address space use */
/* ex.c: [System] D3D9Ex (Direct3D 9Ex device, managed resources created in the default pool) */
extern int g_exDevice;                   /* the game's device is a 9Ex device */
void ex_hook_d3d(void *d3d9ex);          /* hook the 9Ex object's CreateDevice when it is another implementation */
void ex_device_created(IDirect3DDevice9 *dev, void **vt);  /* the game's device: check Ex, hook resource creation */
HRESULT ex_present_result(HRESULT hr);   /* 9Ex success codes the game doesn't know -> D3D_OK */
void ex_report(void);                    /* one-line summary of the pool changes */
void ex_load_done(void);                 /* loading.c after a load: free the staging copies left */
typedef struct { UINT w, h, levels; D3DFORMAT fmt; DWORD hash[4]; unsigned long long bytes; } ExDigest;
extern int g_exHash;                     /* memory.c sets it: hash the levels written through staging copies */
int ex_tex_digest(IDirect3DTexture9 *t, ExDigest *d);   /* content hash of a fully uploaded texture, 0 = none */
int ex_tex_rewritten(IDirect3DTexture9 *t);              /* locked again after its upload, or written in parts */
void ex_tex_mark_shared(IDirect3DTexture9 *t);           /* in memory.c's share table: report its final Release */
/* memory.c: [Memory] */
void mem_hash_level(const BYTE *bits, INT pitch, UINT w, UINT h, D3DFORMAT fmt, UINT level, DWORD hash[4]);
void mem_texture_gone(IDirect3DTexture9 *t, const DWORD hash[4]);   /* ex.c: a shared texture's last reference went */
void mem_install_early(void);            /* DllMain: the allocation owner hooks (Owners) */
void mem_install(void);                  /* game window: heaps, Kernel texture loader and mesh hooks */
void mem_report(const char *when);       /* after each load and at exit */
/* Owners: private memory growth per kind of D3D call during loads (ex.c) */
enum { MT_VB_CREATE, MT_VB_LOCK, MT_VB_UNLOCK, MT_IB_CREATE, MT_IB_LOCK, MT_IB_UNLOCK, MT_TEX_CREATE, MT_TEX_LOCK, MT_TEX_UNLOCK, MT_N };
extern int g_memTrack, g_memInLoad;
LONGLONG mem_track_begin(void);          /* -1 when not measuring */
void mem_track_end(int cat, LONGLONG start);
/* MH_CreateHook on code at a fixed address after comparing its first bytes (and, with ret, the bytes at retOff:
   the `ret N` that fixes the argument count). Logs and returns 0 when anything doesn't match. */
int hook_checked(const char *what, void *addr, const void *prologue, size_t n, int retOff, const void *ret, size_t retN,
                 void *detour, void *orig);
MH_STATUS hook_export(HMODULE m, const char *sym, void *detour, void *orig);
/* Overwrite n bytes of code at a fixed address after comparing them with expect; logs and returns 0 on mismatch. */
int patch_checked(const char *what, void *addr, const void *expect, const void *repl, size_t n);

/* ---------- shared state ---------- */
extern HWND g_hwnd;                   /* game window ("3D-Engine") */
extern RECT g_mon;                    /* the game's monitor ([Display] Monitor, default primary) */
extern UINT_PTR g_exeLo, g_exeHi;     /* sh3.exe image range */
extern int g_active;                  /* last WM_ACTIVATEAPP state (may be stale: ask GetForegroundWindow for "in front") */
extern UINT_PTR g_kernel;             /* Kernel.dll base */
extern IDirect3DDevice9 *g_dev;       /* the game's device */
extern volatile LONG g_bbW, g_bbH;    /* game backbuffer size once the device exists */
extern LONG g_realW, g_realH;         /* real backbuffer size when it differs from the game's (0 = same) */
extern int g_gameW, g_gameH;          /* size the game object is told (0 = untouched) */
extern void *g_game;                  /* sh3.exe game object */
extern char g_menuPath[MAX_PATH];     /* menu layout file the game loaded */
extern void *g_curCam;                /* camera inside sCamera::SetActive */
extern void *g_rtCam;                 /* widened camera rendering into GameRenderTarget */
extern float g_rtK;
extern int g_inSceneBlit;             /* inside sh3.exe!SH3_SCENE_BLIT */
extern int g_probeRemapped;           /* last sun probe copy came from the backbuffer and was remapped */
extern IDirect3DSurface9 *g_bbSurf;   /* real backbuffer surface (pointer only, for comparisons) */
extern float g_vpScale;               /* real/game width of the last viewport the game set (1 = not mapped) */

/* window.c */
int from_exe(void *ra);
int dest_rect(RECT *d);
void apply_clip(void);                  /* after a window/device change: reapply or release the cursor clip */
void poll_clip(void);                   /* per frame: follow foreground changes without WM_ACTIVATEAPP */
void install_window_hooks(void);
/* trace.c: exit trace (who ends the game) */
extern DWORD g_mainTid;                 /* sh3.exe's main thread (the one that loaded SH3Fix) */
void install_exit_trace(void);
void log_callers(void);                 /* logs the modules on this thread's stack, outside SH3Fix */
const char *thread_tag(void);           /* " (game thread)" on the main thread, else "" */
void mod_of(UINT_PTR a, char *out, int n);   /* "module+0xoffset" (main.c) */
/* focus.c */
void install_focus_hooks(void);
void hook_dsound(void);
/* device.c */
void sh3fix_d3d9_ready(IDirect3D9 *d3d, const char *path, int through_reshade);
/* proxy.c */
const char *proxy_build(void);          /* build and profile, shown at the top of sh3fix.log */
/* main.c */
void install_game_code_hooks(void);
/* uifilter.c */
void install_ui_filter(void);
void ui_filter_report(void);     /* sh3.exe and Kernel.dll hooks, once, when the game window is created */
/* widescreen.c */
int ws_on(void);
float ws_k(void);
float wide_cam_k(void *cam);
void wide_cam_set(void *cam, float k);
int is_pillar(void *cam);
void ws_map_viewport(const D3DVIEWPORT9 *v, D3DVIEWPORT9 *o);
void install_widescreen_hooks(void);
void reflection_hook(void);
/* interface.c */
void ui_enter(void);
void ui_leave(void);
void install_interface_hooks(void);
void slideouts_to_edge(void);
/* sun.c */
void install_sun_hooks(void);
void sun_hook_device(void **vt);
/* particles.c */
int pt_is_particle_shader(const DWORD *fn);
void particles_hook_device(void **vt);
void particles_device_reset(IDirect3DDevice9 *dev);
void particles_report(void);
HRESULT particles_create_shader(IDirect3DDevice9 *dev, const DWORD *fn, IDirect3DVertexShader9 **out);
/* post.c */
extern int g_inRuntimePresent;           /* >0: device calls come from SH3Fix's own passes, its hooks let them through (device.c) */
extern IDirect3DTexture9 *g_poDepthTex;  /* readable depth buffer (INTZ) and its surface, NULL without */
extern IDirect3DSurface9 *g_poDepthSurf;
int post_supersample(void);              /* supersampling factor in use (device.c) */
void post_device_lost(IDirect3DDevice9 *dev);
void post_device_gone(void);
void post_device_ready(IDirect3DDevice9 *dev);
void post_depth_constants(const D3DMATRIX *m, float zc[4], float centre[4]);
int post_view(IDirect3DDevice9 *dev);
int post_ao(IDirect3DDevice9 *dev);
void install_post_hooks(void);
void post_report(void);
/* softpart.c */
int soft_translate(const DWORD *fn, DWORD *out, int cap);
int soft_blend_mode(DWORD src, DWORD dst, float m[3]);
void soft_program_created(IDirect3DDevice9 *dev, const DWORD *fn, IDirect3DVertexShader9 *game);
void soft_hook_device(void **vt);
void soft_device_gone(void);
void soft_report(void);
/* gamesize.c */
void install_game_size_hooks(void);
const char *menu_path(void);
void msgpage_centre(void);
void orderbox_centre(void);
void install_dialog_cursor_fix(void);
/* loadscreen.c */
void loadscreen_hook_device(void **vt);
/* loading.c */
int loading_skip_present(void);
/* screenshot.c */
int shot_enabled(void);
void shot_request(void);
void shot_frame(IDirect3DDevice9 *dev, IDirect3DSurface9 *img);
void shot_key_start(void);
/* window.c */
HHOOK set_ll_hook_direct(int id, HOOKPROC proc, HINSTANCE mod);
/* dxt.c */
void dxt_encode(D3DFORMAT fmt, const BYTE *src, int srcPitch, int w, int h, BYTE *dst, int dstPitch, int alpha1);
int dxt_encode_mt(D3DFORMAT fmt, const BYTE *src, int srcPitch, int w, int h, BYTE *dst, int dstPitch, int alpha1);   /* threads used */
BYTE *dxt_to_bgra(const BYTE *src, D3DFORMAT fmt, int pitch, int x0, int y0, int w, int h, int *hasAlpha);
void dxt_box_half(const BYTE *src, int w, int h, BYTE *dst, int *w2, int *h2);
void loading_binding_report(void);
void install_loading_hooks(void);
/* loadfast.c */
void install_loadfast_hooks(void);
void loadfast_report(void);
#endif
