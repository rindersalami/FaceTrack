// Prüft die Filter: Sprung 0 -> 30° bei 30 fps, mit und ohne Vorhersage (FaceTrack und Accela)
#include <cstdio>
#include "head_filter.h"
int main() {
    for (int mode = 0; mode < 2; ++mode)
        for (double lead : {0.0, 0.05}) {
            HeadFilter f;
            f.SetParams(0.8, 0.055, 0.8, 0.083, 0.6, 0.4);
            f.SetMode(mode, 0.1 + 40 * 0.04, 0.02 + 40 * 0.006, 0.1, 0.05);
            f.SetPrediction(lead);
            HeadPose p;
            p.valid = true;
            std::printf("mode %d lead %.2f: ", mode, lead);
            int t90 = -1;
            for (int i = 0; i < 60; ++i) {
                p.yaw = i < 3 ? 0.f : 30.f;
                HeadPose o = f.Smooth(p, 1.0 / 30);
                if (t90 < 0 && o.yaw > 27) t90 = i - 3;
                if (i == 10 || i == 30 || i == 59) std::printf("f%d=%.2f ", i, o.yaw);
            }
            std::printf(" (90%% nach %d Bildern)\n", t90);
        }
}

