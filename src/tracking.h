#pragma once
// Tracking-Thread: Kamera -> Gesichtspunkte -> Kopfpose -> Glättung -> Zentrieren
// -> Kurven -> Ausgabe an DCS. Die Oberfläche holt sich Schnappschüsse davon.

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "camera.h"
#include "dcs_output.h"
#include "face_tracker.h"
#include "neural_pose.h"
#include "image_cal.h"
#include "neural_tracker.h"
#include "point_tracker.h"
#include "pose.h"
#include "settings.h"

// Licht auf dem Gesicht
enum class Light { kUnknown, kDark, kBright, kGood };

struct TrackStats {
    double fps = 0, cpuCore = 0, cpuTotal = 0;
    double lmMs = 0;
    int detRuns = 0;
    double foundPct = 0;
    double gameReadsPerSec = 0;
    long gameId = 0;
    double ftReadsPerSec = 0;  // FreeTrack-Spiele
    long ftGameId = 0;
};

struct LiveState {
    std::vector<uint8_t> gray, uv;  // Bild (NV12), nur wenn angefordert
    uint32_t w = 0, h = 0;
    FaceResult face;
    HeadPose raw;       // relativ zur Kamera
    HeadPose centered;  // geglättet + zentriert = Eingang der Kurven
    float output[kNumAxes] = {};  // nach Kurven (Grad/cm), so geht es an DCS (vor Vorzeichen)
    bool axesOk = false;
    float axes[4][2] = {};
    bool paused = false;
    bool zeroHeld = false;
    Light light = Light::kUnknown;
    int lightLevel = 0;  // mittlere Helligkeit im Gesicht 0..255
    CalState cal = CalState::kIdle;  // Bild-Kalibrierung: läuft / Ergebnis der letzten
    int calRuns = 0;                 // zählt fertige Kalibrierungen
    TrackStats stats;
    std::string cameraInfo;
    std::string error;
};

class TrackingEngine {
public:
    ~TrackingEngine() { Stop(); }

    bool Start(const Settings& s, std::string& error);
    void Stop();
    bool Running() const { return thread_.joinable(); }
    // Bildeinstellungen der laufenden Kamera
    // Die Belichtung reicht nur so weit, wie die Bildrate es zulässt.
    bool CamGet(int p, CamPropInfo& i) const {
        if (!Running() || !cam_.GetControl(p, i)) return false;
        if (p == kCamExposure) i.max = cam_.MaxExposure(i);
        return true;
    }
    bool CamSet(int p, long v) { return Running() && cam_.SetControl(p, v, false); }
    // Alle Regler auf den Standard der Kamera, keine Automatik (IR: kurz belichten)
    void CamReset() {
        if (!Running()) return;
        for (int p = 0; p < kNumCamProps; ++p) ResetControl(p);
    }
    void CalibrateImage() { calRequest_ = true; }  // einmal passend einstellen, Ergebnis in LiveState
    void CamDriverDialog(void* owner) {
        if (Running()) cam_.ShowDriverDialog(owner);
    }

    void UpdateSettings(const Settings& s);
    void RequestCenter() { centerRequest_ = true; }
    void TogglePause() { paused_ = !paused_; }
    void SetZeroHeld(bool held) { zeroHeld_ = held; }

    LiveState Snapshot(bool withImage);
    // Alle Modi der Kamera (nach Start), z. B. für die Auswahl von Auflösung und fps
    std::vector<CameraMode> Modes() {
        std::lock_guard<std::mutex> lock(modesMutex_);
        return modes_;
    }
    uint32_t CameraWidth() const { return cam_.Width(); }
    double CameraFps() const { return cam_.Fps(); }

private:
    void Loop();
    void ResetControl(int p);
    void OutputLoop();  // 250 Hz: Accela-Filter oder weiches Gleiten zwischen den Kamerawerten

    Camera cam_;
    FaceTracker tracker_;
    NeuralTracker neural_;   // opentrack-Neuralnet (nur wenn lokal vorhanden)
    bool useNeural_ = false;
    bool camWasAuto_[kNumCamProps] = {};  // beim Beenden für andere Programme zurückstellen
    bool usePoints_ = false;  // IR-Punkte statt Gesicht
    DcsOutput dcs_;
    std::thread thread_;
    std::thread outThread_;

    // Ziel für die Ausgabe (vom Kamera-Thread gesetzt)
    std::mutex targetMutex_;
    float target_[kNumAxes] = {};
    uint64_t targetSeq_ = 0;
    // Accela läuft im Ausgabe-Thread: target_ ist dann die zentrierte Haltung vor Filter und Kurven
    bool targetIsPose_ = false, accelaReset_ = false;
    float accelaPose_[kNumAxes] = {}, accelaOut_[kNumAxes] = {};  // zurück zum Anzeigen: gefiltert / nach Kurven
    std::atomic<bool> run_{false};
    std::atomic<bool> centerRequest_{false};
    std::atomic<bool> calRequest_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> zeroHeld_{false};

    std::mutex settingsMutex_;
    Settings settings_;
    std::atomic<int> settingsVersion_{0};

    std::mutex modesMutex_;
    std::vector<CameraMode> modes_;

    std::mutex stateMutex_;
    LiveState state_;
};
