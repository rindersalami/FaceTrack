#pragma once
// IR-Punkt-Tracker: drei helle LEDs (Clip seitlich am Headset oder Cap auf dem Schirm) finden
// und daraus die Kopfhaltung berechnen (3 Punkte, Gauss-Newton über Drehung + Position).

#include <cstdint>

#include "camera.h"
#include "pose.h"

struct PointResult {
    bool found = false;  // mindestens 3 Punkte gesehen (die Auswahl der LEDs macht PointPose)
    int n = 0;           // gefundene helle Flecken (höchstens 8)
    float x[8] = {}, y[8] = {};
    float size[8] = {};  // Durchmesser in Pixeln
    float ms = 0;
};

class PointTracker {
public:
    // threshold 0..100 (Helligkeit, ab der ein Pixel zur LED zählt)
    PointResult Detect(const Frame& f, int threshold);
};

class PointPose {
public:
    enum Model { kClip = 0, kCap = 1 };
    void SetCamera(double fx, double cx, double cy) {
        fx_ = fx;
        cx_ = cx;
        cy_ = cy;
    }
    void Reset() { have_ = false; }
    // Sucht unter allen Punkten die 3 LEDs und berechnet daraus die Haltung. Reflexe werden ignoriert.
    // used: Nummern der benutzten Punkte in p
    bool Solve(const PointResult& p, int model, HeadPose& out, int used[3] = nullptr);

private:
    struct Fit {
        double r[3], t[3], yaw, pitch, roll, err;
    };
    // uv: Bildpunkte in der Reihenfolge der Modellpunkte; track: Startwert ist die letzte Haltung
    bool FitPose(const double uv[6], int model, bool track, Fit& f) const;

    double fx_ = 640, cx_ = 320, cy_ = 240;
    bool have_ = false;
    double r_[3] = {}, t_[3] = {};  // Drehvektor, Position (cm)
};
