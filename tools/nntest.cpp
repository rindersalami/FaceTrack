// Testprogramm: Neuralnet-Modelle laden, einige Kamerabilder auswerten, Ergebnis ausgeben.
#include <windows.h>
#include <mfapi.h>
#include <cstdio>
#include "../src/camera.h"
#include "../src/neural_tracker.h"
#include "../src/pose.h"

int wmain(int argc, wchar_t** argv) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    const std::wstring dir = argc > 1 ? argv[1] : L"models\\neuralnet";
    NeuralTracker nt;
    std::string err;
    if (!nt.Init(dir, 2, err)) { printf("Init fehlgeschlagen: %s\n", err.c_str()); return 1; }
    printf("%s", nt.modelInfo.c_str());
    Camera cam;
    if (!cam.Open(0, 640, 480, 30)) { printf("Kamera: %s\n", cam.Error().c_str()); return 1; }
    PoseEstimator pe;
    pe.SetCamera(static_cast<int>(cam.Width()), static_cast<int>(cam.Height()), 65);
    Frame f; long long ts = 0;
    int found = 0; double ms = 0; int n = 0; long sum = 0;
    for (int i = 0; i < 90; ++i) {
        if (!cam.ReadFrame(f, ts)) { printf("ReadFrame: %s\n", cam.Error().c_str()); break; }
        if (i == 0) { for (auto v : f.y) sum += v; printf("Bild %ux%u, mittlere Helligkeit %ld\n", f.width, f.height, sum / (long)f.y.size()); }
        NeuralResult r = nt.Process(f);
        ++n; ms += r.ms;
        if (r.found) {
            ++found; HeadPose p; pe.FromNeural(r.q, r.cx, r.cy, r.size, p);
            if (found % 10 == 1) printf("yaw %6.1f pitch %6.1f roll %6.1f  x %5.1f y %5.1f z %5.1f cm  conf %.2f  box %.0f,%.0f %.0fx%.0f\n",
                p.yaw, p.pitch, p.roll, p.x, p.y, p.z, r.conf, r.boxX, r.boxY, r.boxW, r.boxH);
        }
    }
    printf("Bilder %d, Kopf gefunden %d, %.1f ms pro Bild\n", n, found, n ? ms / n : 0);
    return 0;
}
