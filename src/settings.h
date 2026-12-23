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
    // Linear: gerade Linie bis maxIn / maxOut. Die eigene Kurve (curve, curveNeg) bleibt dabei erhalten.
    bool linear = false;
    Curve curve;         // + Seite (bei linked für beide Seiten)
    // - Seite (links / unten / ...), nur benutzt, wenn linked == false
    bool linked = false;  // "Symmetric": Änderung an einer Seite gilt für beide
    float maxInNeg = 30, maxOutNeg = 90;
    Curve curveNeg;

    float Map(float x) const { return MapSide(x, !linked && x < 0); }
    float MapSide(float x, bool neg) const {
        if (!linear) return (neg ? curveNeg : curve).Map(x);
        const float in = neg ? maxInNeg : maxIn, out = neg ? maxOutNeg : maxOut;
        const float t = in > 0 ? x / in : 0.0f;
        return out * (t < -1 ? -1.0f : (t > 1 ? 1.0f : t));
    }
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
    std::wstring deviceName;  // die Nummer allein kann sich beim Anstecken ändern
    int model = 1;    // Gesichtspunkte-Modell 0..3
    int tracker = 0;  // 0 = Face, 1 = Neural net, 2 = IR points, 3 = Face + Neural net
    int pointModel = 0;      // 0 = Clip, 1 = Cap
    int pointThreshold = 60; // 0..100
    float fov = 65;
    int camWidth = 640, camHeight = 480;  // gewünschter Kameramodus
    int camFps = 30;

    // Filter: 2 = Accela (Standard), 0 = Easy (zwei Regler 0..100: links direkt, rechts ruhig), 1 = Custom (alle Regler)
    int filterMode = 2;
    struct AccelaSettings {
        float smoothRot = 1.5f, deadRot = 0.03f;  // 0.05..2.5 / 0..0.2 Grad
        float smoothPos = 1.0f, deadPos = 0.1f;   // 0.05..1.5 / 0..1 cm
    } accela;
    int smoothRot = 50;
    int smoothPos = 50;
    // Custom. Mit den Vorgaben verhält es sich wie Easy auf 50.
    struct Custom {
        int smoothRot = 50, reactRot = 50;
        int smoothPos = 50, reactPos = 50;
        int steady = 50;      // Ruhe beim Stillhalten
        int zoomCalm = 50;    // ruhigere Drehung beim Vorlehnen
        int centerCalm = 50;  // ruhigere Drehung beim Blick geradeaus
        int predict = 0;      // Vorhersage, 100 = 50 ms
    } custom;
    // Die Werte, mit denen der Filter wirklich läuft
    Custom ActiveFilter() const;

    // Anzeige
    bool hideCamera = false;
    bool compact = false;      // Einstellungen rechts eingeklappt
    bool autoProfile = true;    // Profil mit dem Namen des verbundenen Spiels automatisch laden
    bool trayHintShown = false; // Hinweis "läuft im Hintergrund weiter" schon gezeigt

    // Bildeinstellungen der Kamera (Reihenfolge wie CamProp in camera.h).
    // Immer feste Werte, nie Automatik. camSet = false: Startwert (Belichtung passend zur Bildrate).
    static constexpr int kCamProps = 8;
    bool camSet[kCamProps] = {};
    int camValue[kCamProps] = {};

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
double FilterBeta(int react, bool rotation);         // wie schnell große Bewegungen durchkommen
double SteadyToDeadzone(int steady, bool rotation);  // Grad bzw. cm
