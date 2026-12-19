#include "curve_editor.h"

#include <windowsx.h>

#include <cmath>
#include <cstdio>

#include "ui.h"

namespace {

const wchar_t kClass[] = L"FaceTrackCurveEditor";
constexpr int kMarginL = 46, kMarginR = 14, kMarginT = 12, kMarginB = 30;
constexpr int kPointR = 5;

struct EditorData {
    AxisSettings* axis = nullptr;
    bool rotation = true;
    float live = 0;
    bool liveValid = false;
    int drag = -1;  // Index des gezogenen Punkts
};

EditorData* Data(HWND h) { return reinterpret_cast<EditorData*>(GetWindowLongPtrW(h, GWLP_USERDATA)); }

RECT Plot(HWND h) {
    RECT rc;
    GetClientRect(h, &rc);
    return {kMarginL, kMarginT, rc.right - kMarginR, rc.bottom - kMarginB};
}

int ToPx(const RECT& p, float in, float maxIn) {
    return p.left + static_cast<int>(std::lround((p.right - p.left) * (in / maxIn)));
}
int ToPy(const RECT& p, float out, float maxOut) {
    return p.bottom - static_cast<int>(std::lround((p.bottom - p.top) * (out / maxOut)));
}

void FromPx(const RECT& p, int x, int y, const AxisSettings& a, float& in, float& out) {
    in = a.maxIn * static_cast<float>(x - p.left) / static_cast<float>(p.right - p.left);
    out = a.maxOut * static_cast<float>(p.bottom - y) / static_cast<float>(p.bottom - p.top);
    in = in < 0.01f * a.maxIn ? 0.01f * a.maxIn : (in > a.maxIn ? a.maxIn : in);
    out = out < 0 ? 0 : (out > a.maxOut ? a.maxOut : out);
}

int HitPoint(HWND h, int x, int y) {
    EditorData* d = Data(h);
    if (!d || !d->axis) return -1;
    const RECT p = Plot(h);
    for (size_t i = 0; i < d->axis->curve.points.size(); ++i) {
        const auto& pt = d->axis->curve.points[i];
        const int px = ToPx(p, pt.in, d->axis->maxIn), py = ToPy(p, pt.out, d->axis->maxOut);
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
        const RECT p = Plot(h);
        const wchar_t* unit = d->rotation ? L"°" : L" cm";

        // Raster + Beschriftung
        HPEN grid = CreatePen(PS_SOLID, 1, RGB(35, 39, 46));
        HGDIOBJ oldPen = SelectObject(mem, grid);
        SetTextColor(mem, ui::C.dim);
        for (int i = 0; i <= 6; ++i) {
            const int x = p.left + (p.right - p.left) * i / 6;
            MoveToEx(mem, x, p.top, nullptr);
            LineTo(mem, x, p.bottom);
            wchar_t b[32];
            swprintf_s(b, L"%.0f", a.maxIn * i / 6.0f);
            RECT t{x - 20, p.bottom + 4, x + 20, p.bottom + 20};
            DrawTextW(mem, b, -1, &t, DT_CENTER | DT_SINGLELINE);
        }
        for (int i = 0; i <= 6; ++i) {
            const int y = p.bottom - (p.bottom - p.top) * i / 6;
            MoveToEx(mem, p.left, y, nullptr);
            LineTo(mem, p.right, y);
            wchar_t b[32];
            swprintf_s(b, L"%.0f", a.maxOut * i / 6.0f);
            RECT t{0, y - 8, p.left - 6, y + 8};
            DrawTextW(mem, b, -1, &t, DT_RIGHT | DT_SINGLELINE);
        }
        SelectObject(mem, oldPen);
        DeleteObject(grid);

        wchar_t lbl[96];
        swprintf_s(lbl, L"Head (input, max %.0f%ls)  \x2192", a.maxIn, unit);
        RECT tl{p.left, p.bottom + 15, p.right, p.bottom + 30};
        DrawTextW(mem, lbl, -1, &tl, DT_RIGHT | DT_SINGLELINE);
        swprintf_s(lbl, L"DCS (output, max %.0f%ls)", a.maxOut, unit);
        RECT to{p.left + 6, p.top + 2, p.right, p.top + 18};
        SetTextColor(mem, ui::C.accentHover);
        DrawTextW(mem, lbl, -1, &to, DT_LEFT | DT_SINGLELINE);

        // 1:1-Linie zur Orientierung
        HPEN diag = CreatePen(PS_DOT, 1, RGB(68, 74, 86));
        oldPen = SelectObject(mem, diag);
        const float m = a.maxIn < a.maxOut ? a.maxIn : a.maxOut;
        MoveToEx(mem, ToPx(p, 0, a.maxIn), ToPy(p, 0, a.maxOut), nullptr);
        LineTo(mem, ToPx(p, m, a.maxIn), ToPy(p, m, a.maxOut));
        SelectObject(mem, oldPen);
        DeleteObject(diag);

        // Kurve
        HPEN curvePen = CreatePen(PS_SOLID, 2, a.enabled ? ui::C.accent : RGB(92, 98, 110));
        oldPen = SelectObject(mem, curvePen);
        const int steps = p.right - p.left;
        for (int i = 0; i <= steps; ++i) {
            const float in = a.maxIn * i / steps;
            float out = a.curve.Map(in);
            out = out > a.maxOut ? a.maxOut : out;
            const int x = p.left + i, y = ToPy(p, out, a.maxOut);
            if (i == 0) MoveToEx(mem, x, y, nullptr);
            else LineTo(mem, x, y);
        }
        SelectObject(mem, oldPen);
        DeleteObject(curvePen);

        // Punkte
        HBRUSH ptBrush = CreateSolidBrush(ui::C.text);
        HGDIOBJ oldBrush = SelectObject(mem, ptBrush);
        HGDIOBJ oldPen2 = SelectObject(mem, GetStockObject(NULL_PEN));
        for (const auto& pt : a.curve.points) {
            const int x = ToPx(p, pt.in, a.maxIn), y = ToPy(p, pt.out, a.maxOut);
            Ellipse(mem, x - kPointR, y - kPointR, x + kPointR + 1, y + kPointR + 1);
        }
        SelectObject(mem, oldBrush);
        DeleteObject(ptBrush);

        // Live-Wert
        if (d->liveValid) {
            float in = std::fabs(d->live);
            in = in > a.maxIn ? a.maxIn : in;
            float out = a.curve.Map(in);
            out = out > a.maxOut ? a.maxOut : out;
            const int x = ToPx(p, in, a.maxIn), y = ToPy(p, out, a.maxOut);
            HPEN live = CreatePen(PS_DOT, 1, ui::C.good);
            SelectObject(mem, live);
            MoveToEx(mem, x, p.bottom, nullptr);
            LineTo(mem, x, y);
            LineTo(mem, p.left, y);
            HBRUSH red = CreateSolidBrush(ui::C.good);
            HGDIOBJ ob = SelectObject(mem, red);
            Ellipse(mem, x - 6, y - 6, x + 7, y + 7);
            SelectObject(mem, ob);
            DeleteObject(red);
            SelectObject(mem, GetStockObject(NULL_PEN));
            DeleteObject(live);

            swprintf_s(lbl, L"now: %+.1f%ls \x2192 %+.1f%ls", d->live, unit, d->live < 0 ? -out : out, unit);
            SetTextColor(mem, ui::C.good);
            RECT tlive{p.left + 6, p.top + 18, p.right, p.top + 34};
            DrawTextW(mem, lbl, -1, &tlive, DT_LEFT | DT_SINGLELINE);
        }
        SelectObject(mem, oldPen2);

        SetTextColor(mem, RGB(132, 140, 154));
        RECT th{p.left, p.top + 2, p.right - 4, p.top + 18};
        DrawTextW(mem, L"Left click: add / drag point   Right click: delete", -1, &th, DT_RIGHT | DT_SINGLELINE);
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
            int hit = HitPoint(h, x, y);
            if (hit < 0) {
                const RECT p = Plot(h);
                if (x < p.left || x > p.right || y < p.top || y > p.bottom) return 0;
                CurvePoint np;
                FromPx(p, x, y, *d->axis, np.in, np.out);
                d->axis->curve.points.push_back(np);
                d->axis->curve.Sort();
                hit = HitPoint(h, x, y);
                Notify(h);
            }
            d->drag = hit;
            SetCapture(h);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEMOVE:
            if (d && d->axis && d->drag >= 0 && d->drag < static_cast<int>(d->axis->curve.points.size())) {
                const RECT p = Plot(h);
                CurvePoint& pt = d->axis->curve.points[d->drag];
                FromPx(p, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), *d->axis, pt.in, pt.out);
                const CurvePoint moved = pt;
                d->axis->curve.Sort();
                d->drag = -1;
                for (size_t i = 0; i < d->axis->curve.points.size(); ++i) {
                    if (d->axis->curve.points[i].in == moved.in && d->axis->curve.points[i].out == moved.out) {
                        d->drag = static_cast<int>(i);
                    }
                }
                InvalidateRect(h, nullptr, FALSE);
                Notify(h);
            }
            return 0;
        case WM_LBUTTONUP:
            if (d) d->drag = -1;
            ReleaseCapture();
            return 0;
        case WM_RBUTTONDOWN: {
            if (!d || !d->axis) return 0;
            const int hit = HitPoint(h, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (hit >= 0 && d->axis->curve.points.size() > 1) {
                d->axis->curve.points.erase(d->axis->curve.points.begin() + hit);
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

void CurveEditorSetAxis(HWND editor, AxisSettings* axis, bool rotation) {
    if (EditorData* d = Data(editor)) {
        d->axis = axis;
        d->rotation = rotation;
        d->drag = -1;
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
