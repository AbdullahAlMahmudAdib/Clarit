// Minimal X11 test window for Phase 5 screen-capture fallback tests.
// Creates a normal top-level window whose WM_CLASS matches "chrome",
// titles it (WM_NAME + _NET_WM_NAME), and paints a moving colour pattern
// inside a configurable video box.
// Usage: x11_test_window TITLE X Y W H BOX_X BOX_Y BOX_W BOX_H
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char **argv) {
    if (argc < 10) {
        fprintf(stderr, "usage: %s TITLE X Y W H BOX_X BOX_Y BOX_W BOX_H\n", argv[0]);
        return 2;
    }
    const char *title = argv[1];
    int x = atoi(argv[2]), y = atoi(argv[3]), w = atoi(argv[4]), h = atoi(argv[5]);
    int bx = atoi(argv[6]), by = atoi(argv[7]), bw = atoi(argv[8]), bh = atoi(argv[9]);

    Display *d = XOpenDisplay(NULL);
    if (!d) { fprintf(stderr, "no X display\n"); return 1; }
    int screen = DefaultScreen(d);
    Window root = RootWindow(d, screen);
    Window win = XCreateSimpleWindow(d, root, x, y, w, h, 0, 0, 0);
    XStoreName(d, win, title);
    Atom netName = XInternAtom(d, "_NET_WM_NAME", False);
    Atom utf8 = XInternAtom(d, "UTF8_STRING", False);
    XChangeProperty(d, win, netName, utf8, 8, PropModeReplace,
                    (const unsigned char *)title, (int)strlen(title));

    XClassHint hint;
    hint.res_name = strdup("chrome");
    hint.res_class = strdup("Chrome");
    XSetClassHint(d, win, &hint);

    XSelectInput(d, win, ExposureMask | StructureNotifyMask);
    XMapWindow(d, win);
    XSync(d, False);

    XImage *img = XCreateImage(d, DefaultVisual(d, screen),
                               (unsigned)DefaultDepth(d, screen), ZPixmap, 0, NULL,
                               (unsigned)w, (unsigned)h, 32, 0);
    if (!img) { fprintf(stderr, "XCreateImage failed\n"); return 1; }
    img->data = calloc((size_t)img->bytes_per_line * h, 1);
    if (!img->data) { fprintf(stderr, "calloc failed\n"); return 1; }

    printf("WINDOW=0x%lx\n", (unsigned long)win);
    fflush(stdout);

    double t0 = now_sec();
    int mapped = 0;
    for (;;) {
        while (XPending(d)) {
            XEvent ev;
            XNextEvent(d, &ev);
            if (ev.type == MapNotify) mapped = 1;
        }
        if (mapped) {
            double t = now_sec() - t0;
            for (int yy = 0; yy < h; ++yy) {
                uint8_t *row = (uint8_t *)img->data + (size_t)yy * img->bytes_per_line;
                for (int xx = 0; xx < w; ++xx) {
                    uint8_t r, g, b;
                    if (xx >= bx && xx < bx + bw && yy >= by && yy < by + bh) {
                        double u = (double)(xx - bx) / (double)bw;
                        double v = (double)(yy - by) / (double)bh;
                        r = (uint8_t)(40 + 180 * u);
                        g = (uint8_t)(30 + 180 * v);
                        b = (uint8_t)(60 + 120 * (0.5 + 0.5 * sin(t * 6.0 + u * 6.0)));
                    } else {
                        r = 24; g = 24; b = 28;
                    }
                    row[xx * 4 + 0] = b;
                    row[xx * 4 + 1] = g;
                    row[xx * 4 + 2] = r;
                    row[xx * 4 + 3] = 255;
                }
            }
            XPutImage(d, win, DefaultGC(d, screen), img, 0, 0, 0, 0,
                      (unsigned)w, (unsigned)h);
            XFlush(d);
        }
        usleep(33000);
    }
    return 0;
}
