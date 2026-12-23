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
// Dunkles Grau wie Programme um 2010, Orange als glänzender Akzent
const Palette C = {
    RGB(30, 31, 34),     // bg
    RGB(44, 45, 49),     // card (Gruppenfelder)
    RGB(16, 16, 18),     // border (dunkle Kontur)
    RGB(56, 57, 62),     // control
    RGB(68, 69, 75),     // hover
    RGB(232, 232, 234),  // text
    RGB(160, 161, 168),  // dim
    RGB(236, 124, 62),   // accent (Orange)
    RGB(250, 150, 90),   // accentHover
    RGB(126, 206, 92),   // good (Grün)
    RGB(232, 192, 78),   // warn
    RGB(224, 92, 92),    // bad
    RGB(14, 14, 16),     // preview
    RGB(255, 255, 255),  // onAccent
    RGB(255, 196, 120),  // focus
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
    int value = 50, maxValue = 100;
    bool hideValue = false;  // Regler ohne Zahl rechts (Wert steht woanders)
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

// ---------- Zeichnen der Elemente (Stil um 2010: Verläufe, Glanzkante, dunkle Kontur) ----------

void FocusRing(HDC dc, RECT r, int radius, const Ctl& c) {
    if (c.foc <= 0.01f) return;
    InflateRect(&r, -2, -2);
    StrokeRound(dc, r, radius, Mix(C.card, C.focus, c.foc), 1.0f);
}

// Schrift mit dunklem Schatten 1 px darunter (typisch für 2010)
void ShadowText(HDC dc, const std::wstring& s, RECT r, HFONT f, COLORREF c, UINT fmt, COLORREF shadow) {
    RECT sr = r;
    OffsetRect(&sr, 0, 1);
    Text(dc, s, sr, f, shadow, fmt);
    Text(dc, s, r, f, c, fmt);
}

// Knopf-Körper: Kontur, Verlauf, helle Kante oben
void Bevel(HDC dc, const RECT& rc, int radius, COLORREF top, COLORREF bottom, COLORREF outline, BYTE gloss) {
    FillGradient(dc, rc, radius, top, bottom, outline);
    if (gloss) {
        RECT hl{rc.left + radius / 2 + 1, rc.top + 1, rc.right - radius / 2 - 1, rc.top + 2};
        FillRoundAlpha(dc, hl, 0, RGB(255, 255, 255), gloss);
    }
}

void PaintTab(HDC dc, const RECT& rc, const Ctl& c, bool onPanel) {
    // Erhabener Reiter, der gewählte geht nahtlos in die Fläche darunter über
    HBRUSH bg = CreateSolidBrush(onPanel ? C.card : C.bg);
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    RECT r = rc;
    if (!c.selected) r.top += S(3);
    const COLORREF top = c.selected ? RGB(66, 67, 72) : Mix(RGB(52, 53, 58), RGB(62, 63, 68), c.hov);
    const COLORREF bot = c.selected ? C.card : Mix(RGB(40, 41, 45), RGB(48, 49, 53), c.hov);
    FillTopRound(dc, r, S(4), top, bot, RGB(16, 16, 18));
    if (c.selected) {  // untere Kante offen lassen
        RECT open{r.left + 1, r.bottom - 1, r.right - 1, r.bottom + 1};
        HBRUSH cb = CreateSolidBrush(C.card);
        FillRect(dc, &open, cb);
        DeleteObject(cb);
    }
    RECT hl{r.left + S(3), r.top + 1, r.right - S(3), r.top + 2};
    FillRoundAlpha(dc, hl, 0, RGB(255, 255, 255), c.selected ? 40 : 18);
    ShadowText(dc, c.text, r, c.selected ? fBold : fText, c.selected ? C.text : Mix(C.dim, C.text, c.hov),
               DT_CENTER | DT_VCENTER | DT_SINGLELINE, RGB(10, 10, 12));
    FocusRing(dc, r, S(3), c);
}

void PaintButton(HDC dc, const RECT& rc, const Ctl& c, bool onPanel) {
    if (c.bkind == kTab) {
        PaintTab(dc, rc, c, onPanel);
        return;
    }
    const bool strong = c.bkind == kPrimary || (c.bkind == kSegment && c.selected);
    COLORREF top, bot, outline, txt;
    if (strong) {
        top = Mix(RGB(250, 158, 98), RGB(255, 178, 122), c.hov);
        bot = Mix(RGB(214, 100, 44), RGB(228, 116, 58), c.hov);
        outline = RGB(110, 46, 18);
        txt = RGB(255, 255, 255);
    } else {
        top = Mix(RGB(84, 85, 91), RGB(100, 101, 108), c.hov);
        bot = Mix(RGB(54, 55, 60), RGB(64, 65, 71), c.hov);
        outline = RGB(16, 16, 18);
        txt = C.text;
    }
    if (c.prs > 0.01f) {  // gedrückt: Verlauf kippt (sieht eingedrückt aus)
        const COLORREF t2 = Mix(top, bot, c.prs), b2 = Mix(bot, top, c.prs);
        top = Mix(t2, RGB(0, 0, 0), 0.15f * c.prs);
        bot = b2;
    }
    Bevel(dc, rc, S(kRadiusControl), top, bot, outline, static_cast<BYTE>(strong ? 90 : 38));
    RECT tr = rc;
    if (c.prs > 0.5f) OffsetRect(&tr, 0, 1);
    ShadowText(dc, c.text, tr, strong ? fBold : fText, txt, DT_CENTER | DT_VCENTER | DT_SINGLELINE,
               strong ? RGB(120, 50, 20) : RGB(12, 12, 14));
    FocusRing(dc, rc, S(kRadiusControl), c);
}

void PaintToggle(HDC dc, const RECT& rc, const Ctl& c) {
    // Vertieftes Kästchen mit Haken
    const int bs = S(15);
    const int x0 = S(3);
    const int y = (rc.bottom - bs) / 2;
    RECT box{x0, y, x0 + bs, y + bs};
    FillGradient(dc, box, S(2), Mix(RGB(26, 26, 29), RGB(34, 34, 38), c.hov), Mix(RGB(46, 46, 51), RGB(58, 58, 64), c.hov),
                 Mix(RGB(14, 14, 16), C.accent, 0.5f * c.hov));
    if (c.onT > 0.01f) {
        EnsureGdiplus();
        Gdiplus::Graphics g(dc);
        Prepare(g);
        Gdiplus::Pen pen(GColor(C.accentHover, static_cast<BYTE>(255 * c.onT)), S(2) * 1.0f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        const float bx = static_cast<float>(box.left), by = static_cast<float>(box.top), s = static_cast<float>(bs);
        Gdiplus::PointF pts[3] = {{bx + s * 0.22f, by + s * 0.52f}, {bx + s * 0.43f, by + s * 0.74f}, {bx + s * 0.80f, by + s * 0.26f}};
        g.DrawLines(&pen, pts, 3);
    }
    if (c.foc > 0.01f) {
        RECT fr{box.left - S(2), box.top - S(2), box.right + S(2), box.bottom + S(2)};
        StrokeRound(dc, fr, S(3), Mix(C.card, C.focus, c.foc), 1.0f);
    }
    RECT t{x0 + bs + S(8), 0, rc.right, rc.bottom};
    ShadowText(dc, c.text, t, fText, C.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(12, 12, 14));
}

RECT SliderTrack(const RECT& rc, bool hideValue = false) {
    const int valueW = hideValue ? S(3) : S(34);
    return {S(13), rc.bottom / 2 - S(3), rc.right - valueW - S(10), rc.bottom / 2 + S(3)};
}

void PaintSlider(HDC dc, const RECT& rc, const Ctl& c) {
    const RECT tr = SliderTrack(rc, c.hideValue);
    // vertiefte Rinne mit heller Unterkante
    RECT under{tr.left, tr.top + 1, tr.right, tr.bottom + 1};
    FillRound(dc, under, S(3), RGB(70, 71, 76), RGB(70, 71, 76));
    FillGradient(dc, tr, S(3), RGB(16, 16, 18), RGB(30, 30, 33), RGB(12, 12, 14));
    const int x = tr.left + (tr.right - tr.left) * c.value / c.maxValue;
    RECT fill{tr.left + 1, tr.top + 1, x, tr.bottom - 1};
    if (x > tr.left + S(3)) FillGradient(dc, fill, S(2), RGB(255, 170, 110), RGB(210, 96, 40), RGB(210, 96, 40));
    // gewölbter Griff
    const int r = S(8);
    const float cy = rc.bottom / 2.0f;
    RECT knob{x - r, static_cast<int>(cy) - r, x + r + 1, static_cast<int>(cy) + r + 1};
    FillGradient(dc, knob, r, Mix(RGB(200, 201, 206), RGB(232, 233, 238), c.hov), Mix(RGB(110, 111, 118), RGB(140, 141, 148), c.hov),
                 RGB(14, 14, 16));
    if (c.foc > 0.01f) RingF(dc, static_cast<float>(x), cy, static_cast<float>(r + S(3)), Mix(C.card, C.focus, c.foc), 1.0f);
    if (c.hideValue) return;
    RECT v{tr.right + S(8), 0, rc.right, rc.bottom};
    ShadowText(dc, std::to_wstring(c.value), v, fBold, C.text, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, RGB(12, 12, 14));
}

void PaintKey(HDC dc, const RECT& rc, const Ctl& c) {
    // vertieftes Eingabefeld
    FillGradient(dc, rc, S(kRadiusControl), Mix(RGB(22, 22, 25), RGB(28, 28, 31), c.hov), Mix(RGB(36, 36, 40), RGB(44, 44, 48), c.hov),
                 c.capturing ? C.accent : RGB(14, 14, 16));
    RECT lo{rc.left + 2, rc.bottom, rc.right - 2, rc.bottom + 1};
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
    tr.left += S(10);
    tr.right -= S(8);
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
            case kButton: {
                // Reiter tiefer im Fenster liegen auf einem Gruppenfeld (z. B. Achsen), sonst auf dem Hintergrund
                RECT wr;
                GetWindowRect(h, &wr);
                POINT tl{wr.left, wr.top};
                ScreenToClient(GetParent(h), &tl);
                PaintButton(mem, rc, *c, tl.y > S(60));
                break;
            }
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
    v = (std::max)(0, (std::min)(c->maxValue, v));
    if (v != c->value) {
        c->value = v;
        InvalidateRect(h, nullptr, FALSE);
        NotifyParent(h, kSliderChanged);
    }
}

void SliderFromMouse(HWND h, Ctl* c, int mx) {
    RECT rc;
    GetClientRect(h, &rc);
    const RECT tr = SliderTrack(rc, c->hideValue);
    const int w = (std::max)(1, static_cast<int>(tr.right - tr.left));
    // wenige Schritte: zum nächsten Schritt runden, sonst springt der Griff von der Maus weg
    SetSlider(h, c, ((mx - tr.left) * c->maxValue + (c->maxValue < 100 ? w / 2 : 0)) / w);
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
                SetSlider(h, c, c->value + (GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1 : -1) * (c->maxValue < 100 ? 1 : 2));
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
                    case VK_END: SetSlider(h, c, c->maxValue); return 0;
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
    // Klassisches Segoe UI (Windows 7), nicht die neue "Variable"-Schrift
    const wchar_t* face = L"Segoe UI";
    const wchar_t* display = L"Segoe UI";
    // Klare Stufen: 24 Titel / 21 Kennzahl / 15 Abschnitt / 14 Text / 12 Hinweis.
    // Segoe UI hat gleich breite Ziffern (wie tabular-nums): Kennzahlen springen nicht.
    fText = MakeFont(face, 13, FW_NORMAL);
    fSmall = MakeFont(face, 12, FW_NORMAL);
    fBold = MakeFont(face, 13, FW_SEMIBOLD);
    fTitle = MakeFont(display, 22, FW_BOLD);
    fValue = MakeFont(display, 19, FW_BOLD);
    fCaption = MakeFont(display, 13, FW_BOLD);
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

void FillGradient(HDC dc, const RECT& r, int radius, COLORREF top, COLORREF bottom, COLORREF border) {
    EnsureGdiplus();
    Gdiplus::Graphics g(dc);
    Prepare(g);
    const float x = static_cast<float>(r.left), y = static_cast<float>(r.top);
    const float w = static_cast<float>(r.right - r.left), h = static_cast<float>(r.bottom - r.top);
    Gdiplus::GraphicsPath p;
    RoundPath(p, x, y, w, h, static_cast<float>(radius));
    Gdiplus::LinearGradientBrush b(Gdiplus::PointF(0, y - 0.5f), Gdiplus::PointF(0, y + h + 0.5f), GColor(top), GColor(bottom));
    g.FillPath(&b, &p);
    Gdiplus::GraphicsPath pb;
    RoundPath(pb, x + 0.5f, y + 0.5f, w - 1, h - 1, radius - 0.5f);
    Gdiplus::Pen pen(GColor(border), 1.0f);
    g.DrawPath(&pen, &pb);
}

void FillTopRound(HDC dc, const RECT& r, int radius, COLORREF top, COLORREF bottom, COLORREF border) {
    EnsureGdiplus();
    Gdiplus::Graphics g(dc);
    Prepare(g);
    const float x = static_cast<float>(r.left) + 0.5f, y = static_cast<float>(r.top) + 0.5f;
    const float w = static_cast<float>(r.right - r.left) - 1, h = static_cast<float>(r.bottom - r.top);
    const float d = 2.0f * radius;
    Gdiplus::GraphicsPath p;
    p.AddLine(x, y + h, x, y + radius);
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddLine(x + w, y + radius, x + w, y + h);
    Gdiplus::LinearGradientBrush b(Gdiplus::PointF(0, y - 0.5f), Gdiplus::PointF(0, y + h + 0.5f), GColor(top), GColor(bottom));
    g.FillPath(&b, &p);
    Gdiplus::Pen pen(GColor(border), 1.0f);
    g.DrawPath(&pen, &p);
}

void Panel(HDC dc, const RECT& r, const wchar_t* title) {
    // Gruppenfeld: dunkle Kontur, Fläche, bei Titel ein Kopfband mit Verlauf
    FillGradient(dc, r, S(kRadiusCard), C.card, C.card, C.border);  // einfarbig, damit Elemente nahtlos sitzen
    RECT hl{r.left + S(4), r.top + 1, r.right - S(4), r.top + 2};
    FillRoundAlpha(dc, hl, 0, RGB(255, 255, 255), 22);
    if (title && *title) {
        RECT band{r.left + 1, r.top + 1, r.right - 1, r.top + S(30)};
        EnsureGdiplus();
        {
            Gdiplus::Graphics g(dc);
            Prepare(g);
            Gdiplus::GraphicsPath p;
            const float bx = static_cast<float>(band.left), by = static_cast<float>(band.top);
            const float bw = static_cast<float>(band.right - band.left), bh = static_cast<float>(band.bottom - band.top);
            const float rad = static_cast<float>(S(kRadiusCard) - 1), d = 2 * rad;
            p.AddLine(bx, by + bh, bx, by + rad);
            p.AddArc(bx, by, d, d, 180, 90);
            p.AddArc(bx + bw - d, by, d, d, 270, 90);
            p.AddLine(bx + bw, by + rad, bx + bw, by + bh);
            p.CloseFigure();
            Gdiplus::LinearGradientBrush b(Gdiplus::PointF(0, by - 0.5f), Gdiplus::PointF(0, by + bh + 0.5f), GColor(RGB(70, 71, 77)),
                                           GColor(RGB(52, 53, 58)));
            g.FillPath(&b, &p);
        }
        RECT line{band.left, band.bottom, band.right, band.bottom + 1};
        HBRUSH lb = CreateSolidBrush(C.border);
        FillRect(dc, &line, lb);
        DeleteObject(lb);
        RECT t{band.left + S(kPadCard), band.top, band.right - S(kPadCard), band.bottom};
        ShadowText(dc, title, t, fCaption, C.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(12, 12, 14));
    }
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
        c->value = (std::max)(0, (std::min)(c->maxValue, v));
        InvalidateRect(s, nullptr, FALSE);
    }
}
void SliderHideValue(HWND s) {
    if (Ctl* c = Get(s)) c->hideValue = true;
}
void SliderMax(HWND s, int max) {
    if (Ctl* c = Get(s)) c->maxValue = max;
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
