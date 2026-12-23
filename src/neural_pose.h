#pragma once
// Vom Ergebnis des Neuralnets zur Kopfhaltung, nach opentrack (tracker-neuralnet, ISC, Michael Welter):
//   - das Netz misst die Drehung zur Blicklinie der Kamera: sitzt man neben der Bildmitte, wird das korrigiert
//   - Drehpunkt 10 cm hinter dem Gesicht
//   - Totzone aus der Unsicherheit des Netzes: Änderungen, die im Rauschen liegen, kommen kaum durch.
//     Ist sich das Netz unsicher (z. B. Blick nach unten), wird die Totzone von selbst größer.
// Achsen: Kamera, x rechts, y unten, z weg. Quaternionen (w, x, y, z).

#include <algorithm>
#include <cmath>

#include "neural_tracker.h"
#include "pose.h"

class NeuralPose {
public:
    void SetCamera(double fx, double cx, double cy) {
        fx_ = fx;
        cx_ = cx;
        cy_ = cy;
        have_ = false;
    }

    bool Estimate(const NeuralResult& n, HeadPose& out) {
        out = HeadPose{};
        if (!n.found || !(n.size > 1)) return false;
        P now = World(n, nullptr);
        if (have_ && n.hasUncertainty) now = Deadzone(n);
        for (double v : now.q)
            if (!std::isfinite(v)) return false;
        for (double v : now.t)
            if (!std::isfinite(v)) return false;
        last_ = now;
        have_ = true;
        const double w = now.q[0], x = now.q[1], y = now.q[2], z = now.q[3], deg = 180 / 3.14159265358979323846;
        const double sp = -2 * (y * z - w * x);
        out.valid = true;
        out.yaw = static_cast<float>(std::atan2(2 * (x * z + w * y), 1 - 2 * (x * x + y * y)) * deg);
        out.pitch = static_cast<float>(std::asin((std::max)(-1.0, (std::min)(1.0, sp))) * deg);
        out.roll = static_cast<float>(std::atan2(2 * (x * y + w * z), 1 - 2 * (x * x + z * z)) * deg);
        out.x = static_cast<float>(now.t[0] / 10);
        out.y = static_cast<float>(now.t[1] / 10);
        out.z = static_cast<float>(now.t[2] / 10);
        return true;
    }

private:
    static constexpr double kHeadMm = 200, kBackMm = 100, kDeadSize = 1.0, kDeadHard = 1.5, kMetre = 1000;
    struct P {
        double q[4] = {1, 0, 0, 0}, t[3] = {};  // Drehung, Position in mm
    };

    static void Mul(const double a[4], const double b[4], double r[4]) {
        const double c[4] = {a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3],
                             a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2],
                             a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1],
                             a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0]};
        std::copy(c, c + 4, r);
    }
    static void FromVec(const double v[3], double q[4]) {
        const double a = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        const double k = a > 1e-12 ? std::sin(a / 2) / a : 0.5;
        q[0] = std::cos(a / 2);
        for (int i = 0; i < 3; ++i) q[i + 1] = v[i] * k;
    }
    static void ToVec(const double q[4], double v[3]) {
        const double s = std::sqrt(q[1] * q[1] + q[2] * q[2] + q[3] * q[3]), sg = q[0] < 0 ? -1 : 1;
        const double k = s > 1e-12 ? 2 * std::atan2(s, std::fabs(q[0])) / s : 2.0;
        for (int i = 0; i < 3; ++i) v[i] = sg * q[i + 1] * k;
    }

    // s: Abweichung (Mitte x/y und Größe in Pixeln, Drehvektor), nullptr = keine
    P World(const NeuralResult& n, const double* s) const {
        double q[4] = {n.q[0], n.q[1], n.q[2], n.q[3]}, cx = n.cx, cy = n.cy, size = n.size;
        if (s) {
            double d[4];
            FromVec(s + 3, d);
            Mul(q, d, q);
            cx += s[0];
            cy += s[1];
            size = (std::max)(0.1 * size, size + s[2]);
        }
        P p;
        const double z = fx_ * kHeadMm / (2 * size);
        const double t[3] = {(cx - cx_) * z / fx_, (cy - cy_) * z / fx_, z};
        // Drehung von der Kameraachse (0, 0, 1) zur Richtung des Kopfes
        const double ax = -t[1], ay = t[0], len = std::hypot(ax, ay), ang = std::atan2(len, t[2]);
        const double k = len > 1e-9 ? ang / len : 0;
        const double v[3] = {ax * k, ay * k, 0};
        double corr[4];
        FromVec(v, corr);
        Mul(corr, q, p.q);
        // Drehpunkt hinter dem Gesicht: 3. Spalte der Drehmatrix
        const double w = p.q[0], x = p.q[1], y = p.q[2], c = p.q[3];
        p.t[0] = t[0] + kBackMm * 2 * (x * c + w * y);
        p.t[1] = t[1] + kBackMm * 2 * (y * c - w * x);
        p.t[2] = t[2] + kBackMm * (1 - 2 * (x * x + y * y));
        return p;
    }

    void Delta(const P& p, double d[6]) const {
        for (int i = 0; i < 3; ++i) d[i] = (p.t[i] - last_.t[i]) / kMetre;
        const double inv[4] = {last_.q[0], -last_.q[1], -last_.q[2], -last_.q[3]};
        double q[4];
        Mul(inv, p.q, q);
        ToVec(q, d + 3);
    }

    // Unscented-Transformation: Unsicherheit des Netzes auf die Haltung übertragen, dann die Änderung
    // zum letzten Bild nach ihrem Abstand (in Standardabweichungen) dämpfen
    P Deadzone(const NeuralResult& n) const {
        constexpr int N = 6;
        constexpr double kAlpha = 0.01, kBeta = 2, kKappa = 3 - N;
        const double lambda = kAlpha * kAlpha * (N + kKappa) - N, spread = std::sqrt(lambda + N);
        double tril[N][N] = {};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c <= r; ++c) {
                tril[r][c] = n.posSizeTril[r * 3 + c];
                tril[r + 3][c + 3] = n.rotTril[r * 3 + c];
            }
        double d[2 * N + 1][N];
        for (int k = 0; k <= 2 * N; ++k) {
            double s[N] = {};
            if (k > 0)
                for (int i = 0; i < N; ++i) s[i] = (k <= N ? spread : -spread) * tril[i][(k - 1) % N];
            Delta(World(n, s), d[k]);
        }
        const double wi = 0.5 / (N + lambda), wm0 = lambda / (N + lambda), wc0 = wm0 + 1 - kAlpha * kAlpha + kBeta;
        double mu[N] = {}, cov[N][N] = {};
        for (int k = 0; k <= 2 * N; ++k)
            for (int i = 0; i < N; ++i) mu[i] += (k ? wi : wm0) * d[k][i];
        for (int k = 0; k <= 2 * N; ++k)
            for (int i = 0; i < N; ++i)
                for (int j = 0; j < N; ++j) cov[i][j] += (k ? wi : wc0) * (d[k][i] - mu[i]) * (d[k][j] - mu[j]);
        double m2 = 0, atten = 1;
        if (Mahalanobis(cov, mu, m2)) atten = 1 / (1 + std::exp(-(std::sqrt(m2) - kDeadSize) * kDeadHard));
        P p;
        for (int i = 0; i < 3; ++i) p.t[i] = last_.t[i] + mu[i] * atten * kMetre;
        const double v[3] = {mu[3] * atten, mu[4] * atten, mu[5] * atten};
        double q[4];
        FromVec(v, q);
        Mul(last_.q, q, p.q);
        double len = 0;
        for (double c : p.q) len += c * c;
        for (double& c : p.q) c /= std::sqrt(len);
        return p;
    }

    // mu^T * cov^-1 * mu über Cholesky
    static bool Mahalanobis(const double a[6][6], const double mu[6], double& m2) {
        double l[6][6] = {}, y[6];
        m2 = 0;
        for (int i = 0; i < 6; ++i) {
            for (int j = 0; j <= i; ++j) {
                double s = a[i][j];
                for (int k = 0; k < j; ++k) s -= l[i][k] * l[j][k];
                if (i == j) {
                    if (!(s > 0)) return false;
                    l[i][i] = std::sqrt(s);
                } else {
                    l[i][j] = s / l[j][j];
                }
            }
            double s = mu[i];
            for (int k = 0; k < i; ++k) s -= l[i][k] * y[k];
            y[i] = s / l[i][i];
            m2 += y[i] * y[i];
        }
        return std::isfinite(m2);
    }

    double fx_ = 640, cx_ = 320, cy_ = 240;
    bool have_ = false;
    P last_;
};
