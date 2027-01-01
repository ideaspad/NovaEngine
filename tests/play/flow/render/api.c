// Standalone C client of the installed entry points. No HWND or GPU.
#include "surface.h"

_Static_assert(sizeof(NovaSurfaceReceipt) == 64, "receipt layout");
_Static_assert(offsetof(NovaSurfaceReceipt, vendor) == 32, "device fields");
_Static_assert(offsetof(NovaSurfaceReceipt, presented) == 56, "outcomes");

int main(void) {
    NovaSurfaceReceipt receipt = {0};
    receipt.submitted = 1;
    if (ViewClose() || LiveOpen(NULL, 0, 0, NULL, NULL, NULL, 0) != 104 ||
        ViewDraw(NULL, 0, NULL, 0, NULL) != 104 || ViewDraw(NULL, 0, NULL, 0, &receipt) != 207 ||
        receipt.submitted || ViewBlit(NULL, 0, 0, NULL, 0) != 207) {
        return 1;
    }
#ifdef NOVA_SURFACE_PREVIEW
    if (ViewImages(NULL, 0) != 207) {
        return 2;
    }
#endif
    return ViewClose() == 0 ? 0 : 3;
}
