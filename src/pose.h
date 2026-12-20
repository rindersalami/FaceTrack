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
    void Reset() {  // die gelernte Gesichtsform bleibt erhalten
        have_ = false;
        rejects_ = 0;
    }
    // Gesichtsform: in den ersten Sekunden frontal lernt der Tracker die Abweichung deines
    // Gesichts vom Durchschnittsmodell (nur x/y, begrenzt). ShapeReady: fertig oder aufgegeben.
    bool ShapeReady() const { return shapeDone_; }
    // Position am Drehpunkt im Nacken statt an der Nase messen (0..1): reines Drehen verschiebt dann
    // die Position nicht mehr (wie opentrack "translation compensation")
    void SetNeck(float amount) { neck_ = amount; }
    void SkipShape() { shapeDone_ = true; }

    // Rohe Pose relativ zur Kamera (ohne Zentrierung)
    bool Estimate(const std::array<Landmark, 66>& lm, HeadPose& out);
    // Pose direkt vom Neuralnet: Drehung (w, x, y, z) in Kamera-Achsen (frontal = keine Drehung),
    // Kopfmitte im Bild und halbe Kopfhöhe in Pixeln (Kopfhöhe ~20 cm wie bei opentrack)
    bool FromNeural(const float q[4], float cxPx, float cyPx, float halfSizePx, HeadPose& out);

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
    int idx_[kMaxPts] = {};  // Landmarke zu jedem Punkt

    // gelernte Gesichtsform (Modelleinheiten, im gespiegelten Modell)
    double adj_[66][2] = {};
    double adjSum_[66][2] = {};
    int adjFrames_ = 0;
    bool shapeDone_ = false;
    float neck_ = 1.0f;
    // Nacken-Drehpunkt relativ zum Messpunkt, in Kopf-Achsen bei Frontalhaltung (cm: rechts, unten, hinten)
    void AddNeck(const double Rrel[9], double down, double back, HeadPose& out) const {
        const double oy = down * neck_, oz = back * neck_;
        out.x += static_cast<float>(Rrel[1] * oy + Rrel[2] * oz);
        out.y += static_cast<float>(Rrel[4] * oy + Rrel[5] * oz);
        out.z += static_cast<float>(Rrel[7] * oy + Rrel[8] * oz);
    }
    void LearnShape(const std::array<Landmark, 66>& lm, const double R[9], const double t[3], double yawDeg,
                    double pitchDeg, double rollDeg);
};
