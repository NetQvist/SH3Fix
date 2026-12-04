// proxy.c - the d3d9.dll exports of Sh3Fix.
// As d3d9.dll in the game folder it is loaded by Kernel.dll's static d3d9 import at process start, in place of
// SH3 Enhancer. DllMain (main.c) installs the hooks; this file only provides the export Kernel.dll needs
// (Direct3DCreate9, its only d3d9 import) and forwards it to the system d3d9.dll, or to the runtime named by
// [System] D3D9Dll (e.g. DXVK). With [System] D3D9Ex=1, Kernel.dll gets the runtime's IDirect3D9Ex object instead
// (ex.c), which makes the game's device a 9Ex device.
// The system DLL is loaded on the first call, not in DllMain (loader lock).
#include <windows.h>

void sh3fix_proxy_ready(void);   /* device.c: hooks the runtime's IDirect3D9::CreateDevice */
const char *real_d3d9_path(void); /* main.c */
int ex_wanted(void **stack, void *target);   /* ex.c */
void ex_hook_d3d(void *d3d9ex);   /* device.c */

typedef void *(WINAPI *Create9_t)(UINT);
typedef HRESULT (WINAPI *Create9Ex_t)(UINT, void **);

void *WINAPI Direct3DCreate9(UINT sdk) {   /* exported undecorated through d3d9.def */
    static Create9_t real;
    static Create9Ex_t realEx;
    if (!real) {
        HMODULE sys = LoadLibraryA(real_d3d9_path());
        real = sys ? (Create9_t)(void *)GetProcAddress(sys, "Direct3DCreate9") : NULL;
        realEx = sys ? (Create9Ex_t)(void *)GetProcAddress(sys, "Direct3DCreate9Ex") : NULL;
        if (!real) return NULL;
    }
    sh3fix_proxy_ready();
    /* our return address slot and up: Kernel's call may be a few frames up (sh3diag hooks this export) */
    if (realEx && ex_wanted((void **)__builtin_frame_address(0) + 1, (void *)Direct3DCreate9)) {
        void *ex = NULL;
        if (SUCCEEDED(realEx(sdk, &ex)) && ex) {   /* IDirect3D9Ex derives from IDirect3D9: the caller can use it as one */
            ex_hook_d3d(ex);
            return ex;
        }
    }
    return real(sdk);
}
