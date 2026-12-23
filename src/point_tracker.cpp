#include "point_tracker.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr size_t kMaxBlobs = 16;

struct Blob {
    int x0, y0, x1, y1, id;
    double radius, bright, x, y;
};

struct V3 {
    double x, y, z;
};
V3 operator+(const V3& a, const V3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator*(const V3& a, double k) { return {a.x * k, a.y * k, a.z * k}; }
double Dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 Cross(const V3& a, const V3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

// Automatische Schwelle: so viele Pixel dürfen hell sein, wie drei Punkte dieser Größe haben
int AutoThreshold(const uint8_t* img, int w, int h, int slider) {
    const double lo = 1.75 * w / 640.0, hi = 30.0 * h / 480.0;
    const double r = (std::max)(0.0, (hi - lo) * slider / 255.0 + lo);
    const int area = static_cast<int>(std::lround(3 * kPi * r * r));
    int hist[256] = {};
    for (int i = 0; i < w * h; ++i) ++hist[img[i]];
    int thr = 1, cnt = 0;
    for (int i = 255; i > 1; --i) {
        cnt += hist[i];
        if (cnt >= area) break;
        thr = i;
    }
    return thr;
}

// Mitte auf Bruchteile eines Pixels genau (Mean Shift mit rundem Kern)
void Refine(const uint8_t* img, int w, Blob& b) {
    double m = 0, cx = 0, cy = 0;
    for (int y = b.y0; y <= b.y1; ++y)
        for (int x = b.x0; x <= b.x1; ++x) {
            const double v = img[y * w + x] / 255.0;
            m += v;
            cx += x * v;
            cy += y * v;
        }
    if (m > 1e-4) {
        cx /= m;
        cy /= m;
    } else {
        cx = (b.x0 + b.x1) / 2.0;
        cy = (b.y0 + b.y1) / 2.0;
    }
    const double k = 1.75 * b.radius;
    for (int it = 0; it < 10; ++it) {
        double sx = 0, sy = 0;
        m = 0;
        for (int y = b.y0; y <= b.y1; ++y)
            for (int x = b.x0; x <= b.x1; ++x) {
                const double g = img[y * w + x], dx = (x - cx) / k, dy = (y - cy) / k;
                const double v = g * g * (std::max)(0.0, 1 - dx * dx - dy * dy);
                m += v;
                sx += x * v;
                sy += y * v;
            }
        if (m <= 0.1) break;
        const double nx = sx / m, ny = sy / m, d2 = (nx - cx) * (nx - cx) + (ny - cy) * (ny - cy);
        cx = nx;
        cy = ny;
        if (d2 < 1e-3) break;
    }
    b.x = cx;
    b.y = cy;
}

}  // namespace

PointResult PointTracker::Detect(const Frame& f, int threshold, double minSize, double maxSize) {
    const auto t0 = std::chrono::steady_clock::now();
    PointResult res;
    const int w = static_cast<int>(f.width), h = static_cast<int>(f.height);
    if (w <= 0 || h <= 0 || f.y.size() < static_cast<size_t>(w) * h) return res;
    const uint8_t* img = f.y.data();
    const int thr = AutoThreshold(img, w, h, (std::max)(0, (std::min)(255, threshold)));
    label_.assign(static_cast<size_t>(w) * h, 0);
    std::vector<Blob> blobs;
    int id = 0;
    for (int i0 = 0; i0 < w * h && blobs.size() < kMaxBlobs; ++i0) {
        if (label_[i0] || img[i0] <= thr) continue;
        Blob b{w, h, -1, -1, ++id, 0, 0, 0, 0};
        int cnt = 0;
        double sum = 0;
        stack_.assign(1, i0);
        label_[i0] = id;
        while (!stack_.empty()) {
            const int i = stack_.back(), x = i % w, y = i / w;
            stack_.pop_back();
            ++cnt;
            sum += img[i];
            b.x0 = (std::min)(b.x0, x);
            b.x1 = (std::max)(b.x1, x);
            b.y0 = (std::min)(b.y0, y);
            b.y1 = (std::max)(b.y1, y);
            auto Add = [&](int j) {
                if (!label_[j] && img[j] > thr) {
                    label_[j] = id;
                    stack_.push_back(j);
                }
            };
            if (x > 0) Add(i - 1);
            if (x + 1 < w) Add(i + 1);
            if (y > 0) Add(i - w);
            if (y + 1 < h) Add(i + w);
        }
        b.radius = std::sqrt(cnt / kPi);
        if (b.radius < minSize || b.radius > maxSize) continue;
        b.bright = std::pow(sum, 1.1) / cnt;
        blobs.push_back(b);
    }
    std::stable_sort(blobs.begin(), blobs.end(), [](const Blob& a, const Blob& b) { return a.bright > b.bright; });
    res.n = static_cast<int>((std::min)(blobs.size(), static_cast<size_t>(8)));
    for (int i = 0; i < res.n; ++i) {
        Refine(img, w, blobs[i]);
        res.x[i] = static_cast<float>(blobs[i].x);
        res.y[i] = static_cast<float>(blobs[i].y);
        res.size[i] = static_cast<float>(blobs[i].radius);
    }
    res.found = res.n >= 3;
    res.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

bool PointPose::Solve(const PointResult& p, int model, HeadPose& out) {
    if (!p.found) return false;
    // Punkte in mm ab dem ersten (x rechts, y oben, z zur Kamera)
    const V3 m1 = model == kCap ? V3{-40, -60, -100} : V3{0, 40, -30};
    const V3 m2 = model == kCap ? V3{40, -60, -100} : V3{0, -70, -80};

    // Zuordnung: Bildpunkte und Modellpunkte entlang derselben Richtung sortieren
    double sx[3], sy[3], key[3], mkey[3];
    const double dx = m1.x - m2.x, dy = m1.y - m2.y;
    for (int i = 0; i < 3; ++i) {
        sx[i] = (p.x[i] * w_ / (w_ - 1) - w_ / 2) / w_;
        sy[i] = -(p.y[i] * h_ / (h_ - 1) - h_ / 2) / w_;
        key[i] = dx * sx[i] + dy * sy[i];
    }
    mkey[0] = 0;
    mkey[1] = dx * m1.x + dy * m1.y;
    mkey[2] = dx * m2.x + dy * m2.y;
    int po[3] = {0, 1, 2}, mo[3] = {0, 1, 2};
    std::sort(po, po + 3, [&](int a, int b) { return key[a] < key[b]; });
    std::sort(mo, mo + 3, [&](int a, int b) { return mkey[a] < mkey[b]; });
    int pick[3];
    for (int i = 0; i < 3; ++i) pick[mo[i]] = po[i];
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (model == kCap && have_ && now - time_ < 0.25) {
        // zu jedem Modellpunkt den nächsten Bildpunkt; sind zwei gleich, neu anfangen
        const V3 m[3] = {{0, 0, 0}, m1, m2};
        int next[3] = {};
        for (int i = 0; i < 3; ++i) {
            const double X = R_[0] * m[i].x + R_[1] * m[i].y + R_[2] * m[i].z + x_ * z_ / f_;
            const double Y = R_[3] * m[i].x + R_[4] * m[i].y + R_[5] * m[i].z + y_ * z_ / f_;
            const double Z = z_ - (R_[6] * m[i].x + R_[7] * m[i].y + R_[8] * m[i].z);
            double best2 = 1e300;
            for (int j = 0; j < 3; ++j) {
                const double d = std::hypot(sx[j] - f_ * X / Z, sy[j] - f_ * Y / Z);
                if (d < best2) best2 = d, next[i] = j;
            }
        }
        if (next[0] != next[1] && next[1] != next[2] && next[0] != next[2]) std::copy(next, next + 3, pick);
        else Reset();
    }
    double x[3], y[3];
    for (int i = 0; i < 3; ++i) {
        x[i] = sx[pick[i]];
        y[i] = sy[pick[i]];
    }

    // POSIT für drei Punkte (Oberkampf, DeMenthon, Davis). Von den zwei möglichen Lösungen zählt die,
    // die näher an der letzten Drehung liegt.
    const V3 u0 = Cross(m1, m2), u = u0 * (1 / std::sqrt(Dot(u0, u0)));
    const double s11 = Dot(m1, m1), s12 = Dot(m1, m2), s22 = Dot(m2, m2), det = s11 * s22 - s12 * s12;
    V3 k{R_[6], R_[7], R_[8]}, best[3]{};
    double z0 = z_ < 1e-4 ? 1000 : z_, e1o = 0, e2o = 0;
    for (int it = 1; it < 100; ++it) {
        // z zeigt zur Kamera: Punkte mit größerem z sind näher
        const double e1 = -Dot(k, m1) / z0, e2 = -Dot(k, m2) / z0;
        auto Row = [&](const double c[3]) {
            const double a1 = c[1] * (1 + e1) - c[0], a2 = c[2] * (1 + e2) - c[0];
            return m1 * ((s22 * a1 - s12 * a2) / det) + m2 * ((s11 * a2 - s12 * a1) / det);
        };
        const V3 I0 = Row(x), J0 = Row(y);
        const double II = Dot(I0, I0), IJ = Dot(I0, J0), JJ = Dot(J0, J0);
        double rho, theta;
        if (JJ == II) {
            rho = std::sqrt(std::fabs(2 * IJ));
            theta = IJ < 0 ? kPi / 4 : -kPi / 4;
        } else {
            rho = std::sqrt(std::sqrt((JJ - II) * (JJ - II) + 4 * IJ * IJ));
            theta = 0.5 * (std::atan(-2 * IJ / (JJ - II)) + (JJ - II < 0 ? kPi : 0));
        }
        double bestDev = 1e300, scale = 1;
        for (int sgn : {1, -1}) {
            const V3 I = I0 + u * (sgn * rho * std::cos(theta)), J = J0 + u * (sgn * rho * std::sin(theta));
            scale = 1 / std::sqrt(Dot(I, I));
            const V3 r0 = I * scale, r1 = J * scale, r2 = Cross(r0, r1);
            // Abstand zur letzten Drehung: |1 - R_alt * R^T|
            double dev = 0;
            const V3 r[3] = {r0, r1, r2};
            for (int a = 0; a < 3; ++a)
                for (int b = 0; b < 3; ++b) {
                    const double v = (a == b) - Dot(V3{R_[a * 3], R_[a * 3 + 1], R_[a * 3 + 2]}, r[b]);
                    dev += v * v;
                }
            if (dev < bestDev) {
                bestDev = dev;
                std::copy(r, r + 3, best);
            }
        }
        z0 = scale * f_;
        k = best[2];
        const double delta = std::fabs(e1 - e1o) + std::fabs(e2 - e2o);
        e1o = e1;
        e2o = e2;
        if (delta < 1e-8) break;
    }
    const double t[3] = {x[0] * z0 / f_, y[0] * z0 / f_, z0};
    double sum = t[0] + t[1] + t[2];
    for (const V3& r : best) sum += r.x + r.y + r.z;
    if (!std::isfinite(sum)) {
        Reset();
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        R_[i * 3] = best[i].x;
        R_[i * 3 + 1] = best[i].y;
        R_[i * 3 + 2] = best[i].z;
    }
    x_ = x[0];
    y_ = y[0];
    z_ = z0;
    time_ = now;
    have_ = true;

    // in unsere Kamera-Achsen (y unten, z weg): R' = D R D mit D = diag(1, -1, -1)
    const double deg = 180 / kPi;
    out = HeadPose{};
    out.valid = true;
    out.yaw = static_cast<float>(std::atan2(-R_[2], R_[8]) * deg);
    out.pitch = static_cast<float>(std::asin((std::max)(-1.0, (std::min)(1.0, -R_[5]))) * deg);
    out.roll = static_cast<float>(std::atan2(-R_[3], R_[4]) * deg);
    out.x = static_cast<float>(t[0] / 10);
    out.y = static_cast<float>(-t[1] / 10);
    out.z = static_cast<float>(t[2] / 10);
    return true;
}
