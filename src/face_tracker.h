#pragma once
// Gesichtsfinder (YuNet) + 66 Gesichtspunkte mit den OpenSeeFace-Modellen (BSD-2-Clause,
// https://github.com/emilianavt/OpenSeeFace), ausgeführt über ONNX Runtime.
//
// Ablauf wie bei AITrack: In jedem Bild sucht der Gesichtsfinder das Gesicht neu, der Ausschnitt geht an das
// Punkte-Modell. Findet er nichts (z. B. beim Blick nach unten), wandert der letzte Ausschnitt mit der Nase mit.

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

    // modelDir: Ordner mit face_detection.onnx und lm_model<N>_opt.onnx
    bool Init(const std::wstring& modelDir, int landmarkModel, int threads, std::string& error);
    FaceResult Process(const Frame& frame);

    std::string modelInfo;  // Ein- und Ausgaben der Modelle, zur Kontrolle

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    // Letzter gefundener Rahmen und die Nase darin
    bool tracking_ = false;
    float boxW_ = 0, boxH_ = 0, boxDx_ = 0, boxDy_ = 0;  // Größe, Lage zur Nase
    float noseX_ = 0, noseY_ = 0;

    bool Detect(const Frame& f, float& x, float& y, float& w, float& h, float& ms);
    bool Landmarks(const Frame& f, float bx, float by, float bw, float bh, FaceResult& r);

    std::vector<float> input_;
};
