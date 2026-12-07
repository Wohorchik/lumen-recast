// The Win32 front end of the software keyboard (swkbd.h): a modal window owned by the game window, run on the guest
// thread that called. The text starts as the game's initial text, else a default name from the catalog (ui_text.c),
// selected, so a controller can confirm it: A = OK, B = cancel (each after it was seen released); Enter / Esc and the
// buttons work too.
//   TOTK_SWKBD_TEST=ok|cancel   open the window, then press OK / Cancel on the first timer tick
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "input.h"
#include "input_win.h"
#include "swkbd.h"
#include "ui/menu.h"
#include "ui_text.h"
#include "vk.h"

enum { B_A = 0, B_B = 1, B_PLUS = 10 };   // input.h bits

// Dark card in the game's colours instead of the grey Windows dialog: no caption, a gold title and OK button.
#define COL_BG RGB(26, 28, 36)
#define COL_EDIT RGB(44, 48, 62)
#define COL_TEXT RGB(236, 238, 244)
#define COL_DIM RGB(150, 156, 172)
#define COL_GOLD RGB(255, 202, 64)
#define COL_BTN RGB(58, 63, 82)
static HBRUSH br_bg, br_edit;
static HWND hover_btn;

#define TIMER_ID 1
#define TIMER_MS 16
typedef struct {
    const SwkbdRequest *req;
    HWND wnd, edit;
    WNDPROC edit_proc;
    uint16_t text[KB_LIMIT * 2 + 1];
    size_t n;
    int result;                          // 0 open, 1 OK, -1 cancelled
    uint64_t armed;                      // buttons seen released since the window opened
    int test;                            // TOTK_SWKBD_TEST: 1 press OK, -1 press Cancel
} Entry;

static wchar_t *wide(const char *utf8, wchar_t *buf, int cap) {
    if (!MultiByteToWideChar(CP_UTF8, 0, utf8, -1, buf, cap)) buf[0] = 0;
    return buf;
}

static void finish(Entry *e, int result) {
    if (e->result) return;
    if (result > 0) {
        int n = GetWindowTextW(e->edit, (wchar_t *)e->text, KB_LIMIT * 2 + 1);
        e->n = n > 0 ? (size_t)n : 0;
    }
    e->result = result;
}

static LRESULT CALLBACK edit_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    Entry *e = (Entry *)GetWindowLongPtrW(GetParent(h), GWLP_USERDATA);
    if (m == WM_CHAR && w >= 0x20 && !(w >= 0xd800 && w < 0xe000) &&
        !swkbd_allowed((uint16_t)w, e->req->disabled, e->req->numeric)) {
        MessageBeep(MB_OK);
        return 0;
    }
    return CallWindowProcW(e->edit_proc, h, m, w, l);
}

static LRESULT CALLBACK entry_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    Entry *e = (Entry *)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (m) {
    case WM_COMMAND:
        if (LOWORD(w) == IDOK) finish(e, 1);
        else if (LOWORD(w) == IDCANCEL) finish(e, -1);
        return 0;
    case WM_CLOSE:
        finish(e, -1);
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)w;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetDlgCtrlID((HWND)l) == 200 ? COL_GOLD : GetDlgCtrlID((HWND)l) == 201 ? COL_DIM : COL_TEXT);
        return (LRESULT)br_bg;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)w;
        SetBkColor(dc, COL_EDIT);
        SetTextColor(dc, COL_TEXT);
        return (LRESULT)br_edit;
    }
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT *d = (const DRAWITEMSTRUCT *)l;
        int ok = (int)d->CtlID == IDOK, down = (d->itemState & ODS_SELECTED) != 0, focus = (d->itemState & ODS_FOCUS) != 0;
        COLORREF fill = ok ? COL_GOLD : COL_BTN;
        if (down) fill = ok ? RGB(214, 164, 40) : RGB(42, 46, 62);
        else if (d->hwndItem == hover_btn || focus) fill = ok ? RGB(255, 218, 110) : RGB(78, 84, 108);
        FillRect(d->hDC, &d->rcItem, br_bg);   // the corners outside the rounded shape
        HBRUSH b = CreateSolidBrush(fill);
        HGDIOBJ ob = SelectObject(d->hDC, b), op = SelectObject(d->hDC, GetStockObject(NULL_PEN));
        int r = (d->rcItem.bottom - d->rcItem.top) / 2;
        RoundRect(d->hDC, d->rcItem.left, d->rcItem.top, d->rcItem.right + 1, d->rcItem.bottom + 1, r, r);
        SelectObject(d->hDC, op);
        SelectObject(d->hDC, ob);
        DeleteObject(b);
        wchar_t t[64];
        GetWindowTextW(d->hwndItem, t, 64);
        SetBkMode(d->hDC, TRANSPARENT);
        SetTextColor(d->hDC, ok ? RGB(30, 26, 10) : COL_TEXT);
        HGDIOBJ of = SelectObject(d->hDC, (HFONT)SendMessageW(d->hwndItem, WM_GETFONT, 0, 0));
        RECT rc = d->rcItem;
        DrawTextW(d->hDC, t, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(d->hDC, of);
        return TRUE;
    }
    case WM_TIMER: {
        if (e->test) { finish(e, e->test); return 0; }
        POINT pt;
        GetCursorPos(&pt);
        HWND under = WindowFromPoint(pt), hb = under == GetDlgItem(h, IDOK) || under == GetDlgItem(h, IDCANCEL) ? under : NULL;
        if (hb != hover_btn) {
            HWND was = hover_btn;
            hover_btn = hb;
            if (was) InvalidateRect(was, NULL, FALSE);
            if (hb) InvalidateRect(hb, NULL, FALSE);
        }
        uint64_t b;
        int32_t lx, ly, rx, ry;
        input_poll_ui(&b, &lx, &ly, &rx, &ry);
        uint64_t pressed = b & e->armed;   // down now, up at the previous tick
        e->armed = ~b;
        if (pressed & (1ull << B_A | 1ull << B_PLUS)) finish(e, 1);
        else if (pressed & 1ull << B_B) finish(e, -1);
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

static HWND child(HWND parent, const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id,
                  HFONT font) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, parent, (HMENU)(intptr_t)id,
                             GetModuleHandleW(NULL), NULL);
    if (c) SendMessageW(c, WM_SETFONT, (WPARAM)font, FALSE);
    return c;
}

// Shows the window and waits for the answer. Returns 1 with the text in out (n units), 0 when cancelled.
int text_entry_run(const SwkbdRequest *req, uint16_t *out, size_t cap, size_t *n) {
    // The keyboard inside the game window (ui/menu.cpp); the Win32 window below stays for TOTK_SWKBD_TEST, a window
    // that is not up, or an overlay that does not come up. TOTK_SWKBD_WINDOW=1 asks for it.
    const char *force_win = cfg_get("TOTK_SWKBD_WINDOW");
    if (!cfg_get("TOTK_SWKBD_TEST") && !(force_win && *force_win && *force_win != '0') && gfx_window_handle()) {
        int r = menu_kbd_run(req, out, cap, n);
        if (r >= 0) return r;
    }
    static const wchar_t cls[] = L"TotKTextEntry";
    HINSTANCE inst = GetModuleHandleW(NULL);
    if (!br_bg) br_bg = CreateSolidBrush(COL_BG);
    WNDCLASSEXW wc = {.cbSize = sizeof wc, .lpfnWndProc = entry_proc, .hInstance = inst,
                      .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW), .hbrBackground = br_bg,
                      .lpszClassName = cls};
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        rt_fatal("nn::swkbd::ShowKeyboard: RegisterClassEx (error %lu)", GetLastError());

    if (!br_edit) br_edit = CreateSolidBrush(COL_EDIT);
    Entry e = {.req = req, .armed = 0};
    const char *test = cfg_get("TOTK_SWKBD_TEST");
    if (test && *test) e.test = !strcmp(test, "cancel") ? -1 : 1;
    // The process is per-monitor DPI aware: the font and the layout below are measured at the game window's DPI, the
    // monitor the dialog opens on, not at the system DPI that plain SystemParametersInfo and AdjustWindowRectEx use.
    HWND owner = gfx_window_handle();
    UINT dpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
    NONCLIENTMETRICSW ncm = {.cbSize = sizeof ncm};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, dpi);
    ncm.lfMessageFont.lfHeight = ncm.lfMessageFont.lfHeight * 13 / 10;   // a larger, easier to read face
    ncm.lfMessageFont.lfQuality = CLEARTYPE_QUALITY;
    HFONT font = CreateFontIndirectW(&ncm.lfMessageFont);
    LOGFONTW tf = ncm.lfMessageFont;
    tf.lfWeight = FW_BOLD;
    tf.lfHeight = tf.lfHeight * 13 / 10;
    HFONT font_title = CreateFontIndirectW(&tf);
    HDC dc = GetDC(NULL);
    HGDIOBJ old = SelectObject(dc, font);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(NULL, dc);
    int u = tm.tmHeight > 8 ? tm.tmHeight : 16, pad = u * 3 / 2, cw = 24 * u, bw = 7 * u, bh = u * 2;
    int y_title = pad, h_title = u * 2, y_prompt = y_title + h_title, h_prompt = u * 5 / 2, y_edit = y_prompt + h_prompt + u / 4, h_edit = u * 2;
    int y_hint = y_edit + h_edit + u / 2, y_btn = y_hint + u * 3 / 2, ch = y_btn + bh + pad;

    RECT wr = {0, 0, cw + 2 * pad, ch};
    DWORD style = WS_POPUP | WS_BORDER, ex = WS_EX_CONTROLPARENT | WS_EX_TOPMOST;
    AdjustWindowRectExForDpi(&wr, style, FALSE, ex, dpi);
    int ww = wr.right - wr.left, wh = wr.bottom - wr.top, x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    RECT orc;
    if (owner && GetWindowRect(owner, &orc)) {
        x = orc.left + (orc.right - orc.left - ww) / 2;
        y = orc.top + (orc.bottom - orc.top - wh) / 2;
    }
    wchar_t title[128], ok[64], cancel[64], hint[160];
    e.wnd = CreateWindowExW(ex, cls, wide(ui_text(UI_SWKBD_TITLE), title, 128), style, x, y, ww, wh, owner, NULL, inst,
                            NULL);
    if (!e.wnd) rt_fatal("nn::swkbd::ShowKeyboard: CreateWindowEx (error %lu)", GetLastError());
    SetWindowLongPtrW(e.wnd, GWLP_USERDATA, (LONG_PTR)&e);
    wchar_t prompt[0x102];
    if (req->prompt[0]) memcpy(prompt, req->prompt, sizeof req->prompt), prompt[0x101] = 0;
    else wide(ui_text(UI_SWKBD_PROMPT), prompt, 0x102);
    wchar_t title_text[128];
    HWND tw = child(e.wnd, L"STATIC", wide(ui_text(UI_SWKBD_TITLE), title_text, 128), SS_LEFT | SS_NOPREFIX, pad, y_title,
                    cw, h_title, 200, font_title);
    (void)tw;
    child(e.wnd, L"STATIC", prompt, SS_LEFT | SS_NOPREFIX, pad, y_prompt, cw, h_prompt, -1, font);
    e.edit = child(e.wnd, L"EDIT", (const wchar_t *)req->initial,
                   WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL | (req->password ? ES_PASSWORD : 0) | (req->numeric ? ES_NUMBER : 0),
                   pad, y_edit, cw, h_edit, 100, font);
    child(e.wnd, L"STATIC", wide(ui_text(UI_SWKBD_PAD_HINT), hint, 160), SS_LEFT | SS_NOPREFIX, pad, y_hint, cw, u * 3 / 2,
          201, font);
    child(e.wnd, L"BUTTON", wide(ui_text(UI_SWKBD_OK), ok, 64), WS_TABSTOP | BS_OWNERDRAW, pad + cw - 2 * bw - u / 2,
          y_btn, bw, bh, IDOK, font);
    child(e.wnd, L"BUTTON", wide(ui_text(UI_SWKBD_CANCEL), cancel, 64), WS_TABSTOP | BS_OWNERDRAW, pad + cw - bw, y_btn,
          bw, bh, IDCANCEL, font);
    SendMessageW(e.edit, EM_LIMITTEXT, (WPARAM)req->max_len, 0);
    e.edit_proc = (WNDPROC)SetWindowLongPtrW(e.edit, GWLP_WNDPROC, (LONG_PTR)edit_proc);

    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(e.wnd, SW_SHOW);
    SetForegroundWindow(e.wnd);
    SetFocus(e.edit);
    SendMessageW(e.edit, EM_SETSEL, 0, -1);
    SetTimer(e.wnd, TIMER_ID, TIMER_MS, NULL);
    MSG msg;
    int quit = 0;
    while (!e.result) {
        BOOL got = GetMessageW(&msg, NULL, 0, 0);
        if (got <= 0) { quit = got == 0; finish(&e, -1); break; }
        if (msg.message == WM_KEYDOWN && (msg.wParam == VK_RETURN || msg.wParam == VK_ESCAPE) &&
            (msg.hwnd == e.wnd || IsChild(e.wnd, msg.hwnd))) {
            // Enter on the Cancel button cancels; elsewhere it confirms
            finish(&e, msg.wParam == VK_ESCAPE || GetDlgCtrlID(msg.hwnd) == IDCANCEL ? -1 : 1);
            continue;
        }
        if (IsDialogMessageW(e.wnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    KillTimer(e.wnd, TIMER_ID);
    if (owner) EnableWindow(owner, TRUE);   // before the window goes, so activation returns to the game window
    DestroyWindow(e.wnd);
    if (owner) SetForegroundWindow(owner);
    DeleteObject(font);
    DeleteObject(font_title);
    if (quit) PostQuitMessage((int)msg.wParam);
    if (e.result < 0) return 0;
    *n = e.n < cap ? e.n : cap;
    memcpy(out, e.text, *n * 2);
    return 1;
}

