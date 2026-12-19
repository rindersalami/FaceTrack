#pragma once
// Kopfpose aus 2D-Gesichtspunkten: eigenes, schlankes solvePnP
// (Levenberg-Marquardt auf 6 Parametern), ohne OpenCV.

#include <array>

#include "face_tracker.h"

struct HeadPose {
    bool valid = false;
    // Winkel in Grad. Frontal zur Kamera = 0.
    float yaw = 0;    // Drehen links/rechts
    float pitch = 0;  // Nicken hoch/runter
    float roll = 0;   // Neigen zur Schulter
    // Position der Nasenspitze in cm (Kamera: x rechts, y unten, z von der Kamera weg)
    float x = 0, y = 0, z = 0;
    float rmsPx = 0;  // mittlerer Fehler in Pixeln (Qualität der Anpassung)
};

class PoseEstimator {
public:
    // hfovDeg: horizontaler Bildwinkel der Kamera
    void SetCamera(int width, int height, float hfovDeg);
    void Reset() {
        have_ = false;
        rejects_ = 0;
    }

    // Rohe Pose relativ zur Kamera (ohne Zentrierung)
    bool Estimate(const std::array<Landmark, 66>& lm, HeadPose& out);

    // Projiziert einen Punkt im Kopf-Koordinatensystem (Modelleinheiten) ins Bild,
    // mit der zuletzt berechneten Pose. Für die Achsen-Anzeige.
    bool Project(const double p[3], float& u, float& v) const;

private:
    double Residuals(const double R[9], const double t[3], double* r) const;

    double fx_ = 640, cx_ = 320, cy_ = 240;
    bool have_ = false;
    int rejects_ = 0;  // verworfene Bilder in Folge
    double R_[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    double t_[3] = {0, 0, 10};

    // aktuelle Eingabe
    static constexpr int kMaxPts = 20;
    int n_ = 0;
    double obj_[kMaxPts][3] = {};
    double img_[kMaxPts][2] = {};
    double w_[kMaxPts] = {};
};
