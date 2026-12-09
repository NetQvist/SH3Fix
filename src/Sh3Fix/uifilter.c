// uifilter.c - [Display] UiFilter: bilinear filtering for the interface's fonts and menu bitmaps when SH3Fix draws the
// interface larger than its layout (output scaling, supersampling, widescreen). Those textures are loaded with material
// flag 0x08, which makes Kernel's texture setup choose D3DTEXF_LINEAR for min and mag instead of point sampling.
// Without it the bitmap glyphs and menu art are enlarged pixel by pixel and look blocky or uneven at fractional scales.
// The textures are loaded by sh3.exe through FileManager.dll's
// LoadTgaTexture(char *file, unsigned flags, unsigned format, char *name), from these sh3.exe functions:
//   0x0050d9e0 font loading (flags 0x21)
//   0x004cc320 menu item bitmaps (flags from the menu file)
//   0x004cf5f0 / 0x004cf6b0, 0x004d0d40 / 0x004d0e00 menu controls (arrows, bars, knobs)
// The call is recognised by its return address inside one of those functions.
#include "sh3fix.h"

#define UIF_LINEAR 0x08   /* material flag: linear min/mag filter (Kernel's sampler block) */

static const struct { UINT_PTR lo, hi; const char *name; } k_uifSites[] = {
    {0x0050d9e0, 0x0050dcc0, "fonts"},
    {0x004cc320, 0x004cc5d0, "menu bitmaps"},
    {0x004cf5f0, 0x004cf6b0, "menu control arrows"},
    {0x004cf6b0, 0x004cf770, "menu control bars"},
    {0x004d0d40, 0x004d0e00, "menu control knobs"},
    {0x004d0e00, 0x004d0ec0, "menu control bars"},
};
#define UIF_NSITES ((int)(sizeof k_uifSites / sizeof k_uifSites[0]))

/* Which UI loader a return address belongs to (-1 = none). */
static int uif_site(UINT_PTR ra) {
    for (int i = 0; i < UIF_NSITES; i++) if (ra >= k_uifSites[i].lo && ra < k_uifSites[i].hi) return i;
    return -1;
}

/* Is the interface drawn larger than its layout? Once the device exists: the real backbuffer differs from the game's
   (g_realW). Before it: predicted from the settings. */
static int uif_scaled(void) {
    if (g_bbW) return g_realW != 0;
    return cfg.out_w != 0 || cfg.out_h != 0 || cfg.supersample > 1 || cfg.widescreen;
}

/* The flags a UI load is given. UiFilter: 0 = the game's, 1 = linear when the interface is scaled, 2 = always linear. */
static unsigned uif_flags(unsigned flags, UINT_PTR ra) {
    if (!cfg.ui_filter || uif_site(ra) < 0) return flags;
    if (cfg.ui_filter == 1 && !uif_scaled()) return flags;
    return flags | UIF_LINEAR;
}

typedef void *(__cdecl *LoadTga_t)(char *, unsigned, unsigned, char *);
static LoadTga_t o_LoadTga;
static volatile LONG g_uifSeen[UIF_NSITES], g_uifChanged;

static void *__cdecl h_LoadTga(char *file, unsigned flags, unsigned format, char *name) {
    UINT_PTR ra = (UINT_PTR)__builtin_return_address(0);
    unsigned f = uif_flags(flags, ra);
    int s = uif_site(ra);
    if (s >= 0) {
        if (f != flags) InterlockedIncrement(&g_uifChanged);
        if (InterlockedIncrement(&g_uifSeen[s]) == 1)
            slog("UiFilter: %s (%s) loaded with flags 0x%x -> 0x%x", k_uifSites[s].name, file ? file : "-", flags, f);
        else dlog("UiFilter: %s %s flags 0x%x -> 0x%x", k_uifSites[s].name, file ? file : "-", flags, f);
    }
    return o_LoadTga(file, f, format, name);
}

/* main.c install_game_code_hooks: hook FileManager.dll's LoadTgaTexture (sh3.exe imports it). */
void install_ui_filter(void) {
    if (!cfg.ui_filter) return;
    HMODULE fm = GetModuleHandleA("FileManager.dll");
    if (!fm) { slog("UiFilter: FileManager.dll not loaded, off"); return; }
    MH_STATUS s = hook_export(fm, "?LoadTgaTexture@@YAPAUsTexture@@PADII0@Z", (void *)h_LoadTga, &o_LoadTga);
    slog("UiFilter=%d (%s): LoadTgaTexture hook %s", cfg.ui_filter,
         cfg.ui_filter == 1 ? "linear when the interface is scaled" : "always linear", MH_StatusToString(s));
}

/* Summary for the log (main.c at exit). */
void ui_filter_report(void) {
    if (cfg.ui_filter && o_LoadTga) slog("UiFilter: %ld UI texture loads given linear filtering", g_uifChanged);
}
