#pragma once
// Alle Einstellungen von FaceTrack, gespeichert in settings.ini neben der .exe.

#include <windows.h>

#include <string>

#include "curve.h"

enum AxisId { kYaw = 0, kPitch, kRoll, kX, kY, kZ, kNumAxes };

inline const wchar_t* AxisName(int a) {
    static const wchar_t* n[kNumAxes] = {L"Yaw", L"Pitch", L"Roll", L"X", L"Y", L"Z"};
    return n[a];
}
inline bool IsRotation(int a) { return a < kX; }

struct AxisSettings {
    bool enabled = true;
    bool invert = false;
    float maxIn = 30;    // größter Eingang im Diagramm (Grad bzw. cm)
    float maxOut = 90;   // größter Ausgang im Diagramm (Grad bzw. cm)
    Curve curve;         // + Seite (bei linked für beide Seiten)
    // - Seite (links / unten / ...), nur benutzt, wenn linked == false
    bool linked = false;  // "Symmetric": Änderung an einer Seite gilt für beide
    float maxInNeg = 30, maxOutNeg = 90;
    Curve curveNeg;

    float Map(float x) const { return (!linked && x < 0) ? curveNeg.Map(x) : curve.Map(x); }
    void MirrorToNeg() {
        maxInNeg = maxIn;
        maxOutNeg = maxOut;
        curveNeg = curve;
    }
};

// Taste, Maustaste (vk = VK_MBUTTON / VK_XBUTTON1 / VK_XBUTTON2) oder Joystick-Knopf
struct Hotkey {
    UINT mods = 0;    // MOD_CONTROL | MOD_SHIFT | MOD_ALT
    UINT vk = 0;      // 0 = keine Taste
    GUID joy{};       // Joystick (DirectInput-Instanz), nur wenn button >= 0
    int button = -1;  // Joystick-Knopf ab 0, -1 = kein Joystick
    Hotkey() = default;
    Hotkey(UINT m, UINT v) : mods(m), vk(v) {}
    bool IsJoy() const { return button >= 0; }
    bool IsSet() const { return vk != 0 || button >= 0; }
};

struct Settings {
    // Kamera / Erkennung
    int device = 0;
    int model = 1;
    float fov = 65;
    int camWidth = 640, camHeight = 480;  // gewünschter Kameramodus
    int camFps = 30;

    // Glättung 0..100 (One-Euro-Filter) und Ruhe beim Stillhalten 0..100 (dynamische Totzone)
    int smoothRot = 50;
    int smoothPos = 50;
    int reactRot = 50;  // wie schnell große Bewegungen durchkommen (Filter-Beta)
    int reactPos = 50;
    int steady = 50;

    // Anzeige
    bool hideCamera = false;
    bool compact = false;      // Einstellungen rechts eingeklappt
    bool trayHintShown = false; // Hinweis "läuft im Hintergrund weiter" schon gezeigt

    // Zusätzlich an opentrack senden (Eingang "UDP over network"), DCS bleibt direkt
    bool udpOut = false;
    int udpPort = 4242;

    // Tasten
    Hotkey keyCenter{MOD_CONTROL | MOD_SHIFT, 'C'};
    Hotkey keyToggle{MOD_CONTROL | MOD_SHIFT, 'T'};  // Tracking an/aus (Blick bleibt stehen)
    Hotkey keyCenter2, keyToggle2;                   // zweite Belegung (z. B. HOTAS-Knopf)

    AxisSettings axis[kNumAxes];

    Settings();
    void ResetAxis(int a);
    bool Load(const std::wstring& file);
    bool Save(const std::wstring& file) const;
};

// Regler -> Filterparameter
double SmoothToMinCutoff(int smooth, bool rotation);
double FilterBeta(int react, bool rotation);     // wie schnell große Bewegungen durchkommen
double SteadyToDeadzone(int steady, bool rotation);  // Grad bzw. cm
