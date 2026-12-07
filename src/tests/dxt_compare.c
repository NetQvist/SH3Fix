// Offline comparison of Sh3Fix's DXT encoder (Sh3Fix/dxt.c) with D3DX's (d3dx9_26.dll, the same 2005 generation as
// the D3DX that Kernel.dll links statically). For every .tga under a folder: compress to DXT1 (DXT5 when the texture
// has alpha) with D3DXLoadSurfaceFromMemory(filter NONE, as Kernel calls it) and with dxt_encode, decode both with the
// reference decoder from dxt_tests.h, and report the error against the source and the time each took.
// Manual tool, not part of run_tests.ps1. Build (from the project root):
//   i686-w64-mingw32-clang -O2 -Iopt/minhook-1.3.4/include src/tests/dxt_compare.c -o out/build/tests/dxt_compare.exe -luser32
//   out/build/tests/dxt_compare.exe <folder with .tga files> [max files] > out/analysis/<Install>/dxt_compare.txt
#include "../Sh3Fix/dxt.c"
#include <stdio.h>

/* only the reference decoder and the error measure */
#include "dxt_tests_decoder.h"

typedef HRESULT (WINAPI *LoadSurfMemFn)(IDirect3DSurface9 *, const PALETTEENTRY *, const RECT *, const void *, D3DFORMAT, UINT,
                                        const PALETTEENTRY *, const RECT *, DWORD, D3DCOLOR);

/* Minimal TGA reader: types 2 (true colour) and 10 (RLE true colour), 24/32 bits, either origin. BGRA out. */
static BYTE *read_tga(const char *path, int *w, int *h, int *alpha) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    BYTE *b = (BYTE *)malloc(n);
    if (!b || fread(b, 1, n, f) != (size_t)n) { fclose(f); free(b); return NULL; }
    fclose(f);
    int idLen = b[0], cmap = b[1], type = b[2], bpp = b[16], desc = b[17];
    *w = b[12] | b[13] << 8; *h = b[14] | b[15] << 8;
    if (cmap || (type != 2 && type != 10) || (bpp != 24 && bpp != 32) || *w <= 0 || *h <= 0) { free(b); return NULL; }
    int bytes = bpp / 8, count = *w * *h;
    BYTE *px = (BYTE *)malloc((size_t)count * 4), *s = b + 18 + idLen, *end = b + n;
    int i = 0;
    while (i < count && s < end) {
        if (type == 2) { memcpy(px + i * 4, s, bytes); if (bytes == 3) px[i * 4 + 3] = 255; s += bytes; i++; continue; }
        int c = *s++, run = (c & 127) + 1;
        if (c & 128) { for (int k = 0; k < run && i < count; k++, i++) { memcpy(px + i * 4, s, bytes); if (bytes == 3) px[i * 4 + 3] = 255; } s += bytes; }
        else for (int k = 0; k < run && i < count && s < end; k++, i++, s += bytes) { memcpy(px + i * 4, s, bytes); if (bytes == 3) px[i * 4 + 3] = 255; }
    }
    free(b);
    if (!(desc & 0x20)) {                                   /* bottom-up: flip */
        BYTE *row = (BYTE *)malloc(*w * 4);
        for (int y = 0; y < *h / 2; y++) {
            BYTE *a = px + (size_t)y * *w * 4, *c = px + (size_t)(*h - 1 - y) * *w * 4;
            memcpy(row, a, *w * 4); memcpy(a, c, *w * 4); memcpy(c, row, *w * 4);
        }
        free(row);
    }
    *alpha = 0;
    for (int k = 0; k < count; k++) if (px[k * 4 + 3] != 255) { *alpha = 1; break; }
    return px;
}

static IDirect3DDevice9 *g_cmpDev;
static LoadSurfMemFn g_load;
static double g_tot[2][2], g_time[2];   /* [d3dx/ours][rgb/alpha] summed squared error x texels, seconds */
static long long g_texels;

static void compare(const char *path) {
    int w, h, alpha;
    BYTE *px = read_tga(path, &w, &h, &alpha);
    if (!px) return;
    if ((w & 3) || (h & 3)) { free(px); return; }
    D3DFORMAT f = alpha ? D3DFMT_DXT5 : D3DFMT_DXT1;
    IDirect3DSurface9 *s = NULL;
    if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(g_cmpDev, w, h, f, D3DPOOL_SCRATCH, &s, NULL))) { free(px); return; }
    RECT r = {0, 0, w, h};
    LARGE_INTEGER q, t0, t1, t2;
    QueryPerformanceFrequency(&q);
    QueryPerformanceCounter(&t0);
    HRESULT hr = g_load(s, NULL, NULL, px, D3DFMT_A8R8G8B8, w * 4, NULL, &r, 1, 0);
    QueryPerformanceCounter(&t1);
    int bs = f == D3DFMT_DXT1 ? 8 : 16, pitch = (w / 4) * bs;
    BYTE *mine = (BYTE *)malloc((size_t)pitch * (h / 4));
    dxt_encode(f, px, w * 4, w, h, mine, pitch, alpha);
    QueryPerformanceCounter(&t2);
    BYTE *dx = (BYTE *)malloc((size_t)w * h * 4), *dm = (BYTE *)malloc((size_t)w * h * 4);
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(hr) && SUCCEEDED(IDirect3DSurface9_LockRect(s, &lr, NULL, D3DLOCK_READONLY))) {
        tdxt_decode(f, (const BYTE *)lr.pBits, lr.Pitch, w, h, dx);
        IDirect3DSurface9_UnlockRect(s);
        tdxt_decode(f, mine, pitch, w, h, dm);
        double m[2], a[2]; int mx[2], mxa[2];
        tdxt_err(px, dx, w * h, &m[0], &a[0], &mx[0], &mxa[0]);
        tdxt_err(px, dm, w * h, &m[1], &a[1], &mx[1], &mxa[1]);
        double td = (double)(t1.QuadPart - t0.QuadPart) / q.QuadPart, tm = (double)(t2.QuadPart - t1.QuadPart) / q.QuadPart;
        printf("%-60s %5dx%-5d %s  rgb mse d3dx %7.2f ours %7.2f  alpha mse d3dx %6.2f ours %6.2f  time d3dx %7.1f ms ours %6.2f ms\n",
               path, w, h, alpha ? "DXT5" : "DXT1", m[0], m[1], a[0], a[1], td * 1000, tm * 1000);
        for (int k = 0; k < 2; k++) { g_tot[k][0] += m[k] * w * h; g_tot[k][1] += a[k] * w * h; }
        g_time[0] += td; g_time[1] += tm; g_texels += (long long)w * h;
    }
    IDirect3DSurface9_Release(s);
    free(px); free(mine); free(dx); free(dm);
}

static int g_max = 200, g_done;
static void walk(const char *dir) {
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE hf = FindFirstFileA(pat, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        if (g_done >= g_max) break;
        if (fd.cFileName[0] == '.') continue;
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%s\\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) walk(p);
        else { size_t l = strlen(p); if (l > 4 && !_stricmp(p + l - 4, ".tga")) { compare(p); g_done++; } }
    } while (FindNextFileA(hf, &fd));
    FindClose(hf);
}

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: dxt_compare <folder> [max files]\n"); return 1; }
    if (argc > 2) g_max = atoi(argv[2]);
    const char *dxName = getenv("DXT_COMPARE_D3DX") ? getenv("DXT_COMPARE_D3DX") : "d3dx9_26.dll";   /* e.g. d3dx9_24.dll */
    HMODULE dx = LoadLibraryA(dxName);
    g_load = dx ? (LoadSurfMemFn)GetProcAddress(dx, "D3DXLoadSurfaceFromMemory") : NULL;
    HMODULE d9 = LoadLibraryA("d3d9.dll");
    IDirect3D9 *(WINAPI *create)(UINT) = d9 ? (IDirect3D9 *(WINAPI *)(UINT))GetProcAddress(d9, "Direct3DCreate9") : NULL;
    IDirect3D9 *d3d = create ? create(D3D_SDK_VERSION) : NULL;
    if (!g_load || !d3d) { printf("d3dx9_26.dll or d3d9.dll missing\n"); return 1; }
    HWND w = CreateWindowExA(0, "STATIC", "", WS_POPUP, 0, 0, 64, 64, NULL, NULL, NULL, NULL);
    D3DPRESENT_PARAMETERS pp = {0};
    pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.BackBufferWidth = 64; pp.BackBufferHeight = 64; pp.hDeviceWindow = w;
    if (FAILED(IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, w, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &g_cmpDev))) {
        printf("CreateDevice failed\n"); return 1;
    }
    walk(argv[1]);
    if (g_texels)
        printf("\nTOTAL %d files, %.1f Mtexels: rgb mse d3dx %.2f ours %.2f, alpha mse d3dx %.2f ours %.2f; time d3dx %.2f s ours %.3f s (%.0fx)\n",
               g_done, g_texels / 1e6, g_tot[0][0] / g_texels, g_tot[1][0] / g_texels, g_tot[0][1] / g_texels, g_tot[1][1] / g_texels,
               g_time[0], g_time[1], g_time[1] > 0 ? g_time[0] / g_time[1] : 0);
    return 0;
}
