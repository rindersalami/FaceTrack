#pragma once
// Accela-Filter, nachgebaut nach opentrack (filter-accela, spline):
//
// Copyright (c) 2012-2016 Stanislaw Halik
//
// Permission to use, copy, modify, and/or distribute this software for any purpose with or without
// fee is hereby granted, provided that the above copyright notice and this permission notice appear
// in all copies.
//
// Läuft mit 250 Hz auf der zentrierten Haltung, vor den Kurven. Der Abstand zwischen Ziel und Ausgabe
// bestimmt über eine Kennlinie die Geschwindigkeit: kleine Abweichungen kriechen, große kommen sofort durch.

#include <algorithm>
#include <cmath>
#include <vector>

// Kennlinie: Catmull-Rom durch die Punkte, vor dem ersten ab (0, 0), nach dem letzten waagerecht
class GainSpline {
public:
    struct Pt {
        double x, y;
    };
    GainSpline(std::vector<Pt> p) {
        if (p.front().y > 0) p.insert(p.begin(), Pt{0, 0});
        maxX_ = p.back().x;
        const int n = static_cast<int>(p.size());
        auto At = [&](int i) { return i < 0 ? Pt{0, 0} : p[(std::min)(i, n - 1)]; };
        auto Cr = [](double a, double b, double c, double d, double t) {
            return 0.5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t * t + (3 * b - a - 3 * c + d) * t * t * t);
        };
        table_.resize(kN + 1);
        int s = 0;
        for (int k = 0; k <= kN; ++k) {
            const double x = maxX_ * k / kN;
            while (s < n - 2 && x > p[s + 1].x) ++s;
            const Pt a = At(s - 1), b = At(s), c = At(s + 1), d = At(s + 2);
            double lo = 0, hi = 1;  // x(t) = x suchen
            for (int i = 0; i < 40; ++i) {
                const double m = (lo + hi) / 2;
                (Cr(a.x, b.x, c.x, d.x, m) < x ? lo : hi) = m;
            }
            table_[k] = (std::max)(0.0, (std::min)(p.back().y, Cr(a.y, b.y, c.y, d.y, hi)));
        }
    }
    double operator()(double x) const {
        const double q = (std::max)(0.0, x) / maxX_ * kN;
        if (q >= kN) return table_[kN];
        const int i = static_cast<int>(q);
        return table_[i] + (table_[i + 1] - table_[i]) * (q - i);
    }

private:
    static constexpr int kN = 8192;
    double maxX_ = 1;
    std::vector<double> table_;
};

// 6 Werte: yaw, pitch, roll (Grad), x, y, z (cm)
class Accela {
public:
    void Reset() { init_ = false; }
    void SetParams(double rotSmooth, double rotDeadzone, double posSmooth, double posDeadzone) {
        smooth_[0] = (std::max)(0.05, rotSmooth);
        smooth_[1] = (std::max)(0.05, posSmooth);
        dz_[0] = rotDeadzone;
        dz_[1] = posDeadzone;
    }
    void Filter(const double in[6], double out[6], double dt) {
        if (!init_) {
            init_ = true;
            for (int i = 0; i < 6; ++i) out[i] = last_[i] = in[i];
            return;
        }
        static const GainSpline rot({{.5, .4}, {1, 1.5}, {1.5, 8}, {2.5, 35}, {5, 100}, {8, 200}, {9, 300}});
        static const GainSpline pos({{0, 0}, {.33, .375}, {.66, .75}, {1.33, 2.25}, {1.66, 4.5}, {2, 7.5},
                                     {3, 24}, {5, 60}, {7, 110}, {8, 150}, {9, 200}});
        for (int g = 0; g < 2; ++g) {
            double d[3], len = 0, sum = 0;
            for (int i = 0; i < 3; ++i) {
                d[i] = in[g * 3 + i] - last_[g * 3 + i];
                if (g == 0) d[i] = Wrap(d[i]);
                d[i] = std::fabs(d[i]) > dz_[g] ? d[i] - std::copysign(dz_[g], d[i]) : 0.0;
                len += d[i] * d[i];
                sum += std::fabs(d[i]);
            }
            len = std::sqrt(len) / smooth_[g];
            // Tempo nach Anteil auf die Achsen verteilen
            const double speed = len > 1e-6 ? (g == 0 ? rot : pos)(len) : 0.0;
            for (int i = 0; i < 3; ++i) {
                double step = len > 1e-6 ? d[i] / sum * speed * dt : 0.0;
                // Nie über das Ziel hinaus (bei ganz kleinem Smoothing würde es sonst schwingen)
                if (std::fabs(step) > std::fabs(d[i])) step = d[i];
                double& l = last_[g * 3 + i];
                l += step;
                if (g == 0) l = Wrap(l);
                out[g * 3 + i] = l;
            }
        }
    }

private:
    static double Wrap(double a) { return std::fabs(a) > 180 ? a - std::copysign(360.0, a) : a; }
    bool init_ = false;
    double smooth_[2] = {1.5, 1.0}, dz_[2] = {0.03, 0.1};
    double last_[6] = {};
};
