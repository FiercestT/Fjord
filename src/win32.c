#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <imm.h>
#include <wchar.h>
#include "internal.h"

typedef struct {
    HINSTANCE module;
    ATOM atom;
    HANDLE timer;
    DPI_AWARENESS_CONTEXT previous_dpi;
} win_app;

typedef struct {
    HWND hwnd;
    HDC canvas;
    HICON icon;
    WCHAR high;
    bool tracking, live, layered, refresh;
    int show;
} win_window;

static const WCHAR class_name[] = L"Fjord.NativeWindow.1";
static win_window *win(fj_window *w) { return w->platform; }
static bool win_error(const char *fn) { return fj_fail("%s failed (Win32 %lu)", fn, GetLastError()); }

static WCHAR *wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    WCHAR *copy = n ? malloc((size_t)n * sizeof(WCHAR)) : NULL;
    if (!copy || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, copy, n)) {
        free(copy);
        fj_fail("Cannot convert UTF-8 to UTF-16");
        return NULL;
    }
    return copy;
}

static BITMAPINFO bitmap(int width, int height)
{
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    return info;
}

static bool allocate(fj_window *w, fj_slot *slot, size_t bytes)
{
    (void)bytes;
    BITMAPINFO info = bitmap(slot->surface.w, slot->surface.h);
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return win_error("CreateCompatibleDC");
    void *pixels = NULL;
    HBITMAP image = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, NULL, 0);
    if (!image || !pixels || !SelectObject(dc, image)) {
        DeleteDC(dc);
        if (image) DeleteObject(image);
        return win_error("CreateDIBSection");
    }
    win(w)->canvas = dc;
    slot->handle = (uintptr_t)image;
    slot->surface.pixels = pixels;
    return true;
}

static void release(fj_slot *slot)
{
    win_window *p = win(slot->owner);
    DeleteDC(p->canvas);
    p->canvas = NULL;
    DeleteObject((HBITMAP)slot->handle);
}

static bool paint(HDC dc, HDC canvas, fj_rect r)
{
    /* Both DCs use the same top-left origin, even for partial updates. */
    return BitBlt(dc, r.x, r.y, r.w, r.h, canvas, r.x, r.y, SRCCOPY) != 0;
}

/* A borderless client owns every pixel of the HWND. Submit its DIB directly
   to the compositor: a redirected window DC can add a refresh or more on
   mixed-rate desktops. Use one update so disjoint changes appear together. */
static bool present_layer(win_window *p, const fj_surface *s, const fj_damage *d)
{
    SIZE size = {s->w, s->h};
    POINT origin = {0, 0};
    RECT dirty = {0};
    for (unsigned i = 0; i < d->count; ++i) {
        fj_rect r = d->rect[i];
        RECT part = {r.x, r.y, r.x + r.w, r.y + r.h};
        UnionRect(&dirty, &dirty, &part);
    }
    UPDATELAYEREDWINDOWINFO info = {
        .cbSize = sizeof(info), .psize = &size, .hdcSrc = p->canvas, .pptSrc = &origin,
        .dwFlags = ULW_OPAQUE | ULW_EX_NORESIZE, .prcDirty = &dirty
    };
    return UpdateLayeredWindowIndirect(p->hwnd, &info) != 0;
}

static bool submit(fj_window *w, fj_slot *slot, const fj_damage *d)
{
    win_window *p = win(w);
    HWND hwnd = p->hwnd;
    if (!w->visible || IsIconic(hwnd)) {
        p->refresh = true;
        return true;
    }
    fj_damage full = {.count = 1, .rect = {{0, 0, slot->surface.w, slot->surface.h}}};
    if (!d || p->refresh) d = &full;
    p->refresh = false;
    if (p->layered) {
        if (present_layer(p, &slot->surface, d)) return true;
        /* A desktop or native integration can reject layered updates. Swap
           back to a regular window DC and seed it with the complete image. */
        LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if ((style & WS_EX_LAYERED) &&
            !SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style & ~WS_EX_LAYERED))
            return win_error("Disable layered window");
        p->layered = false;
        d = &full;
    }
    HDC dc = GetDC(hwnd);
    if (!dc) return win_error("GetDC");
    bool ok = true;
    for (unsigned i = 0; i < d->count && ok; ++i) ok = paint(dc, p->canvas, d->rect[i]);
    GdiFlush();
    ReleaseDC(hwnd, dc);
    return ok || win_error("BitBlt");
}

static void refresh(fj_window *w)
{
    /* The application can update a hidden or minimized framebuffer without
       submitting another frame when it becomes visible again. */
    if (win(w)->refresh && w->front && !w->drawing &&
        !submit(w, w->front, NULL)) w->app->failed = true;
}

static fj_scan scan_code(WPARAM vk, LPARAM flags)
{
    unsigned code = (unsigned)(flags >> 16) & 255;
    if (vk == VK_PAUSE) return FJ_SCAN_PAUSE;
    if (vk == VK_SNAPSHOT) return FJ_SCAN_PRINTSCREEN;
    if (vk >= VK_F13 && vk <= VK_F24) return (fj_scan)(FJ_SCAN_F13 + vk - VK_F13);
    if (!code) code = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
    if (flags & (1 << 24)) {
        switch (code) {
        case 0x1c: return FJ_SCAN_KP_ENTER;
        case 0x1d: return FJ_SCAN_RCTRL;
        case 0x35: return FJ_SCAN_KP_DIVIDE;
        case 0x38: return FJ_SCAN_RALT;
        case 0x47: return FJ_SCAN_HOME;
        case 0x48: return FJ_SCAN_UP;
        case 0x49: return FJ_SCAN_PAGEUP;
        case 0x4b: return FJ_SCAN_LEFT;
        case 0x4d: return FJ_SCAN_RIGHT;
        case 0x4f: return FJ_SCAN_END;
        case 0x50: return FJ_SCAN_DOWN;
        case 0x51: return FJ_SCAN_PAGEDOWN;
        case 0x52: return FJ_SCAN_INSERT;
        case 0x53: return FJ_SCAN_DELETE;
        case 0x5b: return FJ_SCAN_LSUPER;
        case 0x5c: return FJ_SCAN_RSUPER;
        case 0x5d: return FJ_SCAN_MENU;
        case 0x45: return FJ_SCAN_NUMLOCK;
        default: return FJ_SCAN_UNKNOWN;
        }
    }
    return code <= 88 ? fj_pc_scan(code) : FJ_SCAN_UNKNOWN;
}

static uint32_t translated(UINT vk, UINT sc, BYTE state[256])
{
    WCHAR text[8];
    /* Bit 2 leaves the keyboard's dead-key state for TranslateMessage. */
    int n = ToUnicodeEx(vk, sc, state, text, 8, 4, GetKeyboardLayout(0));
    if (n == 1 && text[0] >= 32 && text[0] != 127) return text[0];
    if (n == 2 && IS_SURROGATE_PAIR(text[0], text[1]))
        return 0x10000u + ((text[0] - 0xd800u) << 10) + text[1] - 0xdc00u;
    return 0;
}

static void keyboard(fj_window *w, WPARAM vk, LPARAM lp, bool down)
{
    fj_scan scan = scan_code(vk, lp);
    fj_mod mods = w->mods;
    if (scan >= FJ_SCAN_LCTRL && scan <= FJ_SCAN_RSUPER) {
        unsigned bit = 1u << (scan - FJ_SCAN_LCTRL);
        mods = (fj_mod)(down ? mods | bit : mods & ~bit);
    }
    mods &= ~(FJ_CAPS | FJ_NUM | FJ_ALTGR);
    if (GetKeyState(VK_CAPITAL) & 1) mods |= FJ_CAPS;
    if (GetKeyState(VK_NUMLOCK) & 1) mods |= FJ_NUM;
    if ((mods & FJ_RALT) && (GetKeyState(VK_CONTROL) & 0x8000)) mods |= FJ_ALTGR;
    fj_key_event key = {.scan = scan, .mods = mods, .down = down,
                         .repeat = down && (lp & (1u << 30)) != 0};
    if (fj_us_key(scan, 0) < 0x110000 && scan) {
        BYTE map[256] = {0};
        UINT code = (UINT)(lp >> 16) & 255;
        key.key = translated((UINT)vk, code, map);
        if (mods & FJ_SHIFT) map[VK_SHIFT] = 0x80;
        if (mods & FJ_CAPS) map[VK_CAPITAL] = 1;
        if (mods & FJ_ALTGR) map[VK_CONTROL] = map[VK_MENU] = 0x80;
        key.symbol = translated((UINT)vk, code, map);
    }
    fj_keyboard(w, key);
}

static void character(fj_window *w, uint32_t cp)
{
    win_window *p = win(w);
    if (IS_HIGH_SURROGATE(cp)) { p->high = (WCHAR)cp; return; }
    if (p->high && IS_LOW_SURROGATE(cp))
        cp = 0x10000u + ((p->high - 0xd800u) << 10) + cp - 0xdc00u;
    p->high = 0;
    if (cp < 32 || cp == 127) return;
    char s[5] = {0};
    fj_utf8_encode(cp, s);
    fj_text(w, FJ_TEXT, s);
}

static void cursor(fj_window *w)
{
    static const LPCWSTR cursors[] = {IDC_ARROW, IDC_IBEAM, IDC_HAND, IDC_CROSS,
                                      IDC_SIZEWE, IDC_SIZENS, IDC_SIZENWSE, IDC_SIZENESW};
    SetCursor(LoadCursorW(NULL, cursors[fj_pointer_cursor(w)]));
}

static void text_rect(fj_window *w)
{
    HWND hwnd = win(w)->hwnd;
    HIMC im = ImmGetContext(hwnd);
    if (!im) return;
    COMPOSITIONFORM form = {.dwStyle = CFS_POINT, .ptCurrentPos = {w->caret.x, w->caret.y}};
    ImmSetCompositionWindow(im, &form);
    ImmReleaseContext(hwnd, im);
}

static RECT outer(fj_window *w, int width, int height, DWORD style, UINT dpi)
{
    RECT r = {0, 0, width, height};
    if (!(w->desc.flags & FJ_BORDERLESS)) AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
    return r;
}

static void resized(fj_window *w)
{
    HWND hwnd = win(w)->hwnd;
    RECT r;
    if (!GetClientRect(hwnd, &r) || IsIconic(hwnd)) return;
    fj_resize(w, (fj_size){r.right, r.bottom, r.right, r.bottom, GetDpiForWindow(hwnd) / 96.f});
    if (win(w)->live) fj_live_resize(w);
}

static LRESULT CALLBACK procedure(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    fj_window *w = (fj_window *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        w = (fj_window *)((CREATESTRUCTW *)lp)->lpCreateParams;
        win(w)->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)w);
    }
    if (!w) return DefWindowProcW(hwnd, msg, wp, lp);
    win_window *p = win(w);
    bool borderless = (w->desc.flags & FJ_BORDERLESS) != 0;
    switch (msg) {
    case WM_NCDESTROY: SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0); break;
    case WM_CLOSE: fj_notify(w, FJ_CLOSE); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT r = ps.rcPaint;
        if (!w->front || w->drawing) fj_notify(w, FJ_EXPOSE);
        else if (!p->layered) {
            paint(dc, p->canvas, (fj_rect){r.left, r.top, r.right-r.left, r.bottom-r.top});
            GdiFlush();
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_NCCALCSIZE:
        if (borderless) return 0;
        break;
    case WM_NCHITTEST: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &pt);
        static const int codes[] = {HTCLIENT, HTCAPTION, HTTOP, HTBOTTOM, HTLEFT, HTRIGHT,
                                   HTTOPLEFT, HTTOPRIGHT, HTBOTTOMLEFT, HTBOTTOMRIGHT};
        fj_hit hit = fj_hit_at(w, pt.x, pt.y);
        if (borderless || hit != FJ_CLIENT) return codes[hit];
        break;
    }
    case WM_GETMINMAXINFO: {
        RECT r = outer(w, w->desc.min_width, w->desc.min_height,
                       (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE), GetDpiForWindow(hwnd));
        MINMAXINFO *info = (MINMAXINFO *)lp;
        if (borderless) {
            /* Keep the whole window equal to its client area, including
               when maximized. The usual invisible sizing frame would make
               the layered image smaller than the HWND. */
            MONITORINFO mi = {.cbSize = sizeof(mi)};
            if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
                RECT b = mi.rcWork;
                info->ptMaxPosition = (POINT){b.left - mi.rcMonitor.left, b.top - mi.rcMonitor.top};
                info->ptMaxSize = (POINT){b.right - b.left, b.bottom - b.top};
            }
        }
        if (w->desc.min_width) info->ptMinTrackSize.x = r.right - r.left;
        if (w->desc.min_height) info->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lp;
        SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        resized(w);
        return 0;
    }
    case WM_ENTERSIZEMOVE: p->live = true; return 0;
    case WM_EXITSIZEMOVE: p->live = false; return 0;
    case WM_SIZE:
        fj_state_changed(w, wp == SIZE_MINIMIZED ? FJ_MINIMIZED :
                            wp == SIZE_MAXIMIZED ? FJ_MAXIMIZED : FJ_NORMAL);
        resized(w);
        if (wp != SIZE_MINIMIZED) refresh(w);
        return 0;
    case WM_SETFOCUS: fj_focus(w, true); return 0;
    case WM_KILLFOCUS: p->high = 0; fj_focus(w, false); fj_lost_capture(w); return 0;
    case WM_ACTIVATE: if (LOWORD(wp) == WA_INACTIVE) fj_lost_capture(w); break;
    case WM_CANCELMODE: case WM_CAPTURECHANGED: fj_lost_capture(w); break;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { cursor(w); return TRUE; }
        break;
    case WM_MOUSELEAVE: p->tracking = false; fj_notify(w, FJ_MOUSE_LEAVE); return 0;
    case WM_MOUSEMOVE: {
        if (!p->tracking) {
            TRACKMOUSEEVENT tm = {sizeof(tm), TME_LEAVE, hwnd, 0};
            p->tracking = TrackMouseEvent(&tm) != 0;
        }
        unsigned buttons = (wp & MK_LBUTTON ? 1 : 0) | (wp & MK_MBUTTON ? 2 : 0) |
                           (wp & MK_RBUTTON ? 4 : 0) | (wp & MK_XBUTTON1 ? 8 : 0) |
                           (wp & MK_XBUTTON2 ? 16 : 0);
        if ((w->buttons & 1) && !(buttons & 1)) fj_lost_capture(w);
        w->buttons = buttons;
        fj_mouse(w, FJ_MOUSE_MOVE, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), 0, 0, 0);
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_XBUTTONDOWN: case WM_XBUTTONUP: {
        bool down = msg == WM_LBUTTONDOWN || msg == WM_MBUTTONDOWN ||
                    msg == WM_RBUTTONDOWN || msg == WM_XBUTTONDOWN;
        unsigned button = msg <= WM_LBUTTONUP ? 1 : msg <= WM_RBUTTONUP ? 3 :
                          msg <= WM_MBUTTONUP ? 2 : GET_XBUTTON_WPARAM(wp) + 3;
        if (down) SetFocus(hwnd);
        fj_mouse(w, down ? FJ_MOUSE_DOWN : FJ_MOUSE_UP, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), button, 0, 0);
        if (!down && !w->buttons) fj_capture(w, false);
        return TRUE;
    }
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &pt);
        float steps = GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA;
        fj_mouse(w, FJ_WHEEL, pt.x, pt.y, 0, msg == WM_MOUSEHWHEEL ? steps : 0,
                 msg == WM_MOUSEWHEEL ? steps : 0);
        return 0;
    }
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
        if (wp == VK_CONTROL && !(lp & (1 << 24))) {
            /* Windows synthesizes a left control event for AltGr. */
            MSG next;
            if (PeekMessageW(&next, hwnd, WM_KEYFIRST, WM_KEYLAST, PM_NOREMOVE) &&
                next.wParam == VK_MENU && (next.lParam & (1 << 24)) &&
                next.time == (DWORD)GetMessageTime() &&
                (next.message == WM_KEYDOWN || next.message == WM_SYSKEYDOWN) == down) return 0;
        }
        if (wp == VK_ESCAPE && down) fj_lost_capture(w);
        keyboard(w, wp, lp, down);
        if (msg == WM_SYSKEYDOWN && wp == VK_F4) break;
        return 0;
    }
    case WM_IME_STARTCOMPOSITION: text_rect(w); fj_text(w, FJ_EDIT, ""); break;
    case WM_CHAR: character(w, (uint32_t)wp); return 0;
    case WM_UNICHAR:
        if (wp == UNICODE_NOCHAR) return TRUE;
        character(w, (uint32_t)wp);
        return 0;
    case WM_SYSCHAR: return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool open_app(fj_app *a)
{
    win_app *p = a->platform = calloc(1, sizeof(*p));
    if (!p) return fj_fail("Out of memory");
    p->previous_dpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    p->timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_MODIFY_STATE | SYNCHRONIZE);
    p->module = GetModuleHandleW(NULL);
    WNDCLASSEXW wc = {.cbSize = sizeof(wc), .lpfnWndProc = procedure, .hInstance = p->module,
                      .lpszClassName = class_name, .hCursor = LoadCursorW(NULL, IDC_ARROW)};
    p->atom = RegisterClassExW(&wc);
    return p->atom || win_error("RegisterClassEx");
}

static void close_app(fj_app *a)
{
    win_app *p = a->platform;
    if (!p) return;
    if (p->timer) CloseHandle(p->timer);
    if (p->atom) UnregisterClassW(class_name, p->module);
    if (p->previous_dpi) SetThreadDpiAwarenessContext(p->previous_dpi);
    free(p);
}

static bool create_window(fj_window *w, const char *title)
{
    win_window *p = w->platform = calloc(1, sizeof(*p));
    if (!p) return fj_fail("Out of memory");
    WCHAR *text = wide(title);
    if (!text) return false;
    DWORD style = WS_OVERLAPPEDWINDOW;
    if (w->desc.flags & FJ_BORDERLESS) style = WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX |
                                             WS_MAXIMIZEBOX | WS_THICKFRAME;
    if (w->desc.flags & FJ_FIXED_SIZE) style &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
    RECT r = outer(w, w->size.width, w->size.height, style, GetDpiForSystem());
    p->show = SW_SHOWNORMAL;
    HWND h = CreateWindowExW(0, class_name, text, style, CW_USEDEFAULT, CW_USEDEFAULT,
                             r.right-r.left, r.bottom-r.top, NULL, NULL,
                             ((win_app *)w->app->platform)->module, w);
    free(text);
    if (!h) { p->hwnd = NULL; return win_error("CreateWindowEx"); }
    if (w->desc.flags & FJ_BORDERLESS) {
        LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        SetLastError(0);
        p->layered = SetWindowLongPtrW(h, GWL_EXSTYLE, ex | WS_EX_LAYERED) || !GetLastError();
    }
    w->native.window = (uintptr_t)h;
    resized(w);
    return true;
}

static void destroy_window(fj_window *w)
{
    win_window *p = win(w);
    if (!p) return;
    if (p->hwnd) DestroyWindow(p->hwnd);
    if (p->icon) DestroyIcon(p->icon);
    free(p);
}

static bool pump(fj_app *a, int ms)
{
    /* Short idle deadlines otherwise round up to a whole Windows clock tick.
       Arm a one-shot only while waiting; never change the process timer period. */
    win_app *p = a->platform;
    HANDLE handles[] = {a->signal, p->timer};
    DWORD count = 1, timeout = ms < 0 ? INFINITE : (DWORD)ms;
    if (ms > 0 && ms < 32 && p->timer) {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)ms * 10000;
        if (SetWaitableTimer(p->timer, &due, 0, NULL, NULL, FALSE)) {
            count = 2;
            timeout = INFINITE;
        }
    }
    DWORD rc = MsgWaitForMultipleObjectsEx(count, handles, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    if (count == 2 && rc != WAIT_OBJECT_0 + 1) CancelWaitableTimer(p->timer);
    if (rc == WAIT_FAILED) return win_error("MsgWaitForMultipleObjectsEx");
    if (rc == WAIT_OBJECT_0) fj_emit(a, (fj_event){.type = FJ_WAKE});
    MSG msg;
    for (unsigned i = 0; i < 128 && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE); ++i) {
        if (msg.message == WM_QUIT) {
            for (fj_window *w = a->windows; w; w = w->next) fj_notify(w, FJ_CLOSE);
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return true;
}

static bool title(fj_window *w, const char *s)
{
    WCHAR *text = wide(s);
    if (!text) return false;
    bool ok = SetWindowTextW(win(w)->hwnd, text) != 0;
    free(text);
    return ok || win_error("SetWindowText");
}

static bool size_window(fj_window *w, int width, int height)
{
    HWND hwnd = win(w)->hwnd;
    RECT r = outer(w, width, height, (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE), GetDpiForWindow(hwnd));
    return SetWindowPos(hwnd, NULL, 0, 0, r.right-r.left, r.bottom-r.top,
                        SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE) || win_error("SetWindowPos");
}

static void state(fj_window *w, fj_state s)
{
    win(w)->show = s == FJ_MAXIMIZED ? SW_MAXIMIZE : s == FJ_MINIMIZED ? SW_MINIMIZE : SW_RESTORE;
    if (w->visible) ShowWindow(win(w)->hwnd, win(w)->show);
}

static void show(fj_window *w, bool visible)
{
    win_window *p = win(w);
    ShowWindow(p->hwnd, visible ? p->show : SW_HIDE);
    if (visible) refresh(w);
}

static bool capture(fj_window *w, bool on)
{
    HWND hwnd = win(w)->hwnd;
    if (!on) {
        if (GetCapture() == hwnd) ReleaseCapture();
        return true;
    }
    SetCapture(hwnd);
    return GetCapture() == hwnd || win_error("SetCapture");
}

static bool icon(fj_window *w, const fj_surface *s)
{
    BITMAPINFO info = bitmap(s->w, s->h);
    void *bits = NULL;
    HBITMAP color = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!color || !bits) {
        if (color) DeleteObject(color);
        return win_error("CreateDIBSection");
    }
    uint32_t *dst = bits;
    for (int y = 0; y < s->h; ++y) for (int x = 0; x < s->w; ++x) {
        uint32_t v = s->pixels[(size_t)y * (s->pitch / 4) + x], a = v >> 24;
        *dst++ = (a << 24) | ((v >> 16 & 255)*a/255 << 16) |
                 ((v >> 8 & 255)*a/255 << 8) | (v & 255)*a/255;
    }
    HBITMAP mask = CreateBitmap(s->w, s->h, 1, 1, NULL);
    ICONINFO ii = {.fIcon = TRUE, .hbmColor = color, .hbmMask = mask};
    HICON result = mask ? CreateIconIndirect(&ii) : NULL;
    if (mask) DeleteObject(mask);
    DeleteObject(color);
    if (!result) return win_error("CreateIconIndirect");
    SendMessageW(win(w)->hwnd, WM_SETICON, ICON_SMALL, (LPARAM)result);
    SendMessageW(win(w)->hwnd, WM_SETICON, ICON_BIG, (LPARAM)result);
    if (win(w)->icon) DestroyIcon(win(w)->icon);
    win(w)->icon = result;
    return true;
}

static bool copy(fj_app *a, const char *text)
{
    if (!a->windows) return fj_fail("Clipboard needs a window");
    int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (size_t)len * sizeof(WCHAR));
    if (!mem) return win_error("GlobalAlloc");
    WCHAR *data = GlobalLock(mem);
    bool ok = data && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, data, len);
    if (data) GlobalUnlock(mem);
    if (ok && OpenClipboard(win(a->windows)->hwnd)) {
        ok = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, mem);
        CloseClipboard();
        if (ok) return true;
    }
    GlobalFree(mem);
    return win_error("Copy to clipboard");
}

static bool paste(fj_app *a)
{
    if (!OpenClipboard(win(a->paste_window)->hwnd)) return win_error("OpenClipboard");
    char *out = NULL;
    HGLOBAL mem = GetClipboardData(CF_UNICODETEXT);
    bool image = !mem && (IsClipboardFormatAvailable(CF_DIB) || IsClipboardFormatAvailable(CF_BITMAP)
                          || IsClipboardFormatAvailable(RegisterClipboardFormatW(L"PNG")));
    if (mem) {
        const WCHAR *data = GlobalLock(mem);
        SIZE_T cap = GlobalSize(mem) / sizeof(WCHAR);
        if (data && cap && cap <= FJ_CLIP_LIMIT + 64 && wmemchr(data, 0, cap)) {
            int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, data, -1, NULL, 0, NULL, NULL);
            if (n > 0 && n <= (int)FJ_CLIP_LIMIT + 1 && (out = malloc((size_t)n)))
                WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, data, -1, out, n, NULL, NULL);
        }
        if (data) GlobalUnlock(mem);
    }
    CloseClipboard();
    fj_clipboard_done(a, out, image);
    return true;
}

const fj_ops fj_win32_ops = {
    .driver = FJ_WIN32, .open = open_app, .close = close_app, .pump = pump,
    .create = create_window, .destroy = destroy_window, .title = title, .size = size_window,
    .state = state, .show = show, .cursor = cursor, .capture = capture, .text_rect = text_rect,
    .icon = icon, .allocate = allocate, .release = release, .submit = submit, .copy = copy, .paste = paste
};
