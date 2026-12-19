#pragma once
// Glättung (One-Euro-Filter) und Zentrierung der Kopfpose.
//
// One-Euro-Filter (Casiez et al. 2012): bei ruhigem Kopf stark glätten (kein Zittern),
// bei schneller Bewegung kaum glätten (keine Verzögerung).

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

    double Filter(double x, double dt) {
        if (!init_ || dt <= 0) {
            init_ = true;
            x_ = x;
            dx_ = 0;
            return x;
        }
        const double dxRaw = (x - x_) / dt;
        dx_ += Alpha(dCutoff_, dt) * (dxRaw - dx_);
        const double cutoff = minCutoff_ + beta_ * std::fabs(dx_);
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

// 6 Werte: yaw, pitch, roll (Grad), x, y, z (cm)
class HeadFilter {
public:
    HeadFilter() {
        for (int i = 0; i < 3; ++i) f_[i].SetParams(0.8, 0.055);
        for (int i = 3; i < 6; ++i) f_[i].SetParams(0.8, 0.083);
    }

    void Reset() {
        for (auto& f : f_) f.Reset();
        for (auto& z : z_) z.Reset();
    }

    void SetParams(double rotMinCutoff, double rotBeta, double posMinCutoff, double posBeta, double rotDeadzone,
                   double posDeadzone) {
        for (int i = 0; i < 3; ++i) f_[i].SetParams(rotMinCutoff, rotBeta);
        for (int i = 3; i < 6; ++i) f_[i].SetParams(posMinCutoff, posBeta);
        rotDz_ = rotDeadzone;
        posDz_ = posDeadzone;
    }

    // Rohpose -> geglättete Pose (noch nicht zentriert)
    HeadPose Smooth(const HeadPose& raw, double dt) {
        HeadPose p = raw;
        if (!raw.valid) return p;
        const double in[6] = {raw.yaw, raw.pitch, raw.roll, raw.x, raw.y, raw.z};
        double o[6];
        for (int i = 0; i < 6; ++i) {
            const bool rot = i < 3;
            o[i] = f_[i].Filter(in[i], dt);
            // ab ~15 °/s bzw. 6 cm/s gilt der Kopf als "in Bewegung"
            o[i] = z_[i].Filter(o[i], f_[i].Speed(), rot ? rotDz_ : posDz_, rot ? 15.0 : 6.0, dt);
        }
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
        c.yaw = Wrap(p.yaw - center_.yaw);
        c.pitch = p.pitch - center_.pitch;
        c.roll = Wrap(p.roll - center_.roll);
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
    OneEuro f_[6];
    SteadyZone z_[6];
    double rotDz_ = 0.6, posDz_ = 0.4;
    HeadPose center_;
    bool hasCenter_ = false;
};
