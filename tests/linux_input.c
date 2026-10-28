// Drives the Linux skin's window with synthetic X events (#90), for the linux_smoke suite's input
// cases: what a user's keyboard, mouse and clipboard would send. XTest would inject real device
// events, but its client library (libxtst-dev) is not installed here; XSendEvent reaches the
// same handlers, since the skin does not reject synthetic events.
//   linux_input WINDOW key NAME [ctrl] [shift] [alt]   a key by keysym name (Return, l, F6...)
//   linux_input WINDOW type TEXT                       printable ASCII, a key per character
//   linux_input WINDOW click X Y                       button 1 press + release, device px
//   linux_input WINDOW wheel up|down COUNT             button 4/5 clicks
//   linux_input WINDOW clicks X Y COUNT [shift]        COUNT button 1 clicks 50 ms apart in event time
//                                                      (a double or triple click), device px
//   linux_input WINDOW drag X1 Y1 X2 Y2 [STEPS]        button 1 down at X1 Y1, motion to X2 Y2, up
//   linux_input WINDOW clipboard-get                   prints the CLIPBOARD text the window owns
//   linux_input WINDOW clipboard-set TEXT SECONDS      owns CLIPBOARD with TEXT, serving requests
//   linux_input WINDOW close                           WM_DELETE_WINDOW, as a window manager's close
//   linux_input WINDOW drag-resize FROM TO STEPS MS    resizes the window FROM -> TO -> FROM px wide in
//                                                      2 x STEPS steps, MS apart, as a drag would (#128)
// WINDOW is the id the skin prints with --trace ("window 0x...").
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

static Display *display;
static Window target;

static void send_key(KeySym keysym, unsigned int state)
{
    KeyCode keycode = XKeysymToKeycode(display, keysym);
    if (keycode == 0) {
        fprintf(stderr, "linux_input: no keycode for keysym 0x%lx\n", keysym);
        exit(1);
    }
    // A character on the key's second level needs Shift.
    if (XkbKeycodeToKeysym(display, keycode, 0, 0) != keysym && XkbKeycodeToKeysym(display, keycode, 0, 1) == keysym)
        state |= ShiftMask;
    XEvent event;
    memset(&event, 0, sizeof event);
    event.xkey.type = KeyPress;
    event.xkey.display = display;
    event.xkey.window = target;
    event.xkey.root = DefaultRootWindow(display);
    event.xkey.subwindow = None;
    event.xkey.time = CurrentTime;
    event.xkey.x = 1;
    event.xkey.y = 1;
    event.xkey.x_root = 1;
    event.xkey.y_root = 1;
    event.xkey.state = state;
    event.xkey.keycode = keycode;
    event.xkey.same_screen = True;
    XSendEvent(display, target, True, KeyPressMask, &event);
    event.xkey.type = KeyRelease;
    XSendEvent(display, target, True, KeyReleaseMask, &event);
}

// Button 1 down, moves, up with event times: what a drag or a multi-click sends (the skin tells
// a double click by time, and ignores CurrentTime for it).
static void send_pointer(int type, int x, int y, Time time, unsigned int state)
{
    XEvent event;
    memset(&event, 0, sizeof event);
    event.type = type;
    if (type == MotionNotify) {
        event.xmotion.display = display;
        event.xmotion.window = target;
        event.xmotion.root = DefaultRootWindow(display);
        event.xmotion.time = time;
        event.xmotion.x = x;
        event.xmotion.y = y;
        event.xmotion.x_root = x;
        event.xmotion.y_root = y;
        event.xmotion.state = state | Button1Mask;
        event.xmotion.same_screen = True;
        XSendEvent(display, target, True, PointerMotionMask, &event);
        return;
    }
    event.xbutton.display = display;
    event.xbutton.window = target;
    event.xbutton.root = DefaultRootWindow(display);
    event.xbutton.time = time;
    event.xbutton.x = x;
    event.xbutton.y = y;
    event.xbutton.x_root = x;
    event.xbutton.y_root = y;
    event.xbutton.button = 1;
    event.xbutton.state = state | (type == ButtonRelease ? Button1Mask : 0);
    event.xbutton.same_screen = True;
    XSendEvent(display, target, True, type == ButtonPress ? ButtonPressMask : ButtonReleaseMask, &event);
}

static void send_button(unsigned int button, int x, int y)
{
    XEvent event;
    memset(&event, 0, sizeof event);
    event.xbutton.type = ButtonPress;
    event.xbutton.display = display;
    event.xbutton.window = target;
    event.xbutton.root = DefaultRootWindow(display);
    event.xbutton.time = CurrentTime;
    event.xbutton.x = x;
    event.xbutton.y = y;
    event.xbutton.x_root = x;
    event.xbutton.y_root = y;
    event.xbutton.button = button;
    event.xbutton.same_screen = True;
    XSendEvent(display, target, True, ButtonPressMask, &event);
    event.xbutton.type = ButtonRelease;
    event.xbutton.state = button == 1 ? Button1Mask : 0;
    XSendEvent(display, target, True, ButtonReleaseMask, &event);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: linux_input WINDOW key|type|click|wheel|clipboard-get|clipboard-set ...\n");
        return 2;
    }
    display = XOpenDisplay(NULL);
    if (!display) {
        fprintf(stderr, "linux_input: cannot open display\n");
        return 1;
    }
    target = (Window)strtoul(argv[1], NULL, 0);
    const char *command = argv[2];
    if (strcmp(command, "key") == 0 && argc >= 4) {
        unsigned int state = 0;
        for (int index = 4; index < argc; index++) {
            if (strcmp(argv[index], "ctrl") == 0)
                state |= ControlMask;
            else if (strcmp(argv[index], "shift") == 0)
                state |= ShiftMask;
            else if (strcmp(argv[index], "alt") == 0)
                state |= Mod1Mask;
        }
        KeySym keysym = XStringToKeysym(argv[3]);
        if (keysym == NoSymbol) {
            fprintf(stderr, "linux_input: unknown key %s\n", argv[3]);
            return 1;
        }
        send_key(keysym, state);
    } else if (strcmp(command, "type") == 0 && argc == 4) {
        for (const char *at = argv[3]; *at; at++) {
            if (*at < 0x20 || *at > 0x7E) {
                fprintf(stderr, "linux_input: type takes printable ASCII\n");
                return 1;
            }
            send_key((KeySym)(unsigned char)*at, 0);
        }
    } else if (strcmp(command, "click") == 0 && argc == 5) {
        send_button(1, atoi(argv[3]), atoi(argv[4]));
    } else if (strcmp(command, "clicks") == 0 && (argc == 6 || argc == 7)) {
        int x = atoi(argv[3]);
        int y = atoi(argv[4]);
        int count = atoi(argv[5]);
        unsigned int state = argc == 7 && strcmp(argv[6], "shift") == 0 ? ShiftMask : 0;
        Time time = 100000;
        for (int index = 0; index < count; index++) {
            send_pointer(ButtonPress, x, y, time, state);
            send_pointer(ButtonRelease, x, y, time + 10, state);
            time += 50;
        }
    } else if (strcmp(command, "drag") == 0 && (argc == 7 || argc == 8)) {
        int x1 = atoi(argv[3]);
        int y1 = atoi(argv[4]);
        int x2 = atoi(argv[5]);
        int y2 = atoi(argv[6]);
        int steps = argc == 8 ? atoi(argv[7]) : 8;
        if (steps < 1)
            steps = 1;
        Time time = 200000;
        send_pointer(ButtonPress, x1, y1, time, 0);
        for (int step = 1; step <= steps; step++) {
            time += 16;
            send_pointer(MotionNotify, x1 + (x2 - x1) * step / steps, y1 + (y2 - y1) * step / steps, time, 0);
        }
        send_pointer(ButtonRelease, x2, y2, time + 16, 0);
    } else if (strcmp(command, "wheel") == 0 && argc == 5) {
        int count = atoi(argv[4]);
        for (int index = 0; index < count; index++)
            send_button(strcmp(argv[3], "up") == 0 ? 4 : 5, 100, 300);
    } else if (strcmp(command, "drag-resize") == 0 && argc == 7) {
        // No window manager runs under Xvfb: XResizeWindow takes effect at once and the skin
        // gets one ConfigureNotify per call, the stream a drag hands a real window.
        int from = atoi(argv[3]);
        int to = atoi(argv[4]);
        int steps = atoi(argv[5]);
        int pause_ms = atoi(argv[6]);
        XWindowAttributes attributes;
        XGetWindowAttributes(display, target, &attributes);
        for (int step = 1; step <= 2 * steps; step++) {
            int rise = step <= steps ? step : 2 * steps - step;
            int width = from + (to - from) * rise / steps;
            XResizeWindow(display, target, (unsigned int)width, (unsigned int)attributes.height);
            XFlush(display);
            struct timespec pause = {pause_ms / 1000, (long)(pause_ms % 1000) * 1000000L};
            nanosleep(&pause, NULL);
        }
    } else if (strcmp(command, "close") == 0) {
        XEvent event;
        memset(&event, 0, sizeof event);
        event.xclient.type = ClientMessage;
        event.xclient.window = target;
        event.xclient.message_type = XInternAtom(display, "WM_PROTOCOLS", False);
        event.xclient.format = 32;
        event.xclient.data.l[0] = (long)XInternAtom(display, "WM_DELETE_WINDOW", False);
        event.xclient.data.l[1] = CurrentTime;
        XSendEvent(display, target, False, NoEventMask, &event);
    } else if (strcmp(command, "clipboard-get") == 0 || (strcmp(command, "clipboard-set") == 0 && argc == 5)) {
        Window own = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 1, 1, 0, 0, 0);
        Atom clipboard = XInternAtom(display, "CLIPBOARD", False);
        Atom utf8 = XInternAtom(display, "UTF8_STRING", False);
        Atom property = XInternAtom(display, "LINUX_INPUT", False);
        if (strcmp(command, "clipboard-get") == 0) {
            XConvertSelection(display, clipboard, utf8, property, own, CurrentTime);
            time_t give_up = time(NULL) + 5;
            while (time(NULL) < give_up) {
                XEvent event;
                if (!XPending(display)) {
                    struct timespec pause = {0, 20000000};
                    nanosleep(&pause, NULL);
                    continue;
                }
                XNextEvent(display, &event);
                if (event.type != SelectionNotify)
                    continue;
                if (event.xselection.property == None) {
                    fprintf(stderr, "linux_input: the owner refused UTF8_STRING\n");
                    return 1;
                }
                Atom type;
                int format;
                unsigned long count;
                unsigned long left;
                unsigned char *data = NULL;
                XGetWindowProperty(display, own, property, 0, 1 << 16, True, AnyPropertyType, &type, &format, &count, &left, &data);
                printf("%.*s\n", (int)count, data ? (const char *)data : "");
                return 0;
            }
            fprintf(stderr, "linux_input: no answer from the CLIPBOARD owner\n");
            return 1;
        }
        const char *text = argv[3];
        XSetSelectionOwner(display, clipboard, own, CurrentTime);
        XFlush(display);
        time_t until = time(NULL) + atoi(argv[4]);
        while (time(NULL) < until) {
            if (!XPending(display)) {
                struct timespec pause = {0, 20000000};
                nanosleep(&pause, NULL);
                continue;
            }
            XEvent event;
            XNextEvent(display, &event);
            if (event.type != SelectionRequest)
                continue;
            XSelectionRequestEvent *request = &event.xselectionrequest;
            XSelectionEvent reply;
            memset(&reply, 0, sizeof reply);
            reply.type = SelectionNotify;
            reply.requestor = request->requestor;
            reply.selection = request->selection;
            reply.target = request->target;
            reply.time = request->time;
            reply.property = None;
            if (request->target == utf8) {
                XChangeProperty(display, request->requestor, request->property, utf8, 8, PropModeReplace, (const unsigned char *)text,
                                (int)strlen(text));
                reply.property = request->property;
            }
            XSendEvent(display, request->requestor, False, 0, (XEvent *)&reply);
            XFlush(display);
        }
        return 0;
    } else {
        fprintf(stderr, "linux_input: bad arguments\n");
        return 2;
    }
    XSync(display, False);
    XCloseDisplay(display);
    return 0;
}
