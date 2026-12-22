// Prüft den IR-Punkt-Tracker mit künstlichen Bildern: 3 LEDs aus bekannter Kopfhaltung zeichnen,
// erkennen, Haltung zurückrechnen und vergleichen.
#include <cmath>
#include <cstdio>

#include "../src/point_tracker.h"

namespace {
constexpr double kPi = 3.14159265358979323846;

// R = Ry(yaw) * Rx(pitch) * Rz(roll)
void Euler(double yawD, double pitchD, double rollD, double R[9]) {
    const double y = yawD * kPi / 180, p = pitchD * kPi / 180, r = rollD * kPi / 180;
    const double Ry[9] = {std::cos(y), 0, std::sin(y), 0, 1, 0, -std::sin(y), 0, std::cos(y)};
    const double Rx[9] = {1, 0, 0, 0, std::cos(p), -std::sin(p), 0, std::sin(p), std::cos(p)};
    const double Rz[9] = {std::cos(r), -std::sin(r), 0, std::sin(r), std::cos(r), 0, 0, 0, 1};
    double T[9] = {};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
                for (int k = 0; k < 3; ++k) T[i * 3 + j] += Ry[i * 3 + k] * Rx[k * 3 + j];
    for (int i = 0; i < 9; ++i) R[i] = 0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k) R[i * 3 + j] += T[i * 3 + k] * Rz[k * 3 + j];
}

Frame Render(int model, double yaw, double pitch, double roll, const double t[3], double fx, int w, int h) {
    const double clip[3][3] = {{0, 0, 0}, {0, -4.0, 3.0}, {0, 7.0, 8.0}};
    const double cap[3][3] = {{0, 0, 0}, {-4.0, 6.0, 10.0}, {4.0, 6.0, 10.0}};
    const auto& M = model == 1 ? cap : clip;
    double R[9];
    Euler(yaw, pitch, roll, R);
    Frame f;
    f.width = w;
    f.height = h;
    f.y.assign(static_cast<size_t>(w) * h, 20);
    for (int i = 0; i < 3; ++i) {
        const double X = R[0] * M[i][0] + R[1] * M[i][1] + R[2] * M[i][2] + t[0];
        const double Y = R[3] * M[i][0] + R[4] * M[i][1] + R[5] * M[i][2] + t[1];
        const double Z = R[6] * M[i][0] + R[7] * M[i][1] + R[8] * M[i][2] + t[2];
        const double u = w / 2.0 + fx * X / Z, v = h / 2.0 + fx * Y / Z;
        for (int yy = -4; yy <= 4; ++yy)
            for (int xx = -4; xx <= 4; ++xx) {
                const int px = static_cast<int>(std::floor(u)) + xx, py = static_cast<int>(std::floor(v)) + yy;
                if (px < 0 || py < 0 || px >= w || py >= h) continue;
                const double d2 = (px + 0.5 - u) * (px + 0.5 - u) + (py + 0.5 - v) * (py + 0.5 - v);
                const double val = 255 * std::exp(-d2 / 3.0);
                uint8_t& p = f.y[static_cast<size_t>(py) * w + px];
                if (val > p) p = static_cast<uint8_t>(val);
            }
    }
    return f;
}
}  // namespace

int main() {
    const int w = 640, h = 480;
    const double fx = w / 2.0 / std::tan(65.0 / 2 * kPi / 180);
    PointTracker det;
    double worst = 0;
    for (int model = 0; model < 2; ++model) {
        PointPose pose;
        pose.SetCamera(fx, w / 2.0, h / 2.0);
        std::printf("%s\n", model ? "Cap" : "Clip");
        // Kopf dreht langsam (wie im echten Betrieb: Startwert aus dem letzten Bild)
        for (int s = 0; s <= 60; ++s) {
            const double yaw = 35 * std::sin(s * 0.11), pitch = 15 * std::sin(s * 0.07), roll = 8 * std::sin(s * 0.05);
            const double t[3] = {4 * std::sin(s * 0.09), -3 * std::sin(s * 0.06), 60 + 8 * std::sin(s * 0.08)};
            const Frame f = Render(model, yaw, pitch, roll, t, fx, w, h);
            const PointResult p = det.Detect(f, 50);
            HeadPose o;
            const bool ok = pose.Solve(p, model, o);
            const double e = ok ? (std::max)({std::fabs(o.yaw - yaw), std::fabs(o.pitch - pitch), std::fabs(o.roll - roll)}) : 999;
            const double ez = ok ? std::fabs(o.z - t[2]) : 999;
            if (s > 2) worst = (std::max)(worst, e);
            if (s % 10 == 0)
                std::printf("  soll yaw %6.1f pitch %6.1f roll %5.1f z %5.1f | ist %6.1f %6.1f %5.1f z %5.1f | Fehler %.2f° %.2f cm (%.2f ms, %d Punkte)\n",
                            yaw, pitch, roll, t[2], o.yaw, o.pitch, o.roll, o.z, e, ez, p.ms, p.n);
        }
    }
    std::printf("Groesster Winkelfehler: %.2f Grad\n", worst);

    // Mit Reflexen: feste und wandernde helle Punkte, eine Lampe, ein heller Streifen, starkes Neigen
    double worst2 = 0;
    int lost = 0, total = 0;
    float ms = 0;
    for (int model = 0; model < 2; ++model) {
        PointPose pose;
        pose.SetCamera(fx, w / 2.0, h / 2.0);
        for (int s = 0; s <= 300; ++s) {
            const double yaw = 40 * std::sin(s * 0.05), pitch = 15 * std::sin(s * 0.035), roll = 25 * std::sin(s * 0.03);
            const double t[3] = {8 * std::sin(s * 0.045), -4 * std::sin(s * 0.03), 60 + 12 * std::sin(s * 0.04)};
            Frame f = Render(model, yaw, pitch, roll, t, fx, w, h);
            auto box = [&](int x, int y, int bw, int bh) {
                for (int yy = y; yy < y + bh; ++yy)
                    for (int xx = x; xx < x + bw; ++xx)
                        if (xx >= 0 && yy >= 0 && xx < w && yy < h) f.y[static_cast<size_t>(yy) * w + xx] = 250;
            };
            box(120, 90, 4, 4);
            box(500 + static_cast<int>(40 * std::sin(s * 0.1)), 380, 5, 5);
            box(20, 20, 90, 80);   // Lampe
            box(200, 440, 90, 3);  // Streifen
            const PointResult p = det.Detect(f, 50);
            HeadPose o;
            ++total;
            ms = (std::max)(ms, p.ms);
            if (!pose.Solve(p, model, o)) {
                ++lost;
                continue;
            }
            worst2 = (std::max)(worst2, (std::max)({std::fabs(o.yaw - yaw), std::fabs(o.pitch - pitch), std::fabs(o.roll - roll)}));
        }
    }
    std::printf("Mit Reflexen: groesster Fehler %.2f Grad, verloren %d von %d Bildern, hoechstens %.2f ms\n", worst2, lost, total, ms);
    const bool ok = worst < 3 && worst2 < 3 && lost < 5;
    std::printf(ok ? "OK\n" : "FEHLER\n");
    return ok ? 0 : 1;
}
