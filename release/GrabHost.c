// For the inactive-desktop end-to-end test only. Windows denies desktop
// BitBlt there, so feed a known pattern to the actual selector and pipe.
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "../native/pp_win.h"

static BOOL fixture_blit(HDC dst, int x, int y, int width, int height, HDC src, int sx, int sy, DWORD mode) {
    if (!(mode & CAPTUREBLT)) return BitBlt(dst,x,y,width,height,src,sx,sy,mode);
    RECT bounds = {0,0,width,height};
    SetDCBrushColor(dst,RGB(48,96,164));
    return FillRect(dst,&bounds,GetStockObject(DC_BRUSH)) != 0;
}
#define BitBlt fixture_blit
#include "../native/screenshot.h"
#include "NativeTheme.h"

int main(int argc,char **argv) {
    if (argc!=3 || strcmp(argv[1],"--grab")) return 2;
    return pp_win_grab(atoi(argv[2]),theme,ARRAYSIZE(theme),NULL,0,NULL,0) ? 0 : 1;
}
