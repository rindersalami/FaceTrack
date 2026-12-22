#include "curve_editor.h"

#include <windowsx.h>

#include <cmath>
#include <cstdio>

#include "ui.h"

namespace {

const wchar_t kClass[] = L"FaceTrackCurveEditor";
constexpr int kMarginL = 40, kMarginR = 12, kMarginT = 12, kMarginB = 30;
constexpr int kPointR = 5;

struct EditorData {
    AxisSettings* axis = nullptr;
    bool rotation = true;
    bool neg = false;  // - Seite: gespiegelt gezeichnet (Kopf-Eingang wächst nach links)
    float live = 0;
    bool liveValid = false;
    int drag = -1;   // Index des gezogenen Punkts
    int hover = -1;  // Punkt unter der Maus
    bool tracking = false;
};

EditorData* Data(HWND h) { return reinterpret_cast<EditorData*>(GetWindowLongPtrW(h, GWLP_USERDATA)); }

float MaxIn(const EditorData* d) { return d->neg ? d->axis->maxInNeg : d->axis->maxIn; }
float MaxOut(const EditorData* d) { return d->neg ? d->axis->maxOutNeg : d->axis->maxOut; }
Curve& Cv(EditorData* d) { return d->neg ? d->axis->curveNeg : d->axis->curve; }

RECT Plot(HWND h) {
    RECT rc;
    GetClientRect(h, &rc);
    return {kMarginL, kMarginT, rc.right - kMarginR, rc.bottom - kMarginB};
}

int ToPx(const RECT& p, float in, float maxIn, bool flip) {
    const int dx = static_cast<int>(std::lround((p.right - p.left) * (in / maxIn)));
    return flip ? p.right - dx : p.left + dx;
}
int ToPy(const RECT& p, float out, float maxOut) {
    return p.bottom - static_cast<int>(std::lround((p.bottom - p.top) * (out / maxOut)));
}

void FromPx(const RECT& p, int x, int y, const EditorData* d, float& in, float& out) {
    const float mi = MaxIn(d), mo = MaxOut(d);
    const float fx = static_cast<float>(x - p.left);
    in = mi * fx / static_cast<float>(p.right - p.left);
    out = mo * static_cast<float>(p.bottom - y) / static_cast<float>(p.bottom - p.top);
    in = in < 0.01f * mi ? 0.01f * mi : (in > mi ? mi : in);
    out = out < 0 ? 0 : (out > mo ? mo : out);
}

int HitPoint(HWND h, int x, int y) {
    EditorData* d = Data(h);
    if (!d || !d->axis || d->axis->linear) return -1;
    const RECT p = Plot(h);
    const Curve& c = Cv(d);
    for (size_t i = 0; i < c.points.size(); ++i) {
        const auto& pt = c.points[i];
        const int px = ToPx(p, pt.in, MaxIn(d), false), py = ToPy(p, pt.out, MaxOut(d));
        if (std::abs(px - x) <= kPointR + 3 && std::abs(py - y) <= kPointR + 3) return static_cast<int>(i);
    }
    return -1;
}

void Notify(HWND h) { SendMessageW(GetParent(h), WM_CURVE_CHANGED, GetDlgCtrlID(h), 0); }

void Paint(HWND h) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    HGDIOBJ oldFont = SelectObject(mem, ui::fSmall);

    HBRUSH bg = CreateSolidBrush(RGB(20, 22, 27));
    FillRect(mem, &rc, bg);
    DeleteObject(bg);
    SetBkMode(mem, TRANSPARENT);

    EditorData* d = Data(h);
    if (d && d->axis) {
        const AxisSettings& a = *d->axis;
        const Curve& cv = Cv(d);
        const float mi = MaxIn(d), mo = MaxOut(d);
        const bool flip = false;  // beide Seiten gleich: 0 links
        const RECT p = Plot(h);
        const wchar_t* unit = d->rotation ? L"°" : L" cm";

        // Raster + Beschriftung
        HPEN grid = CreatePen(PS_SOLID, 1, RGB(35, 39, 46));
        HGDIOBJ oldPen = SelectObject(mem, grid);
        SetTextColor(mem, ui::C.dim);
        for (int i = 0; i <= 6; ++i) {
            const float v = mi * i / 6.0f;
            const int x = ToPx(p, v, mi, flip);
            MoveToEx(mem, x, p.top, nullptr);
            LineTo(mem, x, p.bottom);
            if (i % 2 == 0) {  // jede zweite Zahl: schmalerer Graph
                wchar_t b[32];
                swprintf_s(b, L"%.0f", v);
                RECT t{x - 20, p.bottom + 4, x + 20, p.bottom + 20};
                DrawTextW(mem, b, -1, &t, DT_CENTER | DT_SINGLELINE);
            }
        }
        for (int i = 0; i <= 6; ++i) {
            const int y = p.bottom - (p.bottom - p.top) * i / 6;
            MoveToEx(mem, p.left, y, nullptr);
            LineTo(mem, p.right, y);
            wchar_t b[32];
            swprintf_s(b, L"%.0f", mo * i / 6.0f);
            RECT t{0, y - 8, p.left - 6, y + 8};
            DrawTextW(mem, b, -1, &t, DT_RIGHT | DT_SINGLELINE);
        }
        SelectObject(mem, oldPen);
        DeleteObject(grid);

        wchar_t lbl[96];
        if (flip) swprintf_s(lbl, L"\x2190  Head, max %.0f%ls", mi, unit);
        else swprintf_s(lbl, L"Head, max %.0f%ls  \x2192", mi, unit);
        RECT tl{p.left, p.bottom + 15, p.right, p.bottom + 30};
        DrawTextW(mem, lbl, -1, &tl, (flip ? DT_LEFT : DT_RIGHT) | DT_SINGLELINE);
        swprintf_s(lbl, L"View, max %.0f%ls", mo, unit);
        RECT to{p.left + 6, p.top + 2, p.right - 6, p.top + 18};
        SetTextColor(mem, ui::C.accentHover);
        DrawTextW(mem, lbl, -1, &to, (flip ? DT_RIGHT : DT_LEFT) | DT_SINGLELINE);
        // Seite
        HGDIOBJ f2 = SelectObject(mem, ui::fBold);
        SetTextColor(mem, ui::C.text);
        RECT ts{p.left, p.top + 2, p.right, p.top + 18};
        DrawTextW(mem, d->neg ? L"\x2013 side" : L"+ side", -1, &ts, DT_CENTER | DT_SINGLELINE);
        SelectObject(mem, f2);

        // 1:1-Linie zur Orientierung
        HPEN diag = CreatePen(PS_DOT, 1, RGB(68, 74, 86));
        oldPen = SelectObject(mem, diag);
        const float m = mi < mo ? mi : mo;
        MoveToEx(mem, ToPx(p, 0, mi, flip), ToPy(p, 0, mo), nullptr);
        LineTo(mem, ToPx(p, m, mi, flip), ToPy(p, m, mo));
        SelectObject(mem, oldPen);
        DeleteObject(diag);

        // Kurve
        HPEN curvePen = CreatePen(PS_SOLID, 2, a.enabled ? ui::C.accent : RGB(92, 98, 110));
        oldPen = SelectObject(mem, curvePen);
        const int steps = p.right - p.left;
        for (int i = 0; i <= steps; ++i) {
            const float in = mi * i / steps;
            float out = a.MapSide(in, d->neg);
            out = out > mo ? mo : out;
            const int x = ToPx(p, in, mi, flip), y = ToPy(p, out, mo);
            if (i == 0) MoveToEx(mem, x, y, nullptr);
            else LineTo(mem, x, y);
        }
        SelectObject(mem, oldPen);
        DeleteObject(curvePen);

        // Punkte
        for (const auto& pt : cv.points)
            if (!a.linear) ui::Dot(mem, ToPx(p, pt.in, mi, flip), ToPy(p, pt.out, mo), kPointR, ui::C.text);

        // Werte des gegriffenen (oder überfahrenen) Punkts direkt daneben
        const int sel = d->drag >= 0 ? d->drag : d->hover;
        if (!a.linear && sel >= 0 && sel < static_cast<int>(cv.points.size())) {
            const CurvePoint& pt = cv.points[sel];
            const int x = ToPx(p, pt.in, mi, flip), y = ToPy(p, pt.out, mo);
            ui::Dot(mem, x, y, kPointR + 2, ui::C.accent);
            ui::Dot(mem, x, y, kPointR - 1, ui::C.text);
            wchar_t v[96];
            swprintf_s(v, L"Head %s%.1f%ls  \x2192  View %s%.1f%ls", d->neg ? L"\x2013" : L"", pt.in, unit,
                       d->neg ? L"\x2013" : L"", pt.out, unit);
            HGDIOBJ of = SelectObject(mem, ui::fBold);
            SIZE sz{};
            GetTextExtentPoint32W(mem, v, static_cast<int>(wcslen(v)), &sz);
            const int bw = sz.cx + 16, bh = sz.cy + 8;
            int bx = flip ? x - 12 - bw : x + 12;
            int by = y - bh - 8;
            if (bx < p.left) bx = x + 12;
            if (bx + bw > p.right) bx = x - 12 - bw;
            if (by < p.top) by = y + 10;
            RECT br{bx, by, bx + bw, by + bh};
            ui::FillRoundAlpha(mem, br, 4, ui::C.bg, 235);
            ui::Text(mem, v, br, ui::fBold, ui::C.text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(mem, of);
        }

        // Live-Wert, nur auf der Seite, auf der der Kopf gerade ist
        const bool mySide = d->neg ? d->live < 0 : d->live >= 0;
        if (d->liveValid && mySide) {
            float in = std::fabs(d->live);
            in = in > mi ? mi : in;
            float out = a.MapSide(in, d->neg);
            out = out > mo ? mo : out;
            const int x = ToPx(p, in, mi, flip), y = ToPy(p, out, mo);
            HPEN live = CreatePen(PS_DOT, 1, ui::C.good);
            HGDIOBJ op = SelectObject(mem, live);
            MoveToEx(mem, x, p.bottom, nullptr);
            LineTo(mem, x, y);
            LineTo(mem, flip ? p.right : p.left, y);
            SelectObject(mem, op);
            DeleteObject(live);
            ui::Dot(mem, x, y, 6, ui::C.good);

            swprintf_s(lbl, L"now %+.1f%ls \x2192 %+.1f%ls", d->live, unit, d->live < 0 ? -out : out, unit);
            SetTextColor(mem, ui::C.good);
            RECT tlive{p.left + 6, p.top + 20, p.right - 6, p.top + 36};
            DrawTextW(mem, lbl, -1, &tlive, (flip ? DT_RIGHT : DT_LEFT) | DT_SINGLELINE);
        }
    }

    BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldFont);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(h, &ps);
}

LRESULT CALLBACK Proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    EditorData* d = Data(h);
    switch (msg) {
        case WM_NCCREATE:
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(new EditorData));
            break;
        case WM_NCDESTROY:
            delete d;
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            break;
        case WM_PAINT:
            Paint(h);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_LBUTTONDOWN: {
            if (!d || !d->axis) return 0;
            const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            if (d->axis->linear) {  // erster Klick holt nur die eigene Kurve zurück, ohne sie zu ändern
                d->axis->linear = false;
                Notify(h);
                return 0;
            }
            int hit = HitPoint(h, x, y);
            if (hit < 0) {
                const RECT p = Plot(h);
                if (x < p.left || x > p.right || y < p.top || y > p.bottom) return 0;
                CurvePoint np;
                FromPx(p, x, y, d, np.in, np.out);
                Cv(d).points.push_back(np);
                Cv(d).Sort();
                hit = HitPoint(h, x, y);
                Notify(h);
            }
            d->drag = hit;
            SetCapture(h);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSELEAVE:
            if (d) {
                d->tracking = false;
                if (d->hover >= 0) {
                    d->hover = -1;
                    InvalidateRect(h, nullptr, FALSE);
                }
            }
            return 0;
        case WM_MOUSEMOVE:
            if (d && d->axis && d->drag < 0) {
                if (!d->tracking) {
                    TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
                    TrackMouseEvent(&tme);
                    d->tracking = true;
                }
                const int hit = HitPoint(h, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
                if (hit != d->hover) {
                    d->hover = hit;
                    InvalidateRect(h, nullptr, FALSE);
                }
            }
            if (d && d->axis && d->drag >= 0 && d->drag < static_cast<int>(Cv(d).points.size())) {
                const RECT p = Plot(h);
                Curve& c = Cv(d);
                CurvePoint& pt = c.points[d->drag];
                FromPx(p, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), d, pt.in, pt.out);
                const CurvePoint moved = pt;
                c.Sort();
                d->drag = -1;
                for (size_t i = 0; i < c.points.size(); ++i) {
                    if (c.points[i].in == moved.in && c.points[i].out == moved.out) d->drag = static_cast<int>(i);
                }
                InvalidateRect(h, nullptr, FALSE);
                Notify(h);
            }
            return 0;
        case WM_LBUTTONUP:
            if (d) {
                d->hover = d->drag;  // Werte bleiben stehen, solange die Maus auf dem Punkt ist
                d->drag = -1;
                InvalidateRect(h, nullptr, FALSE);
            }
            ReleaseCapture();
            return 0;
        case WM_RBUTTONDOWN: {
            if (!d || !d->axis) return 0;
            const int hit = HitPoint(h, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (hit >= 0 && Cv(d).points.size() > 1) {
                Cv(d).points.erase(Cv(d).points.begin() + hit);
                InvalidateRect(h, nullptr, FALSE);
                Notify(h);
            }
            return 0;
        }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

void RegisterCurveEditorClass(HINSTANCE inst) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = Proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_CROSS);
    wc.lpszClassName = kClass;
    RegisterClassW(&wc);
}

HWND CreateCurveEditor(HWND parent, int id, int x, int y, int w, int h) {
    return CreateWindowExW(0, kClass, L"", WS_CHILD | WS_VISIBLE, x, y, w, h, parent,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
}

void CurveEditorSetAxis(HWND editor, AxisSettings* axis, bool rotation, bool negativeSide) {
    if (EditorData* d = Data(editor)) {
        d->axis = axis;
        d->rotation = rotation;
        d->neg = negativeSide;
        d->drag = -1;
        d->hover = -1;
        InvalidateRect(editor, nullptr, FALSE);
    }
}

void CurveEditorSetLive(HWND editor, float input, bool valid) {
    if (EditorData* d = Data(editor)) {
        if (d->liveValid == valid && std::fabs(d->live - input) < 0.05f) return;
        d->live = input;
        d->liveValid = valid;
        InvalidateRect(editor, nullptr, FALSE);
    }
}
