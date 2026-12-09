/* Test stand-in for ReShade's D3D9 entry points. Forward to Windows' runtime and intercept the
   returned object's CreateDevice slot so the smoke test can see whether SH3Fix preserves that hook. */
#include <windows.h>
/* Keep the SDK prototypes distinct from the test DLL's exported definitions. */
#define Direct3DCreate9 sdk_Direct3DCreate9
#define Direct3DCreate9Ex sdk_Direct3DCreate9Ex
#include <d3d9.h>
#undef Direct3DCreate9
#undef Direct3DCreate9Ex
#include <stdio.h>
#include <string.h>

__declspec(dllexport) const char *ReShadeVersion = "SH3Fix test stand-in";

static HMODULE self;

BOOL WINAPI DllMain(HINSTANCE dll, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) self = dll;
    return TRUE;
}

static void record(const char *event) {
    char path[MAX_PATH + sizeof "reshade-test.log"];
    DWORD len = GetModuleFileNameA(self, path, MAX_PATH);
    if (!len || len >= MAX_PATH) return;
    char *tail = strrchr(path, '\\');
    if (!tail) return;
    strcpy(tail + 1, "reshade-test.log");
    FILE *log = fopen(path, "a");
    if (log) {
        fprintf(log, "%s\n", event);
        fclose(log);
    }
}

static FARPROC native_export(const char *name) {
    static HMODULE runtime;
    if (!runtime) {
        char path[MAX_PATH];
        UINT len = GetSystemDirectoryA(path, MAX_PATH);
        if (!len || len + sizeof "\\d3d9.dll" > MAX_PATH) return NULL;
        strcpy(path + len, "\\d3d9.dll");
        runtime = LoadLibraryA(path);
    }
    return runtime ? GetProcAddress(runtime, name) : NULL;
}

static IDirect3D9Vtbl plain_vtable;
static HRESULT (WINAPI *plain_create_device)(IDirect3D9 *, UINT, D3DDEVTYPE, HWND, DWORD,
                                             D3DPRESENT_PARAMETERS *, IDirect3DDevice9 **);

static HRESULT WINAPI create_device(IDirect3D9 *d3d, UINT adapter, D3DDEVTYPE type, HWND focus,
                                    DWORD flags, D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out) {
    record("CreateDevice");
    return plain_create_device(d3d, adapter, type, focus, flags, pp, out);
}

__declspec(dllexport) IDirect3D9 *WINAPI Direct3DCreate9(UINT sdk) {
    record("Direct3DCreate9");
    IDirect3D9 *(WINAPI *create)(UINT) = (void *)native_export("Direct3DCreate9");
    IDirect3D9 *d3d = create ? create(sdk) : NULL;
    if (d3d && d3d->lpVtbl != &plain_vtable) {
        plain_vtable = *d3d->lpVtbl;
        plain_create_device = plain_vtable.CreateDevice;
        plain_vtable.CreateDevice = create_device;
        d3d->lpVtbl = &plain_vtable;
    }
    return d3d;
}

#ifndef SH3FIX_TEST_NO_EX
static IDirect3D9ExVtbl ex_vtable;
static HRESULT (WINAPI *ex_create_device)(IDirect3D9Ex *, UINT, D3DDEVTYPE, HWND, DWORD,
                                          D3DPRESENT_PARAMETERS *, IDirect3DDevice9 **);

static HRESULT WINAPI create_device_from_ex(IDirect3D9Ex *d3d, UINT adapter, D3DDEVTYPE type, HWND focus,
                                            DWORD flags, D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out) {
    record("CreateDevice from 9Ex");
    return ex_create_device(d3d, adapter, type, focus, flags, pp, out);
}

__declspec(dllexport) HRESULT WINAPI Direct3DCreate9Ex(UINT sdk, IDirect3D9Ex **out) {
    record("Direct3DCreate9Ex");
    HRESULT (WINAPI *create)(UINT, IDirect3D9Ex **) = (void *)native_export("Direct3DCreate9Ex");
    HRESULT hr = create ? create(sdk, out) : E_NOINTERFACE;
    if (SUCCEEDED(hr) && *out && (*out)->lpVtbl != &ex_vtable) {
        ex_vtable = *(*out)->lpVtbl;
        ex_create_device = ex_vtable.CreateDevice;
        ex_vtable.CreateDevice = create_device_from_ex;
        (*out)->lpVtbl = &ex_vtable;
    }
    return hr;
}
#endif
