#pragma once
// Gesichtsfinder + 66 Gesichtspunkte mit den OpenSeeFace-Modellen (BSD-2-Clause,
// https://github.com/emilianavt/OpenSeeFace), ausgeführt über ONNX Runtime.
//
// Ablauf pro Bild:
//   - Kein Gesicht bekannt: Gesichtsfinder auf dem ganzen (verkleinerten) Bild.
//   - Gesicht bekannt: nur der Ausschnitt um die Punkte des letzten Bildes geht
//     an das Punkte-Modell. Der Gesichtsfinder läuft dann gar nicht.

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "camera.h"

struct Landmark {
    float x = 0, y = 0;  // Pixel im Kamerabild
    float conf = 0;      // 0..1
};

struct FaceResult {
    bool found = false;
    bool detectorRan = false;
    bool hasLandmarks = true;  // false beim Neuralnet-Tracker: dann nur der Kopf-Rahmen (crop*)
    float confidence = 0;     // Mittelwert über alle Punkte
    float detectMs = 0;       // Zeit Gesichtsfinder
    float landmarkMs = 0;     // Zeit Punkte-Modell (inkl. Vorbereitung)
    float cropX = 0, cropY = 0, cropW = 0, cropH = 0;  // Ausschnitt für das Punkte-Modell
    std::array<Landmark, 66> lm{};
    int numPoints = 0;  // IR-Punkt-Tracker: gefundene LEDs
    float px[8] = {}, py[8] = {};
};

class FaceTracker {
public:
    FaceTracker();
    ~FaceTracker();

    // modelDir: Ordner mit mnv3_detection_opt.onnx und lm_model<N>_opt.onnx
    bool Init(const std::wstring& modelDir, int landmarkModel, int threads, std::string& error);
    FaceResult Process(const Frame& frame);
    void Reset() { haveFace_ = false; }

    std::string modelInfo;  // Ein- und Ausgaben der Modelle, zur Kontrolle

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    bool Detect(const Frame& f, float& x, float& y, float& w, float& h, float& ms);
    bool Landmarks(const Frame& f, float bx, float by, float bw, float bh, float threshold, FaceResult& r);

    bool haveFace_ = false;
    float boxX_ = 0, boxY_ = 0, boxW_ = 0, boxH_ = 0;  // Ausschnitt-Rahmen für das nächste Bild
    float lastCx_ = 0, lastCy_ = 0;                    // Mitte der Punkte im letzten Bild
    float velX_ = 0, velY_ = 0;                        // Bewegung pro Bild (Vorhersage)
    std::vector<float> input_;
};
