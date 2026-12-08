/* Unity build of the Sh3Fix sources for the tests: every plugin source file in one translation unit, so the tests
   can reach static functions and globals (file-scope names must therefore be unique across the modules). Keep this
   list in step with the .c files in ../Sh3Fix; proxy.c and act.c are left out (the tests never go
   through an entry). */
#include "../Sh3Fix/main.c"
#include "../Sh3Fix/window.c"
#include "../Sh3Fix/focus.c"
#include "../Sh3Fix/device.c"
#include "../Sh3Fix/widescreen.c"
#include "../Sh3Fix/interface.c"
#include "../Sh3Fix/sun.c"
#include "../Sh3Fix/gamesize.c"
#include "../Sh3Fix/loadscreen.c"
#include "../Sh3Fix/loading.c"
#include "../Sh3Fix/dxt.c"
#include "../Sh3Fix/ex.c"
#include "../Sh3Fix/screenshot.c"
#include "../Sh3Fix/trace.c"
