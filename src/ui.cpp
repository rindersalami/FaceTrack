#include "ui.h"

#include <dwmapi.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cwctype>

// GDI+ braucht min/max, die NOMINMAX abschaltet
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>

namespace ui {

// Warm, ruhig, gut lesbar. Ränder = 8 % Weiß über der Kartenfläche (vorgemischt).
const Palette C = {
    RGB(17, 19, 23),     // bg           #111317
    RGB(24, 27, 32),     // card         #181B20
    RGB(43, 46, 51),     // border       8 % Weiß über card
    RGB(32, 36, 44),     // control      #20242C
    RGB(45, 49, 57),     // hover        control + 6 % Weiß
    RGB(242, 244, 248),  // text         #F2F4F8
    RGB(164, 172, 186),  // dim          #A4ACBA  (7,4 : 1 auf card)
    RGB(242, 135, 108),  // accent       #F2876C  gedämpfte Koralle
    RGB(245, 156, 133),  // accentHover  #F59C85
    RGB(111, 211, 168),  // good         Salbei-Mint
    RGB(239, 193, 107),  // warn         warmes Gelb
    RGB(240, 127, 134),  // bad          weiches Rot
    RGB(13, 15, 18),     // preview      #0D0F12
    RGB(17, 19, 23),     // onAccent     dunkle Schrift auf Koralle (7,5 : 1)
    RGB(255, 208, 194),  // focus        heller Koralle-Ring, sichtbar auf allen Flächen
};

HFONT fText = nullptr, fSmall = nullptr, fBold = nullptr, fTitle = nullptr, fValue = nullptr, fCaption = nullptr;

namespace {

UINT g_dpi = 96;
HBRUSH g_controlBrush = nullptr;
ULONG_PTR g_gdip = 0;
const wchar_t kClass[] = L"FaceTrackControl";
constexpr UINT_PTR kAnimTimer = 1;

void EnsureGdiplus() {
    if (g_gdip) return;
    Gdiplus::GdiplusStartupInput in;
    Gdiplus::GdiplusStartup(&g_gdip, &in, nullptr);
}

Gdiplus::Color GColor(COLORREF c, BYTE a = 255) { return Gdiplus::Color(a, GetRValue(c), GetGValue(c), GetBValue(c)); }

void Prepare(Gdiplus::Graphics& g) {
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
}

void RoundPath(Gdiplus::GraphicsPath& p, float x, float y, float w, float h, float r) {
    r = (std::min)(r, (std::min)(w, h) / 2.0f);
    if (r < 0.5f) {
        p.AddRectangle(Gdiplus::RectF(x, y, w, h));
        return;
    }
    const float d = 2 * r;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
}

void DotF(HDC dc, float cx, float cy, float r, COLORREF c) {
    EnsureGdiplus();
    Gdiplus::Graphics g(dc);
    Prepare(g);
    Gdiplus::SolidBrush b(GColor(c));
    g.FillEllipse(&b, cx - r, cy - r, 2 * r, 2 * r);
}

void RingF(HDC dc, float cx, float cy, float r, COLORREF c, float width) {
    EnsureGdiplus();
    Gdiplus::Graphics g(dc);
    Prepare(g);
    Gdiplus::Pen p(GColor(c), width);
    g.DrawEllipse(&p, cx - r, cy - r, 2 * r, 2 * r);
}

enum Kind { kButton, kToggle, kSlider, kKey };

struct Ctl {
    Kind kind = kButton;
    ButtonKind bkind = kNormal;
    std::wstring text;
    bool hover = false, pressed = false, selected = false, on = false;
    int value = 50;
    Hotkey key;
    bool capturing = false;
    bool dragging = false;
    bool focused = false, focusVisible = false;  // focusVisible = per Tastatur erreicht
    // Animierte Zustände 0..1 (ease-out zum Ziel)
    float hov = 0, prs = 0, onT = 0, foc = 0;
    bool animating = false;
    DWORD tick = 0;
};

struct CreateInfo {
    Kind kind;
    ButtonKind bkind;
};

Ctl* Get(HWND h) { return reinterpret_cast<Ctl*>(GetWindowLongPtrW(h, GWLP_USERDATA)); }

void NotifyParent(HWND h, WORD code) {
    SendMessageW(GetParent(h), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(h), code), reinterpret_cast<LPARAM>(h));
}

// ---------- Animation ----------

void Targets(const Ctl& c, float t[4]) {
    t[0] = (c.hover || c.dragging || c.capturing) ? 1.0f : 0.0f;
    t[1] = c.pressed ? 1.0f : 0.0f;
    t[2] = c.on ? 1.0f : 0.0f;
    t[3] = (c.focused && c.focusVisible) ? 1.0f : 0.0f;
}

// Neu zeichnen und, falls sich ein Ziel geändert hat, sanft dorthin gleiten
void Changed(HWND h, Ctl* c) {
    InvalidateRect(h, nullptr, FALSE);
    if (!c || c->animating) return;
    float t[4];
    Targets(*c, t);
    const float cur[4] = {c->hov, c->prs, c->onT, c->foc};
    for (int i = 0; i < 4; ++i) {
        if (std::fabs(t[i] - cur[i]) > 0.001f) {
            c->animating = true;
            c->tick = GetTickCount();
            SetTimer(h, kAnimTimer, 15, nullptr);
            return;
        }
    }
}

void StepAnimation(HWND h, Ctl* c) {
    const DWORD now = GetTickCount();
    const float dt = (std::min)(0.1f, (now - c->tick) / 1000.0f);
    c->tick = now;
    // Exponentielles Annähern = ease-out; nach kAnimMs sind ~96 % erreicht
    const float k = 1.0f - std::exp(-dt / (kAnimMs / 1000.0f / 3.2f));
    float t[4];
    Targets(*c, t);
    float* v[4] = {&c->hov, &c->prs, &c->onT, &c->foc};
    bool done = true;
    for (int i = 0; i < 4; ++i) {
        *v[i] += (t[i] - *v[i]) * k;
        if (std::fabs(t[i] - *v[i]) < 0.01f) {
            *v[i] = t[i];
        } else {
            done = false;
        }
    }
    if (done) {
        KillTimer(h, kAnimTimer);
        c->animating = false;
    }
    InvalidateRect(h, nullptr, FALSE);
}

HFONT MakeFont(const wchar_t* face, int px, int weight) {
    return CreateFontW(-S(px), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

bool FontExists(const wchar_t* face) {
    HDC dc = GetDC(nullptr);
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy_s(lf.lfFaceName, face, _TRUNCATE);
    bool found = false;
    EnumFontFamiliesExW(
        dc, &lf, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) -> int {
            *reinterpret_cast<bool*>(p) = true;
            return 0;
        },
        reinterpret_cast<LPARAM>(&found), 0);
    ReleaseDC(nullptr, dc);
    return found;
}

// ---------- Zeichnen der Elemente ----------

void FocusRing(HDC dc, RECT r, int radius, const Ctl& c) {
    if (c.foc <= 0.01f) return;
    const float w = S(2) * 1.0f;
    r.left += 1;
    r.top += 1;
    r.right -= 1;
    r.bottom -= 1;
    StrokeRound(dc, r, radius, Mix(C.card, C.focus, c.foc), w);
}

void PaintButton(HDC dc, const RECT& rc, const Ctl& c) {
    const bool strong = c.bkind == kPrimary || (c.bkind == kSegment && c.selected);
    COLORREF fill, txt;
    COLORREF border;
    if (strong) {
        fill = Mix(C.accent, C.accentHover, c.hov);
        fill = Mix(fill, RGB(120, 60, 46), 0.18f * c.prs);
        border = fill;
        txt = C.onAccent;
    } else if (c.bkind == kSegment) {
        // Seitennavigation: ruhig, ohne Rand, nur beim Überfahren eine Fläche
        fill = Mix(C.card, C.control, c.hov);
        fill = Mix(fill, C.bg, 0.5f * c.prs);
        border = fill;
        txt = Mix(C.dim, C.text, c.hov);
    } else {
        fill = Mix(C.control, C.hover, c.hov);
        fill = Mix(fill, C.bg, 0.45f * c.prs);
        border = Mix(C.border, C.hover, c.hov);
        txt = C.text;
    }
    FillRound(dc, rc, S(kRadiusControl), fill, border);
    Text(dc, c.text, rc, strong ? fBold : fText, txt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    FocusRing(dc, rc, S(kRadiusControl), c);
}

void PaintToggle(HDC dc, const RECT& rc, const Ctl& c) {
    const int sw = S(38), sh = S(22);
    const int x0 = S(3);
    const int y = (rc.bottom - sh) / 2;
    RECT pill{x0, y, x0 + sw, y + sh};
    const COLORREF off = Mix(C.control, C.hover, c.hov);
    const COLORREF on = Mix(C.accent, C.accentHover, c.hov);
    const COLORREF track = Mix(off, on, c.onT);
    FillRound(dc, pill, sh / 2, track, Mix(Mix(C.border, C.hover, c.hov), on, c.onT));
    const float kr = sh / 2.0f - S(3);
    const float kx = x0 + sh / 2.0f + (sw - sh) * c.onT;
    DotF(dc, kx, y + sh / 2.0f, kr, Mix(C.dim, C.text, (std::max)(c.onT, c.hov * 0.5f)));
    if (c.foc > 0.01f) {
        RECT fr{pill.left - S(2), pill.top - S(2), pill.right + S(2), pill.bottom + S(2)};
        StrokeRound(dc, fr, (fr.bottom - fr.top) / 2, Mix(C.card, C.focus, c.foc), S(2) * 1.0f);
    }
    RECT t{x0 + sw + S(10), 0, rc.right, rc.bottom};
    Text(dc, c.text, t, fText, C.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}

RECT SliderTrack(const RECT& rc) {
    const int valueW = S(34);
    return {S(13), rc.bottom / 2 - S(2), rc.right - valueW - S(10), rc.bottom / 2 + S(2)};
}

void PaintSlider(HDC dc, const RECT& rc, const Ctl& c) {
    const RECT tr = SliderTrack(rc);
    FillRound(dc, tr, S(2), C.control, C.control);
    const int x = tr.left + (tr.right - tr.left) * c.value / 100;
    RECT fill{tr.left, tr.top, x, tr.bottom};
    if (x > tr.left + S(2)) FillRound(dc, fill, S(2), C.accent, C.accent);
    const float cy = rc.bottom / 2.0f;
    const float r = S(8) + S(2) * c.hov;
    if (c.hov > 0.01f) DotF(dc, static_cast<float>(x), cy, r + S(4) * c.hov, Mix(C.card, C.accent, 0.18f * c.hov));
    DotF(dc, static_cast<float>(x), cy, r, Mix(C.text, RGB(255, 255, 255), c.hov));
    if (c.foc > 0.01f) RingF(dc, static_cast<float>(x), cy, r + S(3), Mix(C.card, C.focus, c.foc), S(2) * 1.0f);
    RECT v{tr.right + S(8), 0, rc.right, rc.bottom};
    Text(dc, std::to_wstring(c.value), v, fBold, C.text, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
}

void PaintKey(HDC dc, const RECT& rc, const Ctl& c) {
    const COLORREF fill = Mix(C.control, C.hover, c.hov);
    FillRound(dc, rc, S(kRadiusControl), fill, c.capturing ? fill : Mix(C.border, C.hover, c.hov));
    if (c.capturing) {
        RECT r = rc;
        InflateRect(&r, -1, -1);
        StrokeRound(dc, r, S(kRadiusControl), C.accent, S(2) * 1.0f);
    }
    std::wstring t;
    COLORREF col;
    HFONT f = fBold;
    if (c.capturing) {
        t = L"Press any key, mouse or HOTAS button …   Del clears, Esc cancels";
        col = C.accentHover;
        f = fSmall;
    } else if (c.key.IsSet()) {
        t = HotkeyText(c.key);
        col = C.text;
    } else {
        t = L"Click to set";
        col = C.dim;
        f = fText;
    }
    RECT tr = rc;
    tr.left += S(14);
    tr.right -= S(10);
    Text(dc, t, tr, f, col, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (!c.capturing) FocusRing(dc, rc, S(kRadiusControl), c);
}

void Paint(HWND h) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(mem, bmp);
    HBRUSH bg = CreateSolidBrush(C.card);
    FillRect(mem, &rc, bg);
    DeleteObject(bg);
    SetBkMode(mem, TRANSPARENT);
    if (const Ctl* c = Get(h)) {
        switch (c->kind) {
            case kButton: PaintButton(mem, rc, *c); break;
            case kToggle: PaintToggle(mem, rc, *c); break;
            case kSlider: PaintSlider(mem, rc, *c); break;
            case kKey: PaintKey(mem, rc, *c); break;
        }
    }
    BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(h, &ps);
}

void SetSlider(HWND h, Ctl* c, int v) {
    v = (std::max)(0, (std::min)(100, v));
    if (v != c->value) {
        c->value = v;
        InvalidateRect(h, nullptr, FALSE);
        NotifyParent(h, kSliderChanged);
    }
}

void SliderFromMouse(HWND h, Ctl* c, int mx) {
    RECT rc;
    GetClientRect(h, &rc);
    const RECT tr = SliderTrack(rc);
    SetSlider(h, c, (mx - tr.left) * 100 / (std::max)(1, static_cast<int>(tr.right - tr.left)));
}

UINT CurrentMods() {
    UINT m = 0;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= MOD_CONTROL;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= MOD_SHIFT;
    if (GetKeyState(VK_MENU) & 0x8000) m |= MOD_ALT;
    return m;
}

void StopCapture(HWND h, Ctl* c) {
    if (!c->capturing) return;
    c->capturing = false;
    Changed(h, c);
    NotifyParent(h, kKeyCaptureEnd);
}

void BeginCapture(HWND h, Ctl* c) {
    if (c->capturing) return;
    c->capturing = true;
    Changed(h, c);
    NotifyParent(h, kKeyCaptureBegin);
}

// Knopf oder Schalter per Tastatur auslösen (kurzes Aufleuchten als Rückmeldung)
void Activate(HWND h, Ctl* c) {
    c->prs = 1.0f;
    if (c->kind == kToggle) c->on = !c->on;
    Changed(h, c);
    NotifyParent(h, BN_CLICKED);
}

LRESULT CALLBACK Proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Ctl* c = Get(h);
    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            auto* ci = static_cast<CreateInfo*>(cs->lpCreateParams);
            Ctl* n = new Ctl;
            n->kind = ci->kind;
            n->bkind = ci->bkind;
            n->text = cs->lpszName ? cs->lpszName : L"";
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(n));
            break;
        }
        case WM_NCDESTROY:
            KillTimer(h, kAnimTimer);
            delete c;
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            break;
        case WM_PAINT:
            Paint(h);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_TIMER:
            if (c && wp == kAnimTimer) StepAnimation(h, c);
            return 0;
        case WM_SETTEXT:
            if (c) {
                c->text = reinterpret_cast<const wchar_t*>(lp);
                InvalidateRect(h, nullptr, FALSE);
            }
            break;
        case WM_SETFOCUS:
            if (c) {
                c->focused = true;
                // wie :focus-visible: Ring nur, wenn der Fokus per Tastatur kam
                c->focusVisible = !(GetKeyState(VK_LBUTTON) & 0x8000);
                Changed(h, c);
            }
            return 0;
        case WM_KILLFOCUS:
            if (c) {
                c->focused = false;
                if (c->kind == kKey) StopCapture(h, c);
                Changed(h, c);
            }
            return 0;
        case WM_MOUSEMOVE:
            if (c && !c->hover) {
                c->hover = true;
                TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
                TrackMouseEvent(&t);
                Changed(h, c);
            }
            if (c && c->kind == kSlider && c->dragging) SliderFromMouse(h, c, GET_X_LPARAM(lp));
            return 0;
        case WM_MOUSELEAVE:
            if (c) {
                c->hover = false;
                Changed(h, c);
            }
            return 0;
        case WM_LBUTTONDOWN:
            if (!c) return 0;
            SetCapture(h);
            if (GetFocus() != h) SetFocus(h);
            c->focusVisible = false;
            if (c->kind == kSlider) {
                c->dragging = true;
                SliderFromMouse(h, c, GET_X_LPARAM(lp));
            } else if (c->kind == kKey) {
                BeginCapture(h, c);
            } else {
                c->pressed = true;
            }
            Changed(h, c);
            return 0;
        case WM_LBUTTONUP: {
            if (!c) return 0;
            ReleaseCapture();
            const POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            RECT rc;
            GetClientRect(h, &rc);
            const bool inside = PtInRect(&rc, pt) != 0;
            if (c->kind == kSlider) {
                c->dragging = false;
            } else if (c->kind != kKey && c->pressed) {
                c->pressed = false;
                if (inside) {
                    if (c->kind == kToggle) c->on = !c->on;
                    Changed(h, c);
                    NotifyParent(h, BN_CLICKED);
                }
            }
            Changed(h, c);
            return 0;
        }
        case WM_MOUSEWHEEL:
            if (c && c->kind == kSlider) {
                SetSlider(h, c, c->value + (GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 2 : -2));
                return 0;
            }
            break;
        case WM_GETDLGCODE: {
            if (!c) break;
            if (c->kind == kKey && c->capturing) return DLGC_WANTALLKEYS;
            LRESULT code = DLGC_WANTCHARS;  // Leertaste ohne Warnton
            if (c->kind == kSlider) code |= DLGC_WANTARROWS;
            const MSG* m = reinterpret_cast<const MSG*>(lp);
            if (m && m->message == WM_KEYDOWN && m->wParam == VK_RETURN) code |= DLGC_WANTMESSAGE;
            return code;
        }
        case WM_CHAR:
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            if (!c) break;
            const UINT vk = static_cast<UINT>(wp);
            if (c->kind == kKey && c->capturing) {
                if (vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN) return 0;
                if (vk == VK_ESCAPE) {
                    StopCapture(h, c);
                    return 0;
                }
                if (vk == VK_DELETE || vk == VK_BACK) {
                    c->key = Hotkey{};
                } else {
                    c->key.vk = vk;
                    c->key.mods = CurrentMods();
                }
                StopCapture(h, c);
                NotifyParent(h, kKeyChanged);
                return 0;
            }
            if (msg != WM_KEYDOWN) break;
            c->focusVisible = true;
            if (c->kind == kSlider) {
                switch (vk) {
                    case VK_LEFT: case VK_DOWN: SetSlider(h, c, c->value - 1); return 0;
                    case VK_RIGHT: case VK_UP: SetSlider(h, c, c->value + 1); return 0;
                    case VK_PRIOR: SetSlider(h, c, c->value + 10); return 0;
                    case VK_NEXT: SetSlider(h, c, c->value - 10); return 0;
                    case VK_HOME: SetSlider(h, c, 0); return 0;
                    case VK_END: SetSlider(h, c, 100); return 0;
                }
            } else if (vk == VK_SPACE || vk == VK_RETURN) {
                if (c->kind == kKey) {
                    BeginCapture(h, c);
                } else {
                    Activate(h, c);
                }
                return 0;
            }
            Changed(h, c);
            break;
        }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

HWND MakeCtl(HWND parent, int id, Kind kind, ButtonKind bkind, const wchar_t* text, int x, int y, int w, int h) {
    CreateInfo ci{kind, bkind};
    return CreateWindowExW(0, kClass, text ? text : L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP, S(x), S(y), S(w), S(h),
                           parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), &ci);
}

}  // namespace

int S(int v) { return MulDiv(v, static_cast<int>(g_dpi), 96); }

COLORREF Mix(COLORREF a, COLORREF b, float t) {
    t = (std::max)(0.0f, (std::min)(1.0f, t));
    auto ch = [t](int x, int y) { return static_cast<BYTE>(std::lround(x + (y - x) * t)); };
    return RGB(ch(GetRValue(a), GetRValue(b)), ch(GetGValue(a), GetGValue(b)), ch(GetBValue(a), GetBValue(b)));
}

void Init(HINSTANCE inst) {
    g_dpi = GetDpiForSystem();
    EnsureGdiplus();
    const wchar_t* face = FontExists(L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
    const wchar_t* display = FontExists(L"Segoe UI Variable Display") ? L"Segoe UI Variable Display" : L"Segoe UI";
    // Klare Stufen: 24 Titel / 21 Kennzahl / 15 Abschnitt / 14 Text / 12 Hinweis.
    // Segoe UI hat gleich breite Ziffern (wie tabular-nums): Kennzahlen springen nicht.
    fText = MakeFont(face, 14, FW_NORMAL);
    fSmall = MakeFont(face, 12, FW_NORMAL);
    fBold = MakeFont(face, 14, FW_SEMIBOLD);
    fTitle = MakeFont(display, 24, FW_SEMIBOLD);
    fValue = MakeFont(display, 21, FW_SEMIBOLD);
    fCaption = MakeFont(display, 15, FW_SEMIBOLD);
    g_controlBrush = CreateSolidBrush(C.control);

    // Dunkle Darstellung für Auswahllisten (Windows 10 1809+; ohne Wirkung auf älteren Systemen)
    if (HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        using SetPreferredAppMode = int(WINAPI*)(int);
        if (auto f = reinterpret_cast<SetPreferredAppMode>(GetProcAddress(ux, MAKEINTRESOURCEA(135)))) f(2);
    }

    WNDCLASSW wc{};
    wc.lpfnWndProc = Proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_HAND);
    wc.lpszClassName = kClass;
    RegisterClassW(&wc);
}

void Shutdown() {
    for (HFONT* f : {&fText, &fSmall, &fBold, &fTitle, &fValue, &fCaption}) {
        if (*f) DeleteObject(*f);
        *f = nullptr;
    }
    if (g_controlBrush) DeleteObject(g_controlBrush);
    g_controlBrush = nullptr;
    if (g_gdip) Gdiplus::GdiplusShutdown(g_gdip);
    g_gdip = 0;
}

void FillRound(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF border) {
    EnsureGdiplus();
    Gdiplus::Graphics g(dc);
    Prepare(g);
    const float x = static_cast<float>(r.left), y = static_cast<float>(r.top);
    const float w = static_cast<float>(r.right - r.left), h = static_cast<float>(r.bottom - r.top);
    Gdiplus::GraphicsPath p;
    RoundPath(p, x, y, w, h, static_cast<float>(radius));
    Gdiplus::SolidBrush b(GColor(fill));
    g.FillPath(&b, &p);
    if (border != fill) {
        Gdiplus::GraphicsPath pb;
        RoundPath(pb, x + 0.5f, y + 0.5f, w - 1, h - 1, radius - 0.5f);
        Gdiplus::Pen pen(GColor(border), 1.0f);
        g.DrawPath(&pen, &pb);
    }
}

void FillRoundAlpha(HDC dc, const RECT& r, int radius, COLORREF fill, BYTE alpha) {
    EnsureGdiplus();
    Gdiplus::Graphics g(dc);
    Prepare(g);
    Gdiplus::GraphicsPath p;
    RoundPath(p, static_cast<float>(r.left), static_cast<float>(r.top), static_cast<float>(r.right - r.left),
              static_cast<float>(r.bottom - r.top), static_cast<float>(radius));
    Gdiplus::SolidBrush b(GColor(fill, alpha));
    g.FillPath(&b, &p);
}

void StrokeRound(HDC dc, const RECT& r, int radius, COLORREF col, float width) {
    EnsureGdiplus();
    Gdiplus::Graphics g(dc);
    Prepare(g);
    const float hw = width / 2;
    Gdiplus::GraphicsPath p;
    RoundPath(p, r.left + hw, r.top + hw, r.right - r.left - width, r.bottom - r.top - width, radius - hw);
    Gdiplus::Pen pen(GColor(col), width);
    g.DrawPath(&pen, &p);
}

void Text(HDC dc, const std::wstring& s, RECT r, HFONT f, COLORREF c, UINT fmt) {
    HGDIOBJ of = SelectObject(dc, f);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    // Große Überschriften etwas enger setzen (negatives Tracking), ab 125 % Skalierung sichtbar
    const int extra = (f == fTitle && g_dpi >= 120) ? -1 : 0;
    const int oldExtra = SetTextCharacterExtra(dc, extra);
    DrawTextW(dc, s.c_str(), -1, &r, fmt | DT_NOPREFIX);
    SetTextCharacterExtra(dc, oldExtra);
    SelectObject(dc, of);
}

void Dot(HDC dc, int cx, int cy, int r, COLORREF c) {
    DotF(dc, static_cast<float>(cx), static_cast<float>(cy), r + 0.5f, c);
}

HWND Button(HWND parent, int id, const wchar_t* text, int x, int y, int w, int h, ButtonKind kind) {
    return MakeCtl(parent, id, kButton, kind, text, x, y, w, h);
}
void ButtonSetSelected(HWND b, bool selected) {
    if (Ctl* c = Get(b); c && c->selected != selected) {
        c->selected = selected;
        InvalidateRect(b, nullptr, FALSE);
    }
}
void ButtonSetText(HWND b, const std::wstring& text) {
    if (Ctl* c = Get(b); c && c->text != text) SetWindowTextW(b, text.c_str());
}

HWND Toggle(HWND parent, int id, const wchar_t* text, int x, int y, int w, int h) {
    return MakeCtl(parent, id, kToggle, kNormal, text, x, y, w, h);
}
void ToggleSet(HWND t, bool on) {
    if (Ctl* c = Get(t); c && c->on != on) {
        c->on = on;
        if (!IsWindowVisible(t)) {
            c->onT = on ? 1.0f : 0.0f;  // beim Aufbau nicht animieren
            InvalidateRect(t, nullptr, FALSE);
        } else {
            Changed(t, c);
        }
    }
}
bool ToggleGet(HWND t) {
    const Ctl* c = Get(t);
    return c && c->on;
}

HWND Slider(HWND parent, int id, int x, int y, int w, int h) { return MakeCtl(parent, id, kSlider, kNormal, L"", x, y, w, h); }
void SliderSet(HWND s, int v) {
    if (Ctl* c = Get(s); c && c->value != v) {
        c->value = (std::max)(0, (std::min)(100, v));
        InvalidateRect(s, nullptr, FALSE);
    }
}
int SliderGet(HWND s) {
    const Ctl* c = Get(s);
    return c ? c->value : 0;
}

HWND KeyBox(HWND parent, int id, int x, int y, int w, int h) { return MakeCtl(parent, id, kKey, kNormal, L"", x, y, w, h); }
void KeySet(HWND k, const Hotkey& hk) {
    if (Ctl* c = Get(k)) {
        c->key = hk;
        InvalidateRect(k, nullptr, FALSE);
    }
}
Hotkey KeyGet(HWND k) {
    const Ctl* c = Get(k);
    return c ? c->key : Hotkey{};
}

namespace {
JoystickNamer g_namer = nullptr;
}
void SetJoystickNamer(JoystickNamer f) { g_namer = f; }

void KeyFinishCapture(HWND k, const Hotkey& hk) {
    Ctl* c = Get(k);
    if (!c || !c->capturing) return;
    c->key = hk;
    StopCapture(k, c);
    NotifyParent(k, kKeyChanged);
}

bool KeyCapturing(HWND k) {
    const Ctl* c = Get(k);
    return c && c->capturing;
}

void Caption(HDC dc, const std::wstring& text, RECT r, COLORREF col) {
    // Normale Schreibweise, halbfett: ruhig und freundlich
    Text(dc, text, r, fCaption, col, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

std::wstring HotkeyText(const Hotkey& h) {
    if (h.IsJoy()) {
        std::wstring dev = g_namer ? g_namer(h.joy) : std::wstring();
        if (dev.empty()) dev = L"Joystick (not connected)";
        return dev + L"  \u00B7  Button " + std::to_wstring(h.button + 1);
    }
    if (!h.vk) return {};
    std::wstring s;
    if (h.mods & MOD_CONTROL) s += L"Ctrl + ";
    if (h.mods & MOD_SHIFT) s += L"Shift + ";
    if (h.mods & MOD_ALT) s += L"Alt + ";
    switch (h.vk) {
        case VK_MBUTTON: return s + L"Middle mouse button";
        case VK_XBUTTON1: return s + L"Mouse button 4";
        case VK_XBUTTON2: return s + L"Mouse button 5";
    }
    UINT sc = MapVirtualKeyW(h.vk, MAPVK_VK_TO_VSC);
    switch (h.vk) {  // Tasten mit "erweitertem" Scancode
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_PRIOR: case VK_NEXT:
        case VK_END: case VK_HOME: case VK_INSERT: case VK_DELETE: case VK_DIVIDE: case VK_NUMLOCK:
            sc |= 0x100;
            break;
    }
    wchar_t name[64] = {};
    if (GetKeyNameTextW(static_cast<LONG>(sc << 16), name, 64) > 0) {
        s += name;
    } else {
        wchar_t b[16];
        swprintf_s(b, L"Key %u", h.vk);
        s += b;
    }
    return s;
}

HICON AppIcon(int size) {
    // Geglättetes Symbol mit echtem Alphakanal: Koralle-Kreis, heller Ring und Punkt
    EnsureGdiplus();
    Gdiplus::Bitmap bmp(size, size, PixelFormat32bppARGB);
    {
        Gdiplus::Graphics g(&bmp);
        Prepare(g);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));
        const float s = static_cast<float>(size);
        Gdiplus::SolidBrush fill(GColor(C.accent));
        g.FillEllipse(&fill, 0.5f, 0.5f, s - 1, s - 1);
        const COLORREF ink = RGB(255, 250, 247);
        const float rr = s * 5 / 16, pw = (std::max)(1.0f, s / 12);
        Gdiplus::Pen ring(GColor(ink), pw);
        g.DrawEllipse(&ring, s / 2 - rr, s / 2 - rr, 2 * rr, 2 * rr);
        const float dr = (std::max)(1.0f, s / 10);
        Gdiplus::SolidBrush dot(GColor(ink));
        g.FillEllipse(&dot, s / 2 - dr, s / 2 - dr, 2 * dr, 2 * dr);
    }
    HICON icon = nullptr;
    bmp.GetHICON(&icon);
    return icon;
}

HWND Combo(HWND parent, int id, int x, int y, int w, int h, bool editable) {
    HWND c = CreateWindowExW(0, L"COMBOBOX", L"",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | (editable ? CBS_DROPDOWN : CBS_DROPDOWNLIST) | WS_VSCROLL,
                             S(x), S(y), S(w), S(h) * 8, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                             GetModuleHandleW(nullptr), nullptr);
    SetWindowTheme(c, L"DarkMode_CFD", nullptr);
    SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(fText), TRUE);
    SendMessageW(c, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), S(h) - S(8));  // Höhe des Feldes
    return c;
}

HBRUSH ControlBrush() { return g_controlBrush; }

void DarkTitleBar(HWND wnd) {
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(wnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    const COLORREF cap = C.bg, txt = C.text;
    DwmSetWindowAttribute(wnd, 35 /*DWMWA_CAPTION_COLOR*/, &cap, sizeof(cap));
    DwmSetWindowAttribute(wnd, 36 /*DWMWA_TEXT_COLOR*/, &txt, sizeof(txt));
}

}  // namespace ui
