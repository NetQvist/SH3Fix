// main.c - DllMain, config, log, hook helpers, crash log. See sh3fix.h for the module map and docs/sh3fix.md.
// The proxy loads with Kernel.dll's static import. Leave runtime loading to proxy.c's Direct3DCreate9 export.
#include "sh3fix.h"

Config cfg;
UINT_PTR g_kernel;

/* Marker export: identifies a SH3Fix module (the smoke test checks it). */
__declspec(dllexport) int SH3FixBuild(void) { return 3; }

/* ---------- log ---------- */
CRITICAL_SECTION g_lock;
FILE *g_log;
LARGE_INTEGER g_qpf, g_t0;

void slog(const char *fmt, ...) {
    if (!g_log) return;
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    EnterCriticalSection(&g_lock);
    fprintf(g_log, "[%10.1f] ", (double)(t.QuadPart - g_t0.QuadPart) * 1000.0 / (double)g_qpf.QuadPart);
    va_list ap; va_start(ap, fmt); vfprintf(g_log, fmt, ap); va_end(ap);
    fputc('\n', g_log); fflush(g_log);
    LeaveCriticalSection(&g_lock);
}

/* A module's export, read from its export table. OAE's Reflection Fix can rewrite GetProcAddress import
   entries, and the system d3d9 exports used here are never forwarders (a forwarder gives NULL). */
void *pe_export(void *module, const char *name) {
    BYTE *b = (BYTE *)module;
    if (!b) return NULL;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dd->VirtualAddress) return NULL;
    IMAGE_EXPORT_DIRECTORY *ex = (IMAGE_EXPORT_DIRECTORY *)(b + dd->VirtualAddress);
    DWORD *names = (DWORD *)(b + ex->AddressOfNames), *funcs = (DWORD *)(b + ex->AddressOfFunctions);
    WORD *ords = (WORD *)(b + ex->AddressOfNameOrdinals);
    for (DWORD i = 0; i < ex->NumberOfNames; i++)
        if (!strcmp((char *)b + names[i], name)) {
            DWORD rva = funcs[ords[i]];
            return rva >= dd->VirtualAddress && rva < dd->VirtualAddress + dd->Size ? NULL : b + rva;
        }
    return NULL;
}

int seen_first(void *table, int *n, int cap, const void *key, size_t size) {
    BYTE *t = (BYTE *)table;
    for (int i = 0; i < *n; i++) if (!memcmp(t + (size_t)i * size, key, size)) return 0;
    if (*n >= cap) return 0;
    memcpy(t + (size_t)(*n)++ * size, key, size);
    return 1;
}

/* ---------- config ---------- */
static float ini_float(const char *sec, const char *key, float def, const char *ini) {
    char b[64];
    GetPrivateProfileStringA(sec, key, "", b, sizeof b, ini);
    char *e; double v = strtod(b, &e);
    return e == b ? def : (float)v;
}
static float ini_range(const char *sec, const char *key, float def, float lo, float hi, const char *ini) {
    float v = ini_float(sec, key, def, ini);
    return !(v >= lo) ? lo : v > hi ? hi : v;   /* NaN -> lo */
}
static int ini_bool(const char *sec, const char *key, int def, const char *ini) {
    char b[16];
    GetPrivateProfileStringA(sec, key, "", b, sizeof b, ini);
    if (!b[0]) return def;
    return !lstrcmpiA(b, "true") || !lstrcmpiA(b, "yes") || atoi(b) != 0;
}
static void path_next_to(HINSTANCE self, const char *name, char *out) {
    char *slash;
    GetModuleFileNameA(self, out, MAX_PATH);
    slash = strrchr(out, '\\');
    lstrcpyA(slash ? slash + 1 : out, name);
}

/* [Display] Monitor: which monitor the borderless window covers (and whose size output scaling and widescreen use).
   "0" or empty = the primary monitor; a number N = the monitor named \\.\DISPLAYN; anything else = a device name,
   with or without the \\.\ prefix, compared case-insensitively. Every monitor is logged at start-up. */
int monitor_matches(const char *want, const char *dev) {
    if (!want || !dev) return 0;
    while (*want == ' ') want++;
    if (!*want) return 0;
    if (!strncmp(dev, "\\\\.\\", 4)) dev += 4;
    if (!strncmp(want, "\\\\.\\", 4)) want += 4;
    char *e; long n = strtol(want, &e, 10);
    while (*e == ' ') e++;
    if (e != want && !*e) {                                   /* a number: DISPLAYN */
        if (n <= 0 || _strnicmp(dev, "DISPLAY", 7)) return 0;
        char *de; long dn = strtol(dev + 7, &de, 10);
        return de != dev + 7 && !*de && dn == n;
    }
    size_t l = strlen(want);
    while (l && want[l - 1] == ' ') l--;
    return l == strlen(dev) && !_strnicmp(want, dev, l);
}
typedef struct { const char *want; int found, primaryFound; RECT r, primary; char dev[CCHDEVICENAME], primaryDev[CCHDEVICENAME]; } MonPick;
static BOOL CALLBACK pick_monitor_cb(HMONITOR m, HDC dc, LPRECT rc, LPARAM lp) {
    (void)dc; (void)rc;
    MonPick *p = (MonPick *)lp;
    MONITORINFOEXA mi; mi.cbSize = sizeof mi;
    if (!GetMonitorInfoA(m, (MONITORINFO *)&mi)) return TRUE;
    int primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    slog("monitor %s %ldx%ld at %ld,%ld%s", mi.szDevice, mi.rcMonitor.right - mi.rcMonitor.left,
         mi.rcMonitor.bottom - mi.rcMonitor.top, mi.rcMonitor.left, mi.rcMonitor.top, primary ? " (primary)" : "");
    if (primary && !p->primaryFound) { p->primaryFound = 1; p->primary = mi.rcMonitor; lstrcpynA(p->primaryDev, mi.szDevice, sizeof p->primaryDev); }
    if (!p->found && monitor_matches(p->want, mi.szDevice)) { p->found = 1; p->r = mi.rcMonitor; lstrcpynA(p->dev, mi.szDevice, sizeof p->dev); }
    return TRUE;
}
int pick_monitor(const char *want, RECT *r, char *dev, size_t devSize) {
    MonPick p; memset(&p, 0, sizeof p); p.want = want;
    EnumDisplayMonitors(NULL, NULL, pick_monitor_cb, (LPARAM)&p);
    if (!p.primaryFound) {                                    /* no enumeration: the monitor at 0,0 */
        POINT origin = {0, 0};
        MONITORINFOEXA mi; mi.cbSize = sizeof mi;
        GetMonitorInfoA(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), (MONITORINFO *)&mi);
        p.primary = mi.rcMonitor; lstrcpynA(p.primaryDev, mi.szDevice, sizeof p.primaryDev);
    }
    int wantPrimary = !want || !want[0] || (want[0] == '0' && !want[1]);
    int ok = p.found && !wantPrimary;
    *r = ok ? p.r : p.primary;
    lstrcpynA(dev, ok ? p.dev : p.primaryDev, (int)devSize);
    return ok || wantPrimary;
}

/* Use Windows' d3d9.dll by absolute path so the proxy does not load itself. */
static char g_sysD3d9[MAX_PATH];
const char *system_d3d9_path(void) {
    if (!g_sysD3d9[0]) { GetSystemDirectoryA(g_sysD3d9, MAX_PATH); lstrcatA(g_sysD3d9, "\\d3d9.dll"); }
    return g_sysD3d9;
}

/* [System] D3D9Dll selects an alternate runtime. ReShadeDll wraps the native Windows runtime. */
int g_altD3d9;
static int g_exRefused;   /* requested D3D9Ex mode switched off with D3D9Dll */
static void resolve_runtime_path(HINSTANCE self, const char *ini, const char *key, char resolved[MAX_PATH]) {
    char want[MAX_PATH], full[MAX_PATH];
    resolved[0] = 0;
    DWORD len = GetPrivateProfileStringA("System", key, "", want, MAX_PATH, ini);
    if (!len) return;
    if (len < MAX_PATH - 1) {
        int absolute = (len > 2 && want[1] == ':' && (want[2] == '\\' || want[2] == '/')) ||
                       (want[0] == '\\' && want[1] == '\\');
        if (absolute) lstrcpyA(full, want);
        else {
            DWORD path_len = GetModuleFileNameA(self, full, MAX_PATH);
            char *slash = path_len && path_len < MAX_PATH ? strrchr(full, '\\') : NULL;
            if (!slash || (size_t)(slash + 1 - full) + len >= MAX_PATH) {
                slog("%s=%s: path is too long or cannot be resolved", key, want);
                return;
            }
            lstrcpyA(slash + 1, want);
        }
        DWORD attrs = GetFileAttributesA(full);
        if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY) &&
            lstrcmpiA(full, system_d3d9_path())) {
            lstrcpyA(resolved, full);
            return;
        }
    }
    slog("%s=%s not usable, using %s", key, want, system_d3d9_path());
}

static void resolve_d3d9_dll(HINSTANCE self, const char *ini) {
    resolve_runtime_path(self, ini, "D3D9Dll", cfg.d3d9_dll);
    resolve_runtime_path(self, ini, "ReShadeDll", cfg.reshade_dll);
    g_altD3d9 = cfg.d3d9_dll[0] != 0;
    if (!g_altD3d9) lstrcpyA(cfg.d3d9_dll, system_d3d9_path());
    if (g_altD3d9 && cfg.reshade_dll[0]) {
        slog("ReShadeDll ignored with D3D9Dll; for DXVK, install ReShade as a Vulkan layer");
        cfg.reshade_dll[0] = 0;
    }
}
const char *real_d3d9_path(void) { return cfg.d3d9_dll; }

/* sh3fix.ini next to this DLL. SH3 Enhancer's d3d9.ini is ignored: GWX-KC and OAE use the same [Resolution] and
   [LoadScreens] values, which are the defaults here. */
void load_config(HINSTANCE self) {
    char ini[MAX_PATH];
    path_next_to(self, "sh3fix.ini", ini);
#define I(sec, key, def) GetPrivateProfileIntA(sec, key, def, ini)
    cfg.skip_intro = I("Startup", "SkipIntro", 0);
    cfg.enabled = I("Display", "Enabled", 1);
    cfg.block_mode_changes = I("Display", "BlockModeChanges", 1);
    cfg.borderless = I("Display", "Borderless", 1);
    cfg.pillarbox = I("Display", "Pillarbox", 1);
    cfg.clip_cursor = I("Display", "ClipCursor", 1);
    cfg.dpi_aware = I("Display", "DpiAware", 1);
    cfg.out_w = I("Display", "OutputWidth", 0);
    cfg.out_h = I("Display", "OutputHeight", 0);
    cfg.supersample = I("Display", "Supersample", 1);
    if (cfg.supersample != 2 && cfg.supersample != 4) cfg.supersample = 1;   /* exact box filter needs powers of two */
    cfg.anisotropic_filtering = I("Display", "AnisotropicFiltering", 0);
    if (cfg.anisotropic_filtering < 2) cfg.anisotropic_filtering = 0;
    if (cfg.anisotropic_filtering > 16) cfg.anisotropic_filtering = 16;
    cfg.game_w = I("Display", "GameWidth", 0);
    cfg.game_h = I("Display", "GameHeight", 0);
    cfg.fix_event_camera = I("Display", "FixEventCamera", 1);
    cfg.fix_dialog_cursor = I("Display", "FixDialogCursor", 1);
    cfg.no_dialog_warp = I("Display", "NoDialogCursorWarp", 0);
    cfg.fix_sun_probe = I("Display", "FixSunGlareProbe", 1);
    cfg.sun_count_scale = I("Display", "SunGlareCountScale", 1);
    cfg.scale_particles = I("Display", "ScaleParticles", 1);
    cfg.ship_reflections = I("Display", "ShipReflections", 0);
    cfg.ui_filter = I("Display", "UiFilter", 0);
    if (cfg.ui_filter < 0 || cfg.ui_filter > 2) cfg.ui_filter = 1;
    cfg.widescreen = I("Widescreen", "Enabled", 0);
    cfg.correct_aspect = I("Widescreen", "CorrectAspect", 1);
    cfg.widen_scene_effects = I("Widescreen", "WidenSceneEffects", 1);
    cfg.clip_interface = I("Widescreen", "ClipInterface", 0);
    cfg.widen_overlays = I("Widescreen", "WidenOverlays", 1);
    cfg.slideouts_to_edge = I("Widescreen", "SlideOutsToEdge", 1);
    cfg.parked_to_edge = I("Widescreen", "ParkedToEdge", 1);    cfg.hide_damage_sprites = I("Widescreen", "HideDamageSprites", 1);
    cfg.fix_sun_halo = I("Widescreen", "FixSunHalo", 1);
    cfg.relay_ll_hooks = I("System", "RelayLowLevelHooks", 1);
    cfg.always_active = I("System", "AlwaysActive", 1);
    cfg.background_audio = I("System", "BackgroundAudio", 1);
    cfg.no_power_throttling = I("System", "NoPowerThrottling", 1);
    resolve_d3d9_dll(self, ini);
    cfg.d3d9ex = I("System", "D3D9Ex", 0);
    if (cfg.d3d9ex < 0 || cfg.d3d9ex > 2) cfg.d3d9ex = 1;   /* 1 = static textures + staging, 2 = dynamic textures */
    g_exRefused = g_altD3d9 ? cfg.d3d9ex : 0;   /* DXVK handles managed resources itself */
    if (g_exRefused) cfg.d3d9ex = 0;
    cfg.flip_model = I("System", "FlipModel", 0) ? 1 : 0;
    cfg.frame_latency = I("System", "MaxFrameLatency", 0);
    if (cfg.frame_latency < 0 || cfg.frame_latency > 16) cfg.frame_latency = 0;
    cfg.ld_max_fps = I("Loading", "LoadScreenMaxFps", 10);
    cfg.ld_no_tex_compression = I("Loading", "NoTextureCompression", 0);
    cfg.ld_fast_binding = I("Loading", "FastLateBinding", 1);
    cfg.ld_fast_dxt = I("Loading", "FastTextureCompression", 1);
    cfg.ld_fast_mesh = I("Loading", "FastMeshOptimizer", 1);
    cfg.ld_fast_upload = I("Loading", "FastTextureUpload", 1);
    cfg.ld_fast_loader = I("Loading", "FastLoaderLookup", 1);
    cfg.ld_fast_weld = I("Loading", "FastVertexWeld", 1);
    cfg.ld_skip_frame_draw = I("Loading", "SkipLoadingFrameDraw", 0);
    cfg.mem_owners = I("Memory", "Owners", 0);
    cfg.mem_mesh_data = I("Memory", "MeshData", 0);
    cfg.mem_lfh = I("Memory", "LowFragmentationHeap", 0);
    cfg.mem_compress_plain = I("Memory", "CompressPlainTextures", 0);
    cfg.mem_compress_plain = cfg.mem_compress_plain > 0;   /* 2 (all textures) was dropped: it broke the menu video */
    cfg.mem_share_textures = I("Memory", "ShareDuplicateTextures", 0);
    /* Without any setting: 1920x1080 (GWX-KC and OAE lay out their interface for it) */
    cfg.disp_w = I("Resolution", "DisplayWidth", 1920);
    cfg.disp_h = I("Resolution", "DisplayHeight", 1080);
    cfg.ls_enabled = I("LoadScreens", "Enabled", 1);
    cfg.shot_enabled = I("Screenshot", "Enabled", 1);
    cfg.shot_sound = I("Screenshot", "Sound", 1);
    cfg.shot_winshifts = I("Screenshot", "WinShiftS", 0);
    cfg.debug_log = I("Debug", "Log", 0);
#undef I
    cfg.ls_tx = ini_float("LoadScreens", "tx", 0.044f, ini);
    cfg.ls_ty = ini_float("LoadScreens", "ty", 0.0205f, ini);
    cfg.ls_sx = ini_float("LoadScreens", "sx", 0.04f, ini);
    cfg.ls_sy = ini_float("LoadScreens", "sy", 0.02f, ini);
    cfg.ls_maxscale = ini_bool("LoadScreens", "maxscale", 1, ini);
    GetPrivateProfileStringA("Display", "Monitor", "0", cfg.monitor, sizeof cfg.monitor, ini);
    GetPrivateProfileStringA("Screenshot", "Folder", "Screenshots", cfg.shot_folder, sizeof cfg.shot_folder, ini);
    cfg.sun_halo_strength = ini_float("Display", "SunHaloStrength", 1.0f, ini);
    if (!(cfg.sun_halo_strength >= 0.0f)) cfg.sun_halo_strength = 1.0f;   /* negative or NaN */
    if (cfg.sun_halo_strength > 10.0f) cfg.sun_halo_strength = 10.0f;
    cfg.pp_aa = GetPrivateProfileIntA("PostProcess", "Antialiasing", 0, ini) ? 1 : 0;
    cfg.pp_sharpen = ini_range("PostProcess", "Sharpen", 0.0f, 0.0f, 1.0f, ini);
    cfg.pp_ao = ini_range("PostProcess", "AmbientOcclusion", 0.0f, 0.0f, 2.0f, ini);
    cfg.pp_ao_radius = ini_range("PostProcess", "AmbientOcclusionRadius", 1.5f, 0.1f, 20.0f, ini);
    cfg.pp_soft = ini_range("PostProcess", "SoftParticles", 0.0f, 0.0f, 2.0f, ini);
}

static void log_config(void) {
    slog("sh3fix loaded: enabled=%d blockModes=%d borderless=%d pillarbox=%d clip=%d dpi=%d output=%dx%d supersample=%d game=%dx%d",
         cfg.enabled, cfg.block_mode_changes, cfg.borderless, cfg.pillarbox, cfg.clip_cursor, cfg.dpi_aware,
         cfg.out_w, cfg.out_h, cfg.supersample, cfg.game_w, cfg.game_h);
    slog("widescreen=%d correctAspect=%d widenSceneEffects=%d clipInterface=%d widenOverlays=%d slideOutsToEdge=%d hideDamageSprites=%d",
         cfg.widescreen, cfg.correct_aspect, cfg.widen_scene_effects, cfg.clip_interface, cfg.widen_overlays,
         cfg.slideouts_to_edge, cfg.hide_damage_sprites);
    slog("alwaysActive=%d backgroundAudio=%d noPowerThrottling=%d relayLowLevelHooks=%d", cfg.always_active,
         cfg.background_audio, cfg.no_power_throttling, cfg.relay_ll_hooks);
    slog("postProcess: antialiasing=%d sharpen=%.2f ambientOcclusion=%.2f radius=%.1f softParticles=%.2f", cfg.pp_aa, cfg.pp_sharpen,
         cfg.pp_ao, cfg.pp_ao_radius, cfg.pp_soft);
    slog("d3d9 runtime: %s", cfg.d3d9_dll);
    if (cfg.reshade_dll[0]) slog("ReShade D3D9 proxy: %s", cfg.reshade_dll);
    if (g_exRefused) slog("D3D9Ex=%d ignored with [System] D3D9Dll", g_exRefused);
    if ((cfg.flip_model || cfg.frame_latency) && !cfg.d3d9ex)
        slog("FlipModel/MaxFrameLatency ignored: they need D3D9Ex=1 (a Direct3D 9Ex device)");
    else if (cfg.flip_model || cfg.frame_latency)
        slog("flipModel=%d maxFrameLatency=%d", cfg.flip_model, cfg.frame_latency);
    if (cfg.d3d9ex) slog("D3D9Ex=%d: the game gets a Direct3D 9Ex device; managed buffers go to the default pool, managed textures %s",
                         cfg.d3d9ex, cfg.d3d9ex == 1 ? "become static default textures filled through staging copies" : "become dynamic default textures");
    slog("screenshot=%d sound=%d winshifts=%d folder=%s", cfg.shot_enabled, cfg.shot_sound, cfg.shot_winshifts, cfg.shot_folder);
    slog("skipIntro=%d anisotropicFiltering=%d uiFilter=%d scaleParticles=%d", cfg.skip_intro, cfg.anisotropic_filtering,
         cfg.ui_filter, cfg.scale_particles);
    slog("loadScreenMaxFps=%d noTextureCompression=%d fastTextureCompression=%d fastLateBinding=%d fastMeshOptimizer=%d fastTextureUpload=%d fastLoaderLookup=%d fastVertexWeld=%d skipLoadingFrameDraw=%d",
         cfg.ld_max_fps, cfg.ld_no_tex_compression, cfg.ld_fast_dxt, cfg.ld_fast_binding, cfg.ld_fast_mesh, cfg.ld_fast_upload,
         cfg.ld_fast_loader, cfg.ld_fast_weld, cfg.ld_skip_frame_draw);
    slog("memory: owners=%d meshData=%d lowFragmentationHeap=%d compressPlainTextures=%d shareDuplicateTextures=%d",
         cfg.mem_owners, cfg.mem_mesh_data, cfg.mem_lfh, cfg.mem_compress_plain, cfg.mem_share_textures);
    slog("backbuffer size %dx%d fixEventCamera=%d fixDialogCursor=%d noDialogCursorWarp=%d sunHaloStrength=%.2f monitor=%s", cfg.disp_w, cfg.disp_h,
         cfg.fix_event_camera, cfg.fix_dialog_cursor, cfg.no_dialog_warp, cfg.sun_halo_strength, cfg.monitor);
    slog("loading-screen refit %s: tx=%.4f ty=%.4f sx=%.4f sy=%.4f maxscale=%d", cfg.ls_enabled ? "on" : "off",
         cfg.ls_tx, cfg.ls_ty, cfg.ls_sx, cfg.ls_sy, cfg.ls_maxscale);
}

/* ---------- hook helpers ---------- */
int readable(const void *p, size_t n) {
    const BYTE *a = (const BYTE *)p, *end = a + n;
    while (a < end) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery(a, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
            return 0;
        a = (const BYTE *)mi.BaseAddress + mi.RegionSize;
    }
    return 1;
}

int hook_checked(const char *what, void *addr, const void *prologue, size_t n, int retOff, const void *ret, size_t retN,
                 void *detour, void *orig) {
    BYTE *p = (BYTE *)addr;
    if (!readable(p, n) || memcmp(p, prologue, n) ||
        (ret && (!readable(p + retOff, retN) || memcmp(p + retOff, ret, retN)))) {
        slog("%s: code at %p not recognised, left alone", what, addr);
        return 0;
    }
    MH_STATUS s = MH_CreateHook(p, detour, (void **)orig);
    slog("%s hook %s", what, MH_StatusToString(s));
    return s == MH_OK;
}

int patch_checked(const char *what, void *addr, const void *expect, const void *repl, size_t n) {
    BYTE *p = (BYTE *)addr;
    DWORD old;
    if (!readable(p, n) || memcmp(p, expect, n)) { slog("%s: code at %p not recognised, left alone", what, addr); return 0; }
    if (!VirtualProtect(p, n, PAGE_EXECUTE_READWRITE, &old)) { slog("%s: VirtualProtect failed", what); return 0; }
    memcpy(p, repl, n);
    VirtualProtect(p, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, n);
    slog("%s: patched", what);
    return 1;
}

MH_STATUS hook_export(HMODULE m, const char *sym, void *detour, void *orig) {
    void *p = m ? (void *)GetProcAddress(m, sym) : NULL;
    return p ? MH_CreateHook(p, detour, (void **)orig) : MH_ERROR_FUNCTION_NOT_FOUND;
}

/* ---------- memory ---------- */
/* Private bytes / peak commit (kernel32's K32GetProcessMemoryInfo, looked up so no psapi import is needed) and the
   address space walk: used (committed + reserved), free, and the largest free block. sh3.exe is large-address-aware,
   so the limit is 4096 MB on 64-bit Windows. */
typedef struct { DWORD cb, PageFaultCount; SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage,
    QuotaPagedPoolUsage, QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage; } PmcEx;
void log_memory(const char *when) {
    static BOOL (WINAPI *gpmi)(HANDLE, void *, DWORD);
    if (!gpmi) gpmi = (BOOL (WINAPI *)(HANDLE, void *, DWORD))GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32GetProcessMemoryInfo");
    PmcEx pm = {sizeof pm};
    int havePm = gpmi && gpmi(GetCurrentProcess(), &pm, sizeof pm);
    SYSTEM_INFO si; GetSystemInfo(&si);
    UINT_PTR a = (UINT_PTR)si.lpMinimumApplicationAddress, end = (UINT_PTR)si.lpMaximumApplicationAddress;
    unsigned long long used = 0, freeb = 0, maxFree = 0;
    MEMORY_BASIC_INFORMATION mi;
    while (a < end && VirtualQuery((void *)a, &mi, sizeof mi)) {
        if (mi.State == MEM_FREE) { freeb += mi.RegionSize; if (mi.RegionSize > maxFree) maxFree = mi.RegionSize; }
        else used += mi.RegionSize;
        if ((UINT_PTR)mi.BaseAddress + mi.RegionSize <= a) break;
        a = (UINT_PTR)mi.BaseAddress + mi.RegionSize;
    }
    slog("memory %s: private %lu MB (peak commit %lu MB), address space used %llu MB, free %llu MB, largest free block %llu MB",
         when, havePm ? (unsigned long)(pm.PrivateUsage >> 20) : 0ul, havePm ? (unsigned long)(pm.PeakPagefileUsage >> 20) : 0ul,
         used >> 20, freeb >> 20, maxFree >> 20);
}

/* ---------- crash log ---------- */
/* Logs the first access violations (module+offset, registers, scene-effect state, return addresses found on the
   stack) and lets the game's own handling continue. Logging only. */
void mod_of(UINT_PTR a, char *out, int n) {
    HMODULE m = NULL; char path[MAX_PATH], *b;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &m) && m &&
        GetModuleFileNameA(m, path, MAX_PATH)) {
        b = strrchr(path, '\\');
        snprintf(out, n, "%s+0x%lx", b ? b + 1 : path, (unsigned long)(a - (UINT_PTR)m));
    } else snprintf(out, n, "%08lx", (unsigned long)a);
}
/* 16 bytes of memory per line (only the readable words; "????????" otherwise). */
static void dump_line(const BYTE *p) {
    char out[128]; int n = snprintf(out, sizeof out, "    %08lx:", (unsigned long)(UINT_PTR)p);
    for (int w = 0; w < 4; w++)
        n += snprintf(out + n, sizeof out - n, readable(p + w * 4, 4) ? " %08lx" : " ????????",
                      readable(p + w * 4, 4) ? (unsigned long)*(const DWORD *)(p + w * 4) : 0ul);
    slog("%s", out);
}
/* Words in the top stack slots that point to data (not code, not the stack, not text): the objects the faulting
   frames were working on. Dump 0x20 bytes before and 0x60 from each, so a zeroed field shows its neighbourhood
   (a lone zeroed pointer vs. a run of zeros or pixel-like bytes from a stray write). An object that looks like
   SimData's CPlatform (equipment array at +0x38, count at +0x3c) also gets each entry's name pointer (+0x0c). */
static void crash_dump_objects(const UINT_PTR *sp, int n) {
    UINT_PTR seen[8]; int ns = 0;
    for (int i = 0; i < n && ns < 8 && readable(sp + i, 4); i++) {
        UINT_PTR v = sp[i] & ~(UINT_PTR)3;
        MEMORY_BASIC_INFORMATION mi;
        if (v < 0x10000 || !readable((void *)v, 4) || !VirtualQuery((void *)v, &mi, sizeof mi)) continue;
        if (mi.Type == MEM_IMAGE || (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) continue;
        if (v >= (UINT_PTR)sp - 0x10000 && v < (UINT_PTR)sp + 0x10000) continue;   /* the stack */
        const char *t = (const char *)v;
        if (t[0] >= 0x20 && t[0] < 0x7f && readable(t + 3, 1) && t[1] >= 0x20 && t[1] < 0x7f && t[2] >= 0x20 && t[2] < 0x7f) continue;
        int dup = 0;
        for (int k = 0; k < ns; k++) if (seen[k] == v) dup = 1;
        if (dup) continue;
        seen[ns++] = v;
        slog("  object %08lx (sp+0x%02x, region %08lx %s):", (unsigned long)v, i * 4, (unsigned long)(UINT_PTR)mi.AllocationBase,
             mi.Type == MEM_PRIVATE ? "private" : mi.Type == MEM_MAPPED ? "mapped" : "?");
        for (int o = -0x20; o < 0x60; o += 16) dump_line((const BYTE *)v + o);
        if (readable((void *)(v + 0x38), 8)) {
            const UINT_PTR *arr = *(UINT_PTR *const *)(v + 0x38);
            LONG cnt = *(const LONG *)(v + 0x3c);
            if (cnt > 0 && cnt <= 64 && readable(arr, cnt * 4)) {
                slog("    as CPlatform: %ld equipment entries at %08lx", cnt, (unsigned long)(UINT_PTR)arr);
                for (LONG k = 0; k < cnt; k++) {
                    const BYTE *eq = (const BYTE *)arr[k];
                    if (!readable(eq, 0x20)) { slog("      [%ld] %08lx (unreadable)", k, (unsigned long)(UINT_PTR)eq); continue; }
                    const char *nm = *(const char *const *)(eq + 0x0c);
                    char pv[33] = "";
                    for (int c = 0; c < 32 && nm && readable(nm + c, 1) && nm[c]; c++) { pv[c] = nm[c] >= 0x20 && nm[c] < 0x7f ? nm[c] : '.'; pv[c + 1] = 0; }
                    slog("      [%ld] %08lx name %08lx \"%s\" slots %ld-%ld", k, (unsigned long)(UINT_PTR)eq, (unsigned long)(UINT_PTR)nm, pv,
                         *(const LONG *)(eq + 0x10), *(const LONG *)(eq + 0x14));
                }
            }
        }
    }
}
static LONG CALLBACK crash_veh(EXCEPTION_POINTERS *e) {
    static LONG count;
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || InterlockedIncrement(&count) > 3) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT *c = e->ContextRecord; char at[96], s[96];
    mod_of((UINT_PTR)e->ExceptionRecord->ExceptionAddress, at, sizeof at);
    slog("CRASH access violation at %s (%s 0x%08lx)", at, e->ExceptionRecord->ExceptionInformation[0] ? "write" : "read",
         (unsigned long)e->ExceptionRecord->ExceptionInformation[1]);
    slog("  eax=%08lx ebx=%08lx ecx=%08lx edx=%08lx esi=%08lx edi=%08lx ebp=%08lx esp=%08lx", c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
    slog("  state: rtCam=%p rtK=%.3f inSceneBlit=%d curCam=%p", g_rtCam, g_rtK, g_inSceneBlit, g_curCam);
    log_memory("at crash");
    UINT_PTR *sp = (UINT_PTR *)c->Esp;
    /* Raw top of stack: saved registers and arguments of the faulting frames, with a preview where a word points to
       text (e.g. the names a library lookup was comparing). */
    for (int i = 0; i < 24 && readable(sp + i, 4); i++) {
        const char *t = (const char *)sp[i];
        char pv[40] = "";
        if (sp[i] >= 0x10000 && readable(t, 4) && t[0] >= 0x20 && t[0] < 0x7f) {
            int k = 0;
            while (k < 32 && readable(t + k, 1) && t[k] >= 0x20 && t[k] < 0x7f) { pv[k] = t[k]; k++; }
            pv[k] = 0;
            if (k < 3 || (readable(t + k, 1) && t[k] != 0 && k < 32)) pv[0] = 0;   /* not a C string */
        }
        slog("  sp+0x%02x = %08lx%s%s%s", i * 4, (unsigned long)sp[i], pv[0] ? " \"" : "", pv, pv[0] ? "\"" : "");
    }
    crash_dump_objects(sp, 24);
    int found = 0;
    for (int i = 0; i < 512 && found < 16 && readable(sp + i, 4); i++) {
        UINT_PTR v = sp[i];
        MEMORY_BASIC_INFORMATION mi;
        if (v < 0x10000 || !VirtualQuery((void *)v, &mi, sizeof mi) || !(mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) continue;
        BYTE *q = (BYTE *)v;   /* return address: preceded by a call (e8 rel32 or ff /2) */
        if (!readable(q - 6, 6) || !(q[-5] == 0xe8 || q[-6] == 0xff || q[-2] == 0xff || q[-3] == 0xff)) continue;
        mod_of(v, s, sizeof s);
        slog("  stack +0x%03x: %s", i * 4, s);
        found++;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

/* ---------- setup ---------- */
static void install_skip_intro(void *call_site) {
    if (!cfg.skip_intro) return;
    static const BYTE call[] = {0xff, 0x15, 0x7c, 0xd1, 0x51, 0x00};
    static const BYTE nops[] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
    /* Keep the four cdecl argument pushes. WinMain still removes them in its shared stack cleanup. */
    patch_checked("SkipIntro", call_site, call, nops, sizeof call);
}

static void install(HINSTANCE self) {
    char path[MAX_PATH];
    path_next_to(self, "sh3fix.log", path);
    g_log = fopen(path, "w");
    load_config(self);
    slog("d3d9.dll build: %s", proxy_build());
    log_config();
    if (!cfg.enabled) return;

    HMODULE exe = GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((BYTE *)exe + ((IMAGE_DOS_HEADER *)exe)->e_lfanew);
    g_exeLo = (UINT_PTR)exe; g_exeHi = g_exeLo + nt->OptionalHeader.SizeOfImage;

    if (cfg.dpi_aware) {
        /* Must happen before any window exists; we're loaded before the game window is created. */
        BOOL (WINAPI *ctx)(HANDLE) = (BOOL (WINAPI *)(HANDLE))GetProcAddress(GetModuleHandleA("user32.dll"), "SetProcessDpiAwarenessContext");
        BOOL ok = ctx ? ctx((HANDLE)-4 /* PER_MONITOR_AWARE_V2 */) : SetProcessDPIAware();
        slog("DPI awareness: %s", ok ? "set" : "failed");
    }

    /* The game blocks its message loop while loading; without this Windows replaces the borderless window
       with a "Not Responding" ghost window, which disturbs the taskbar and other windows. */
    DisableProcessWindowsGhosting();

    char dev[CCHDEVICENAME];
    int found = pick_monitor(cfg.monitor, &g_mon, dev, sizeof dev);
    slog("game monitor %s %ldx%ld at %ld,%ld%s", dev, g_mon.right - g_mon.left, g_mon.bottom - g_mon.top, g_mon.left, g_mon.top,
         found ? "" : " (primary: [Display] Monitor not found)");

    AddVectoredExceptionHandler(0, crash_veh);
    MH_Initialize();
    mem_install_early();
    g_mainTid = GetCurrentThreadId();
    install_window_hooks();
    install_exit_trace();
    /* Game-code hooks wait for the game window (window.c, h_CreateWindowExA), so every .act has loaded and patched first and
       the byte checks see their changes. */
    slog("hooks enabled: %s", MH_StatusToString(MH_EnableHook(MH_ALL_HOOKS)));
}

/* sh3.exe and Kernel.dll code hooks, installed when the game window is created (window.c): after the .act loader and
   before Init3DEngine, the intro and the menu. */
void install_game_code_hooks(void) {
    static int done;
    if (done++) return;
    /* Here, not in install(): the stock Steam sh3.exe is packed on disk and only unpacked once the game runs, so its
       code is not readable at DllMain time (OAE/GWX are stored unpacked). */
    install_skip_intro((void *)SH3_PLAY_INTRO_CALL);
    install_focus_hooks();
    install_game_size_hooks();
    install_dialog_cursor_fix();
    g_kernel = (UINT_PTR)GetModuleHandleA("Kernel.dll");
    install_sun_hooks();
    install_loading_hooks();
    mem_install();
    install_ui_filter();
    install_post_hooks();
    if (cfg.widescreen && g_kernel) {
        install_widescreen_hooks();
        install_interface_hooks();
    }
    slog("hooks enabled: %s", MH_StatusToString(MH_EnableHook(MH_ALL_HOOKS)));
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&g_lock);
        QueryPerformanceFrequency(&g_qpf); QueryPerformanceCounter(&g_t0);
        install(inst);
    } else if (reason == DLL_PROCESS_DETACH && g_log) {
        ClipCursor(NULL);
        log_memory("at exit");
        mem_report("at exit");
        ex_report();
        ui_filter_report();
        particles_report();
        post_report();
        slog("sh3fix unloading");
        fclose(g_log); g_log = NULL;
    }
    return TRUE;
}
