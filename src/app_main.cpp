// FaceTrack: lightweight webcam head tracker with its own TrackIR interface for DCS.
//
// Without arguments the window starts. On start FaceTrack registers itself as the
// TrackIR interface if it is not yet. Closing the window keeps it running in the tray.
// Console options:
//   facetrack.exe --register      register NPClient64.dll in the registry
//   facetrack.exe --unregister    unregister (restores the previous entry)
//   facetrack.exe --test 10 [--model N] [--calibrate]   measure for 10 seconds without a window
//   facetrack.exe --import-dry FILE       show what an opentrack import would take over
//   facetrack.exe --quit          exit a running FaceTrack
//
// Settings: settings.ini next to the .exe (hotkeys and window state, saved automatically),
// profiles in Documents\FaceTrack\*.ini.

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <dbt.h>
#include <mfapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

#include "curve_editor.h"
#include "dcs_output.h"
#include "joystick.h"
#include "profiles.h"
#include "settings.h"
#include "tracking.h"
#include "game_data.h"
#include "ui.h"

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

using ui::S;

namespace {

enum Id {
    // Hauptfenster
    IdPreview = 100,
    IdHideCam,
    IdCenter,
    IdPause,
    IdProfile,
    IdOpenSettings,
    // Einstellungen: Navigation
    IdNavFirst = 150,  // 150..154
    // Kamera & Modell
    IdDevice = 170,
    IdModel,
    IdFov,
    IdCamMode,
    IdCalibDist,
    IdCalibrate,
    // Profile
    IdProfileSave = 180,
    IdProfileImport,
    IdProfileFolder,
    // Achsen
    IdAxisFirst = 200,  // 200..205
    IdCurve = 220,
    IdEnabled,
    IdInvert,
    IdMaxIn,
    IdMaxOut,
    IdCustom,
    IdLinear,
    IdCurveNeg,
    IdMaxInNeg,
    IdMaxOutNeg,
    IdLinked,
    IdSwap,
    // Glättung
    IdAutoProfile = 242,
    IdTracker,
    IdPointModel,
    IdPointThresh,
    IdPointMin,
    IdPointMax,
    IdProfileGame,
    // Tasten
    IdKeyCenter = 260,
    IdKeyCenter2,
    IdKeyToggle,
    IdKeyToggle2,
    IdJoyRescan,
    // Tray-Menü
    IdMenuOpen = 300,
    IdCamSlider = 400,  // 400..407
    IdCamPower = 420,
    IdCamDefaults,
    IdCamDriver,
    IdImage,
    IdMenuSettings,
    IdMenuCenter,
    IdMenuFreeze,
    IdMenuExit,
    // Filter: Auswahl und die Regler von Custom (Reihenfolge wie kCust)
    IdFilterMode = 440,
    IdCustFirst = 450,  // 450..457
    IdAccFirst = 460,   // 460..463
    IdCamCalibrate = 470,
};

enum Page { kPageAxes, kPageSmoothing, kPageHotkeys, kPageCamera, kPageImage, kPageProfiles, kNumPages };
const wchar_t* kPageNames[kNumPages] = {L"Curves", L"Filter", L"Hotkeys", L"Camera", L"Image", L"Profiles"};

constexpr UINT WM_APP_TRAY = WM_APP + 1;  // Nachrichten vom Tray-Symbol
constexpr UINT WM_APP_SHOW = WM_APP + 2;  // zweiter Start: Fenster nach vorn holen
constexpr UINT WM_APP_QUIT = WM_APP + 3;  // facetrack.exe --quit: laufendes FaceTrack beenden
constexpr UINT_PTR kTimerRefresh = 1, kTimerSave = 2, kTimerEdit = 3, kTimerJoyScan = 4;
constexpr int kMainW = 560, kMainH = 776;   // Hauptfenster (logische Pixel)
constexpr int kSetW = 1100, kSetH = 760;     // Einstellungen
const wchar_t kWindowClass[] = L"FaceTrackMain";
const wchar_t kSettingsClass[] = L"FaceTrackSettings";
const wchar_t kMutexName[] = L"Local\\FaceTrack_SingleInstance";

const float kRotIn[] = {10, 15, 20, 25, 30, 45, 60, 90, 180};
const float kRotOut[] = {30, 45, 60, 90, 120, 180};
const float kPosIn[] = {5, 10, 15, 20, 30, 50};
const float kPosOut[] = {10, 15, 20, 30, 50, 75, 100};
const float kFovs[] = {50, 55, 60, 65, 70, 75, 80, 90};
constexpr float kDefaultFov = 65;

// Landmark models (OpenSeeFace). CPU measured on an i5-11400F at 30 fps.
struct ModelInfo {
    int id;
    const wchar_t* name;
};
const ModelInfo kModels[] = {
    {0, L"Fast  \x00B7  ~2 % CPU"},
    {1, L"Balanced  \x00B7  ~3 % CPU"},
    {2, L"Accurate  \x00B7  ~4.5 % CPU"},
    {3, L"Very accurate  \x00B7  ~5 % CPU"},
};
constexpr int kNumModels = sizeof(kModels) / sizeof(kModels[0]);

// Karten im Hauptfenster
struct Card {
    RECT r;
    const wchar_t* title;
};
const Card kCards[] = {
    {{20, 72, 540, 532}, L"Camera"},
    {{20, 548, 540, 644}, L"Status"},
    {{20, 660, 540, 704}, nullptr},
    {{20, 716, 540, 760}, nullptr},
};

// Reihenfolge in der Auswahl; id = Settings::tracker
struct TrackerInfo {
    int id;
    const wchar_t* name;
};
const TrackerInfo kTrackers[] = {{0, L"Face Track"}, {1, L"Neuralnet Track"}, {2, L"IR Track"}};
const RECT kStatsRect = {20, 548, 540, 644};
const RECT kHeaderRect = {0, 0, kMainW, 64};

// Einstellungen: Bereiche
constexpr int kTabsBottom = 46;    // Reiter oben, darunter eine feine Linie
constexpr int kL = 24, kR = 1076;  // Inhalt links/rechts
constexpr int kCustW = 500;        // Filter-Seite Custom: zwei Spalten
constexpr int kGraphW = kR - kL - 176, kGraphH = 270;  // Kurven-Graphen
constexpr int kGraphY[2] = {126, 406};                // - Seite, + Seite
constexpr int kSideX = kL + kGraphW + 16;        // Spalte rechts neben den Graphen
void ToggleTracking();  // Start / Stop (Knopf, Hotkey, Infobereich)
void RefreshCamPage();
void RefreshStatus();

struct App {
    HINSTANCE inst = nullptr;
    HWND wnd = nullptr, set = nullptr, preview = nullptr, curve = nullptr, curveNeg = nullptr;
    HICON iconBig = nullptr, iconSmall = nullptr;
    UINT taskbarCreated = 0;
    Settings s;
    std::wstring ini;
    TrackingEngine engine;
    Joysticks joy;
    LiveState live;
    int axis = kYaw;
    int page = kPageAxes;
    HWND image = nullptr;            // Live-Bild auf der Seite "Image"
    CamPropInfo cam[kNumCamProps];   // Bildeinstellungen der laufenden Kamera
    int tick = 0;
    bool loading = false;
    int pendingEdit = 0;        // Auswahlliste, in die gerade getippt wird
    HWND captureBox = nullptr;  // Tastenfeld, das gerade auf eine Eingabe wartet
    bool mouseAtCapture[3] = {};
    std::wstring profile;       // aktives Profil (Datei in Dokumente\\FaceTrack)
    std::string startError;
    bool registered = false;
    std::wstring regInfo;
    std::vector<std::pair<int, HWND>> pageCtls;  // Seite -> Element
    std::vector<CameraMode> modeList;  // Einträge der Auswahl "Resolution & frame rate"
    double zAvg = 0;                   // gemittelter Abstand zur Kamera (cm) für die Kalibrierung
    int zCount = 0;
};
App g;

// Reihenfolge in der Auswahl; id = Settings::filterMode
struct FilterInfo {
    int id;
    const wchar_t* name;
};
const FilterInfo kFilters[] = {{2, L"Accela"}, {1, L"Custom"}};
struct AccelaSlider {
    float Settings::AccelaSettings::*value;
    float lo, step;
    int steps;
    const wchar_t* cap;
    const wchar_t* unit;
};
const AccelaSlider kAcc[] = {
    {&Settings::AccelaSettings::smoothRot, 0.05f, 0.05f, 49, L"Smoothing", L"\u00B0"},
    {&Settings::AccelaSettings::deadRot, 0, 0.01f, 20, L"Deadzone", L"\u00B0"},
    {&Settings::AccelaSettings::smoothPos, 0.05f, 0.05f, 29, L"Smoothing", L" cm"},
    {&Settings::AccelaSettings::deadPos, 0, 0.05f, 20, L"Deadzone", L" cm"}};
constexpr int kNumAcc = sizeof(kAcc) / sizeof(kAcc[0]);
int AccY(int i) { return 124 + i * 82 + (i / 2) * 48; }
std::wstring AccText(int i, float v) {
    wchar_t b[32];
    swprintf_s(b, L"%.4g%s", v, kAcc[i].unit);
    return b;
}
struct CustomSlider {
    int Settings::Custom::*value;
    const wchar_t* cap;
    const wchar_t* info;
};
const CustomSlider kCust[] = {
    {&Settings::Custom::smoothRot, L"Rotation smoothing", L"Yaw, pitch, roll.  Right = calmer, a bit more delay."},
    {&Settings::Custom::reactRot, L"Rotation reaction", L"Right = fast turns come through more directly."},
    {&Settings::Custom::smoothPos, L"Movement smoothing", L"X, Y, Z.  Right = calmer, a bit more delay."},
    {&Settings::Custom::reactPos, L"Movement reaction", L"Right = fast leaning comes through more directly."},
    {&Settings::Custom::steady, L"Steady when still", L"Right = less shake while you hold still."},
    {&Settings::Custom::zoomCalm, L"Steady when zoomed", L"Right = calmer turning when you lean in."},
    {&Settings::Custom::centerCalm, L"Steady in the center", L"Right = calmer turning while you look ahead."},
    {&Settings::Custom::predict, L"Prediction", L"Hides camera delay.  0 = off, too high overshoots."}};
constexpr int kNumCust = sizeof(kCust) / sizeof(kCust[0]);
constexpr int kIrW = 250;  // Kamera-Seite, IR: drei Regler nebeneinander
int IrX(int i) { return 286 + i * (kIrW + 20); }
int CustX(int i) { return i < 4 ? kL : kR - kCustW; }
int CustY(int i) { return 104 + (i % 4) * 96; }

RECT Scaled(const RECT& r) { return {S(r.left), S(r.top), S(r.right), S(r.bottom)}; }

std::wstring ExeDir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p(path);
    return p.substr(0, p.find_last_of(L"\\/"));
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

bool SamePath(std::wstring a, std::wstring b) {
    for (auto* s : {&a, &b}) {
        for (auto& c : *s) c = (c == L'\\') ? L'/' : static_cast<wchar_t>(towlower(c));
        if (!s->empty() && s->back() != L'/') s->push_back(L'/');
    }
    return a == b;
}

bool ModelInstalled(int id) {
    if (id == 4) return NeuralTracker::Installed(ExeDir() + L"\\models\\neuralnet");
    const std::wstring p = ExeDir() + L"\\models\\lm_model" + std::to_wstring(id) + L"_opt.onnx";
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Element suchen: Hauptfenster oder Einstellungsfenster
HWND Ctl(int id) {
    if (HWND h = GetDlgItem(g.wnd, id)) return h;
    return g.set ? GetDlgItem(g.set, id) : nullptr;
}

const Settings& Defaults() {
    static const Settings d;
    return d;
}

std::wstring Num(float v) {
    wchar_t b[32];
    if (std::fabs(v - std::round(v)) < 0.05f) swprintf_s(b, L"%.0f", v);
    else swprintf_s(b, L"%.1f", v);
    return b;
}

std::wstring JoyName(const GUID& gd) { return g.joy.Name(gd); }

// ---------- DCS-Eintrag ----------

// Prüft beim Start, ob FaceTrack als TrackIR-Schnittstelle eingetragen ist, und trägt es sonst ein.
// TrackIR-Spiele (NPClient) und FreeTrack-Spiele (FreeTrackClient) finden FaceTrack über die Registry.
void EnsureRegistered() {
    const std::wstring dir = ExeDir();
    const bool npOk = SamePath(ReadNpClientPath(), dir), ftOk = SamePath(ReadFreeTrackPath(), dir);
    if (npOk && ftOk) {
        g.registered = true;
        g.regInfo = L"Registered for TrackIR and FreeTrack";
        return;
    }
    std::wstring prev;
    std::string err;
    bool ok = true;
    if (!npOk) ok = RegisterNpClient(dir, prev, err) && ok;
    if (!ftOk) ok = RegisterFreeTrack(dir, prev, err) && ok;
    g.registered = SamePath(ReadNpClientPath(), dir) && SamePath(ReadFreeTrackPath(), dir);
    if (g.registered)
        g.regInfo = L"Registered \x2013 restart a running game";
    else
        g.regInfo = L"Not registered: " + Widen(err.empty() ? std::string("unknown error") : err);
}

// Name des Spiels, das gerade Kopfdaten abholt (leer: keins)
std::wstring ConnectedGame(const TrackStats& s) {
    if (s.gameReadsPerSec > 0.5) {
        if (const GameInfo* gi = FindGame(static_cast<int>(s.gameId))) return Widen(gi->name);
        return s.gameId ? L"TrackIR game #" + std::to_wstring(s.gameId) : L"TrackIR game";
    }
    if (s.ftReadsPerSec > 0.5) {
        if (const GameInfo* gi = FindGame(static_cast<int>(s.ftGameId))) return Widen(gi->name);
        return L"FreeTrack game";
    }
    return L"";
}

// ---------- Tray-Symbol ----------

void TrayAdd() {
    NOTIFYICONDATAW n{sizeof(n)};
    n.hWnd = g.wnd;
    n.uID = 1;
    n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    n.uCallbackMessage = WM_APP_TRAY;
    n.hIcon = g.iconSmall;
    wcscpy_s(n.szTip, L"FaceTrack \x2013 webcam head tracking");
    Shell_NotifyIconW(NIM_ADD, &n);
    n.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &n);
}

void TrayRemove() {
    NOTIFYICONDATAW n{sizeof(n)};
    n.hWnd = g.wnd;
    n.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &n);
}

void TrayBalloon(const wchar_t* title, const wchar_t* text) {
    NOTIFYICONDATAW n{sizeof(n)};
    n.hWnd = g.wnd;
    n.uID = 1;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = NIIF_INFO;
    wcscpy_s(n.szInfoTitle, title);
    wcscpy_s(n.szInfo, text);
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

void ShowMainWindow() {
    ShowWindow(g.wnd, IsIconic(g.wnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g.wnd);
}

void ShowPage(int p);
void ShowModeCtls();
void ShowSettings(int page = -1) {
    if (!g.set) return;
    if (page >= 0) ShowPage(page);
    if (!IsWindowVisible(g.set)) {
        // rechts neben das Hauptfenster, sonst mittig darüber
        RECT m, s;
        GetWindowRect(g.wnd, &m);
        GetWindowRect(g.set, &s);
        const int w = s.right - s.left, h = s.bottom - s.top;
        RECT work;
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        int x = m.right + S(8), y = m.top;
        if (x + w > work.right) x = (std::max)(static_cast<int>(work.left), static_cast<int>(m.left + (m.right - m.left - w) / 2));
        if (y + h > work.bottom) y = (std::max)(static_cast<int>(work.top), static_cast<int>(work.bottom - h));
        SetWindowPos(g.set, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    ShowWindow(g.set, IsIconic(g.set) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g.set);
}

void TrayMenu(int x, int y) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IdMenuOpen, L"Open FaceTrack");
    AppendMenuW(m, MF_STRING, IdMenuSettings, L"Settings …");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IdMenuCenter, L"Center");
    AppendMenuW(m, MF_STRING, IdMenuFreeze, g.engine.Running() ? L"Stop tracking" : L"Start tracking");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IdMenuExit, L"Exit");
    SetMenuDefaultItem(m, IdMenuOpen, FALSE);
    SetForegroundWindow(g.wnd);  // sonst schließt sich das Menü nicht beim Klick daneben
    const UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, x, y, 0, g.wnd, nullptr);
    PostMessageW(g.wnd, WM_NULL, 0, 0);
    DestroyMenu(m);
    switch (cmd) {
        case IdMenuOpen: ShowMainWindow(); break;
        case IdMenuSettings: ShowSettings(); break;
        case IdMenuCenter: g.engine.RequestCenter(); break;
        case IdMenuFreeze: ToggleTracking(); break;
        case IdMenuExit: DestroyWindow(g.wnd); break;
    }
}

// ---------- Einstellungen anwenden ----------

void SettingsChanged() {
    if (g.loading) return;
    g.engine.UpdateSettings(g.s);
    SetTimer(g.wnd, kTimerSave, 800, nullptr);  // gesammelt speichern
}

// ---------- Tasten ----------
// Tasten werden selbst abgefragt (GetAsyncKeyState / DirectInput) statt über RegisterHotKey:
// Spiele wie DCS lesen die Tastatur per Raw Input mit RIDEV_NOHOTKEYS, dann liefert
// Windows keine Hotkeys mehr, solange das Spiel im Vordergrund ist.

bool AsyncDown(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

UINT CurrentMods() {
    UINT m = 0;
    if (AsyncDown(VK_CONTROL)) m |= MOD_CONTROL;
    if (AsyncDown(VK_SHIFT)) m |= MOD_SHIFT;
    if (AsyncDown(VK_MENU)) m |= MOD_ALT;
    return m;
}

bool KeyDown(const Hotkey& h) {
    if (h.IsJoy()) return g.joy.Down(h.joy, h.button);
    if (!h.vk || !AsyncDown(static_cast<int>(h.vk))) return false;
    return CurrentMods() == h.mods;
}

const int kMouseVk[3] = {VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};

void PollHotkeys() {
    g.joy.Poll();
    static bool wasCenter = false, wasToggle = false;
    const bool capturing = g.captureBox != nullptr;
    const bool c = !capturing && (KeyDown(g.s.keyCenter) || KeyDown(g.s.keyCenter2));
    const bool t = !capturing && (KeyDown(g.s.keyToggle) || KeyDown(g.s.keyToggle2));
    if (c && !wasCenter) g.engine.RequestCenter();  // nur beim Drücken, nicht beim Halten
    if (t && !wasToggle) ToggleTracking();
    wasCenter = c;
    wasToggle = t;

    // Beim Belegen: Maustasten (mittlere, Seitentasten) und Joystick-Knöpfe übernehmen
    if (capturing) {
        for (int i = 0; i < 3; ++i) {
            const bool down = AsyncDown(kMouseVk[i]);
            if (down && !g.mouseAtCapture[i]) {
                ui::KeyFinishCapture(g.captureBox, Hotkey(CurrentMods(), static_cast<UINT>(kMouseVk[i])));
                return;
            }
            g.mouseAtCapture[i] = down;
        }
        Hotkey j;
        if (g.joy.NewPress(j.joy, j.button)) ui::KeyFinishCapture(g.captureBox, j);
    }
}

// ---------- Auswahllisten ----------

void FillCombo(HWND c, const float* vals, int n, float current, const wchar_t* unit) {
    SendMessageW(c, CB_RESETCONTENT, 0, 0);
    int sel = -1;
    for (int i = 0; i < n; ++i) {
        const std::wstring t = Num(vals[i]) + unit;
        SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t.c_str()));
        if (std::fabs(vals[i] - current) < 0.01f) sel = i;
    }
    if (sel >= 0) {
        SendMessageW(c, CB_SETCURSEL, sel, 0);
    } else {  // eigener Wert: nur im Eingabefeld zeigen
        SendMessageW(c, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
        SetWindowTextW(c, (Num(current) + unit).c_str());
    }
}

// Wert aus einer Auswahlliste: gewählter Eintrag oder eingetippter Text. 0 = ungültig.
float ComboValue(HWND c, bool fromSelection) {
    wchar_t b[64] = {};
    const LRESULT i = SendMessageW(c, CB_GETCURSEL, 0, 0);
    if (fromSelection && i >= 0) SendMessageW(c, CB_GETLBTEXT, i, reinterpret_cast<LPARAM>(b));
    else GetWindowTextW(c, b, 64);
    for (wchar_t& ch : b)
        if (ch == L',') ch = L'.';
    const float v = static_cast<float>(_wtof(b));
    return std::isfinite(v) && v > 0 ? v : 0;
}

// Achsen-Knöpfe zeigen, welche Achse umgekehrt oder aus ist
void UpdateAxisButtons() {
    for (int i = 0; i < kNumAxes; ++i) {
        std::wstring t = AxisName(i);
        if (!g.s.axis[i].enabled) t += L"  off";
        else if (g.s.axis[i].invert) t += L"  \u21C4";
        ui::ButtonSetText(Ctl(IdAxisFirst + i), t);
        ui::ButtonSetSelected(Ctl(IdAxisFirst + i), i == g.axis);
    }
}

// side: 1 = + Seite, -1 = - Seite, 0 = beide
void FillAxisCombos(int side = 0) {
    const AxisSettings& ax = g.s.axis[g.axis];
    const bool rot = IsRotation(g.axis);
    const wchar_t* unit = rot ? L"°" : L" cm";
    g.loading = true;
    if (side >= 0) {
        FillCombo(Ctl(IdMaxIn), rot ? kRotIn : kPosIn, rot ? 9 : 6, ax.maxIn, unit);
        FillCombo(Ctl(IdMaxOut), rot ? kRotOut : kPosOut, rot ? 6 : 7, ax.maxOut, unit);
    }
    if (side <= 0) {
        FillCombo(Ctl(IdMaxInNeg), rot ? kRotIn : kPosIn, rot ? 9 : 6, ax.maxInNeg, unit);
        FillCombo(Ctl(IdMaxOutNeg), rot ? kRotOut : kPosOut, rot ? 6 : 7, ax.maxOutNeg, unit);
    }
    g.loading = false;
}

void RedrawCurves() {
    InvalidateRect(g.curve, nullptr, FALSE);
    InvalidateRect(g.curveNeg, nullptr, FALSE);
}

// Bei "gleich für - und +" die gerade bearbeitete Seite auf die andere übertragen
void SyncSides(bool fromNeg) {
    AxisSettings& ax = g.s.axis[g.axis];
    if (!ax.linked) return;
    if (fromNeg) {
        ax.maxIn = ax.maxInNeg;
        ax.maxOut = ax.maxOutNeg;
        ax.curve = ax.curveNeg;
    } else {
        ax.MirrorToNeg();
    }
    RedrawCurves();
}

void UpdateCurveMode() {
    const bool lin = g.s.axis[g.axis].linear;
    ui::ButtonSetSelected(Ctl(IdLinear), lin);
    ui::ButtonSetSelected(Ctl(IdCustom), !lin);
    RedrawCurves();
}

void ShowAxis(int a) {
    g.axis = a;
    g.loading = true;
    UpdateAxisButtons();
    AxisSettings& ax = g.s.axis[a];
    ui::ToggleSet(Ctl(IdEnabled), ax.enabled);
    ui::ToggleSet(Ctl(IdInvert), ax.invert);
    ui::ToggleSet(Ctl(IdLinked), ax.linked);
    UpdateCurveMode();
    g.loading = false;
    FillAxisCombos();
    CurveEditorSetAxis(g.curve, &ax, IsRotation(a), false);
    CurveEditorSetAxis(g.curveNeg, &ax, IsRotation(a), true);
    if (g.set) InvalidateRect(g.set, nullptr, FALSE);  // Standardwerte unter den Listen
}

void FillFov() {
    g.loading = true;
    FillCombo(Ctl(IdFov), kFovs, 8, g.s.fov, L"°");
    g.loading = false;
}

void SelectTracker() {
    for (int i = 0; i < 3; ++i)
        if (kTrackers[i].id == g.s.tracker) SendMessageW(Ctl(IdTracker), CB_SETCURSEL, i, 0);
}

void FillModels() {
    HWND m = Ctl(IdModel);
    SendMessageW(m, CB_RESETCONTENT, 0, 0);
    for (const auto& mi : kModels) {
        std::wstring t = std::to_wstring(mi.id) + L" – " + mi.name;
        if (!ModelInstalled(mi.id)) t += L" (missing)";
        SendMessageW(m, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t.c_str()));
    }
    SendMessageW(m, CB_SETCURSEL, (g.s.model >= 0 && g.s.model < kNumModels) ? g.s.model : 1, 0);
}

void LoadKeys() {
    ui::KeySet(Ctl(IdKeyCenter), g.s.keyCenter);
    ui::KeySet(Ctl(IdKeyCenter2), g.s.keyCenter2);
    ui::KeySet(Ctl(IdKeyToggle), g.s.keyToggle);
    ui::KeySet(Ctl(IdKeyToggle2), g.s.keyToggle2);
}

void FillDevices() {
    HWND dev = Ctl(IdDevice);
    const auto list = Camera::ListDevices();
    static std::vector<std::wstring> shown;
    if (list != shown || SendMessageW(dev, CB_GETCOUNT, 0, 0) != static_cast<LRESULT>(list.size())) {
        SendMessageW(dev, CB_RESETCONTENT, 0, 0);
        for (const auto& n : list) SendMessageW(dev, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(n.c_str()));
        shown = list;
    }
    SendMessageW(dev, CB_SETCURSEL, Camera::FindDevice(g.s.deviceName, g.s.device), 0);
}

void SelectFilter() {
    // Custom gibt es nur bei Face Track
    HWND c = Ctl(IdFilterMode);
    SendMessageW(c, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < (g.s.tracker == 0 ? 2 : 1); ++i) {
        SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(kFilters[i].name));
        if (kFilters[i].id == g.s.Filter()) SendMessageW(c, CB_SETCURSEL, i, 0);
    }
}

void LoadControls() {
    g.loading = true;
    ui::ToggleSet(Ctl(IdHideCam), g.s.hideCamera);
    SelectTracker();
    SelectFilter();
    for (int i = 0; i < kNumAcc; ++i)
        ui::SliderSet(Ctl(IdAccFirst + i), static_cast<int>(std::lround((g.s.accela.*kAcc[i].value - kAcc[i].lo) / kAcc[i].step)));
    for (int i = 0; i < kNumCust; ++i) ui::SliderSet(Ctl(IdCustFirst + i), g.s.custom.*kCust[i].value);
    SendMessageW(Ctl(IdPointModel), CB_SETCURSEL, g.s.pointModel, 0);
    ui::SliderSet(Ctl(IdPointThresh), g.s.pointThreshold);
    ui::SliderSet(Ctl(IdPointMin), static_cast<int>(std::lround(g.s.pointMin * 2)));
    ui::SliderSet(Ctl(IdPointMax), static_cast<int>(std::lround(g.s.pointMax)));
    ui::ToggleSet(Ctl(IdAutoProfile), g.s.autoProfile);
    ShowModeCtls();
    LoadKeys();

    FillDevices();
    FillModels();
    g.loading = false;
    FillFov();
    ShowAxis(g.axis);
}

HWND DialogOwner();

// Auflösungen und Bildraten, die die Kamera anbietet (doppelte zusammengefasst)
void FillModes() {
    HWND c = Ctl(IdCamMode);
    if (!c) return;
    std::vector<CameraMode> list;
    for (const auto& m : g.engine.Modes()) {
        if (m.width < 320 || m.fps < 10) continue;
        const int fps = static_cast<int>(std::lround(m.fps));
        bool dup = false;
        for (const auto& o : list)
            dup |= o.width == m.width && o.height == m.height && static_cast<int>(std::lround(o.fps)) == fps;
        if (!dup) list.push_back(m);
    }
    // Nur sinnvolle Bildraten: je Auflösung die höchste, dazu alles ab 30 fps
    std::vector<CameraMode> keep;
    for (const auto& m : list) {
        double best = 0;
        for (const auto& o : list)
            if (o.width == m.width && o.height == m.height) best = (std::max)(best, o.fps);
        if (m.fps >= 29.5 || std::fabs(m.fps - best) < 0.5) keep.push_back(m);
    }
    list.swap(keep);
    std::sort(list.begin(), list.end(), [](const CameraMode& a, const CameraMode& b) {
        const double aa = static_cast<double>(a.width) * a.height, bb = static_cast<double>(b.width) * b.height;
        return aa != bb ? aa < bb : a.fps < b.fps;
    });
    g.loading = true;
    SendMessageW(c, CB_RESETCONTENT, 0, 0);
    int sel = -1;
    const double curFps = g.engine.CameraFps();
    for (size_t i = 0; i < list.size(); ++i) {
        const CameraMode& m = list[i];
        const int fps = static_cast<int>(std::lround(m.fps));
        wchar_t b[96];
        swprintf_s(b, L"%u \u00D7 %u   \u00B7   %d fps%s", m.width, m.height, fps,
                   (m.width == 640 && m.height == 480 && fps == 30) ? L"   (default)" : L"");
        SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(b));
        if (m.width == g.engine.CameraWidth() && std::fabs(m.fps - curFps) < 1.0 &&
            static_cast<int>(m.height) == g.s.camHeight)
            sel = static_cast<int>(i);
    }
    if (sel < 0)  // tatsächlicher Modus weicht vom Wunsch ab: passenden Eintrag suchen
        for (size_t i = 0; i < list.size(); ++i)
            if (list[i].width == g.engine.CameraWidth() && std::fabs(list[i].fps - curFps) < 1.0) sel = static_cast<int>(i);
    SendMessageW(c, CB_SETCURSEL, sel, 0);
    g.modeList = list;
    g.loading = false;
}

bool g_userStopped = false;  // per Stop angehalten: nicht von selbst wieder starten



void RestartEngine() {
    g.engine.Stop();
    std::string err;
    if (g_userStopped) {
        g.startError.clear();
    } else if (!g.engine.Start(g.s, err)) {
        g.startError = err;
    } else {
        g.startError.clear();
    }
    g.zAvg = 0;
    g.zCount = 0;
    FillModes();
    RefreshCamPage();
}

void ToggleTracking() {
    g_userStopped = g.engine.Running();
    RestartEngine();  // startet nur, wenn nicht angehalten
    RefreshStatus();
    InvalidateRect(g.preview, nullptr, FALSE);
}

// Bildwinkel aus dem echten Abstand zur Kamera bestimmen: der gemessene Abstand ist proportional
// zur angenommenen Brennweite, also Brennweite im Verhältnis echt / gemessen korrigieren.
void Calibrate() {
    const float real = ComboValue(Ctl(IdCalibDist), false);
    if (real < 20 || real > 300) {
        MessageBoxW(DialogOwner(), L"Please enter your distance to the camera in cm (20 – 300).", L"FaceTrack",
                    MB_ICONINFORMATION);
        return;
    }
    if (!g.live.raw.valid || g.zCount < 15 || g.zAvg < 10) {
        MessageBoxW(DialogOwner(), L"FaceTrack does not see your face right now.\nSit in front of the camera and try again.",
                    L"FaceTrack", MB_ICONINFORMATION);
        return;
    }
    const double w = g.engine.CameraWidth() ? g.engine.CameraWidth() : 640;
    const double kPi = 3.14159265358979;
    const double fOld = (w / 2.0) / std::tan(g.s.fov * kPi / 360.0);
    const double measured = g.zAvg;
    const double fNew = fOld * real / measured;
    double fov = 2.0 * std::atan((w / 2.0) / fNew) * 180.0 / kPi;
    fov = (std::max)(30.0, (std::min)(130.0, fov));
    const float old = g.s.fov;
    g.s.fov = static_cast<float>(std::round(fov));
    FillFov();
    SettingsChanged();
    g.zAvg = 0;
    g.zCount = 0;
    wchar_t b[256];
    swprintf_s(b, L"Field of view set to %.0f° (was %.0f°).\n\nFaceTrack measured %.0f cm, you entered %.0f cm.",
               g.s.fov, old, measured, real);
    MessageBoxW(DialogOwner(), b, L"FaceTrack – calibrated", MB_ICONINFORMATION);
}

// Eingetippter oder gewählter Wert für Max. Kopf / Max. DCS / Bildwinkel übernehmen
void ApplyComboValue(int id, float v) {
    if (v <= 0) return;
    if (id == IdFov) {
        v = v < 20 ? 20 : (v > 160 ? 160 : v);
        if (std::fabs(v - g.s.fov) < 0.01f) return;
        g.s.fov = v;
        SettingsChanged();
        return;
    }
    AxisSettings& ax = g.s.axis[g.axis];
    const float hi = IsRotation(g.axis) ? 180.0f : 100.0f;
    v = v < 1 ? 1 : (v > hi ? hi : v);
    const bool neg = id == IdMaxInNeg || id == IdMaxOutNeg;
    const bool isIn = id == IdMaxIn || id == IdMaxInNeg;
    float& cur = neg ? (isIn ? ax.maxInNeg : ax.maxOutNeg) : (isIn ? ax.maxIn : ax.maxOut);
    if (std::fabs(v - cur) < 0.01f) return;
    // Kurve mit skalieren, damit ihre Form erhalten bleibt
    const float f = v / cur;
    for (auto& p : (neg ? ax.curveNeg : ax.curve).points) (isIn ? p.in : p.out) *= f;
    cur = v;
    if (ax.linked) {
        SyncSides(neg);
        FillAxisCombos(neg ? 1 : -1);  // nur die andere Seite neu füllen (hier wird ggf. getippt)
    }
    RedrawCurves();
    SettingsChanged();
}

// ---------- Profile ----------
// Tasten und Fensterzustand gelten für alle Profile (settings.ini neben der .exe),
// alles andere gehört zum Profil (Dokumente\FaceTrack\<Name>.ini).

void KeepGlobal(Settings& n, const Settings& from) {
    n.compact = from.compact;
    n.trayHintShown = from.trayHintShown;
    n.autoProfile = from.autoProfile;
    n.keyCenter = from.keyCenter;
    n.keyCenter2 = from.keyCenter2;
    n.keyToggle = from.keyToggle;
    n.keyToggle2 = from.keyToggle2;
    // Das Bild hängt von Kamera und Raum ab, nicht vom Spiel. IR braucht ein dunkles Bild, das bleibt getrennt.
    if (n.device == from.device && n.deviceName == from.deviceName && (n.tracker == 2) == (from.tracker == 2)) {
        std::copy(std::begin(from.camSet), std::end(from.camSet), n.camSet);
        std::copy(std::begin(from.camValue), std::end(from.camValue), n.camValue);
    }
}

void SaveAll() {
    g.s.Save(g.ini);
    WritePrivateProfileStringW(L"Profil", L"Name", g.profile.c_str(), g.ini.c_str());
    if (!g.profile.empty()) g.s.Save(ProfilePath(g.profile));
}

void FillProfiles() {
    HWND c = Ctl(IdProfile);
    if (!c) return;
    g.loading = true;
    SendMessageW(c, CB_RESETCONTENT, 0, 0);
    int sel = 0;
    const auto list = ListProfiles();
    for (size_t i = 0; i < list.size(); ++i) {
        SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(list[i].c_str()));
        if (_wcsicmp(list[i].c_str(), g.profile.c_str()) == 0) sel = static_cast<int>(i);
    }
    SendMessageW(c, CB_SETCURSEL, sel, 0);
    g.loading = false;
    if (g.set) InvalidateRect(g.set, nullptr, FALSE);
}

// Beim Start: zuletzt benutztes Profil laden, sonst "Default" aus den aktuellen Einstellungen anlegen.
void InitProfiles() {
    wchar_t b[260] = {};
    GetPrivateProfileStringW(L"Profil", L"Name", L"", b, 260, g.ini.c_str());
    std::wstring name = b;
    if (name.empty()) name = L"Default";  // frisch installiert: mitgeliefertes Standardprofil
    if (GetFileAttributesW(ProfilePath(name).c_str()) != INVALID_FILE_ATTRIBUTES) {
        Settings n;
        n.Load(ProfilePath(name));
        KeepGlobal(n, g.s);
        g.s = n;
    } else {
        name = L"Default";
        if (GetFileAttributesW(ProfilePath(name).c_str()) == INVALID_FILE_ATTRIBUTES) g.s.Save(ProfilePath(name));
    }
    g.profile = name;
}

void SwitchProfile(const std::wstring& name) {
    if (_wcsicmp(name.c_str(), g.profile.c_str()) != 0) SaveAll();  // altes Profil sichern
    Settings n;
    n.Load(ProfilePath(name));
    KeepGlobal(n, g.s);
    const bool restart = n.device != g.s.device || n.deviceName != g.s.deviceName || n.model != g.s.model || n.tracker != g.s.tracker;
    g.s = n;
    g.profile = name;
    g.engine.UpdateSettings(g.s);
    if (restart) RestartEngine();
    LoadControls();
    FillProfiles();
    SaveAll();
    InvalidateRect(g.wnd, nullptr, FALSE);
}

std::wstring Stem(const std::wstring& path) {
    std::wstring n = path.substr(path.find_last_of(L"\\/") + 1);
    const size_t dot = n.find_last_of(L'.');
    return dot == std::wstring::npos ? n : n.substr(0, dot);
}

HWND DialogOwner() { return g.set && IsWindowVisible(g.set) ? g.set : g.wnd; }

// Spielname als Dateiname (ohne \ / : * ? " < > |)
std::wstring SafeName(const std::wstring& n) {
    std::wstring r;
    for (wchar_t c : n) r.push_back(wcschr(L"\\/:*?\"<>|", c) ? L'-' : c);
    while (!r.empty() && (r.back() == L' ' || r.back() == L'.')) r.pop_back();
    return r;
}

// Aktuelle Einstellungen als Profil für das verbundene Spiel speichern und aktivieren
void SaveProfileForGame() {
    const std::wstring game = SafeName(ConnectedGame(g.live.stats));
    HWND owner = g.set && IsWindowVisible(g.set) ? g.set : g.wnd;
    if (game.empty()) {
        MessageBoxW(owner, L"No game connected. Start the game first.", L"FaceTrack",
                    MB_OK | MB_ICONINFORMATION);
        return;
    }
    SaveAll();
    g.s.Save(ProfilePath(game));
    g.profile = game;
    SaveAll();
    FillProfiles();
    InvalidateRect(g.wnd, nullptr, FALSE);
}

// Verbindet sich ein Spiel mit eigenem Profil, dorthin wechseln (einmal pro Verbindung)
void AutoProfileForGame() {
    static std::wstring last;
    const std::wstring game = SafeName(ConnectedGame(g.live.stats));
    if (game == last) return;
    last = game;
    if (game.empty() || !g.s.autoProfile || _wcsicmp(game.c_str(), g.profile.c_str()) == 0) return;
    if (GetFileAttributesW(ProfilePath(game).c_str()) == INVALID_FILE_ATTRIBUTES) return;
    SwitchProfile(game);
}

void SaveProfileAs() {
    wchar_t file[MAX_PATH] = {};
    wcsncpy_s(file, (g.profile + L" copy").c_str(), _TRUNCATE);
    const std::wstring dir = ProfilesDir();
    OPENFILENAMEW o{sizeof(o)};
    o.hwndOwner = DialogOwner();
    o.lpstrFilter = L"FaceTrack profile (*.ini)\0*.ini\0";
    o.lpstrFile = file;
    o.nMaxFile = MAX_PATH;
    o.lpstrInitialDir = dir.c_str();
    o.lpstrDefExt = L"ini";
    o.lpstrTitle = L"Save profile as";
    o.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&o)) return;
    SaveAll();  // aktuelles Profil sichern
    g.profile = Stem(file);  // Profile liegen immer im Profilordner
    SaveAll();
    FillProfiles();
}

void ImportOpenTrackProfile() {
    wchar_t file[MAX_PATH] = {};
    std::wstring dir = ProfilesDir();
    dir = dir.substr(0, dir.find_last_of(L"\\/"));  // Dokumente
    for (const wchar_t* sub : {L"\\opentrack-2.3", L"\\opentrack"}) {
        if (GetFileAttributesW((dir + sub).c_str()) != INVALID_FILE_ATTRIBUTES) {
            dir += sub;
            break;
        }
    }
    OPENFILENAMEW o{sizeof(o)};
    o.hwndOwner = DialogOwner();
    o.lpstrFilter = L"opentrack profile (*.ini)\0*.ini\0All files\0*.*\0";
    o.lpstrFile = file;
    o.nMaxFile = MAX_PATH;
    o.lpstrInitialDir = dir.c_str();
    o.lpstrTitle = L"Import opentrack settings";
    o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&o)) return;

    Settings n;
    std::wstring notes;
    std::string err;
    if (!ImportOpenTrack(file, g.s, Camera::ListDevices(), n, notes, err)) {
        MessageBoxW(DialogOwner(), (L"Import failed: " + Widen(err)).c_str(), L"FaceTrack", MB_ICONERROR);
        return;
    }
    SaveAll();  // aktuelles Profil sichern
    const std::wstring name = UniqueProfileName(Stem(file));
    n.Save(ProfilePath(name));
    SwitchProfile(name);
    // Tasten aus opentrack übernehmen (gelten für alle Profile)
    g.s.keyCenter = n.keyCenter;
    g.s.keyCenter2 = n.keyCenter2;
    g.s.keyToggle = n.keyToggle;
    g.s.keyToggle2 = n.keyToggle2;
    LoadKeys();
    SettingsChanged();
    const std::wstring msg = L"Imported as profile \"" + name + L"\":\n\n" + notes +
                             L"\nPlease check the direction of each axis in DCS and use Invert if needed.";
    MessageBoxW(DialogOwner(), msg.c_str(), L"FaceTrack – opentrack import", MB_ICONINFORMATION);
}

// ---------- Vorschau ----------

struct GrayBitmapInfo {
    BITMAPINFOHEADER hdr;
    RGBQUAD pal[256];
};

void Pill(HDC dc, RECT r, const std::wstring& text, COLORREF dot, COLORREF fg) {
    // halbtransparente Fläche über dem Kamerabild statt schwarzem Kasten
    ui::FillRoundAlpha(dc, r, (r.bottom - r.top) / 2, ui::C.bg, 200);
    ui::Dot(dc, r.left + S(14), (r.top + r.bottom) / 2, S(4), dot);
    r.left += S(26);
    ui::Text(dc, text, r, ui::fSmall, fg, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}

// Licht auf dem Gesicht: sagen, was zu tun ist
const wchar_t* LightText(Light l) {
    switch (l) {
        case Light::kDark: return L"Too dark \x2013 calibrate the image or add light";
        case Light::kBright: return L"Too bright \x2013 calibrate the image or reduce light";
        case Light::kGood: return L"Light perfect";
        default: return L"";
    }
}

void PaintPreview(HWND h) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    const int cw = rc.right, ch = rc.bottom;
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, cw, ch);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    HBRUSH bgb = CreateSolidBrush(ui::C.preview);
    FillRect(mem, &rc, bgb);
    DeleteObject(bgb);
    SetBkMode(mem, TRANSPARENT);


    const LiveState& st = g.live;
    const uint32_t w = st.w, hh = st.h;
    if (w && hh) {
        const double scale = (std::min)(static_cast<double>(cw) / w, static_cast<double>(ch) / hh);
        const int dw = static_cast<int>(w * scale), dh = static_cast<int>(hh * scale);
        const int dx = (cw - dw) / 2, dy = (ch - dh) / 2;
        if (!g.s.hideCamera && st.gray.size() >= static_cast<size_t>(w) * hh) {
            static GrayBitmapInfo bi = [] {
                GrayBitmapInfo b{};
                for (int i = 0; i < 256; ++i) b.pal[i].rgbRed = b.pal[i].rgbGreen = b.pal[i].rgbBlue = static_cast<BYTE>(i);
                return b;
            }();
            bi.hdr.biSize = sizeof(BITMAPINFOHEADER);
            bi.hdr.biWidth = static_cast<LONG>(w);
            bi.hdr.biHeight = -static_cast<LONG>(hh);
            bi.hdr.biPlanes = 1;
            bi.hdr.biBitCount = 8;
            bi.hdr.biCompression = BI_RGB;
            bi.hdr.biClrUsed = 256;
            SetStretchBltMode(mem, HALFTONE);
            // DIB-Zeilen müssen auf 4 Byte ausgerichtet sein: bei krummen Breiten umkopieren
            const uint8_t* pixels = st.gray.data();
            static std::vector<uint8_t> padded;
            if (w % 4) {
                const size_t stride = (w + 3) & ~3u;
                padded.resize(stride * hh);
                for (uint32_t y = 0; y < hh; ++y) std::memcpy(&padded[y * stride], &st.gray[static_cast<size_t>(y) * w], w);
                pixels = padded.data();
            }
            StretchDIBits(mem, dx, dy, dw, dh, 0, 0, static_cast<int>(w), static_cast<int>(hh), pixels,
                          reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, SRCCOPY);
        }
        auto X = [&](float v) { return dx + static_cast<int>(v * scale); };
        auto Y = [&](float v) { return dy + static_cast<int>(v * scale); };
        if (st.face.numPoints > 0) {  // IR-Punkte
            for (int i = 0; i < st.face.numPoints; ++i)
                ui::Dot(mem, X(st.face.px[i]), Y(st.face.py[i]), S(5), st.face.found ? ui::C.good : ui::C.warn);
        } else if (st.face.found && !st.face.hasLandmarks) {  // Neuralnet: Kopf-Rahmen
            RECT br{X(st.face.cropX), Y(st.face.cropY), X(st.face.cropX + st.face.cropW), Y(st.face.cropY + st.face.cropH)};
            ui::StrokeRound(mem, br, S(4), st.face.confidence >= 0.5f ? ui::C.good : ui::C.warn, 2.0f);
        } else if (st.face.found) {
            for (const auto& l : st.face.lm) {
                ui::Dot(mem, X(l.x), Y(l.y), S(2), l.conf >= 0.5f ? ui::C.good : ui::C.warn);
            }
        }
        if (st.axesOk) {
            const COLORREF col[3] = {ui::C.bad, ui::C.good, ui::C.accent};
            for (int i = 0; i < 3; ++i) {
                HPEN pen = CreatePen(PS_SOLID, S(3), col[i]);
                HGDIOBJ old = SelectObject(mem, pen);
                MoveToEx(mem, X(st.axes[0][0]), Y(st.axes[0][1]), nullptr);
                LineTo(mem, X(st.axes[i + 1][0]), Y(st.axes[i + 1][1]));
                SelectObject(mem, old);
                DeleteObject(pen);
            }
        }
    }

    // Zustand oben links
    const wchar_t* tag = nullptr;
    COLORREF tagCol = ui::C.warn;
    if (!g.engine.Running()) {
        tag = L"Tracking stopped";
        tagCol = ui::C.bad;
    } else if (st.paused) {
        tag = L"Frozen";
        tagCol = ui::C.accent;
    } else if (!st.face.found) {
        tag = g.s.tracker == 2 ? L"Looking for the IR points \x2026" : L"Looking for your face \x2026";
        tagCol = ui::C.warn;
    } else {
        tag = L"Tracking";
        tagCol = ui::C.good;
    }
    {
        SIZE sz{};
        HGDIOBJ of = SelectObject(mem, ui::fSmall);
        GetTextExtentPoint32W(mem, tag, static_cast<int>(wcslen(tag)), &sz);
        SelectObject(mem, of);
        RECT pr{S(14), S(14), S(14) + sz.cx + S(40), S(14) + S(28)};
        Pill(mem, pr, tag, tagCol, ui::C.text);
    }
    // Licht oben rechts
    if (g.engine.Running() && st.light != Light::kUnknown) {
        const std::wstring lt = LightText(st.light);
        SIZE sz{};
        HGDIOBJ of = SelectObject(mem, ui::fSmall);
        GetTextExtentPoint32W(mem, lt.c_str(), static_cast<int>(lt.size()), &sz);
        SelectObject(mem, of);
        RECT pr{cw - S(14) - sz.cx - S(40), S(14), cw - S(14), S(14) + S(28)};
        Pill(mem, pr, lt.c_str(), st.light == Light::kGood ? ui::C.good : ui::C.warn, ui::C.text);
    }

    // Leere Zustände mittig: kurz sagen, was los ist und was hilft
    auto EmptyState = [&](const wchar_t* title, const std::wstring& hint) {
        RECT tr{S(32), ch / 2 - S(34), cw - S(32), ch / 2 - S(8)};
        ui::Text(mem, title, tr, ui::fCaption, ui::C.text, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        RECT hr{S(40), ch / 2 - S(2), cw - S(40), ch / 2 + S(90)};
        ui::Text(mem, hint, hr, ui::fSmall, ui::C.dim, DT_CENTER | DT_WORDBREAK);
    };
    if (!g.engine.Running() && g_userStopped) {
        EmptyState(L"Tracking stopped", L"Press Start or your hotkey.");
    } else if (!g.engine.Running()) {
        const std::wstring e = Widen(g.startError.empty() ? st.error : g.startError);
        if (e.empty()) {
            EmptyState(L"Starting camera \x2026", L"");
        } else {
            if (e.find(L"camera") != std::wstring::npos)
                EmptyState(L"Camera not available", e + L"\nYou can pick another camera in Settings.");
            else
                EmptyState(L"Could not start", e);
        }
    } else if (!st.face.found && !st.paused && (g.s.hideCamera || st.w == 0)) {
        if (g.s.tracker == 2) EmptyState(L"No IR points found", L"The camera needs to see all 3 points.");
        else EmptyState(L"No face found", L"Sit in front of the camera with light on your face.");
    }

    // Kopfhaltung unten
    if (st.centered.valid) {
        wchar_t b[160];
        swprintf_s(b, L"Yaw %+.1f°   Pitch %+.1f°   Roll %+.1f°      X %+.1f   Y %+.1f   Z %+.1f cm", st.centered.yaw,
                   st.centered.pitch, st.centered.roll, st.centered.x, st.centered.y, st.centered.z);
        RECT br{S(10), ch - S(38), cw - S(10), ch - S(10)};
        ui::FillRoundAlpha(mem, br, S(10), ui::C.bg, 200);
        br.left += S(14);
        ui::Text(mem, b, br, ui::fSmall, ui::C.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else if (g.s.hideCamera) {
        RECT br{0, ch - S(30), cw - S(12), ch};
        ui::Text(mem, L"Camera image hidden", br, ui::fSmall, ui::C.dim, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }

    BitBlt(hdc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(h, &ps);
}

LRESULT CALLBACK PreviewProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PaintPreview(h);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------- Seite "Image": Bildeinstellungen der Kamera ----------

constexpr int kImgX = kL, kImgY = 74, kImgW = 512, kImgH = 384;  // Live-Bild
constexpr int kCamX = kL + 548, kCamRowY = 74, kCamRowH = 62;    // Regler rechts
const wchar_t* const kCamNames[kNumCamProps] = {L"Exposure", L"Gain", L"Brightness", L"Contrast",
                                                L"Gamma", L"Sharpness", L"Backlight compensation", L"Anti-flicker"};

int CamToSlider(const CamPropInfo& i, long v) {
    return static_cast<int>(std::lround(100.0 * (v - i.min) / static_cast<double>(i.max - i.min)));
}
long CamFromSlider(const CamPropInfo& i, int s) {
    const double raw = i.min + s * (i.max - i.min) / 100.0;
    long v = i.min + static_cast<long>(std::lround((raw - i.min) / i.step)) * i.step;
    return (std::min)(i.max, (std::max)(i.min, v));
}
std::wstring CamValueText(int p, const CamPropInfo& i) {
    if (p == kCamExposure && i.min < 0 && i.value <= 0)  // UVC: 2^Wert Sekunden
        return L"1/" + std::to_wstring(1L << (std::min)(30L, -i.value)) + L" s";
    if (p == kCamPowerLine) return i.value == 1 ? L"50 Hz" : i.value == 2 ? L"60 Hz" : i.value == 3 ? L"Auto" : L"Off";
    return std::to_wstring(i.value);
}

// Werte aus der Kamera lesen, Regler setzen, nicht unterstützte ausblenden
void RefreshCamPage() {
    if (!g.set) return;
    const bool onPage = g.page == kPageImage;
    g.loading = true;
    for (int p = 0; p < kNumCamProps; ++p) {
        CamPropInfo& i = g.cam[p];
        if (!g.engine.CamGet(p, i)) i = CamPropInfo{};
        if (p == kCamPowerLine) {
            HWND c = Ctl(IdCamPower);
            SendMessageW(c, CB_RESETCONTENT, 0, 0);
            if (i.supported) {
                for (long v = i.min; v <= i.max; ++v) {
                    CamPropInfo t = i;
                    t.value = v;
                    SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(CamValueText(p, t).c_str()));
                }
                SendMessageW(c, CB_SETCURSEL, static_cast<WPARAM>(i.value - i.min), 0);
            }
            if (onPage) ShowWindow(c, i.supported ? SW_SHOW : SW_HIDE);
            continue;
        }
        HWND s = Ctl(IdCamSlider + p);
        if (i.supported) ui::SliderSet(s, CamToSlider(i, i.value));
        if (onPage) ShowWindow(s, i.supported ? SW_SHOW : SW_HIDE);
    }
    if (onPage) {
        ShowWindow(Ctl(IdCamDefaults), g.engine.Running() ? SW_SHOW : SW_HIDE);
        ShowWindow(Ctl(IdCamDriver), g.engine.Running() ? SW_SHOW : SW_HIDE);
        ShowWindow(Ctl(IdCamCalibrate), g.engine.Running() && g.s.tracker != 2 ? SW_SHOW : SW_HIDE);
    }
    g.loading = false;
    InvalidateRect(g.set, nullptr, FALSE);
}

// Wert an die Kamera geben und im Profil merken
void SetCam(int p, long v) {
    if (!g.engine.CamSet(p, v)) {
        RefreshCamPage();
        return;
    }
    g.s.camSet[p] = true;
    g.s.camValue[p] = static_cast<int>(v);
    SettingsChanged();
    RefreshCamPage();
}

void CamDefaults() {
    for (int p = 0; p < kNumCamProps; ++p) {
        const CamPropInfo& i = g.cam[p];
        if (i.supported) g.engine.CamSet(p, g.engine.CamStartValue(p, i));
        g.s.camSet[p] = false;
    }
    SettingsChanged();
    RefreshCamPage();
}

// Kalibrierung fertig: die gefundenen Werte bleiben fest und gelten für alle Profile
void CheckImageCalibration() {
    static int seen = 0;
    static CalState was = CalState::kIdle;
    if (g.live.cal != was) {
        was = g.live.cal;
        ui::ButtonSetText(Ctl(IdCamCalibrate), was == CalState::kRunning ? L"Calibrating \x2026" : L"Calibrate image");
        if (g.set) InvalidateRect(g.set, nullptr, FALSE);
    }
    if (g.live.calRuns < seen) seen = 0;  // Kamera neu gestartet
    if (g.live.calRuns == seen) return;
    seen = g.live.calRuns;
    for (int p = 0; p < kNumCamProps; ++p) {
        CamPropInfo i;
        if (p == kCamPowerLine || !g.engine.CamGet(p, i)) continue;
        g.s.camSet[p] = true;
        g.s.camValue[p] = static_cast<int>(i.value);
    }
    SettingsChanged();
    RefreshCamPage();
}

std::wstring CalText(CalState c) {
    switch (c) {
        case CalState::kRunning: return L"Look at the camera and hold still.";
        case CalState::kGood: return L"Done. The values stay fixed.";
        case CalState::kDark: return L"Still too dark. Add light in front of you and calibrate again.";
        case CalState::kBright: return L"Still too bright. Reduce the light and calibrate again.";
        default: return L"Sets the image once for your light. Click again when the light changes.";
    }
}

void PaintImage(HWND h) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(mem, bmp);
    HBRUSH bg = CreateSolidBrush(ui::C.preview);
    FillRect(mem, &rc, bg);
    DeleteObject(bg);
    SetBkMode(mem, TRANSPARENT);
    const LiveState& st = g.live;
    const uint32_t w = st.w, hh = st.h;
    if (g.engine.Running() && w && hh && st.gray.size() >= static_cast<size_t>(w) * hh) {
        const double scale = (std::min)(static_cast<double>(rc.right) / w, static_cast<double>(rc.bottom) / hh);
        const int dw = static_cast<int>(w * scale), dh = static_cast<int>(hh * scale);
        const int dx = (rc.right - dw) / 2, dy = (rc.bottom - dh) / 2;
        static GrayBitmapInfo bi = [] {
            GrayBitmapInfo b{};
            for (int i = 0; i < 256; ++i) b.pal[i].rgbRed = b.pal[i].rgbGreen = b.pal[i].rgbBlue = static_cast<BYTE>(i);
            return b;
        }();
        bi.hdr.biSize = sizeof(BITMAPINFOHEADER);
        bi.hdr.biWidth = static_cast<LONG>(w);
        bi.hdr.biHeight = -static_cast<LONG>(hh);
        bi.hdr.biPlanes = 1;
        bi.hdr.biBitCount = 8;
        bi.hdr.biCompression = BI_RGB;
        bi.hdr.biClrUsed = 256;
        SetStretchBltMode(mem, HALFTONE);
        const uint8_t* px = st.gray.data();
        static std::vector<uint8_t> padded;
        if (w % 4) {
            const size_t stride = (w + 3) & ~3u;
            padded.resize(stride * hh);
            for (uint32_t y = 0; y < hh; ++y) std::memcpy(&padded[y * stride], &st.gray[static_cast<size_t>(y) * w], w);
            px = padded.data();
        }
        StretchDIBits(mem, dx, dy, dw, dh, 0, 0, static_cast<int>(w), static_cast<int>(hh), px,
                      reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, SRCCOPY);
        if (st.light != Light::kUnknown) {
            const bool good = st.light == Light::kGood;
            const std::wstring lt = std::wstring(LightText(st.light)) + L"   \x00B7   Brightness " + std::to_wstring(st.lightLevel) + L" / 255";
            RECT band{0, rc.bottom - S(28), rc.right, rc.bottom};
            ui::FillRoundAlpha(mem, band, 0, RGB(0, 0, 0), 170);
            RECT tr{band.left + S(10), band.top, band.right - S(10), band.bottom};
            ui::Text(mem, lt, tr, ui::fSmall, good ? ui::C.good : ui::C.warn, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        for (int i = 0; i < st.face.numPoints; ++i)
            ui::Dot(mem, dx + static_cast<int>(st.face.px[i] * scale), dy + static_cast<int>(st.face.py[i] * scale), S(5),
                    st.face.found ? ui::C.good : ui::C.warn);
        if (st.face.found && st.face.hasLandmarks) {
            for (const auto& l : st.face.lm)
                ui::Dot(mem, dx + static_cast<int>(l.x * scale), dy + static_cast<int>(l.y * scale), S(2),
                        l.conf >= 0.5f ? ui::C.good : ui::C.warn);
        }
    } else {
        ui::Text(mem, g.engine.Running() ? L"Waiting for the camera \x2026" : L"Start tracking to see the image.",
                 rc, ui::fText, ui::C.dim, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(h, &ps);
}

LRESULT CALLBACK ImageProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PaintImage(h);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------- Zeichenhilfen ----------

void Label(HDC dc, int x, int y, int w, const std::wstring& t, bool dim = true) {
    RECT r{S(x), S(y), S(x + w), S(y + 18)};
    ui::Text(dc, t, r, ui::fSmall, dim ? ui::C.dim : ui::C.text, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
}

void Para(HDC dc, int x, int y, int w, int h, const std::wstring& t) {
    RECT r{S(x), S(y), S(x + w), S(y + h)};
    ui::Text(dc, t, r, ui::fSmall, ui::C.dim, DT_LEFT | DT_WORDBREAK);
}

void Cap(HDC dc, int x, int y, int w, const std::wstring& t) {
    ui::Caption(dc, t, RECT{S(x), S(y), S(x + w), S(y + 18)}, ui::C.text);
}

void Tile(HDC dc, int x, int y, int w, const std::wstring& value, const wchar_t* label, COLORREF valueCol, bool low = false) {
    RECT r{S(x), S(y), S(x + w), S(y + 50)};
    ui::FillGradient(dc, r, S(ui::kRadiusTile), RGB(28, 28, 31), RGB(36, 36, 40), ui::C.border);  // vertieft
    RECT v{r.left + S(12), r.top + S(5), r.right - S(8), r.top + S(30)};
    ui::Text(dc, value, v, ui::fValue, valueCol, DT_LEFT | DT_SINGLELINE);
    RECT l{r.left + S(12), r.top + S(30), r.right - S(4), r.bottom - S(3)};
    // Zustand nicht nur über Farbe: zu niedrige Werte bekommen ein Wort dazu
    ui::Text(dc, low ? L"low" : label, l, low ? ui::fBold : ui::fSmall, low ? ui::C.warn : ui::C.dim,
             DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
}

void HeaderPill(HDC dc, int& right, const std::wstring& text, COLORREF dot) {
    SIZE sz{};
    HGDIOBJ of = SelectObject(dc, ui::fSmall);
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &sz);
    SelectObject(dc, of);
    const int w = sz.cx + S(38);
    RECT r{right - w, S(20), right, S(48)};
    ui::FillGradient(dc, r, (r.bottom - r.top) / 2, RGB(62, 63, 68), RGB(42, 43, 47), ui::C.border);  // Kapsel
    ui::Dot(dc, r.left + S(15), (r.top + r.bottom) / 2, S(4), dot);
    RECT t{r.left + S(26), r.top, r.right, r.bottom};
    ui::Text(dc, text, t, ui::fSmall, ui::C.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    right = r.left - S(8);
}

struct Canvas {
    HWND h;
    PAINTSTRUCT ps{};
    HDC hdc = nullptr, mem = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ old = nullptr;
    RECT rc{};
    explicit Canvas(HWND w) : h(w) {
        hdc = BeginPaint(h, &ps);
        GetClientRect(h, &rc);
        mem = CreateCompatibleDC(hdc);
        bmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
        old = SelectObject(mem, bmp);
        HBRUSH bg = CreateSolidBrush(ui::C.bg);
        FillRect(mem, &rc, bg);
        DeleteObject(bg);
        SetBkMode(mem, TRANSPARENT);
    }
    ~Canvas() {
        BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
    }
};

// ---------- Hauptfenster ----------

void PaintMain(HWND h) {
    Canvas cv(h);
    HDC mem = cv.mem;

    // Kopf: Symbol und Name
    {
        static HICON logo = ui::AppIcon(S(36));
        DrawIconEx(mem, S(24), S(16), logo, S(36), S(36), 0, nullptr, DI_NORMAL);
        RECT tr{S(70), S(12), S(320), S(42)};
        ui::Text(mem, L"FaceTrack", tr, ui::fTitle, ui::C.text, DT_LEFT | DT_SINGLELINE);
        RECT sr{S(71), S(40), S(320), S(58)};
        ui::Text(mem, L"Webcam head tracking", sr, ui::fSmall, ui::C.dim, DT_LEFT | DT_SINGLELINE);
    }

    const LiveState& st = g.live;
    const TrackStats& s = st.stats;
    int right = S(kMainW - 20);
    const std::wstring game = ConnectedGame(s);
    if (!game.empty()) {
        std::wstring b = game.size() > 22 ? game.substr(0, 21) + L"\x2026" : game;
        HeaderPill(mem, right, b, ui::C.good);
    } else {
        HeaderPill(mem, right, L"No game connected", ui::C.dim);
    }
    HeaderPill(mem, right, g.registered ? L"Registered" : L"Not registered", g.registered ? ui::C.good : ui::C.bad);

    // Karten
    for (const Card& c : kCards) {
        const RECT r = Scaled(c.r);
        ui::Panel(mem, r, c.title);
    }

    // Kamera-Info rechts im Titel der Kamera-Karte
    if (!st.cameraInfo.empty()) {
        RECT ci{S(150), S(84), S(524), S(104)};
        ui::Text(mem, Widen(st.cameraInfo), ci, ui::fSmall, ui::C.dim, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    // Status-Werte
    {
        const bool run = g.engine.Running();
        wchar_t v[5][32];
        swprintf_s(v[0], L"%.0f", run ? s.fps : 0.0);
        swprintf_s(v[1], L"%.1f %%", run ? s.cpuTotal : 0.0);
        swprintf_s(v[2], L"%.1f ms", run ? s.lmMs : 0.0);
        swprintf_s(v[3], L"%.0f %%", run ? s.foundPct : 0.0);
        if (st.raw.valid) swprintf_s(v[4], L"%.0f cm", st.raw.z);
        else swprintf_s(v[4], L"–");
        const wchar_t* labels[5] = {L"FPS", L"CPU", L"Model", L"Found", L"Distance"};
        const bool lowFps = run && s.fps < 20, lowFace = run && s.foundPct < 90;
        const bool low[5] = {lowFps, false, false, lowFace, false};
        for (int i = 0; i < 5; ++i) Tile(mem, 36 + i * 98, 582, 90, v[i], labels[i], low[i] ? ui::C.warn : ui::C.text, low[i]);
    }

    // Profil-Leiste
    ui::Caption(mem, L"Tracker", RECT{S(36), S(668), S(110), S(696)}, ui::C.text);
    ui::Caption(mem, L"Filter", RECT{S(326), S(668), S(376), S(696)}, ui::C.text);
    ui::Caption(mem, L"Profile", RECT{S(36), S(724), S(110), S(752)}, ui::C.text);
}

void RefreshStatus() {
    RECT r = Scaled(kHeaderRect);
    InvalidateRect(g.wnd, &r, FALSE);
    r = Scaled(kStatsRect);
    InvalidateRect(g.wnd, &r, FALSE);
    RECT ci{S(150), S(80), S(530), S(108)};
    InvalidateRect(g.wnd, &ci, FALSE);
    ui::ButtonSetText(Ctl(IdPause), g.engine.Running() ? L"Stop" : L"Start");
}

void CreateMainControls() {
    WNDCLASSW pc{};
    pc.lpfnWndProc = PreviewProc;
    pc.hInstance = g.inst;
    pc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    pc.lpszClassName = L"FaceTrackPreview";
    RegisterClassW(&pc);
    g.preview = CreateWindowExW(0, L"FaceTrackPreview", L"", WS_CHILD | WS_VISIBLE, S(36), S(112), S(488), S(366), g.wnd,
                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdPreview)), g.inst, nullptr);

    ui::Toggle(g.wnd, IdHideCam, L"Hide camera image", 36, 488, 190, 30);
    ui::Button(g.wnd, IdCenter, L"Center", 298, 487, 110, 32, ui::kPrimary);
    ui::Button(g.wnd, IdPause, L"Stop", 414, 487, 110, 32);

    ui::Combo(g.wnd, IdTracker, 112, 667, 200, 30);
    ui::Combo(g.wnd, IdFilterMode, 376, 667, 148, 30);
    for (const TrackerInfo& t : kTrackers) SendMessageW(Ctl(IdTracker), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t.name));
    ui::Combo(g.wnd, IdProfile, 112, 723, 260, 30);
    ui::Button(g.wnd, IdOpenSettings, L"Settings  \u203A", 384, 722, 140, 32);
}

// ---------- Einstellungsfenster ----------

void ShowPage(int p) {
    g.page = p;
    for (int i = 0; i < kNumPages; ++i) ui::ButtonSetSelected(Ctl(IdNavFirst + i), i == p);
    for (const auto& [page, h] : g.pageCtls) ShowWindow(h, page == p ? SW_SHOW : SW_HIDE);
    if (p == kPageImage) RefreshCamPage();
    ShowModeCtls();
    InvalidateRect(g.set, nullptr, FALSE);
}

void PaintSettings(HWND h) {
    Canvas cv(h);
    HDC mem = cv.mem;
    // Reiter oben, darunter ein Gruppenfeld für die Seite
    RECT panel{S(8), S(kTabsBottom) - 1, cv.rc.right - S(8), cv.rc.bottom - S(8)};
    ui::Panel(mem, panel, nullptr);
    RECT saved{S(kR - 260), S(10), S(kR), S(42)};
    ui::Text(mem, L"Saved automatically", saved, ui::fSmall, ui::C.dim, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // Seitentitel

    switch (g.page) {
        case kPageAxes: {
            const AxisSettings& d = Defaults().axis[g.axis];
            const wchar_t* unit = IsRotation(g.axis) ? L"°" : L" cm";
            Para(mem, kL, 58, kR - kL, 20, L"Bottom: your head.  Left: the view in the game.");
            for (int side = 0; side < 2; ++side) {
                const int y = kGraphY[side];
                Label(mem, kSideX, y + 12, kR - kSideX, L"Max. head");
                Label(mem, kSideX, y + 66, kR - kSideX, L"default " + Num(d.maxIn) + unit);
                Label(mem, kSideX, y + 94, kR - kSideX, L"Max. view");
                Label(mem, kSideX, y + 148, kR - kSideX, L"default " + Num(d.maxOut) + unit);
            }
            Para(mem, kL + 400, kGraphY[1] + kGraphH + 16, kR - kL - 620, 36,
                 L"Click: add or move a point.  Right-click: delete.\nGreen: your head now.");
            break;
        }
        case kPageSmoothing: {
            if (g.s.Filter() == 2) {
                Para(mem, kL, 58, kR - kL, 20, L"Smoothing: right = calmer, more delay.  Deadzone: ignores tiny movements.");
                Cap(mem, kL, 92, 400, L"Rotation  (yaw, pitch, roll)");
                Cap(mem, kL, 304, 400, L"Movement  (X, Y, Z)");
                for (int k = 0; k < kNumAcc; ++k) {
                    const int y = AccY(k);
                    Label(mem, kL, y, 300, kAcc[k].cap);
                    RECT vr{S(kR - 200), S(y), S(kR), S(y + 20)};
                    ui::Text(mem, AccText(k, g.s.accela.*kAcc[k].value), vr, ui::fBold, ui::C.text,
                             DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                    Label(mem, kL, y + 50, 300, L"default " + AccText(k, Defaults().accela.*kAcc[k].value));
                }
            } else {
                Para(mem, kL, 58, kR - kL, 20, L"Set everything yourself.");
                for (int k = 0; k < kNumCust; ++k) {
                    Cap(mem, CustX(k), CustY(k), kCustW, kCust[k].cap);
                    Para(mem, CustX(k), CustY(k) + 52, kCustW, 20, kCust[k].info);
                }
            }
            break;
        }
        case kPageHotkeys: {
            Para(mem, kL, 58, kR - kL, 20, L"Also work while a game is in front.");
            Cap(mem, kL, 92, 300, L"Center view");
            Cap(mem, kL, 186, 300, L"Start / stop tracking");
            Label(mem, kL, 116, 200, L"Key 1");
            Label(mem, 504, 116, 200, L"Key 2");
            Label(mem, kL, 210, 200, L"Key 1");
            Label(mem, 504, 210, 200, L"Key 2");
            Para(mem, kL, 284, kR - kL, 60,
                 L"Click a box, then press a key, mouse button or joystick button.  Del: clear.  Esc: cancel.");
            Cap(mem, kL, 356, 300, L"Joysticks");
            std::wstring list;
            for (const auto& n : g.joy.Names()) list += L"\u2022  " + n + L"\n";
            if (list.empty()) list = L"None connected.";
            Para(mem, kL, 380, 380, 200, list);
            break;
        }
        case kPageCamera:
            Cap(mem, kL, 86, 300, L"Camera");
            Cap(mem, kL, 150, 300, L"Resolution");
            Para(mem, kL, 206, kR - kL, 20, L"60 fps: smoother, about twice the CPU.");
            if (g.s.tracker == 2) {
                Cap(mem, kL, 250, 220, L"IR model");
                Cap(mem, IrX(0), 250, kIrW, L"Threshold  " + std::to_wstring(g.s.pointThreshold));
                Cap(mem, IrX(1), 250, kIrW, L"Min. point size  " + Num(g.s.pointMin) + L" px");
                Cap(mem, IrX(2), 250, kIrW, L"Max. point size  " + Num(g.s.pointMax) + L" px");
                Para(mem, kL, 306, kR - kL, 20, L"Lower the exposure until only the IR points are bright.  The 3 brightest points count.");
            } else if (g.s.tracker == 1) {
                Cap(mem, kL, 250, 300, L"Model");
                Para(mem, kL, 276, kR - kL, 20, L"Neuralnet Track: no options.");
            } else {
                Cap(mem, kL, 250, 300, L"Face model");
                Para(mem, kL, 306, kR - kL, 20, L"Higher = steadier, a bit more CPU.");
            }
            Cap(mem, kL, 344, 300, L"Field of view");
            Label(mem, kL, 370, 130, L"Angle");
            Label(mem, 372, 370, 200, L"Distance to camera");
            Label(mem, kL, 424, 130, L"default " + Num(kDefaultFov) + L"°");
            Para(mem, kL, 470, kR - kL, 40,
                 L"Sit normally, enter your distance to the camera and click Calibrate.  Again after changing the resolution.");
            break;
        case kPageImage: {
            Para(mem, kL, 50, kR - kL, 20, L"Even light on your face gives the calmest tracking.");
            if (!g.engine.Running()) break;
            for (int p = 0; p < kNumCamProps; ++p) {
                const int y = kCamRowY + p * kCamRowH;
                const CamPropInfo& i = g.cam[p];
                Cap(mem, kCamX, y, 300, kCamNames[p]);
                RECT vr{S(kR - 100), S(y), S(kR), S(y + 20)};
                if (i.supported)
                    ui::Text(mem, CamValueText(p, i), vr, ui::fBold, ui::C.text,
                             DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                else
                    Label(mem, kCamX, y + 26, 380, L"not available");
            }
            if (g.s.tracker != 2)
                Para(mem, kImgX + 176, kImgY + kImgH + 16, kImgW - 176, 40, CalText(g.live.cal));
            Para(mem, kImgX, kImgY + kImgH + 72, kImgW, 100,
                 L"Tips:  Light from the front.  Exposure stops where the fps would drop.  Too dark: more Gain.  "
                 L"Anti-flicker: 50 Hz in Europe.");
            break;
        }
        case kPageProfiles: {
            Cap(mem, kL, 92, 300, L"Active profile");
            RECT pn{S(kL), S(112), S(kR), S(140)};
            ui::Text(mem, g.profile, pn, ui::fValue, ui::C.accent, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            Para(mem, kL, 206, kR - kL, 40, L"Folder: " + ProfilesDir() + L"\nHotkeys apply to all profiles.");
            Cap(mem, kL, 306, 400, L"Profile per game");
            Para(mem, kL, 366, kR - kL, 20, L"Uses the profile named like the game, e.g. \x201C" +
                     (ConnectedGame(g.live.stats).empty() ? std::wstring(L"DCS World") : SafeName(ConnectedGame(g.live.stats))) +
                     L"\x201D.");
            break;
        }
    }
}

HWND OnPage(int page, HWND h) {
    g.pageCtls.push_back({page, h});
    return h;
}

void CreateSettingsControls() {
    HWND w = g.set;
    for (int i = 0; i < kNumPages; ++i)
        ui::Button(w, IdNavFirst + i, kPageNames[i], 14 + i * 132, 12, 130, 34, ui::kTab);

    // Achsen
    for (int i = 0; i < kNumAxes; ++i)
        OnPage(kPageAxes, ui::Button(w, IdAxisFirst + i, AxisName(i), kL + i * 96, 84, 92, 34, ui::kTab));
    // Zwei Graphen: - Seite links (gespiegelt), + Seite rechts
    // Zwei Graphen untereinander: - Seite oben (gespiegelt), + Seite unten; Grenzen jeweils rechts daneben
    g.curveNeg = OnPage(kPageAxes, CreateCurveEditor(w, IdCurveNeg, S(kL), S(kGraphY[0]), S(kGraphW), S(kGraphH)));
    g.curve = OnPage(kPageAxes, CreateCurveEditor(w, IdCurve, S(kL), S(kGraphY[1]), S(kGraphW), S(kGraphH)));
    OnPage(kPageAxes, ui::Combo(w, IdMaxInNeg, kSideX, kGraphY[0] + 32, kR - kSideX, 30, true));
    OnPage(kPageAxes, ui::Combo(w, IdMaxOutNeg, kSideX, kGraphY[0] + 114, kR - kSideX, 30, true));
    OnPage(kPageAxes, ui::Combo(w, IdMaxIn, kSideX, kGraphY[1] + 32, kR - kSideX, 30, true));
    OnPage(kPageAxes, ui::Combo(w, IdMaxOut, kSideX, kGraphY[1] + 114, kR - kSideX, 30, true));
    const int rowY = kGraphY[1] + kGraphH + 18;
    OnPage(kPageAxes, ui::Toggle(w, IdEnabled, L"Enabled", kL, rowY, 110, 30));
    OnPage(kPageAxes, ui::Toggle(w, IdInvert, L"Invert", kL + 124, rowY, 110, 30));
    OnPage(kPageAxes, ui::Toggle(w, IdLinked, L"Symmetric", kL + 248, rowY, 130, 30));
    OnPage(kPageAxes, ui::Button(w, IdLinear, L"Linear", kR - 200, rowY - 1, 96, 32, ui::kSegment));
    OnPage(kPageAxes, ui::Button(w, IdCustom, L"Custom", kR - 96, rowY - 1, 96, 32, ui::kSegment));

    // Glättung
    {
        for (int i = 0; i < kNumAcc; ++i) {
            HWND s = ui::Slider(w, IdAccFirst + i, kL, AccY(i) + 20, kR - kL, 30);
            ui::SliderMax(s, kAcc[i].steps);
            ui::SliderHideValue(s);
            OnPage(kPageSmoothing, s);
        }
        for (int i = 0; i < kNumCust; ++i)
            OnPage(kPageSmoothing, ui::Slider(w, IdCustFirst + i, CustX(i), CustY(i) + 22, kCustW, 30));
    }

    // Tasten
    OnPage(kPageHotkeys, ui::KeyBox(w, IdKeyCenter, kL, 134, 264, 32));
    OnPage(kPageHotkeys, ui::KeyBox(w, IdKeyCenter2, 504, 134, 264, 32));
    OnPage(kPageHotkeys, ui::KeyBox(w, IdKeyToggle, kL, 228, 264, 32));
    OnPage(kPageHotkeys, ui::KeyBox(w, IdKeyToggle2, 504, 228, 264, 32));
    OnPage(kPageHotkeys, ui::Button(w, IdJoyRescan, L"Search again", 628, 376, 140, 32));

    // Kamera & Modell
    OnPage(kPageCamera, ui::Combo(w, IdDevice, kL, 106, kR - kL, 30));
    OnPage(kPageCamera, ui::Combo(w, IdCamMode, kL, 170, kR - kL, 30));
    OnPage(kPageCamera, ui::Combo(w, IdModel, kL, 270, kR - kL, 30));
    {
        HWND pm = OnPage(kPageCamera, ui::Combo(w, IdPointModel, kL, 270, 240, 30));
        for (const wchar_t* t : {L"Clip  \x00B7  3 points on the side", L"Cap  \x00B7  3 points on the peak"})
            SendMessageW(pm, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t));
        const int ids[] = {IdPointThresh, IdPointMin, IdPointMax}, steps[] = {255, 40, 100};
        for (int i = 0; i < 3; ++i) {
            HWND s = OnPage(kPageCamera, ui::Slider(w, ids[i], IrX(i), 270, kIrW, 30));
            ui::SliderMax(s, steps[i]);
            ui::SliderHideValue(s);
        }
    }
    OnPage(kPageCamera, ui::Combo(w, IdFov, kL, 390, 120, 30, true));
    HWND dist = OnPage(kPageCamera, ui::Combo(w, IdCalibDist, 372, 390, 120, 30, true));
    for (int cm = 40; cm <= 120; cm += 10)
        SendMessageW(dist, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>((std::to_wstring(cm) + L" cm").c_str()));
    SendMessageW(dist, CB_SETCURSEL, 3, 0);  // 70 cm
    OnPage(kPageCamera, ui::Button(w, IdCalibrate, L"Calibrate", 504, 389, 130, 32, ui::kPrimary));

    // Bild
    {
        WNDCLASSW ic{};
        ic.lpfnWndProc = ImageProc;
        ic.hInstance = g.inst;
        ic.hCursor = LoadCursor(nullptr, IDC_ARROW);
        ic.lpszClassName = L"FaceTrackImage";
        RegisterClassW(&ic);
        g.image = OnPage(kPageImage, CreateWindowExW(0, L"FaceTrackImage", L"", WS_CHILD, S(kImgX), S(kImgY), S(kImgW), S(kImgH), w,
                                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdImage)), g.inst, nullptr));
        for (int p = 0; p < kNumCamProps; ++p) {
            const int y = kCamRowY + p * kCamRowH + 22;
            if (p == kCamPowerLine) {
                OnPage(kPageImage, ui::Combo(w, IdCamPower, kCamX, y, 200, 30));
                continue;
            }
            ui::SliderHideValue(OnPage(kPageImage, ui::Slider(w, IdCamSlider + p, kCamX, y, kR - kCamX, 30)));
        }
        const int by = kCamRowY + kNumCamProps * kCamRowH + 8;
        OnPage(kPageImage, ui::Button(w, IdCamCalibrate, L"Calibrate image", kImgX, kImgY + kImgH + 14, 160, 34, ui::kPrimary));
        OnPage(kPageImage, ui::Button(w, IdCamDefaults, L"Camera defaults", kCamX, by, 170, 32));
        OnPage(kPageImage, ui::Button(w, IdCamDriver, L"More camera settings \x2026", kCamX + 180, by, 220, 32));
    }

    // Profile
    OnPage(kPageProfiles, ui::Button(w, IdProfileSave, L"Save as \x2026", kL, 154, 170, 34));
    // opentrack-Import vorerst ausgeblendet (Funktion bleibt im Code)
    OnPage(kPageProfiles, ui::Button(w, IdProfileFolder, L"Open folder", kL + 180, 154, 170, 34));
    OnPage(kPageProfiles,
           ui::Toggle(w, IdAutoProfile, L"Switch automatically", kL, 330, 400, 30));
    OnPage(kPageProfiles, ui::Button(w, IdProfileGame, L"Save for connected game", kL, 410, 260, 34));
}

// Nur zeigen, was zum gewählten Tracker und Filter gehört
void ShowModeCtls() {
    if (!g.set) return;
    const bool flt = g.page == kPageSmoothing, custom = g.s.Filter() == 1;
    for (int i = 0; i < kNumAcc; ++i) ShowWindow(Ctl(IdAccFirst + i), flt && !custom ? SW_SHOW : SW_HIDE);
    for (int i = 0; i < kNumCust; ++i) ShowWindow(Ctl(IdCustFirst + i), flt && custom ? SW_SHOW : SW_HIDE);
    const bool cam = g.page == kPageCamera;
    ShowWindow(Ctl(IdModel), cam && g.s.tracker == 0 ? SW_SHOW : SW_HIDE);
    ShowWindow(Ctl(IdPointModel), cam && g.s.tracker == 2 ? SW_SHOW : SW_HIDE);
    for (int id : {IdPointThresh, IdPointMin, IdPointMax}) ShowWindow(Ctl(id), cam && g.s.tracker == 2 ? SW_SHOW : SW_HIDE);
}

// ---------- Befehle ----------

void OnCommand(int id, int code) {
    if (g.loading) return;
    if (id == IdCamCalibrate && code == BN_CLICKED) {
        g.engine.CalibrateImage();
        return;
    }
    if (g.live.cal == CalState::kRunning && ((id >= IdCamSlider && id < IdCamSlider + kNumCamProps) || id == IdCamPower ||
                                             id == IdCamDefaults || id == IdCamDriver))
        return;  // Bild wird gerade eingestellt
    if (id >= IdCamSlider && id < IdCamSlider + kNumCamProps && code == ui::kSliderChanged) {
        const int p = id - IdCamSlider;
        if (g.cam[p].supported) SetCam(p, CamFromSlider(g.cam[p], ui::SliderGet(Ctl(id))));
        return;
    }
    if (id >= IdCustFirst && id < IdCustFirst + kNumCust && code == ui::kSliderChanged) {
        g.s.custom.*kCust[id - IdCustFirst].value = ui::SliderGet(Ctl(id));
        SettingsChanged();
        return;
    }
    if (id >= IdAccFirst && id < IdAccFirst + kNumAcc && code == ui::kSliderChanged) {
        const int k = id - IdAccFirst;
        g.s.accela.*kAcc[k].value = kAcc[k].lo + kAcc[k].step * ui::SliderGet(Ctl(id));
        RECT vr{S(kR - 200), S(AccY(k)), S(kR), S(AccY(k) + 20)};
        InvalidateRect(g.set, &vr, FALSE);
        SettingsChanged();
        return;
    }
    if (id == IdCamPower && code == CBN_SELCHANGE) {
        const int sel = static_cast<int>(SendMessageW(Ctl(id), CB_GETCURSEL, 0, 0));
        if (sel >= 0 && g.cam[kCamPowerLine].supported) SetCam(kCamPowerLine, g.cam[kCamPowerLine].min + sel);
        return;
    }
    if (id == IdCamDefaults && code == BN_CLICKED) {
        CamDefaults();
        return;
    }
    if (id == IdCamDriver && code == BN_CLICKED) {
        g.engine.CamDriverDialog(g.set);
        // was im Treiber-Fenster geändert wurde, ins Profil übernehmen
        for (int p = 0; p < kNumCamProps; ++p) {
            CamPropInfo i;
            if (g.engine.CamGet(p, i) && (i.value != g.cam[p].value || i.isAuto)) {
                i.value = (std::min)(i.value, i.max);  // Belichtung nie so lang, dass die fps sinken
                g.engine.CamSet(p, i.value);           // Automatik bleibt aus
                g.s.camSet[p] = true;
                g.s.camValue[p] = static_cast<int>(i.value);
            }
        }
        SettingsChanged();
        RefreshCamPage();
        return;
    }
    if (id >= IdAxisFirst && id < IdAxisFirst + kNumAxes && code == BN_CLICKED) {
        ShowAxis(id - IdAxisFirst);
        return;
    }
    if (id >= IdNavFirst && id < IdNavFirst + kNumPages && code == BN_CLICKED) {
        ShowPage(id - IdNavFirst);
        return;
    }
    AxisSettings& ax = g.s.axis[g.axis];
    switch (id) {
        case IdOpenSettings:
            ShowSettings();
            break;
        case IdProfile:
            if (code == CBN_SELCHANGE) {
                wchar_t b[260] = {};
                const LRESULT i = SendMessageW(Ctl(IdProfile), CB_GETCURSEL, 0, 0);
                if (i >= 0) SendMessageW(Ctl(IdProfile), CB_GETLBTEXT, i, reinterpret_cast<LPARAM>(b));
                if (b[0]) SwitchProfile(b);
            }
            break;
        case IdProfileSave:
            SaveProfileAs();
            break;
        case IdProfileImport:
            ImportOpenTrackProfile();
            break;
        case IdProfileFolder:
            ShellExecuteW(g.set, L"open", ProfilesDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case IdTracker:
            if (code == CBN_SELCHANGE) {
                const LRESULT i = SendMessageW(Ctl(id), CB_GETCURSEL, 0, 0);
                if (i < 0 || i > 2) break;
                const int sel = kTrackers[i].id;
                if (sel == 1 && !ModelInstalled(4)) {
                    MessageBoxW(DialogOwner(),
                                L"The neuralnet model is not installed.\nIt belongs in models\\neuralnet next to facetrack.exe.",
                                L"FaceTrack", MB_ICONINFORMATION);
                    g.loading = true;
                    SelectTracker();
                    g.loading = false;
                    break;
                }
                if (sel == g.s.tracker) break;
                if ((sel == 2) != (g.s.tracker == 2))  // IR braucht ein dunkles Bild, das Gesicht ein helles
                    std::fill(std::begin(g.s.camSet), std::end(g.s.camSet), false);
                g.s.tracker = sel;
                g.loading = true;
                SelectFilter();
                g.loading = false;
                ShowModeCtls();
                if (g.set) InvalidateRect(g.set, nullptr, FALSE);
                SettingsChanged();
                RestartEngine();
            }
            break;
        case IdFilterMode:
            if (code == CBN_SELCHANGE) {
                const LRESULT i = SendMessageW(Ctl(id), CB_GETCURSEL, 0, 0);
                if (i < 0 || i > 1 || g.s.tracker != 0) break;
                g.s.filterMode = kFilters[i].id;
                ShowModeCtls();
                if (g.set) InvalidateRect(g.set, nullptr, FALSE);
                SettingsChanged();
            }
            break;
        case IdPointModel:
            if (code == CBN_SELCHANGE) {
                g.s.pointModel = SendMessageW(Ctl(id), CB_GETCURSEL, 0, 0) == 1 ? 1 : 0;
                SettingsChanged();
            }
            break;
        case IdPointThresh:
        case IdPointMin:
        case IdPointMax:
            if (code == ui::kSliderChanged) {
                const int v = ui::SliderGet(Ctl(id));
                if (id == IdPointThresh) g.s.pointThreshold = v;
                else if (id == IdPointMin) g.s.pointMin = (std::max)(0.5f, v / 2.0f);
                else g.s.pointMax = static_cast<float>((std::max)(1, v));
                SettingsChanged();
                InvalidateRect(g.set, nullptr, FALSE);
            }
            break;
        case IdAutoProfile:
            g.s.autoProfile = ui::ToggleGet(Ctl(IdAutoProfile));
            SettingsChanged();
            break;
        case IdProfileGame:
            SaveProfileForGame();
            break;
        case IdHideCam:
            g.s.hideCamera = ui::ToggleGet(Ctl(IdHideCam));
            SettingsChanged();
            InvalidateRect(g.preview, nullptr, FALSE);
            break;
        case IdCenter:
            g.engine.RequestCenter();
            break;
        case IdPause:
            ToggleTracking();
            break;
        case IdEnabled:
            ax.enabled = ui::ToggleGet(Ctl(IdEnabled));
            UpdateAxisButtons();
            RedrawCurves();
            SettingsChanged();
            break;
        case IdLinked:
            ax.linked = ui::ToggleGet(Ctl(IdLinked));
            if (ax.linked) {  // + Seite gilt dann für beide
                ax.MirrorToNeg();
                FillAxisCombos();
                RedrawCurves();
            }
            SettingsChanged();
            break;
        case IdSwap:
            std::swap(ax.maxIn, ax.maxInNeg);
            std::swap(ax.maxOut, ax.maxOutNeg);
            std::swap(ax.curve, ax.curveNeg);
            FillAxisCombos();
            RedrawCurves();
            SettingsChanged();
            break;
        case IdInvert:
            ax.invert = ui::ToggleGet(Ctl(IdInvert));
            UpdateAxisButtons();
            SettingsChanged();
            break;
        case IdMaxIn:
        case IdMaxOut:
        case IdMaxInNeg:
        case IdMaxOutNeg:
        case IdFov:
            if (code == CBN_SELCHANGE) {
                ApplyComboValue(id, ComboValue(Ctl(id), true));
            } else if (code == CBN_EDITCHANGE) {
                g.pendingEdit = id;  // kurz nach dem letzten Tastendruck übernehmen
                SetTimer(g.wnd, kTimerEdit, 700, nullptr);
            } else if (code == CBN_KILLFOCUS) {
                KillTimer(g.wnd, kTimerEdit);
                g.pendingEdit = 0;
                ApplyComboValue(id, ComboValue(Ctl(id), false));
                if (id == IdFov) FillFov();
                else FillAxisCombos();
            }
            break;
        case IdLinear:
        case IdCustom:  // die eigene Kurve bleibt gespeichert
            ax.linear = id == IdLinear;
            UpdateCurveMode();
            SettingsChanged();
            break;
        case IdKeyCenter:
        case IdKeyCenter2:
        case IdKeyToggle:
        case IdKeyToggle2:
            if (code == ui::kKeyCaptureBegin) {
                g.captureBox = Ctl(id);  // beim Eintragen keine Aktion auslösen
                for (int i = 0; i < 3; ++i) g.mouseAtCapture[i] = AsyncDown(kMouseVk[i]);
                g.joy.Poll();
                g.joy.Poll();  // gerade gehaltene Knöpfe zählen nicht
            } else if (code == ui::kKeyChanged) {
                Hotkey& k = id == IdKeyCenter ? g.s.keyCenter : id == IdKeyCenter2 ? g.s.keyCenter2
                          : id == IdKeyToggle ? g.s.keyToggle : g.s.keyToggle2;
                k = ui::KeyGet(Ctl(id));
                SettingsChanged();
            } else if (code == ui::kKeyCaptureEnd) {
                g.captureBox = nullptr;
            }
            break;
        case IdCamMode:
            if (code == CBN_SELCHANGE) {
                const LRESULT i = SendMessageW(Ctl(IdCamMode), CB_GETCURSEL, 0, 0);
                if (i >= 0 && static_cast<size_t>(i) < g.modeList.size()) {
                    const CameraMode m = g.modeList[static_cast<size_t>(i)];
                    g.s.camWidth = static_cast<int>(m.width);
                    g.s.camHeight = static_cast<int>(m.height);
                    g.s.camFps = static_cast<int>(std::lround(m.fps));
                    SettingsChanged();
                    RestartEngine();
                }
            }
            break;
        case IdCalibrate:
            Calibrate();
            break;
        case IdJoyRescan:
            g.joy.Rescan();
            LoadKeys();
            InvalidateRect(g.set, nullptr, FALSE);
            break;
        case IdDevice:
        case IdModel:
            if (code == CBN_SELCHANGE) {
                const int model = static_cast<int>(SendMessageW(Ctl(IdModel), CB_GETCURSEL, 0, 0));
                if (id == IdModel && !ModelInstalled(model)) {
                    MessageBoxW(DialogOwner(),
                                L"This model is not installed yet.\n"
                                L"The file belongs in the \"models\" folder next to facetrack.exe.",
                                L"FaceTrack", MB_ICONINFORMATION);
                    g.loading = true;
                    SendMessageW(Ctl(IdModel), CB_SETCURSEL, g.s.model, 0);
                    g.loading = false;
                    break;
                }
                if (id == IdDevice) {
                    const int sel = static_cast<int>(SendMessageW(Ctl(IdDevice), CB_GETCURSEL, 0, 0));
                    const auto list = Camera::ListDevices();
                    if (sel < 0 || sel >= static_cast<int>(list.size())) break;
                    g.s.device = sel;
                    g.s.deviceName = list[sel];
                }
                g.s.model = model;
                SettingsChanged();
                RestartEngine();
            }
            break;
    }
}

LRESULT ControlColors(WPARAM wp) {
    HDC dc = reinterpret_cast<HDC>(wp);
    SetTextColor(dc, ui::C.text);
    SetBkColor(dc, ui::C.control);
    return reinterpret_cast<LRESULT>(ui::ControlBrush());
}

LRESULT CALLBACK SettingsProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            g.set = h;
            ui::DarkTitleBar(h);
            CreateSettingsControls();
            return 0;
        case WM_PAINT:
            PaintSettings(h);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_COMMAND:
            OnCommand(LOWORD(wp), HIWORD(wp));
            return 0;
        case WM_CURVE_CHANGED:
            SyncSides(static_cast<int>(wp) == IdCurveNeg);
            UpdateCurveMode();
            SettingsChanged();
            return 0;
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC:
            return ControlColors(wp);
        case WM_CLOSE:
            ShowWindow(h, SW_HIDE);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void CreateSettingsWindow() {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = SettingsProc;
    wc.hInstance = g.inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = g.iconBig;
    wc.hIconSm = g.iconSmall;
    wc.lpszClassName = kSettingsClass;
    RegisterClassExW(&wc);
    RECT r{0, 0, S(kSetW), S(kSetH)};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    AdjustWindowRect(&r, style, FALSE);
    CreateWindowExW(0, kSettingsClass, L"FaceTrack – Settings", style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left,
                    r.bottom - r.top, g.wnd, nullptr, g.inst, nullptr);
    ShowPage(kPageAxes);
}

LRESULT CALLBACK MainProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == g.taskbarCreated && g.taskbarCreated) {  // Explorer neu gestartet
        TrayAdd();
        return 0;
    }
    switch (msg) {
        case WM_CREATE:
            g.wnd = h;
            ui::DarkTitleBar(h);
            EnsureRegistered();
            g.joy.Init(h);
            ui::SetJoystickNamer(JoyName);
            CreateMainControls();
            CreateSettingsWindow();
            LoadControls();
            FillProfiles();
            RestartEngine();
            TrayAdd();
            SetTimer(h, kTimerRefresh, 33, nullptr);
            return 0;
        case WM_PAINT:
            PaintMain(h);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_COMMAND:
            OnCommand(LOWORD(wp), HIWORD(wp));
            return 0;
        case WM_DEVICECHANGE:
            if (wp == DBT_DEVNODES_CHANGED) SetTimer(h, kTimerJoyScan, 1500, nullptr);  // Joystick an-/abgesteckt
            return TRUE;
        case WM_APP_TRAY:
            switch (LOWORD(lp)) {
                case NIN_SELECT:
                case NIN_KEYSELECT:
                case WM_LBUTTONUP:
                    ShowMainWindow();
                    break;
                case WM_CONTEXTMENU:
                    TrayMenu(GET_X_LPARAM(wp), GET_Y_LPARAM(wp));
                    break;
            }
            return 0;
        case WM_APP_SHOW:
            ShowMainWindow();
            return 0;
        case WM_APP_QUIT:
            DestroyWindow(h);
            return 0;
        case WM_CLOSE:
            // Schließen = im Hintergrund weiterlaufen. Beenden über das Tray-Menü.
            ShowWindow(h, SW_HIDE);
            if (g.set) ShowWindow(g.set, SW_HIDE);
            if (!g.s.trayHintShown) {
                TrayBalloon(L"FaceTrack keeps running",
                            L"Head tracking continues in the background. Right-click the tray icon to exit.");
                g.s.trayHintShown = true;
                SaveAll();
            }
            return 0;
        case WM_TIMER:
            if (wp == kTimerRefresh) {
                PollHotkeys();
                const bool visible = IsWindowVisible(h) && !IsIconic(h);
                const bool setVisible = g.set && IsWindowVisible(g.set) && !IsIconic(g.set);
                const bool imagePage = setVisible && g.page == kPageImage;
                g.live = g.engine.Snapshot((visible && !g.s.hideCamera) || imagePage);
                CheckImageCalibration();
                AutoProfileForGame();
                if (imagePage) {
                    InvalidateRect(g.image, nullptr, FALSE);
                    // automatische Werte ändert die Kamera selbst: ab und zu neu lesen (nicht beim Ziehen)
                    static int camTick = 0;
                    if (++camTick % 15 == 0 && !GetCapture()) RefreshCamPage();
                }
                if (g.live.raw.valid && g.live.raw.z > 5) {  // Abstand mitteln (für die Kalibrierung)
                    g.zAvg = g.zCount == 0 ? g.live.raw.z : g.zAvg + (g.live.raw.z - g.zAvg) * 0.05;
                    ++g.zCount;
                }
                if (visible) {
                    InvalidateRect(g.preview, nullptr, FALSE);
                    if (++g.tick % 10 == 0) RefreshStatus();
                }
                if (setVisible && g.page == kPageAxes) {
                    const HeadPose& c = g.live.centered;
                    const float in[kNumAxes] = {c.yaw, c.pitch, c.roll, c.x, c.y, c.z};
                    CurveEditorSetLive(g.curve, in[g.axis], c.valid);
                    CurveEditorSetLive(g.curveNeg, in[g.axis], c.valid);
                }
            } else if (wp == kTimerSave) {
                KillTimer(h, kTimerSave);
                SaveAll();
            } else if (wp == kTimerEdit) {
                KillTimer(h, kTimerEdit);
                if (g.pendingEdit) ApplyComboValue(g.pendingEdit, ComboValue(Ctl(g.pendingEdit), false));
                g.pendingEdit = 0;
            } else if (wp == kTimerJoyScan) {
                KillTimer(h, kTimerJoyScan);
                if (!g.captureBox) {
                    g.joy.Rescan();
                    LoadKeys();
                    FillDevices();  // Kamera an-/abgesteckt
                    if (g.set) InvalidateRect(g.set, nullptr, FALSE);
                }
            }
            return 0;
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC:
            return ControlColors(wp);
        case WM_DESTROY:
            KillTimer(h, kTimerRefresh);
            TrayRemove();
            SaveAll();
            g.engine.Stop();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------- Konsolen-Modus ----------

void AttachToConsole() {
    // Ausgabe schon umgeleitet (Datei/Pipe)? Dann direkt dorthin schreiben.
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out && out != INVALID_HANDLE_VALUE && GetFileType(out) != FILE_TYPE_UNKNOWN && GetFileType(out) != FILE_TYPE_CHAR) {
        if (_fileno(stdout) < 0) {  // GUI-Programm: stdout erst an den geerbten Handle binden
            FILE* f = nullptr;
            freopen_s(&f, "NUL", "w", stdout);
            const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(out), _O_TEXT);
            if (fd >= 0) _dup2(fd, _fileno(stdout));
        }
        setvbuf(stdout, nullptr, _IONBF, 0);
        return;
    }
    if (AttachConsole(ATTACH_PARENT_PROCESS) || AllocConsole()) {
        FILE* f = nullptr;
        freopen_s(&f, "CONOUT$", "w", stdout);
        freopen_s(&f, "CONOUT$", "w", stderr);
        SetConsoleOutputCP(CP_UTF8);
    }
}

int ArgInt(int argc, wchar_t** argv, const wchar_t* name, int def) {
    for (int i = 1; i + 1 < argc; ++i)
        if (wcscmp(argv[i], name) == 0) return _wtoi(argv[i + 1]);
    return def;
}
bool HasFlag(int argc, wchar_t** argv, const wchar_t* name) {
    for (int i = 1; i < argc; ++i)
        if (wcscmp(argv[i], name) == 0) return true;
    return false;
}

int ConsoleMain(int argc, wchar_t** argv) {
    AttachToConsole();
    std::string err;
    if (HasFlag(argc, argv, L"--register")) {
        std::wstring prev;
        std::wstring prevFt;
        if (!RegisterNpClient(ExeDir(), prev, err) || !RegisterFreeTrack(ExeDir(), prevFt, err)) {
            std::printf("Error: %s\n", err.c_str());
            return 1;
        }
        std::printf("FreeTrack interface:\n  %s\n", ToUtf8(ReadFreeTrackPath()).c_str());
        std::printf("FaceTrack is now registered as the TrackIR interface:\n  %s\n", ToUtf8(ReadNpClientPath()).c_str());
        if (!prev.empty()) std::printf("Previous entry (saved, restored with --unregister):\n  %s\n", ToUtf8(prev).c_str());
        return 0;
    }
    if (HasFlag(argc, argv, L"--unregister")) {
        std::wstring restored;
        std::wstring restoredFt;
        if (!UnregisterNpClient(restored, err) || !UnregisterFreeTrack(restoredFt, err)) {
            std::printf("Error: %s\n", err.c_str());
            return 1;
        }
        std::printf("FaceTrack unregistered. Entry now: %s\n", restored.empty() ? "(empty)" : ToUtf8(restored).c_str());
        return 0;
    }
    // --import-dry <opentrack.ini>: nur zeigen, was der Import übernehmen würde
    for (int i = 1; i + 1 < argc; ++i) {
        if (wcscmp(argv[i], L"--import-dry") == 0) {
            Settings n;
            std::wstring notes;
            if (!ImportOpenTrack(argv[i + 1], g.s, Camera::ListDevices(), n, notes, err)) {
                std::printf("Error: %s\n", err.c_str());
                return 1;
            }
            std::printf("%s", ToUtf8(notes).c_str());
            for (int a = 0; a < kNumAxes; ++a) {
                std::printf("  %s points:", ToUtf8(AxisName(a)).c_str());
                for (const auto& p : n.axis[a].curve.points) std::printf(" (%.1f, %.1f)", p.in, p.out);
                std::printf("\n");
            }
            return 0;
        }
    }
    // --test N  [--model M]  [--tracker T]
    const int secs = ArgInt(argc, argv, L"--test", 5);
    InitProfiles();
    if (HasFlag(argc, argv, L"--all-paths")) {  // Prüfung: DirectShow und künstliche PS3 Eye
        Camera::testDevices = true;
        g.s.deviceName.clear();
        g.s.device = ArgInt(argc, argv, L"--device", 0);
    }
    g.s.model = ArgInt(argc, argv, L"--model", g.s.model);
    g.s.tracker = ArgInt(argc, argv, L"--tracker", g.s.tracker);
    if (!g.engine.Start(g.s, err)) {
        std::printf("Error: %s\n", err.c_str());
        return 1;
    }
    if (HasFlag(argc, argv, L"--calibrate")) {  // Bild einstellen, nur anzeigen, nichts speichern
        auto print = [](const char* when) {
            std::printf("%s:", when);
            for (int p = 0; p < kNumCamProps; ++p) {
                CamPropInfo i;
                if (g.engine.CamGet(p, i))
                    std::printf("  %s %ld (%ld..%ld)", ToUtf8(kCamNames[p]).c_str(), i.value, i.min, i.max);
            }
            const LiveState st = g.engine.Snapshot(false);
            std::printf("  | light %d  fps %.1f\n", st.lightLevel, st.stats.fps);
        };
        Sleep(2500);
        print("before");
        g.engine.CalibrateImage();
        int ms = 0;
        while (g.engine.Snapshot(false).calRuns == 0 && ms < 45000) {
            Sleep(20);
            ms += 20;
        }
        const CalState c = g.engine.Snapshot(false).cal;
        Sleep(1500);
        print("after");
        std::printf("result %s after %.1f s\n", c == CalState::kGood ? "good" : c == CalState::kDark ? "too dark" : c == CalState::kBright ? "too bright" : "none", ms / 1000.0);
    }
    std::printf("Measuring for %d seconds (profile %s, model %d, tracker %d):\n", secs, ToUtf8(g.profile).c_str(),
                g.s.model, g.s.tracker);
    for (int i = 0; i < secs; ++i) {
        // Unruhe: Schwankung des DCS-Blicks (Yaw / Pitch) innerhalb der Sekunde
        double sum[2] = {}, sq[2] = {};
        int n = 0;
        for (int k = 0; k < 30; ++k) {
            Sleep(33);
            const LiveState st = g.engine.Snapshot(false);
            if (!st.centered.valid) continue;
            const double v[2] = {st.output[kYaw], st.output[kPitch]};
            for (int a = 0; a < 2; ++a) {
                sum[a] += v[a];
                sq[a] += v[a] * v[a];
            }
            ++n;
        }
        const LiveState st = g.engine.Snapshot(false);
        const auto& s = st.stats;
        std::printf("  fps %4.1f | face %5.1f %% | AI %5.2f ms | CPU %4.2f %% total | game reads %.0f/s", s.fps,
                    s.foundPct, s.lmMs, s.cpuTotal, s.gameReadsPerSec);
        if (n > 1) {
            auto sd = [&](int a) { return std::sqrt((std::max)(0.0, sq[a] / n - (sum[a] / n) * (sum[a] / n))); };
            std::printf(" | DCS view spread yaw %.2f° pitch %.2f°", sd(0), sd(1));
        }
        std::printf(" | light %d", st.lightLevel);
        std::printf("\n");
        std::fflush(stdout);
    }
    g.engine.Stop();
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    g.inst = inst;
    g.ini = ExeDir() + L"\\settings.ini";
    g.s.Load(g.ini);

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const bool console = argc > 1;
    if (console && HasFlag(argc, argv, L"--quit")) {
        if (HWND other = FindWindowW(kWindowClass, nullptr)) PostMessageW(other, WM_APP_QUIT, 0, 0);
        LocalFree(argv);
        return 0;
    }

    // Nur ein Fenster: läuft FaceTrack schon, dieses nach vorn holen und beenden.
    HANDLE mutex = nullptr;
    if (!console) {
        mutex = CreateMutexW(nullptr, TRUE, kMutexName);
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            if (HWND other = FindWindowW(kWindowClass, nullptr)) {
                DWORD pid = 0;
                GetWindowThreadProcessId(other, &pid);
                AllowSetForegroundWindow(pid);
                PostMessageW(other, WM_APP_SHOW, 0, 0);
            }
            LocalFree(argv);
            if (mutex) CloseHandle(mutex);
            return 0;
        }
    }

    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || FAILED(MFStartup(MF_VERSION))) {
        MessageBoxW(nullptr, L"Media Foundation could not be started.", L"FaceTrack", MB_ICONERROR);
        return 1;
    }

    if (console) {
        const int rc = ConsoleMain(argc, argv);
        LocalFree(argv);
        MFShutdown();
        return rc;
    }
    LocalFree(argv);

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    InitProfiles();
    ui::Init(inst);
    RegisterCurveEditorClass(inst);
    g.iconBig = ui::AppIcon(GetSystemMetrics(SM_CXICON));
    g.iconSmall = ui::AppIcon(GetSystemMetrics(SM_CXSMICON));
    g.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = MainProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.hIcon = g.iconBig;
    wc.hIconSm = g.iconSmall;
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    RECT r{0, 0, S(kMainW), S(kMainH)};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    AdjustWindowRect(&r, style, FALSE);
    HWND w = CreateWindowW(kWindowClass, L"FaceTrack", style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left,
                           r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    ShowWindow(w, show);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        HWND root = GetAncestor(msg.hwnd, GA_ROOT);
        if (root && IsDialogMessageW(root, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    ui::Shutdown();
    DestroyIcon(g.iconBig);
    DestroyIcon(g.iconSmall);
    MFShutdown();
    if (mutex) CloseHandle(mutex);
    return 0;
}
