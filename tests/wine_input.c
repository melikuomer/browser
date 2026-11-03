// Drives the Windows exe under Wine (#68) with real device events through XTest: Wine ignores
// XSendEvent's synthetic key events, which tests/linux_input.c sends to the Linux skin. libXtst.so.6
// is installed here but not its header, hence the three prototypes. Root-window coordinates;
// without a window manager the Wine window sits where it asked to.
//   cc -O1 tests/wine_input.c /usr/lib/x86_64-linux-gnu/libXtst.so.6 -lX11 -o out/wine_input
//   wine_input list | click X Y | type TEXT | key NAME [ctrl] [shift] [alt] | wheel up|down N | drag X1 Y1 X2 Y2
// list prints the top-level windows (id, geometry, viewable, name): "Browser" is the exe's.
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <X11/keysym.h>
int XTestFakeKeyEvent(Display *, unsigned int, Bool, unsigned long);
int XTestFakeButtonEvent(Display *, unsigned int, Bool, unsigned long);
int XTestFakeMotionEvent(Display *, int, int, int, unsigned long);
static void key(Display *d, KeySym sym, int ctrl, int shift, int alt)
{
    KeyCode code = XKeysymToKeycode(d, sym);
    if (ctrl) XTestFakeKeyEvent(d, XKeysymToKeycode(d, XK_Control_L), True, 0);
    if (shift) XTestFakeKeyEvent(d, XKeysymToKeycode(d, XK_Shift_L), True, 0);
    if (alt) XTestFakeKeyEvent(d, XKeysymToKeycode(d, XK_Alt_L), True, 0);
    XTestFakeKeyEvent(d, code, True, 0);
    XTestFakeKeyEvent(d, code, False, 0);
    if (alt) XTestFakeKeyEvent(d, XKeysymToKeycode(d, XK_Alt_L), False, 0);
    if (shift) XTestFakeKeyEvent(d, XKeysymToKeycode(d, XK_Shift_L), False, 0);
    if (ctrl) XTestFakeKeyEvent(d, XKeysymToKeycode(d, XK_Control_L), False, 0);
    XFlush(d);
    usleep(20000);
}
int main(int argc, char **argv)
{
    Display *d = XOpenDisplay(NULL);
    if (!d || argc < 2) return 1;
    if (!strcmp(argv[1], "list")) {
        Window root_return, parent_return, *children = NULL;
        unsigned int count = 0;
        XQueryTree(d, DefaultRootWindow(d), &root_return, &parent_return, &children, &count);
        for (unsigned int index = 0; index < count; index++) {
            XWindowAttributes attributes;
            XGetWindowAttributes(d, children[index], &attributes);
            char *name = NULL;
            XFetchName(d, children[index], &name);
            printf("0x%lx %dx%d+%d+%d %s %s\n", children[index], attributes.width, attributes.height, attributes.x, attributes.y,
                   attributes.map_state == IsViewable ? "viewable" : "hidden", name ? name : "");
            if (name)
                XFree(name);
        }
    } else if (!strcmp(argv[1], "click") && argc >= 4) {
        XTestFakeMotionEvent(d, -1, atoi(argv[2]), atoi(argv[3]), 0); XFlush(d); usleep(50000);
        XTestFakeButtonEvent(d, 1, True, 0); XFlush(d); usleep(50000);
        XTestFakeButtonEvent(d, 1, False, 0);
    } else if (!strcmp(argv[1], "drag") && argc >= 6) {
        int x1 = atoi(argv[2]), y1 = atoi(argv[3]), x2 = atoi(argv[4]), y2 = atoi(argv[5]);
        XTestFakeMotionEvent(d, -1, x1, y1, 0); XFlush(d); usleep(50000);
        XTestFakeButtonEvent(d, 1, True, 0); XFlush(d);
        for (int i = 1; i <= 8; i++) { usleep(40000); XTestFakeMotionEvent(d, -1, x1 + (x2 - x1) * i / 8, y1 + (y2 - y1) * i / 8, 0); XFlush(d); }
        usleep(50000); XTestFakeButtonEvent(d, 1, False, 0);
    } else if (!strcmp(argv[1], "wheel") && argc >= 4) {
        int button = strcmp(argv[2], "up") == 0 ? 4 : 5;
        for (int i = 0; i < atoi(argv[3]); i++) { XTestFakeButtonEvent(d, button, True, 0); XTestFakeButtonEvent(d, button, False, 0); XFlush(d); usleep(30000); }
    } else if (!strcmp(argv[1], "type") && argc >= 3) {
        for (const char *c = argv[2]; *c; c++) {
            KeySym sym = XStringToKeysym((char[]){*c, 0});
            int shift = 0;
            if (*c == ':') { sym = XK_colon; shift = 1; }
            else if (*c == '/') sym = XK_slash;
            else if (*c == '.') sym = XK_period;
            else if (*c == '-') sym = XK_minus;
            else if (*c == '_') { sym = XK_minus; shift = 1; }
            else if (*c == '?') { sym = XK_slash; shift = 1; }
            else if (*c == '=') sym = XK_equal;
            else if (*c == '&') { sym = XK_7; shift = 1; }
            else if (*c == '>') { sym = XK_period; shift = 1; }
            else if (*c == '(') { sym = XK_9; shift = 1; }
            else if (*c == ')') { sym = XK_0; shift = 1; }
            else if (*c == '"') { sym = XK_apostrophe; shift = 1; }
            else if (*c == ' ') sym = XK_space;
            else if (*c == '+') { sym = XK_equal; shift = 1; }
            else if (*c == '<') { sym = XK_comma; shift = 1; }
            else if (*c >= 'A' && *c <= 'Z') shift = 1;
            key(d, sym, 0, shift, 0);
        }
    } else if (!strcmp(argv[1], "key") && argc >= 3) {
        int ctrl = 0, shift = 0, alt = 0;
        for (int i = 3; i < argc; i++) { ctrl |= !strcmp(argv[i], "ctrl"); shift |= !strcmp(argv[i], "shift"); alt |= !strcmp(argv[i], "alt"); }
        key(d, XStringToKeysym(argv[2]), ctrl, shift, alt);
    }
    XFlush(d);
    XCloseDisplay(d);
    return 0;
}
