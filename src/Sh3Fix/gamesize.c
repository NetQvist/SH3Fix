// gamesize.c - the size the game object is told it runs at, and what depends on it:
//  - sh3.exe passes a hardcoded 1024x768 to its game object (SH3_GAME_INIT(this, w, h, hwnd), stored at +0x65c/+0x660).
//    The object uses it to centre dialogs and to pick data/menu/menu_<W>_<H>.ini. GWX-KC's layout and the backbuffer
//    are 1920x1080, so dialogs ended up centred on (512,384). Pass the real game size instead and keep loading
//    menu_1024_768.ini ([Display] GameWidth/GameHeight);
//  - the event camera view (FixEventCamera);
//  - the message box ("Page message"), centred on the game size;
//  - the cursor warp onto a focused menu item (FixDialogCursor).
// See docs/display.md and docs/sh3fix.md.
#include "sh3fix.h"

int g_gameW, g_gameH;
void *g_game;
char g_menuPath[MAX_PATH];

static void *(__thiscall *o_GameInit)(void *, int, int, HWND);
static void *__fastcall h_GameInit(void *self, void *edx, int w, int h, HWND hwnd) {
    (void)edx;
    g_game = self;
    if (g_gameW > 0 && g_gameH > 0) {
        slog("game object init %dx%d -> %dx%d", w, h, g_gameW, g_gameH);
        w = g_gameW; h = g_gameH;
    }
    return o_GameInit(self, w, h, hwnd);
}

static BOOL (__thiscall *o_CreateIniData)(void *, const char *);
static BOOL __fastcall h_CreateIniData(void *self, void *edx, const char *path) {
    (void)edx;
    char want[64];
    if (path && g_gameW > 0) {
        snprintf(want, sizeof want, "data/menu/menu_%d_%d.ini", g_gameW, g_gameH);
        if (lstrcmpiA(path, want) == 0 && GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) {
            slog("menu layout %s not found, using data/menu/menu_1024_768.ini", path);
            path = "data/menu/menu_1024_768.ini";
        }
        if (lstrcmpiA(path, want) == 0 || lstrcmpiA(path, "data/menu/menu_1024_768.ini") == 0)
            lstrcpynA(g_menuPath, path, sizeof g_menuPath);
    }
    return o_CreateIniData(self, path);
}

/* Menu layout file the game loaded (falls back to the 1024x768 one) */
const char *menu_path(void) { return g_menuPath[0] ? g_menuPath : "data/menu/menu_1024_768.ini"; }

/* Event camera view: sh3.exe!SH3_EVENT_CAM_AREA (thiscall, no arguments, plain ret) finds the "Cam Area" item
   0x23010001 and stores its rect as viewport fractions at EVENTCAM_RECT: x/W, (y-h)/H, w/W, h/H with W,H = the game
   object's size. GWX-KC and OAE tuned the item (Pos=0,0,180,175 in group 2,628) for SH3 Enhancer, which left the game
   object at 1024x768. With our game size the picture shrinks by W/1024 x H/768 and sits below its border. Rescale
   the fractions to the 1024x768 divisor afterwards. */
static void (__thiscall *o_EventCamArea)(void *);
static void __fastcall h_EventCamArea(void *self, void *edx) {
    (void)edx;
    float *f = &FIELD(self, EVENTCAM_RECT, float), before[4];
    memcpy(before, f, sizeof before);
    o_EventCamArea(self);
    if (!memcmp(before, f, sizeof before)) return;   /* item not found: defaults left as they are */
    float sx = g_gameW / 1024.0f, sy = g_gameH / 768.0f;
    slog("event camera view %.4f,%.4f-%.4f,%.4f -> %.4f,%.4f-%.4f,%.4f", f[0], f[1], f[2], f[3], f[0] * sx, f[1] * sy, f[2] * sx, f[3] * sy);
    f[0] *= sx; f[1] *= sy; f[2] *= sx; f[3] *= sy;
}

void install_game_size_hooks(void) {
    int w = cfg.game_w, h = cfg.game_h;
    int sized = 1;
    if (w < 0 || h < 0) { slog("game size fix off"); sized = 0; }
    else {
        if (w == 0 || h == 0) { w = cfg.disp_w; h = cfg.disp_h; }   /* auto: the backbuffer size */
        if (w <= 0 || h <= 0) { slog("game size: no backbuffer size set, game keeps 1024x768"); sized = 0; }
    }
    HMODULE fm = GetModuleHandleA("FileManager.dll");
    void *cid = fm ? (void *)GetProcAddress(fm, "?CreateIniData@CIniFile@@QAE_NPBD@Z") : NULL;
    if (sized && !cid) { slog("game size: FileManager.dll CIniFile::CreateIniData not found, left alone"); sized = 0; }
    /* The game object init is hooked even without a game size: h_GameInit records g_game (slide-outs, message box,
       dialog cursor need it) and passes the size through unchanged while g_gameW is 0.
       push ebx/ebp/esi/edi; xor ebx,ebx; push ebx; push 0x0051dce8 */
    if (!hook_checked("game size: game object init sh3.exe!0x00408d50", (void *)SH3_GAME_INIT,
                      "\x53\x55\x56\x57\x33\xdb\x53\x68\xe8\xdc\x51\x00", 12, 0, NULL, 0, (void *)h_GameInit, &o_GameInit))
        return;
    if (!sized) return;
    g_gameW = w; g_gameH = h;
    slog("game size %dx%d: menu layout hook %s", w, h, MH_StatusToString(MH_CreateHook(cid, (void *)h_CreateIniData, (void **)&o_CreateIniData)));
    if (cfg.fix_event_camera && (w != 1024 || h != 768))
        /* push esi; push edi; push 0; mov esi,ecx; mov eax,[esi]; push 0; push 0x23010000; ... ret at +0xa5 */
        hook_checked("event camera view sh3.exe!0x0044d630", (void *)SH3_EVENT_CAM_AREA,
                     "\x56\x57\x6a\x00\x8b\xf1\x8b\x06\x6a\x00\x68\x00\x00\x01\x23", 15, 0xa5, "\xc3", 1,
                     (void *)h_EventCamArea, &o_EventCamArea);
}

/* ---------- message box ---------- */
/* Dialog background rect relative to the message page (item 0x10000002, the 296x142 CBS03.tga bitmap): read
   from the menu layout file the game loaded. Pos = x, y(top edge, y up), w, h. GWX-KC -20,132,296,142;
   OAE -20,142,296,142. Falls back to GWX-KC's values. */
static void msg_background(float r[4]) {
    r[0] = -20.0f; r[1] = 132.0f; r[2] = 296.0f; r[3] = 142.0f;
    const char *path = menu_path();
    FILE *f = fopen(path, "rb");
    if (!f) { slog("msgpage: %s not readable, using default background rect", path); return; }
    char line[256]; int inItem = 0, found = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '[') { if (inItem) break; continue; }
        if (!_strnicmp(line, "ItemID=0x10000002", 17)) inItem = 1;
        else if (inItem && !_strnicmp(line, "Pos=", 4)) {
            float v[4];
            if (sscanf(line + 4, "%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3]) == 4 && v[2] > 0 && v[3] > 0) {
                memcpy(r, v, sizeof v); found = 1;
            }
            break;
        }
    }
    fclose(f);
    slog("msgpage: background rect %.0f,%.0f %.0fx%.0f (%s %s)", r[0], r[1], r[2], r[3], found ? "from" : "default, not in", path);
}

/* The message page (sh3.exe global SH3_MSGPAGE_PTR, menu item 0x10000000 "Page message") is created at a fixed
   (320,300) (confirmed at runtime, never moved afterwards), which only roughly centres the box for 1024x768. Called
   from Present: once the page exists and still sits there, move it so its background bitmap is centred on the game
   size. Item rect: ITEM_X/ITEM_Y (generic item SetPos sh3.exe!0x004cb480). */
void msgpage_centre(void) {
    if (g_gameW <= 0 || (g_gameW == 1024 && g_gameH == 768) || SH3_MSGPAGE_PTR < g_exeLo || SH3_MSGPAGE_PTR + 4 > g_exeHi) return;   /* sh3.exe only */
    BYTE *page = *(BYTE **)SH3_MSGPAGE_PTR;
    if (!page || !readable(page + ITEM_X, 8)) return;
    float *x = &FIELD(page, ITEM_X, float), *y = &FIELD(page, ITEM_Y, float);
    if (*x != 320.0f || *y != 300.0f) return;   /* not created yet, or already moved */
    float bg[4];
    msg_background(bg);
    *x = (float)(int)(g_gameW * 0.5f - (bg[0] + bg[2] * 0.5f));
    *y = (float)(int)(g_gameH * 0.5f + bg[3] * 0.5f - bg[1]);
    slog("msgpage moved to %.1f,%.1f", *x, *y);
}

/* The order box shown when a unit is spotted ("Message box" 0x3F340000 in group 0x3F330000) is exactly centred in stock's
   1024x768 layout (287,-234 450x300), but GWX-KC (538) and OAE (455) only half adapted it to 1920x1080: too far left
   and too high. How far it is off comes from the layout file the game loaded (box and parent Pos), so a mod that centres it
   itself is left alone. Its text and buttons are children and follow. Called from Present until the item is there. */
#define ORDERBOX_ID     0x3F340000u
#define ORDERBOX_PARENT 0x3F330000u
void orderbox_centre(void) {
    static int state, tries;                 /* 0 = file not read, 1 = looking for the item, 2 = done */
    static float dx, dy;
    if (state == 2 || !g_menuPath[0] || !g_game || g_gameW <= 0 || g_gameH <= 0 || g_exeLo != 0x400000) return;
    if (state == 0) {
        state = 2;
        FILE *f = fopen(g_menuPath, "rb");
        if (!f) return;
        char line[256]; unsigned id = 0; float box[4] = {0}, par[4] = {0}, v[4];
        while (fgets(line, sizeof line, f)) {
            if (line[0] == '[') id = 0;
            else if (!_strnicmp(line, "ItemID=", 7)) id = (unsigned)strtoul(line + 7, NULL, 0);
            else if ((id == ORDERBOX_ID || id == ORDERBOX_PARENT) && !_strnicmp(line, "Pos=", 4) &&
                     sscanf(line + 4, "%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3]) == 4)
                memcpy(id == ORDERBOX_ID ? box : par, v, sizeof v);
        }
        fclose(f);
        if (box[2] <= 0 || box[3] <= 0 || par[2] <= 0) { slog("order box: not found in %s", g_menuPath); return; }
        dx = (float)(int)((g_gameW - box[2]) * 0.5f - (par[0] + box[0]));
        dy = (float)(int)((g_gameH + box[3]) * 0.5f - (par[1] + box[1]));
        if (dx == 0 && dy == 0) return;
        state = 1;
    }
    if (++tries > 2000) { slog("order box: menu item not found"); state = 2; return; }
    void *(__thiscall *find)(void *, unsigned, void *, int) =
        (void *(__thiscall *)(void *, unsigned, void *, int))(*(void ***)g_game)[GAME_FINDITEM_VT / 4];
    if ((UINT_PTR)find < g_exeLo || (UINT_PTR)find >= g_exeHi) return;
    BYTE *it = (BYTE *)find(g_game, ORDERBOX_ID, NULL, 1);
    if (!it) return;
    float *x = &FIELD(it, ITEM_X, float), *y = &FIELD(it, ITEM_Y, float);
    slog("order box moved from %.1f,%.1f to %.1f,%.1f", *x, *y, *x + dx, *y + dy);
    *x += dx; *y += dy;
    state = 2;
}

/* ---------- cursor warp onto a focused menu item ([Display] FixDialogCursor) ----------
   When the game focuses a menu item with "move the mouse there" (e.g. the default button of a Yes/No box), it puts the
   cursor at the item: x = left + 2/3 width, y = 768 - (top - height/2) (sh3.exe!SH3_FOCUS_WARP_Y: mov ecx,0x300), then
   ClientToScreen + SetCursorPos (0x00401270). Menu coordinates are y-up from the bottom of the backbuffer, so with a
   1080-high backbuffer (GWX-KC, OAE) the cursor jumped 312 pixels above the button. The immediate becomes the
   backbuffer height. NoDialogCursorWarp=1 removes the warp instead: the 20 bytes from SH3_FOCUS_WARP (push ecx; the
   stores of the warp point into the game's menu mouse position 0x00566024/28; mov ecx,[edx]; push esi;
   call 0x00401270, which pops its 2 arguments) become NOPs, so the stack stays balanced and the stored mouse position
   stays the real one. */
void install_dialog_cursor_fix(void) {
    if (cfg.no_dialog_warp) {
        static const BYTE warp[20] = {0x51, 0x89, 0x35, 0x24, 0x60, 0x56, 0x00, 0xa3, 0x28, 0x60, 0x56, 0x00, 0x8b, 0x0a,
                                      0x56, 0xe8, 0x7c, 0x5a, 0xf3, 0xff};
        BYTE nops[20];
        memset(nops, 0x90, sizeof nops);
        patch_checked("dialog cursor: no warp onto focused menu items sh3.exe!0x004cb7e0", (void *)SH3_FOCUS_WARP, warp,
                      nops, sizeof nops);
        return;
    }
    int h = cfg.disp_h > 0 ? cfg.disp_h : 768;
    if (!cfg.fix_dialog_cursor || h == 768) return;
    static const BYTE expect[5] = {0xb9, 0x00, 0x03, 0x00, 0x00};
    BYTE repl[5] = {0xb9};
    memcpy(repl + 1, &h, 4);
    patch_checked("dialog cursor: menu focus warp height 768 -> backbuffer height sh3.exe!0x004cb7d9", (void *)SH3_FOCUS_WARP_Y,
                  expect, repl, 5);
}
