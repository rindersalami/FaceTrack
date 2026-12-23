#pragma once
// Modernes, dunkles Erscheinungsbild für FaceTrack: Farben, Schriften und eigene,
// selbst gezeichnete Bedienelemente (Knopf, Schalter, Regler, Tastenfeld).
// Alle Elemente melden sich beim Elternfenster per WM_COMMAND (id, Code).

#include <windows.h>

#include <string>

#include "settings.h"

namespace ui {

// ---------- Design-Tokens ----------
// Farben: warmes Schiefer statt Schwarz, Ränder als 8 % Weiß über der Fläche (vorgemischt,
// weil GDI keine Transparenz kennt), gedämpfte Koralle als Akzent mit dunkler Schrift (7,5 : 1).
struct Palette {
    COLORREF bg;           // App-Hintergrund            #111317
    COLORREF card;         // Karten / Flächen           #181B20
    COLORREF border;       // 8 % Weiß über card
    COLORREF control;      // gehobene Flächen (Knöpfe)  #20242C
    COLORREF hover;        // control + 6 % Weiß
    COLORREF text;         // Primärtext                 #F2F4F8
    COLORREF dim;          // Sekundärtext               #A4ACBA
    COLORREF accent;       // gedämpfte Koralle          #F2876C
    COLORREF accentHover;  //                            #F59C85
    COLORREF good, warn, bad;
    COLORREF preview;      // Kamerabild-Hintergrund     #0D0F12
    COLORREF onAccent;     // Schrift auf dem Akzent     #111317
    COLORREF focus;        // Fokus-Ring (Tastatur)
};
extern const Palette C;

// Abstände und Formen (in 96-dpi-Pixeln, mit S() skalieren)
// Kompakt und flach (wie ein Werkzeug, nicht wie eine Webseite)
constexpr int kRadiusCard = 5;      // Karten
constexpr int kRadiusControl = 3;   // Knöpfe, Eingaben
constexpr int kRadiusTile = 4;      // Kacheln in Karten
constexpr int kPadCard = 12;        // Innenabstand der Karten
constexpr int kAnimMs = 160;        // Hover / Klick / Schalter, ease-out

extern HFONT fText, fSmall, fBold, fTitle, fValue, fCaption;

int S(int v);  // für die Bildschirm-Skalierung (DPI)
void Init(HINSTANCE inst);
void Shutdown();

// Zeichenhilfen
// Geglättet (GDI+). radius = Eckenradius in Pixeln; border == fill = ohne Rand.
void FillRound(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF border);
void FillRoundAlpha(HDC dc, const RECT& r, int radius, COLORREF fill, BYTE alpha);
void StrokeRound(HDC dc, const RECT& r, int radius, COLORREF col, float width);
COLORREF Mix(COLORREF a, COLORREF b, float t);  // t = 0 -> a, 1 -> b
// Stil um 2010: senkrechter Verlauf mit Kontur, Reiter (nur oben rund), Gruppenfeld mit Kopfband
void FillGradient(HDC dc, const RECT& r, int radius, COLORREF top, COLORREF bottom, COLORREF border);
void FillTopRound(HDC dc, const RECT& r, int radius, COLORREF top, COLORREF bottom, COLORREF border);
void Panel(HDC dc, const RECT& r, const wchar_t* title);
void Text(HDC dc, const std::wstring& s, RECT r, HFONT f, COLORREF c, UINT fmt);
void Dot(HDC dc, int cx, int cy, int r, COLORREF c);

// Knöpfe
enum ButtonKind { kNormal, kPrimary, kSegment, kTab };  // kTab = Reiter mit Unterstrich
HWND Button(HWND parent, int id, const wchar_t* text, int x, int y, int w, int h, ButtonKind kind = kNormal);
void ButtonSetSelected(HWND b, bool selected);
void ButtonSetText(HWND b, const std::wstring& text);

// Schalter mit Beschriftung
HWND Toggle(HWND parent, int id, const wchar_t* text, int x, int y, int w, int h);
void ToggleSet(HWND t, bool on);
bool ToggleGet(HWND t);

// Regler 0..100
constexpr WORD kSliderChanged = 0x7001;
HWND Slider(HWND parent, int id, int x, int y, int w, int h);
void SliderSet(HWND s, int v);
int SliderGet(HWND s);
void SliderHideValue(HWND s);
void SliderMax(HWND s, int max);  // Schritte 0..max statt 0..100

// Tastenfeld: anklicken, Tastenkombination drücken (Entf = löschen, Esc = abbrechen)
constexpr WORD kKeyChanged = 0x7002;
constexpr WORD kKeyCaptureBegin = 0x7003;  // Elternfenster soll globale Tasten kurz freigeben
constexpr WORD kKeyCaptureEnd = 0x7004;
HWND KeyBox(HWND parent, int id, int x, int y, int w, int h);
void KeySet(HWND k, const Hotkey& h);
Hotkey KeyGet(HWND k);
bool KeyCapturing(HWND k);
// Von außen belegen (Maustaste / Joystick-Knopf während der Eingabe), meldet kKeyChanged
void KeyFinishCapture(HWND k, const Hotkey& h);
std::wstring HotkeyText(const Hotkey& h);
using JoystickNamer = std::wstring (*)(const GUID&);
void SetJoystickNamer(JoystickNamer f);  // Gerätename für die Anzeige von Joystick-Knöpfen

// Zwischenüberschrift (halbfett)
void Caption(HDC dc, const std::wstring& text, RECT r, COLORREF col);

// Auswahlliste im dunklen Stil (Elternfenster beantwortet WM_CTLCOLORLISTBOX mit ControlBrush)
// editable = true: Wert kann auch eingetippt werden
HWND Combo(HWND parent, int id, int x, int y, int w, int h, bool editable = false);

// Programmsymbol (Fenster und Infobereich), size in Pixeln
HICON AppIcon(int size);
HBRUSH ControlBrush();

// Fenster-Titelleiste dunkel
void DarkTitleBar(HWND wnd);

}  // namespace ui
