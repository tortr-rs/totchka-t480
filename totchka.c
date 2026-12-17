#define _POSIX_C_SOURCE 200809L
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct Client Client;
struct Client {
    Window win, frame;
    int x, y, w, h, original_border, ignore_unmap;
    int fullscreen, saved_x, saved_y, saved_w, saved_h;
    Client *next;
};

enum Action { NONE, MOVE, RESIZE, LOWER, CLOSE, TERMINAL };
enum { OUTER, INNER, ACTIVE_OUTER, ACTIVE_INNER };

static struct {
    int outer, inner;
    unsigned mod;
    char colors[4][64];
    char terminal[1024];
    char startup[1024];
    enum Action buttons[3], chords[3];
} cfg = {
    2, 3, Mod1Mask,
    { "#170a09", "#5d3938", "#170a09", "#a46a63" },
    "xterm -bg '#170a09' -fg '#eee0d6' -cr '#dbaaa0' -b 24 -fa monospace -fs 11",
    "",
    { MOVE, LOWER, RESIZE }, { TERMINAL, LOWER, CLOSE }
};

static Display *dpy;
static Window root, support;
static GC gc;
static int screen, width, height, startup_error, claiming;
static unsigned numlock;
static unsigned long colors[4];
static Atom protocols, delete_window, take_focus, wm_state;
static Atom active_window, net_state, net_fullscreen, net_close;
static Client *clients, *focused;
static volatile sig_atomic_t running = 1;
static int signal_pipe[2];
static struct {
    Client *client;
    unsigned buttons;
    enum Action action;
    int x, y, w, h, mouse_x, mouse_y, chord;
} drag;

static char *trim(char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
        *--end = '\0';
    return s;
}

static int setting(const char *key, const char *value)
{
    const char *palette[] = { "outer_color", "inner_color",
        "active_outer_color", "active_inner_color" };
    const char *mouse[] = { "button1", "button2", "button3",
        "chord12", "chord13", "chord23" };
    const char *actions[] = { "none", "move", "resize", "lower", "close", "terminal" };

    for (int i = 0; i < 4; i++) {
        if (strcmp(key, palette[i]) == 0) {
            if (!*value || strlen(value) >= sizeof(cfg.colors[i]))
                return 0;
            strcpy(cfg.colors[i], value);
            return 1;
        }
    }
    for (int i = 0; i < 6; i++) {
        if (strcmp(key, mouse[i]) != 0)
            continue;
        for (int j = NONE; j <= TERMINAL; j++) {
            if (strcmp(value, actions[j]) == 0) {
                if (i < 3)
                    cfg.buttons[i] = (enum Action)j;
                else
                    cfg.chords[i - 3] = (enum Action)j;
                return 1;
            }
        }
        return 0;
    }
    if (strcmp(key, "outer_width") == 0 || strcmp(key, "inner_width") == 0) {
        char *end;
        long n = strtol(value, &end, 10);
        if (end == value || *end || n < 0 || n > 32)
            return 0;
        if (key[0] == 'o')
            cfg.outer = (int)n;
        else
            cfg.inner = (int)n;
        return 1;
    }
    if (strcmp(key, "modifier") == 0) {
        if (strcmp(value, "Alt") == 0)
            cfg.mod = Mod1Mask;
        else if (strcmp(value, "Mouse") == 0)
            cfg.mod = 0;
        else if (strcmp(value, "Super") == 0)
            cfg.mod = Mod4Mask;
        else
            return 0;
        return 1;
    }
    if (strcmp(key, "terminal") == 0 || strcmp(key, "startup") == 0) {
        if (strlen(value) >= sizeof(cfg.terminal))
            return 0;
        strcpy(key[0] == 't' ? cfg.terminal : cfg.startup, value);
        return 1;
    }
    return 0;
}

static int read_config(const char *path, int required)
{
    FILE *file = fopen(path, "r");
    if (!file) {
        if (!required && errno == ENOENT)
            return 1;
        perror(path);
        return 0;
    }
    char *line = NULL;
    size_t capacity = 0;
    unsigned number = 0;
    int ok = 1;
    while (getline(&line, &capacity, file) >= 0) {
        number++;
        char *key = trim(line);
        if (!*key || *key == '#')
            continue;
        char *value = strchr(key, '=');
        if (value) {
            *value++ = '\0';
            if (setting(trim(key), trim(value)))
                continue;
        }
        fprintf(stderr, "%s:%u: invalid setting: %s\n", path, number, key);
        ok = 0;
    }
    if (ferror(file)) {
        perror(path);
        ok = 0;
    }
    free(line);
    fclose(file);
    return ok;
}

static void spawn(const char *command)
{
    if (!*command)
        return;
    pid_t pid = fork();
    if (pid < 0)
        perror("fork");
    if (pid == 0) {
        close(ConnectionNumber(dpy));
        close(signal_pipe[0]);
        close(signal_pipe[1]);
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
}

static int xerror(Display *display, XErrorEvent *event)
{
    if (claiming && event->error_code == BadAccess)
        startup_error = 1;
    else if (event->error_code != BadWindow && event->error_code != BadMatch) {
        char message[128];
        XGetErrorText(display, event->error_code, message, sizeof(message));
        fprintf(stderr, "totchka: %s (request %u)\n", message, event->request_code);
    }
    return 0;
}

static Client *find(Window win)
{
    for (Client *c = clients; c; c = c->next)
        if (c->win == win || c->frame == win)
            return c;
    return NULL;
}

static int border(Client *c)
{
    return c->fullscreen ? 0 : cfg.outer + cfg.inner;
}

static void paint(Client *c)
{
    int b = border(c);
    int index = c == focused ? ACTIVE_OUTER : OUTER;
    if (!b)
        return;
    XSetForeground(dpy, gc, colors[index]);
    XFillRectangle(dpy, c->frame, gc, 0, 0, c->w + 2*b, c->h + 2*b);
    XSetForeground(dpy, gc, colors[index + 1]);
    XFillRectangle(dpy, c->frame, gc, cfg.outer, cfg.outer,
        c->w + 2*cfg.inner, c->h + 2*cfg.inner);
}

static void geometry(Client *c)
{
    int b = border(c);
    XMoveResizeWindow(dpy, c->frame, c->x - b, c->y - b, c->w + 2*b, c->h + 2*b);
    XMoveResizeWindow(dpy, c->win, b, b, c->w, c->h);
    XEvent event = {0};
    event.xconfigure.type = ConfigureNotify;
    event.xconfigure.display = dpy;
    event.xconfigure.event = event.xconfigure.window = c->win;
    event.xconfigure.x = c->x;
    event.xconfigure.y = c->y;
    event.xconfigure.width = c->w;
    event.xconfigure.height = c->h;
    XSendEvent(dpy, c->win, False, StructureNotifyMask, &event);
    paint(c);
}

static int protocol(Client *c, Atom atom, Time time)
{
    Atom *atoms;
    int n, found = 0;
    if (XGetWMProtocols(dpy, c->win, &atoms, &n)) {
        for (int i = 0; i < n; i++)
            if (atoms[i] == atom)
                found = 1;
        XFree(atoms);
    }
    if (found) {
        XEvent event = {0};
        event.xclient.type = ClientMessage;
        event.xclient.window = c->win;
        event.xclient.message_type = protocols;
        event.xclient.format = 32;
        event.xclient.data.l[0] = (long)atom;
        event.xclient.data.l[1] = (long)time;
        XSendEvent(dpy, c->win, False, NoEventMask, &event);
    }
    return found;
}

static void focus(Client *c, Time time)
{
    Client *old = focused;
    if (old == c)
        return;
    focused = c;
    if (old)
        paint(old);
    if (c) {
        XWMHints *hints = XGetWMHints(dpy, c->win);
        if (!hints || !(hints->flags & InputHint) || hints->input)
            XSetInputFocus(dpy, c->win, RevertToPointerRoot, time);
        if (hints)
            XFree(hints);
        protocol(c, take_focus, time);
        paint(c);
    } else {
        XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, time);
    }
    Window win = c ? c->win : None;
    XChangeProperty(dpy, root, active_window, XA_WINDOW, 32, PropModeReplace,
        (unsigned char *)&win, 1);
}

static void fullscreen(Client *c, int enabled)
{
    if (c->fullscreen == enabled)
        return;
    c->fullscreen = enabled;
    if (enabled) {
        c->saved_x = c->x;
        c->saved_y = c->y;
        c->saved_w = c->w;
        c->saved_h = c->h;
        c->x = c->y = 0;
        c->w = width;
        c->h = height;
        XRaiseWindow(dpy, c->frame);
        XChangeProperty(dpy, c->win, net_state, XA_ATOM, 32, PropModeReplace,
            (unsigned char *)&net_fullscreen, 1);
    } else {
        c->x = c->saved_x;
        c->y = c->saved_y;
        c->w = c->saved_w;
        c->h = c->saved_h;
        XDeleteProperty(dpy, c->win, net_state);
    }
    geometry(c);
}

/* Mouse-only controls begin on the exposed frame or bare desktop. */
static long mouse_events(void)
{
    return cfg.mod ? 0 : ButtonPressMask | ButtonReleaseMask | ButtonMotionMask;
}

static void manage(Window win, XWindowAttributes *attr)
{
    static unsigned cascade;
    Client *c = calloc(1, sizeof(*c));
    if (!c) {
        perror("calloc");
        XMapWindow(dpy, win);
        return;
    }
    c->win = win;
    c->original_border = attr->border_width;
    c->x = attr->x + attr->border_width;
    c->y = attr->y + attr->border_width;
    c->w = attr->width;
    c->h = attr->height;
    int b = border(c);
    XSizeHints hints;
    long supplied;
    if (attr->map_state == IsUnmapped &&
        !(XGetWMNormalHints(dpy, win, &hints, &supplied) &&
          (hints.flags & (USPosition | PPosition)))) {
        Window transient;
        Client *parent = NULL;
        if (XGetTransientForHint(dpy, win, &transient))
            parent = find(transient);
        if (parent) {
            c->x = parent->x + (parent->w - c->w)/2;
            c->y = parent->y + (parent->h - c->h)/2;
        } else {
            c->x = 24 + (int)(cascade % 9) * 30;
            c->y = 24 + (int)(cascade % 9) * 30;
            cascade++;
        }
        if (c->x + c->w + b > width)
            c->x = width - c->w - b;
        if (c->y + c->h + b > height)
            c->y = height - c->h - b;
        if (c->x < b)
            c->x = b;
        if (c->y < b)
            c->y = b;
    }
    c->frame = XCreateSimpleWindow(dpy, root, c->x-b, c->y-b,
        c->w+2*b, c->h+2*b, 0, 0, colors[OUTER]);
    XSelectInput(dpy, c->frame, mouse_events() | ExposureMask | EnterWindowMask |
        SubstructureRedirectMask | SubstructureNotifyMask);
    XAddToSaveSet(dpy, win);
    XSetWindowBorderWidth(dpy, win, 0);
    c->ignore_unmap = attr->map_state != IsUnmapped;
    XReparentWindow(dpy, win, c->frame, b, b);
    c->next = clients;
    clients = c;
    long state[] = { NormalState, None };
    XChangeProperty(dpy, win, wm_state, wm_state, 32, PropModeReplace,
        (unsigned char *)state, 2);
    XMapWindow(dpy, win);
    XMapRaised(dpy, c->frame);
    geometry(c);
    focus(c, CurrentTime);
}

static void unmanage(Client *c, int destroyed, int exiting)
{
    Client **link = &clients;
    while (*link != c)
        link = &(*link)->next;
    *link = c->next;
    if (drag.client == c)
        drag.client = NULL;
    if (focused == c) {
        focused = NULL;
        if (clients && !exiting)
            focus(clients, CurrentTime);
        else {
            XDeleteProperty(dpy, root, active_window);
            XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
        }
    }
    if (!destroyed) {
        XReparentWindow(dpy, c->win, root,
            c->x - c->original_border, c->y - c->original_border);
        XSetWindowBorderWidth(dpy, c->win, c->original_border);
        XRemoveFromSaveSet(dpy, c->win);
        XDeleteProperty(dpy, c->win, wm_state);
        XDeleteProperty(dpy, c->win, net_state);
        if (exiting)
            XMapWindow(dpy, c->win);
    }
    XDestroyWindow(dpy, c->frame);
    free(c);
}

static void configure(XConfigureRequestEvent *event)
{
    Client *c = find(event->window);
    XWindowChanges change = {
        .x = event->x, .y = event->y, .width = event->width, .height = event->height,
        .border_width = event->border_width, .sibling = event->above,
        .stack_mode = event->detail
    };
    if (!c) {
        XConfigureWindow(dpy, event->window, event->value_mask, &change);
        return;
    }
    if (!c->fullscreen) {
        if (event->value_mask & CWX)
            c->x = event->x;
        if (event->value_mask & CWY)
            c->y = event->y;
        if (event->value_mask & CWWidth)
            c->w = event->width;
        if (event->value_mask & CWHeight)
            c->h = event->height;
    }
    if (event->value_mask & CWStackMode) {
        Client *sibling = find(event->above);
        if ((event->value_mask & CWSibling) && sibling && sibling != c) {
            change.sibling = sibling->frame;
            XConfigureWindow(dpy, c->frame, CWStackMode | CWSibling, &change);
        } else {
            XConfigureWindow(dpy, c->frame, CWStackMode, &change);
        }
    }
    geometry(c);
}

static void close_client(Client *c, Time time)
{
    if (c && !protocol(c, delete_window, time))
        XBell(dpy, 0);
}

static void click(XButtonEvent *event)
{
    if (event->button < Button1 || event->button > Button3)
        return;
    unsigned bit = 1U << (event->button - Button1);
    if (!drag.buttons) {
        if (!cfg.mod && event->subwindow != None)
            return;
        drag.client = find(cfg.mod ? event->subwindow : event->window);
        drag.mouse_x = event->x_root;
        drag.mouse_y = event->y_root;
        drag.action = cfg.buttons[event->button - Button1];
        drag.chord = 0;
        if (drag.client) {
            focus(drag.client, event->time);
            if (drag.action == MOVE || drag.action == RESIZE)
                XRaiseWindow(dpy, drag.client->frame);
            drag.x = drag.client->x;
            drag.y = drag.client->y;
            drag.w = drag.client->w;
            drag.h = drag.client->h;
        }
    }
    drag.buttons |= bit;
    if (!drag.chord) {
        switch (drag.buttons) {
        case 3: drag.action = cfg.chords[0]; drag.chord = 1; break;
        case 5: drag.action = cfg.chords[1]; drag.chord = 1; break;
        case 6: drag.action = cfg.chords[2]; drag.chord = 1; break;
        }
    }
}

static void release(XButtonEvent *event)
{
    if (event->button < Button1 || event->button > Button3 || !drag.buttons)
        return;
    drag.buttons &= ~(1U << (event->button - Button1));
    if (drag.buttons)
        return;
    Client *c = drag.client;
    switch (drag.action) {
    case LOWER:
        if (c)
            XLowerWindow(dpy, c->frame);
        break;
    case CLOSE:
        close_client(c, event->time);
        break;
    case TERMINAL:
        spawn(cfg.terminal);
        break;
    default:
        break;
    }
    drag.client = NULL;
}

static int fit_size(int value, int min, int max, int base, int step)
{
    if (value > max)
        value = max;
    if (step > 0 && value >= base)
        value -= (value - base) % step;
    if (value < min)
        value = min;
    return value;
}

static void motion(XMotionEvent *event)
{
    Client *c = drag.client;
    if (!c || !drag.buttons || c->fullscreen)
        return;
    int dx = event->x_root - drag.mouse_x;
    int dy = event->y_root - drag.mouse_y;
    if (drag.action == MOVE) {
        c->x = drag.x + dx;
        c->y = drag.y + dy;
    } else if (drag.action == RESIZE) {
        XSizeHints hints = {0};
        long supplied;
        XGetWMNormalHints(dpy, c->win, &hints, &supplied);
        int minw = hints.flags & PMinSize ? hints.min_width : 32;
        int minh = hints.flags & PMinSize ? hints.min_height : 24;
        int maxw = hints.flags & PMaxSize ? hints.max_width : 32000;
        int maxh = hints.flags & PMaxSize ? hints.max_height : 32000;
        int basew = hints.flags & PBaseSize ? hints.base_width : minw;
        int baseh = hints.flags & PBaseSize ? hints.base_height : minh;
        int incw = hints.flags & PResizeInc ? hints.width_inc : 1;
        int inch = hints.flags & PResizeInc ? hints.height_inc : 1;
        c->w = fit_size(drag.w + dx, minw > 0 ? minw : 1, maxw, basew, incw);
        c->h = fit_size(drag.h + dy, minh > 0 ? minh : 1, maxh, baseh, inch);
    } else {
        return;
    }
    geometry(c);
}

static void grab_inputs(void)
{
    XUngrabKey(dpy, AnyKey, AnyModifier, root);
    XUngrabButton(dpy, AnyButton, AnyModifier, root);
    if (!cfg.mod)
        return;
    XModifierKeymap *map = XGetModifierMapping(dpy);
    KeyCode num = XKeysymToKeycode(dpy, XK_Num_Lock);
    numlock = 0;
    if (map) {
        for (int i = 0; num && i < 8 * map->max_keypermod; i++)
            if (map->modifiermap[i] == num)
                numlock |= 1U << (i / map->max_keypermod);
        XFreeModifiermap(map);
    }
    unsigned locks[] = { 0, LockMask, numlock, LockMask | numlock };
    KeySym keys[] = { XK_Return, XK_F4, XK_F11, XK_q };
    for (int i = 0; i < 4; i++) {
        unsigned mod = cfg.mod | locks[i];
        for (unsigned button = Button1; button <= Button3; button++)
            XGrabButton(dpy, button, mod, root, False,
                ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                GrabModeAsync, GrabModeAsync, None, None);
        for (int k = 0; k < 4; k++) {
            KeyCode key = XKeysymToKeycode(dpy, keys[k]);
            if (key)
                XGrabKey(dpy, key, mod | (k == 3 ? ShiftMask : 0),
                    root, False, GrabModeAsync, GrabModeAsync);
        }
    }
}

static void dispatch(XEvent *event)
{
    Client *c = find(event->xany.window);
    switch (event->type) {
    case MapRequest: {
        Window win = event->xmaprequest.window;
        XWindowAttributes attr;
        if (!find(win) && XGetWindowAttributes(dpy, win, &attr)) {
            if (attr.override_redirect || attr.class == InputOnly)
                XMapWindow(dpy, win);
            else
                manage(win, &attr);
        }
        break;
    }
    case ConfigureRequest:
        configure(&event->xconfigurerequest);
        break;
    case ConfigureNotify:
        if (event->xconfigure.window == root) {
            width = event->xconfigure.width;
            height = event->xconfigure.height;
            for (Client *p = clients; p; p = p->next)
                if (p->fullscreen) {
                    p->w = width;
                    p->h = height;
                    geometry(p);
                }
        }
        break;
    case UnmapNotify:
        c = find(event->xunmap.window);
        if (c && c->win == event->xunmap.window &&
            (event->xunmap.event == root || event->xunmap.event == c->frame)) {
            if (c->ignore_unmap && !event->xunmap.send_event)
                c->ignore_unmap--;
            else
                unmanage(c, 0, 0);
        }
        break;
    case DestroyNotify:
        c = find(event->xdestroywindow.window);
        if (c && c->win == event->xdestroywindow.window)
            unmanage(c, 1, 0);
        break;
    case Expose:
        if (c && event->xexpose.count == 0)
            paint(c);
        break;
    case EnterNotify:
        if (c && event->xcrossing.mode == NotifyNormal &&
            event->xcrossing.detail != NotifyInferior)
            focus(c, event->xcrossing.time);
        break;
    case ButtonPress: click(&event->xbutton); break;
    case ButtonRelease: release(&event->xbutton); break;
    case MotionNotify: motion(&event->xmotion); break;
    case MappingNotify:
        XRefreshKeyboardMapping(&event->xmapping);
        grab_inputs();
        break;
    case KeyPress: {
        KeySym key = XLookupKeysym(&event->xkey, 0);
        if (key == XK_Return)
            spawn(cfg.terminal);
        else if (key == XK_F4)
            close_client(focused, event->xkey.time);
        else if (key == XK_F11 && focused)
            fullscreen(focused, !focused->fullscreen);
        else if (key == XK_q)
            running = 0;
        break;
    }
    case ClientMessage: {
        XClientMessageEvent *message = &event->xclient;
        if (!c || message->format != 32)
            break;
        if (message->message_type == net_state &&
            ((Atom)message->data.l[1] == net_fullscreen ||
             (Atom)message->data.l[2] == net_fullscreen)) {
            long op = message->data.l[0];
            if (op >= 0 && op <= 2)
                fullscreen(c, op == 2 ? !c->fullscreen : (int)op);
        } else if (message->message_type == active_window) {
            XRaiseWindow(dpy, c->frame);
            focus(c, CurrentTime);
        } else if (message->message_type == net_close) {
            close_client(c, (Time)message->data.l[0]);
        }
        break;
    }
    }
}

static void stop(int sig)
{
    (void)sig;
    int saved_errno = errno;
    running = 0;
    if (write(signal_pipe[1], "", 1) < 0) {
        /* The flag also covers a full pipe. */
    }
    errno = saved_errno;
}

static void advertise(void)
{
    Atom check = XInternAtom(dpy, "_NET_SUPPORTING_WM_CHECK", False);
    Atom supported = XInternAtom(dpy, "_NET_SUPPORTED", False);
    Atom name = XInternAtom(dpy, "_NET_WM_NAME", False);
    Atom utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    Atom atoms[] = { check, name, active_window, net_state, net_fullscreen, net_close };
    support = XCreateSimpleWindow(dpy, root, 0, 0, 1, 1, 0, 0, 0);
    XChangeProperty(dpy, root, check, XA_WINDOW, 32, PropModeReplace,
        (unsigned char *)&support, 1);
    XChangeProperty(dpy, support, check, XA_WINDOW, 32, PropModeReplace,
        (unsigned char *)&support, 1);
    XChangeProperty(dpy, support, name, utf8, 8, PropModeReplace,
        (const unsigned char *)"totchka", 5);
    XChangeProperty(dpy, root, supported, XA_ATOM, 32, PropModeReplace,
        (unsigned char *)atoms, sizeof(atoms)/sizeof(atoms[0]));
}

int main(int argc, char **argv)
{
    const char *path = NULL;
    int validate = 0;
    int opt;
    while ((opt = getopt(argc, argv, "c:nh")) != -1) {
        if (opt == 'c')
            path = optarg;
        else if (opt == 'n')
            validate = 1;
        else {
            fprintf(opt == 'h' ? stdout : stderr, "usage: totchka [-n] [-c config]\n");
            return opt == 'h' ? 0 : 2;
        }
    }
    if (optind != argc) {
        fprintf(stderr, "usage: totchka [-n] [-c config]\n");
        return 2;
    }
    char default_path[4096];
    const char *config_home = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (path) {
        if (!read_config(path, 1))
            return 1;
    } else if ((config_home && *config_home) || (home && *home)) {
        int n = config_home && *config_home ?
            snprintf(default_path, sizeof(default_path), "%s/totchka/config", config_home) :
            snprintf(default_path, sizeof(default_path), "%s/.config/totchka/config", home);
        if (n < 0 || (size_t)n >= sizeof(default_path)) {
            fprintf(stderr, "totchka: config path is too long\n");
            return 1;
        }
        if (!read_config(default_path, 0))
            return 1;
    }
    if (validate)
        return 0;

    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "totchka: cannot open X display\n");
        return 1;
    }
    screen = DefaultScreen(dpy);
    root = RootWindow(dpy, screen);
    width = DisplayWidth(dpy, screen);
    height = DisplayHeight(dpy, screen);
    XSetErrorHandler(xerror);
    claiming = 1;
    XSelectInput(dpy, root, mouse_events() | SubstructureRedirectMask | SubstructureNotifyMask |
        StructureNotifyMask);
    XSync(dpy, False);
    claiming = 0;
    if (startup_error) {
        fprintf(stderr, "totchka: another window manager owns this display\n");
        XCloseDisplay(dpy);
        return 1;
    }

    if (pipe(signal_pipe) < 0 || fcntl(signal_pipe[1], F_SETFL, O_NONBLOCK) < 0) {
        perror("totchka: signal pipe");
        return 1;
    }
    struct sigaction handler = {0};
    sigemptyset(&handler.sa_mask);
    handler.sa_handler = stop;
    sigaction(SIGINT, &handler, NULL);
    sigaction(SIGTERM, &handler, NULL);
    handler.sa_handler = SIG_IGN;
    handler.sa_flags = SA_NOCLDWAIT;
    sigaction(SIGCHLD, &handler, NULL);

    for (int i = 0; i < 4; i++) {
        XColor exact, color;
        if (!XAllocNamedColor(dpy, DefaultColormap(dpy, screen), cfg.colors[i], &color, &exact)) {
            fprintf(stderr, "totchka: invalid or unavailable color: %s\n", cfg.colors[i]);
            XCloseDisplay(dpy);
            return 1;
        }
        colors[i] = color.pixel;
    }
    gc = XCreateGC(dpy, root, 0, NULL);
    protocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
    delete_window = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    take_focus = XInternAtom(dpy, "WM_TAKE_FOCUS", False);
    wm_state = XInternAtom(dpy, "WM_STATE", False);
    active_window = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
    net_state = XInternAtom(dpy, "_NET_WM_STATE", False);
    net_fullscreen = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);
    net_close = XInternAtom(dpy, "_NET_CLOSE_WINDOW", False);
    advertise();
    grab_inputs();

    Window parent, dummy, *windows;
    unsigned count;
    XGrabServer(dpy);
    if (XQueryTree(dpy, root, &dummy, &parent, &windows, &count)) {
        for (unsigned i = 0; i < count; i++) {
            XWindowAttributes attr;
            if (XGetWindowAttributes(dpy, windows[i], &attr) && !attr.override_redirect &&
                attr.class == InputOutput && attr.map_state == IsViewable)
                manage(windows[i], &attr);
        }
        if (windows)
            XFree(windows);
    }
    XUngrabServer(dpy);
    spawn(cfg.startup);
    struct pollfd fds[] = {
        { ConnectionNumber(dpy), POLLIN, 0 }, { signal_pipe[0], POLLIN, 0 }
    };
    while (running) {
        if (XPending(dpy)) {
            XEvent event;
            XNextEvent(dpy, &event);
            dispatch(&event);
        } else if (poll(fds, 2, -1) < 0 && errno != EINTR) {
            perror("totchka: poll");
            break;
        }
    }
    while (clients) {
        if (clients->fullscreen)
            fullscreen(clients, 0);
        unmanage(clients, 0, 1);
    }
    XDeleteProperty(dpy, root, XInternAtom(dpy, "_NET_SUPPORTING_WM_CHECK", False));
    XDeleteProperty(dpy, root, XInternAtom(dpy, "_NET_SUPPORTED", False));
    XDeleteProperty(dpy, root, active_window);
    XCloseDisplay(dpy);
    return 0;
}
