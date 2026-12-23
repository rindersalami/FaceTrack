#pragma once
// IR-Punkt-Tracker nach opentrack (tracker-pt, ISC, Patrick Ruoff und Stanislaw Halik):
// drei helle LEDs (Clip oder Cap) finden und daraus mit POSIT die Kopfhaltung berechnen.

#include <cstdint>
#include <vector>

#include "camera.h"
#include "pose.h"

struct PointResult {
    bool found = false;  // mindestens 3 Punkte
    int n = 0;           // gefundene Punkte, hellste zuerst (höchstens 8 werden gemeldet)
    float x[8] = {}, y[8] = {};
    float size[8] = {};  // Radius in Pixeln
    float ms = 0;
};

class PointTracker {
public:
    // threshold 0..255: daraus wird die Schwelle je Bild automatisch bestimmt.
    // minSize / maxSize: erlaubter Radius der Punkte in Pixeln
    PointResult Detect(const Frame& f, int threshold, double minSize, double maxSize);

private:
    std::vector<int> label_, stack_;
};

class PointPose {
public:
    enum Model { kClip = 0, kCap = 1 };
    void SetCamera(double fx, double width, double height) {
        f_ = fx / width;
        w_ = width;
        h_ = height;
        Reset();
    }
    void Reset() {
        for (int i = 0; i < 9; ++i) R_[i] = i % 4 == 0;
        z_ = 0;
        have_ = false;
    }
    // Haltung aus den drei hellsten Punkten. Bei ungültigem Ergebnis bleibt die letzte Haltung.
    // Cap: bis 250 ms nach dem letzten Bild werden die Punkte der letzten Haltung zugeordnet. Beim Drehen
    // wandert der vordere Punkt sonst über die hinteren und die Zuordnung kippt.
    bool Solve(const PointResult& p, int model, HeadPose& out);

private:
    double f_ = 1, w_ = 640, h_ = 480;
    double R_[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // letzte Drehung (x rechts, y oben, z zur Kamera)
    bool have_ = false;
    double x_ = 0, y_ = 0, time_ = 0;            // letzte Stelle des ersten Punkts (Bild), Zeit (s)
    double z_ = 0;                               // letzter Abstand (mm)
};
