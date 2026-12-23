#pragma once
// Zweiter Tracker: die Netze des opentrack-"neuralnet"-Trackers (Michael Welter,
// https://github.com/opentrack/opentrack/tree/master/tracker-neuralnet), über ONNX Runtime.
//
// Statt Gesichtspunkten schätzt das Pose-Netz die Kopfdrehung direkt (Quaternion) plus
// Kopfmitte und Kopfgröße im Bild. Dadurch bleibt es auch bei weit gedrehtem Kopf stabil.
//   - head-localizer.onnx: findet den Kopf im ganzen Bild (nur wenn nötig)
//   - head-pose*.onnx:     Drehung, Position, Größe und Rahmen fürs nächste Bild
//
// Die Modelldateien liegen nur lokal in models\neuralnet (nicht im Repo / Setup).

#include <memory>
#include <string>
#include <vector>

#include "camera.h"

struct NeuralResult {
    bool found = false;
    bool localizerRan = false;
    float ms = 0;                              // Zeit für beide Netze in diesem Bild
    float boxX = 0, boxY = 0, boxW = 0, boxH = 0;  // Kopf-Rahmen im Kamerabild (Pixel)
    float cx = 0, cy = 0;                      // Kopfmitte im Bild (Pixel)
    float size = 0;                            // halbe Kopfhöhe in Pixeln
    float q[4] = {1, 0, 0, 0};                 // Drehung (w, x, y, z), Kamera-Achsen: x rechts, y unten, z weg
    bool hasUncertainty = false;               // Streuung vorhanden? (untere Dreiecksmatrizen)
    float posSizeTril[9] = {};                 // Mitte x, y und Größe (Pixel)
    float rotTril[9] = {};                     // Drehung (Radiant)
    float conf = 1;                            // 0..1 aus der Unsicherheit des Netzes (falls vorhanden)
};

class NeuralTracker {
public:
    NeuralTracker();
    ~NeuralTracker();

    // smallModel: das kleine Pose-Modell nehmen, wenn es da ist (Vorgabe bei opentrack)
    bool Init(const std::wstring& dir, int threads, bool smallModel, std::string& error);
    NeuralResult Process(const Frame& frame);
    void Reset() { haveRoi_ = haveLocRoi_ = false; }
    bool Ready() const { return impl_ != nullptr; }

    std::string modelInfo;  // Ein- und Ausgaben, Version

    // Liegen die Dateien da? (Ordner models\neuralnet neben der exe)
    static bool Installed(const std::wstring& dir);
    static std::wstring PoseFile(const std::wstring& dir, bool smallModel = false);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    struct Rect {
        float x = 0, y = 0, w = 0, h = 0;
    };
    bool Localize(const Frame& f, Rect& r, float& p);
    bool Pose(const Frame& f, const Rect& roi, NeuralResult& out, Rect& nextRoi);

    Rect roi_, locRoi_;
    bool haveRoi_ = false, haveLocRoi_ = false;
    std::vector<float> locIn_, poseIn_;
};
