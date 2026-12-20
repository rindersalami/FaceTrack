#pragma once
// IR-Punkt-Tracker: drei helle LEDs (Clip seitlich am Headset oder Cap auf dem Schirm) finden
// und daraus die Kopfhaltung berechnen (3 Punkte, Gauss-Newton über Drehung + Position).

#include <cstdint>

#include "camera.h"
#include "pose.h"

struct PointResult {
    bool found = false;  // genau 3 Punkte gesehen
    int n = 0;           // gefundene helle Flecken (höchstens 8)
    float x[8] = {}, y[8] = {};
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
    bool Solve(const PointResult& p, int model, HeadPose& out);

private:
    double fx_ = 640, cx_ = 320, cy_ = 240;
    bool have_ = false;
    double r_[3] = {}, t_[3] = {};  // Drehvektor, Position (cm)
};
