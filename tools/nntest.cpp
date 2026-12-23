// Testprogramm: Neuralnet-Modelle laden, einige Kamerabilder auswerten, Ergebnis ausgeben.
#include <windows.h>
#include <mfapi.h>
#include <cmath>
#include <cstdio>
#include "../src/camera.h"
#include "../src/neural_tracker.h"
#include "../src/neural_pose.h"

int wmain(int argc, wchar_t** argv) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    const std::wstring dir = argc > 1 ? argv[1] : L"models\\neuralnet";
    NeuralTracker nt[2];  // 0 = großes, 1 = kleines Pose-Modell, beide auf denselben Bildern
    std::string err;
    for (int k = 0; k < 2; ++k) {
        if (!nt[k].Init(dir, 2, k == 1, err)) { printf("Init fehlgeschlagen: %s\n", err.c_str()); return 1; }
        printf("%s: %ls\n", k ? "klein" : "gross", NeuralTracker::PoseFile(dir, k == 1).c_str());
    }
    Camera cam;
    if (!cam.Open(0, 640, 480, 30)) { printf("Kamera: %s\n", cam.Error().c_str()); return 1; }
    NeuralPose pe[2];
    for (auto& e : pe) e.SetCamera(cam.Width() / 2.0 / std::tan(65 * 3.14159265 / 360), cam.Width() / 2.0, cam.Height() / 2.0);
    Frame f; long long ts = 0;
    int found[2] = {}, n = 0, both = 0;
    double ms[2] = {}, conf[2] = {}, diff = 0;
    for (int i = 0; i < 150; ++i) {
        if (!cam.ReadFrame(f, ts)) { printf("ReadFrame: %s\n", cam.Error().c_str()); break; }
        HeadPose p[2];
        for (int k = 0; k < 2; ++k) {
            const NeuralResult r = nt[k].Process(f);
            ms[k] += r.ms;
            if (pe[k].Estimate(r, p[k])) { ++found[k]; conf[k] += r.conf; }
        }
        ++n;
        if (p[0].valid && p[1].valid) { ++both; diff += std::fabs(p[0].yaw - p[1].yaw); }
        if (i % 30 == 29) printf("yaw/pitch gross %.1f / %.1f   klein %.1f / %.1f\n", p[0].yaw, p[0].pitch, p[1].yaw, p[1].pitch);
    }
    for (int k = 0; k < 2; ++k)
        printf("%s: %d von %d Bildern, %.1f ms pro Bild, Sicherheit %.2f\n", k ? "klein" : "gross", found[k], n,
               n ? ms[k] / n : 0, found[k] ? conf[k] / found[k] : 0);
    printf("Yaw-Unterschied im Mittel %.1f Grad (%d Bilder)\n", both ? diff / both : 0, both);
    return 0;
}
