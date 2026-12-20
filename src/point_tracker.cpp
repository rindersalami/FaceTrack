#include "point_tracker.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Blob {
    double sx = 0, sy = 0, w = 0;
    int area = 0;
};

// Drehvektor -> Matrix (zeilenweise)
void Rodrigues(const double r[3], double R[9]) {
    const double th = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    if (th < 1e-12) {
        const double I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        std::copy(I, I + 9, R);
        return;
    }
    const double x = r[0] / th, y = r[1] / th, z = r[2] / th, c = std::cos(th), s = std::sin(th), C = 1 - c;
    R[0] = c + x * x * C;
    R[1] = x * y * C - z * s;
    R[2] = x * z * C + y * s;
    R[3] = y * x * C + z * s;
    R[4] = c + y * y * C;
    R[5] = y * z * C - x * s;
    R[6] = z * x * C - y * s;
    R[7] = z * y * C + x * s;
    R[8] = c + z * z * C;
}

// Modellpunkte in cm, Kamera-Achsen bei Frontalhaltung (x rechts, y unten, z von der Kamera weg).
// Punkt 0 ist der Bezugspunkt. Clip: mittlere LED vorn, obere und untere weiter hinten.
// Cap: vordere LED oben am Schirm, zwei hintere links und rechts tiefer.
void ModelPoints(int model, double M[3][3]) {
    if (model == PointPose::kCap) {
        const double m[3][3] = {{0, 0, 0}, {-4.0, 6.0, 10.0}, {4.0, 6.0, 10.0}};
        std::copy(&m[0][0], &m[0][0] + 9, &M[0][0]);
    } else {
        const double m[3][3] = {{0, 0, 0}, {0, -4.0, 3.0}, {0, 7.0, 8.0}};
        std::copy(&m[0][0], &m[0][0] + 9, &M[0][0]);
    }
}

void Project(const double r[3], const double t[3], const double M[3][3], double fx, double cx, double cy,
             double uv[6]) {
    double R[9];
    Rodrigues(r, R);
    for (int i = 0; i < 3; ++i) {
        const double X = R[0] * M[i][0] + R[1] * M[i][1] + R[2] * M[i][2] + t[0];
        const double Y = R[3] * M[i][0] + R[4] * M[i][1] + R[5] * M[i][2] + t[1];
        double Z = R[6] * M[i][0] + R[7] * M[i][1] + R[8] * M[i][2] + t[2];
        if (Z < 1) Z = 1;
        uv[2 * i] = cx + fx * X / Z;
        uv[2 * i + 1] = cy + fx * Y / Z;
    }
}

// 6x6 lösen (Gauss mit Pivot)
bool Solve6(double A[6][6], double b[6], double x[6]) {
    for (int c = 0; c < 6; ++c) {
        int p = c;
        for (int r = c + 1; r < 6; ++r)
            if (std::fabs(A[r][c]) > std::fabs(A[p][c])) p = r;
        if (std::fabs(A[p][c]) < 1e-12) return false;
        if (p != c) {
            for (int k = 0; k < 6; ++k) std::swap(A[c][k], A[p][k]);
            std::swap(b[c], b[p]);
        }
        for (int r = c + 1; r < 6; ++r) {
            const double f = A[r][c] / A[c][c];
            for (int k = c; k < 6; ++k) A[r][k] -= f * A[c][k];
            b[r] -= f * b[c];
        }
    }
    for (int c = 5; c >= 0; --c) {
        double s = b[c];
        for (int k = c + 1; k < 6; ++k) s -= A[c][k] * x[k];
        x[c] = s / A[c][c];
    }
    return true;
}

}  // namespace

PointResult PointTracker::Detect(const Frame& f, int threshold) {
    const auto t0 = std::chrono::steady_clock::now();
    PointResult res;
    const int w = static_cast<int>(f.width), h = static_cast<int>(f.height);
    if (w <= 0 || h <= 0 || f.y.size() < static_cast<size_t>(w) * h) return res;
    const int thr = 60 + (std::clamp(threshold, 0, 100) * 190) / 100;  // 60..250
    const int maxArea = (w * h) / 150;
    std::vector<uint8_t> seen(static_cast<size_t>(w) * h, 0);
    std::vector<int> stack;
    std::vector<Blob> blobs;
    const uint8_t* img = f.y.data();
    for (int y0 = 0; y0 < h; ++y0)
        for (int x0 = 0; x0 < w; ++x0) {
            const size_t i0 = static_cast<size_t>(y0) * w + x0;
            if (seen[i0] || img[i0] < thr) continue;
            Blob b;
            stack.clear();
            stack.push_back(static_cast<int>(i0));
            seen[i0] = 1;
            while (!stack.empty()) {
                const int i = stack.back();
                stack.pop_back();
                const int x = i % w, y = i / w;
                const double wt = img[i] - thr + 1.0;
                b.sx += wt * x;
                b.sy += wt * y;
                b.w += wt;
                ++b.area;
                const int nb[4][2] = {{x - 1, y}, {x + 1, y}, {x, y - 1}, {x, y + 1}};
                for (const auto& n : nb) {
                    if (n[0] < 0 || n[1] < 0 || n[0] >= w || n[1] >= h) continue;
                    const size_t j = static_cast<size_t>(n[1]) * w + n[0];
                    if (!seen[j] && img[j] >= thr) {
                        seen[j] = 1;
                        stack.push_back(static_cast<int>(j));
                    }
                }
            }
            if (b.area >= 2 && b.area <= maxArea) blobs.push_back(b);
        }
    std::sort(blobs.begin(), blobs.end(), [](const Blob& a, const Blob& b) { return a.w > b.w; });
    res.n = static_cast<int>((std::min)(blobs.size(), static_cast<size_t>(8)));
    for (int i = 0; i < res.n; ++i) {
        res.x[i] = static_cast<float>(blobs[i].sx / blobs[i].w + 0.5);
        res.y[i] = static_cast<float>(blobs[i].sy / blobs[i].w + 0.5);
    }
    res.found = res.n == 3;
    res.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

bool PointPose::Solve(const PointResult& p, int model, HeadPose& out) {
    if (!p.found) return false;
    // Zuordnung: Clip von oben nach unten (oben, Mitte = Bezug, unten), Cap: oberster = Bezug, dann links/rechts
    int idx[3] = {0, 1, 2};
    std::sort(idx, idx + 3, [&](int a, int b) { return p.y[a] < p.y[b]; });
    double uv[6];
    int ord[3];
    if (model == kCap) {
        ord[0] = idx[0];
        const bool lr = p.x[idx[1]] < p.x[idx[2]];
        ord[1] = lr ? idx[1] : idx[2];
        ord[2] = lr ? idx[2] : idx[1];
    } else {
        ord[0] = idx[1];
        ord[1] = idx[0];
        ord[2] = idx[2];
    }
    for (int i = 0; i < 3; ++i) {
        uv[2 * i] = p.x[ord[i]];
        uv[2 * i + 1] = p.y[ord[i]];
    }
    double M[3][3];
    ModelPoints(model, M);

    double r[3], t[3];
    if (have_) {
        std::copy(r_, r_ + 3, r);
        std::copy(t_, t_ + 3, t);
    } else {
        // Startwert: frontal, Abstand aus der Größe des Punktmusters
        double ext = 0, mext = 0;
        for (int i = 1; i < 3; ++i) {
            ext = (std::max)(ext, std::hypot(uv[2 * i] - uv[0], uv[2 * i + 1] - uv[1]));
            mext = (std::max)(mext, std::hypot(M[i][0], M[i][1]));
        }
        const double z = ext > 1 ? fx_ * mext / ext : 60.0;
        r[0] = r[1] = r[2] = 0;
        t[0] = (uv[0] - cx_) * z / fx_;
        t[1] = (uv[1] - cy_) * z / fx_;
        t[2] = z;
    }
    double lambda = 1e-3, err = 0;
    double cur[6];
    Project(r, t, M, fx_, cx_, cy_, cur);
    for (int i = 0; i < 6; ++i) err += (cur[i] - uv[i]) * (cur[i] - uv[i]);
    for (int it = 0; it < 30; ++it) {
        double J[6][6];
        for (int k = 0; k < 6; ++k) {
            double r2[3] = {r[0], r[1], r[2]}, t2[3] = {t[0], t[1], t[2]};
            const double hstep = k < 3 ? 1e-5 : 1e-4;
            (k < 3 ? r2[k] : t2[k - 3]) += hstep;
            double q[6];
            Project(r2, t2, M, fx_, cx_, cy_, q);
            for (int i = 0; i < 6; ++i) J[i][k] = (q[i] - cur[i]) / hstep;
        }
        double A[6][6] = {}, g[6] = {};
        for (int a = 0; a < 6; ++a) {
            for (int b = 0; b < 6; ++b)
                for (int i = 0; i < 6; ++i) A[a][b] += J[i][a] * J[i][b];
            for (int i = 0; i < 6; ++i) g[a] += J[i][a] * (uv[i] - cur[i]);
        }
        for (int a = 0; a < 6; ++a) A[a][a] *= 1.0 + lambda;
        double d[6];
        if (!Solve6(A, g, d)) break;
        double r2[3] = {r[0] + d[0], r[1] + d[1], r[2] + d[2]}, t2[3] = {t[0] + d[3], t[1] + d[4], t[2] + d[5]};
        double q[6], e2 = 0;
        Project(r2, t2, M, fx_, cx_, cy_, q);
        for (int i = 0; i < 6; ++i) e2 += (q[i] - uv[i]) * (q[i] - uv[i]);
        if (e2 < err) {
            std::copy(r2, r2 + 3, r);
            std::copy(t2, t2 + 3, t);
            std::copy(q, q + 6, cur);
            const bool done = err - e2 < 1e-6;
            err = e2;
            lambda *= 0.3;
            if (done) break;
        } else {
            lambda *= 10;
            if (lambda > 1e6) break;
        }
    }
    double R[9];
    Rodrigues(r, R);
    // gleiche Zerlegung wie bei den Gesichtspunkten: R = Ry(yaw) * Rx(pitch) * Rz(roll)
    const double sp = std::clamp(-R[5], -1.0, 1.0);
    const double pitch = std::asin(sp), yaw = std::atan2(R[2], R[8]), roll = std::atan2(R[3], R[4]);
    if (t[2] < 10 || t[2] > 400 || std::fabs(yaw) > kPi * 0.6) {  // unplausibel: neu anfangen
        have_ = false;
        return false;
    }
    std::copy(r, r + 3, r_);
    std::copy(t, t + 3, t_);
    have_ = true;
    out = HeadPose{};
    out.valid = true;
    out.yaw = static_cast<float>(yaw * 180 / kPi);
    out.pitch = static_cast<float>(pitch * 180 / kPi);
    out.roll = static_cast<float>(roll * 180 / kPi);
    out.x = static_cast<float>(t[0]);
    out.y = static_cast<float>(t[1]);
    out.z = static_cast<float>(t[2]);
    out.rmsPx = static_cast<float>(std::sqrt(err / 3));
    return true;
}
