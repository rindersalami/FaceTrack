#pragma once
// Glättung (One-Euro-Filter) und Zentrierung der Kopfpose.
//
// One-Euro-Filter (Casiez et al. 2012): bei ruhigem Kopf stark glätten (kein Zittern),
// bei schneller Bewegung kaum glätten (keine Verzögerung).

#include <algorithm>
#include <array>
#include <cmath>

#include "pose.h"

class OneEuro {
public:
    OneEuro(double minCutoff = 1.0, double beta = 0.05, double dCutoff = 1.0)
        : minCutoff_(minCutoff), beta_(beta), dCutoff_(dCutoff) {}

    void SetParams(double minCutoff, double beta) {
        minCutoff_ = minCutoff;
        beta_ = beta;
    }
    void Reset() { init_ = false; }

    // calm > 1: im Stillstand stärker glätten (nur die Grund-Glättung, schnelle Bewegung bleibt direkt)
    double Filter(double x, double dt, double calm = 1.0) {
        if (!init_ || dt <= 0) {
            init_ = true;
            x_ = x;
            dx_ = 0;
            return x;
        }
        const double dxRaw = (x - x_) / dt;
        dx_ += Alpha(dCutoff_, dt) * (dxRaw - dx_);
        const double cutoff = minCutoff_ / (calm < 1.0 ? 1.0 : calm) + beta_ * std::fabs(dx_);
        x_ += Alpha(cutoff, dt) * (x - x_);
        return x_;
    }
    double Speed() const { return std::fabs(dx_); }  // Einheiten pro Sekunde

private:
    static double Alpha(double cutoff, double dt) {
        const double tau = 1.0 / (2.0 * 3.14159265358979323846 * cutoff);
        return 1.0 / (1.0 + tau / dt);
    }
    double minCutoff_, beta_, dCutoff_;
    bool init_ = false;
    double x_ = 0, dx_ = 0;
};

// Dynamische, weiche Totzone: beim Stillhalten groß (kleines Zittern wird geschluckt),
// bei Bewegung schrumpft sie sofort (keine Verzögerung). Ohne harte Kante:
// Abweichung e bewegt den Ausgang um e * e² / (e² + d²) – klein bleibt fast stehen, groß geht voll durch.
class SteadyZone {
public:
    void Reset() { init_ = false; }
    double Filter(double x, double speed, double deadzone, double moveSpeed, double dt) {
        if (!init_) {
            init_ = true;
            y_ = x;
            return x;
        }
        const double k = speed / moveSpeed;
        const double d = deadzone / (1.0 + k * k);
        const double e = x - y_;
        if (d < 1e-6) {
            y_ = x;
        } else {
            const double e2 = e * e;
            // Anteil pro Bild bei 30 fps, auf die echte Bildzeit umgerechnet (60 fps wirkt gleich)
            const double a = e2 / (e2 + d * d);
            const double frames = dt > 0 ? dt * 30.0 : 1.0;
            y_ += e * (1.0 - std::pow(1.0 - a, frames));
        }
        return y_;
    }

private:
    bool init_ = false;
    double y_ = 0;
};

// Drehung als Ganzes glätten (Quaternion statt drei einzelner Winkel): Yaw, Pitch und Roll
// bewegen sich gemeinsam, ohne dass eine Achse der anderen hinterherläuft.
class QuatOneEuro {
public:
    void Reset() { init_ = false; }
    // in/out: yaw, pitch, roll in Grad (R = Ry * Rx * Rz); speed: geglättete Drehgeschwindigkeit in °/s
    void Filter(const double in[3], double out[3], double minCutoff, double beta, double calm, double dt,
                double& speed) {
        double q[4];
        FromEuler(in, q);
        if (!init_ || dt <= 0) {
            for (int i = 0; i < 4; ++i) q_[i] = last_[i] = q[i];
            for (double& w : w_) w = 0;
            init_ = true;
            for (int i = 0; i < 3; ++i) out[i] = in[i];
            speed = 0;
            return;
        }
        // Drehgeschwindigkeit als Vektor glätten (Zittern hebt sich auf, wie beim Einzel-Filter)
        double v[3];
        Delta(last_, q, v);
        for (int i = 0; i < 4; ++i) last_[i] = q[i];
        const double a1 = Alpha(1.0, dt);
        for (int i = 0; i < 3; ++i) w_[i] += a1 * (v[i] / dt - w_[i]);
        speed = std::sqrt(w_[0] * w_[0] + w_[1] * w_[1] + w_[2] * w_[2]);
        const double cutoff = minCutoff / (calm < 1.0 ? 1.0 : calm) + beta * speed;
        Slerp(q_, q, Alpha(cutoff, dt));
        ToEuler(q_, out);
    }

private:
    static constexpr double kPi = 3.14159265358979323846;
    static double Alpha(double cutoff, double dt) {
        const double tau = 1.0 / (2.0 * kPi * cutoff);
        return 1.0 / (1.0 + tau / dt);
    }
public:
    static void Mul(const double a[4], const double b[4], double r[4]) {  // w, x, y, z
        r[0] = a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3];
        r[1] = a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2];
        r[2] = a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1];
        r[3] = a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0];
    }
    static void FromEuler(const double e[3], double q[4]) {
        const double d = kPi / 360.0;  // halber Winkel
        const double qy[4] = {std::cos(e[0] * d), 0, std::sin(e[0] * d), 0};
        const double qx[4] = {std::cos(e[1] * d), std::sin(e[1] * d), 0, 0};
        const double qz[4] = {std::cos(e[2] * d), 0, 0, std::sin(e[2] * d)};
        double t[4];
        Mul(qy, qx, t);
        Mul(t, qz, q);
    }
    static void ToEuler(const double q[4], double e[3]) {
        const double w = q[0], x = q[1], y = q[2], z = q[3];
        const double R2 = 2 * (x * z + w * y), R5 = 2 * (y * z - w * x), R8 = 1 - 2 * (x * x + y * y);
        const double R3 = 2 * (x * y + w * z), R4 = 1 - 2 * (x * x + z * z);
        const double sp = -R5 < -1 ? -1 : (-R5 > 1 ? 1 : -R5);
        e[0] = std::atan2(R2, R8) * 180 / kPi;
        e[1] = std::asin(sp) * 180 / kPi;
        e[2] = std::atan2(R3, R4) * 180 / kPi;
    }

private:
    // Drehung von a nach b als Drehvektor (Grad)
    static void Delta(const double a[4], const double b[4], double v[3]) {
        const double ai[4] = {a[0], -a[1], -a[2], -a[3]};
        double d[4];
        Mul(b, ai, d);
        if (d[0] < 0)
            for (double& c : d) c = -c;
        const double s = std::sqrt(d[1] * d[1] + d[2] * d[2] + d[3] * d[3]);
        const double ang = 2 * std::atan2(s, d[0]) * 180 / kPi;
        for (int i = 0; i < 3; ++i) v[i] = s > 1e-12 ? d[i + 1] / s * ang : 0;
    }
    static void Slerp(double a[4], const double b[4], double t) {
        double bb[4] = {b[0], b[1], b[2], b[3]};
        double dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
        if (dot < 0) {
            dot = -dot;
            for (double& c : bb) c = -c;
        }
        double k0, k1;
        if (dot > 0.9995) {
            k0 = 1 - t;
            k1 = t;
        } else {
            const double th = std::acos(dot), s = std::sin(th);
            k0 = std::sin((1 - t) * th) / s;
            k1 = std::sin(t * th) / s;
        }
        double n = 0;
        for (int i = 0; i < 4; ++i) {
            a[i] = k0 * a[i] + k1 * bb[i];
            n += a[i] * a[i];
        }
        n = std::sqrt(n);
        for (int i = 0; i < 4; ++i) a[i] /= n;
    }
    bool init_ = false;
    double q_[4] = {1, 0, 0, 0}, last_[4] = {1, 0, 0, 0}, w_[3] = {};
};

// 6 Werte: yaw, pitch, roll (Grad), x, y, z (cm)
class HeadFilter {
public:
    void Reset() {
        rot_.Reset();
        for (auto& f : pos_) f.Reset();
        for (auto& z : z_) z.Reset();
        moving_ = false;
    }

    // Zusatz-Ruhe je Achse (1 = normal, 3 = dreimal so ruhig beim Stillhalten)
    void SetCalm(const std::array<double, 6>& calm) { calm_ = calm; }

    // Vorhersage: Bewegung um lead Sekunden fortschreiben (gleicht die Verzögerung der Kamera aus)
    void SetPrediction(double leadSec) { lead_ = leadSec; }

    void SetParams(double rotMinCutoff, double rotBeta, double posMinCutoff, double posBeta, double rotDeadzone,
                   double posDeadzone) {
        rotMin_ = rotMinCutoff;
        rotBeta_ = rotBeta;
        for (auto& f : pos_) f.SetParams(posMinCutoff, posBeta);
        rotDz_ = rotDeadzone;
        posDz_ = posDeadzone;
    }

    // Rohpose -> geglättete Pose (noch nicht zentriert)
    HeadPose Smooth(const HeadPose& raw, double dt) {
        HeadPose p = raw;
        if (!raw.valid) return p;
        const double in[6] = {raw.yaw, raw.pitch, raw.roll, raw.x, raw.y, raw.z};
        double o[6], rotSpeed = 0;
        rot_.Filter(in, o, rotMin_, rotBeta_, (calm_[0] + calm_[1] + calm_[2]) / 3.0, dt, rotSpeed);
        for (int i = 0; i < 3; ++i) o[3 + i] = pos_[i].Filter(in[3 + i], dt, calm_[3 + i]);
        // ab ~15 °/s bzw. 6 cm/s gilt der Kopf als "in Bewegung"
        for (int i = 0; i < 6; ++i)
            o[i] = i < 3 ? z_[i].Filter(o[i], rotSpeed, rotDz_, 15.0, dt)
                         : z_[i].Filter(o[i], pos_[i - 3].Speed(), posDz_, 6.0, dt);
        // Geschwindigkeit aus der geglätteten Haltung; begrenzt, damit nichts überschießt
        for (int i = 0; i < 6; ++i) {
            vel_[i] = moving_ && dt > 0 ? vel_[i] + 0.5 * ((o[i] - prev_[i]) / dt - vel_[i]) : 0.0;
            prev_[i] = o[i];
            const double lim = i < 3 ? 4.0 : 1.5;
            o[i] += (std::max)(-lim, (std::min)(lim, vel_[i] * lead_));
        }
        moving_ = true;
        p.yaw = static_cast<float>(o[0]);
        p.pitch = static_cast<float>(o[1]);
        p.roll = static_cast<float>(o[2]);
        p.x = static_cast<float>(o[3]);
        p.y = static_cast<float>(o[4]);
        p.z = static_cast<float>(o[5]);
        return p;
    }

    // Aktuelle Haltung als Mitte merken
    void SetCenter(const HeadPose& p) {
        center_ = p;
        hasCenter_ = p.valid;
    }
    bool HasCenter() const { return hasCenter_; }

    HeadPose Centered(const HeadPose& p) const {
        if (!hasCenter_ || !p.valid) return HeadPose{};  // ohne Mitte gibt es noch keine Ausgabe
        HeadPose c = p;
        // Wie opentrack: echte Drehung gegenüber der Mitte statt Winkel abzuziehen. Sonst kippt der Blick
        // beim Drehen, wenn die Kamera über oder unter dem Gesicht steht.
        const double e0[3] = {center_.yaw, center_.pitch, 0};
        const double e1[3] = {p.yaw, p.pitch, Wrap(p.roll - center_.roll)};
        double q0[4], q1[4], d[4], e[3];
        QuatOneEuro::FromEuler(e0, q0);
        QuatOneEuro::FromEuler(e1, q1);
        for (int i = 1; i < 4; ++i) q0[i] = -q0[i];
        QuatOneEuro::Mul(q0, q1, d);
        QuatOneEuro::ToEuler(d, e);
        c.yaw = static_cast<float>(e[0]);
        c.pitch = static_cast<float>(e[1]);
        c.roll = static_cast<float>(e[2]);
        c.x = p.x - center_.x;
        c.y = p.y - center_.y;
        c.z = p.z - center_.z;
        return c;
    }

private:
    static float Wrap(float a) {
        while (a > 180.f) a -= 360.f;
        while (a < -180.f) a += 360.f;
        return a;
    }
    QuatOneEuro rot_;
    OneEuro pos_[3];
    SteadyZone z_[6];
    std::array<double, 6> calm_{1, 1, 1, 1, 1, 1};
    double rotMin_ = 0.8, rotBeta_ = 0.055;
    double rotDz_ = 0.6, posDz_ = 0.4;
    double lead_ = 0, vel_[6] = {}, prev_[6] = {};
    bool moving_ = false;
    HeadPose center_;
    bool hasCenter_ = false;
};
