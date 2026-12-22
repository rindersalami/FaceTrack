#pragma once
// Kennlinie pro Achse: Eingang (Kopfbewegung) -> Ausgang (Blick in DCS).
// Punkte in echten Einheiten (Grad bzw. cm), nur positive Seite; die negative
// Seite ist gespiegelt. Zwischen den Punkten: monotone kubische Interpolation
// (Fritsch-Carlson), also glatt und ohne Überschwingen. Über den letzten Punkt
// hinaus bleibt der Ausgang auf dessen Wert.

#include <algorithm>
#include <cmath>
#include <vector>

struct CurvePoint {
    float in = 0, out = 0;
};

class Curve {
public:
    std::vector<CurvePoint> points;  // ohne (0,0); nach "in" sortiert

    void SetLinear(float maxIn, float maxOut) {
        points.clear();
        points.push_back({maxIn, maxOut});
    }

    // Leicht S-förmig: in der Mitte ruhig, außen schneller
    void SetSoft(float maxIn, float maxOut) {
        points = {{maxIn * 0.25f, maxOut * 0.15f}, {maxIn * 0.6f, maxOut * 0.55f}, {maxIn, maxOut}};
    }
    bool IsLinear(float maxIn, float maxOut) const {
        return points.size() == 1 && std::fabs(points[0].in - maxIn) < 0.02f && std::fabs(points[0].out - maxOut) < 0.02f;
    }

    void Sort() {
        std::sort(points.begin(), points.end(), [](const CurvePoint& a, const CurvePoint& b) { return a.in < b.in; });
        // doppelte Eingänge entfernen
        std::vector<CurvePoint> u;
        for (const auto& p : points) {
            if (p.in <= 0.0f) continue;
            if (!u.empty() && std::fabs(u.back().in - p.in) < 1e-4f) {
                u.back() = p;
            } else {
                u.push_back(p);
            }
        }
        points.swap(u);
    }

    float Map(float x) const {
        const float s = x < 0 ? -1.0f : 1.0f;
        return s * MapPos(std::fabs(x));
    }

private:
    float MapPos(float x) const {
        // Knoten inkl. Ursprung
        const size_t n = points.size() + 1;
        if (n < 2) return x;
        auto X = [&](size_t i) { return i == 0 ? 0.0f : points[i - 1].in; };
        auto Y = [&](size_t i) { return i == 0 ? 0.0f : points[i - 1].out; };
        if (x >= X(n - 1)) return Y(n - 1);

        // Steigungen (Fritsch-Carlson)
        std::vector<float> d(n - 1), m(n);
        for (size_t i = 0; i + 1 < n; ++i) {
            const float h = X(i + 1) - X(i);
            d[i] = h > 1e-6f ? (Y(i + 1) - Y(i)) / h : 0.0f;
        }
        m[0] = d[0];
        m[n - 1] = d[n - 2];
        for (size_t i = 1; i + 1 < n; ++i) m[i] = (d[i - 1] * d[i] <= 0) ? 0.0f : (d[i - 1] + d[i]) * 0.5f;
        for (size_t i = 0; i + 1 < n; ++i) {
            if (std::fabs(d[i]) < 1e-9f) {
                m[i] = m[i + 1] = 0;
                continue;
            }
            const float a = m[i] / d[i], b = m[i + 1] / d[i];
            const float r = a * a + b * b;
            if (r > 9.0f) {
                const float t = 3.0f / std::sqrt(r);
                m[i] = t * a * d[i];
                m[i + 1] = t * b * d[i];
            }
        }

        size_t k = 0;
        while (k + 2 < n && x > X(k + 1)) ++k;
        const float h = X(k + 1) - X(k);
        if (h <= 1e-6f) return Y(k + 1);
        const float t = (x - X(k)) / h, t2 = t * t, t3 = t2 * t;
        return (2 * t3 - 3 * t2 + 1) * Y(k) + (t3 - 2 * t2 + t) * h * m[k] + (-2 * t3 + 3 * t2) * Y(k + 1) +
               (t3 - t2) * h * m[k + 1];
    }
};
