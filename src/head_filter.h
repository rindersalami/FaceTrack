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

// Accela-Filter wie in opentrack (2.3): die Geschwindigkeit, mit der der Ausgang dem Eingang folgt,
// hängt nichtlinear vom Abstand ab (in Vielfachen der "Glättung"). Kleine Abstände = sehr langsam
// (ruhig), große = sehr schnell (direkt). Drehung und Position jeweils als 3er-Vektor.
class Accela {
public:
    void Reset() { init_ = false; }
    // x[3] rein, y[3] raus; thres: Glättung (Grad bzw. cm), dz: Totzone, rot: Tabelle für Drehung
    void Filter(const double x[3], double y[3], double thres, double dz, bool rot, double dt) {
        if (!init_ || dt <= 0) {
            for (int i = 0; i < 3; ++i) y_[i] = x[i];
            init_ = true;
        } else {
            double d[3], n = 0;
            for (int i = 0; i < 3; ++i) {
                d[i] = x[i] - y_[i];
                n += d[i] * d[i];
            }
            n = std::sqrt(n);
            const double eff = n - dz;  // Totzone
            if (eff > 0 && n > 1e-9) {
                const double speed = Gain(eff / thres, rot) * thres;  // Einheiten pro Sekunde
                const double step = (std::min)(speed * dt, eff);
                for (int i = 0; i < 3; ++i) y_[i] += d[i] / n * step;
            }
        }
        for (int i = 0; i < 3; ++i) y[i] = y_[i];
    }

private:
    static double Gain(double v, bool rot) {
        // (Vielfaches der Glättung, Faktor pro Sekunde) aus opentrack accela
        static const double r[][2] = {{0, 0}, {0.5, 0.4}, {1, 1.5}, {1.5, 8}, {2.5, 35}, {5, 100}, {8, 200}, {9, 300}};
        static const double p[][2] = {{0, 0},      {0.33, 0.375}, {0.66, 0.75}, {1.33, 2.25}, {1.66, 4.5}, {2, 7.5},
                                      {3, 24},     {5, 60},       {7, 110},     {8, 150},     {9, 200}};
        const double(*t)[2] = rot ? r : p;
        const int n = rot ? 8 : 11;
        if (v >= t[n - 1][0]) return t[n - 1][1] * v / t[n - 1][0];
        for (int i = 1; i < n; ++i)
            if (v < t[i][0]) {
                const double f = (v - t[i - 1][0]) / (t[i][0] - t[i - 1][0]);
                return t[i - 1][1] + f * (t[i][1] - t[i - 1][1]);
            }
        return t[n - 1][1];
    }
    bool init_ = false;
    double y_[3] = {};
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
        accRot_.Reset();
        accPos_.Reset();
        predInit_ = false;
    }

    // Filterart: 0 = FaceTrack (One-Euro + Ruhe-Zone), 1 = Accela (opentrack)
    void SetMode(int mode, double accRot, double accPos, double accRotDz, double accPosDz) {
        if (mode != mode_) Reset();
        mode_ = mode;
        accRotThres_ = accRot;
        accPosThres_ = accPos;
        accRotDz_ = accRotDz;
        accPosDz_ = accPosDz;
    }
    // Vorhersage: Bewegung um lead Sekunden fortschreiben (gleicht die Verzögerung von Kamera und Filter aus)
    void SetPrediction(double leadSec) { lead_ = leadSec; }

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
        if (mode_ == 1) {
            accRot_.Filter(in, o, accRotThres_, accRotDz_, true, dt);
            accPos_.Filter(in + 3, o + 3, accPosThres_, accPosDz_, false, dt);
        } else {
            for (int i = 0; i < 6; ++i) {
                const bool rot = i < 3;
                o[i] = f_[i].Filter(in[i], dt);
                // ab ~15 °/s bzw. 6 cm/s gilt der Kopf als "in Bewegung"
                o[i] = z_[i].Filter(o[i], f_[i].Speed(), rot ? rotDz_ : posDz_, rot ? 15.0 : 6.0, dt);
            }
        }
        // Vorhersage aus der geglätteten Geschwindigkeit; begrenzt, damit nichts überschießt
        if (predInit_ && dt > 0) {
            for (int i = 0; i < 6; ++i) {
                vel_[i] += 0.5 * ((o[i] - prev_[i]) / dt - vel_[i]);
            }
        } else {
            for (double& v : vel_) v = 0;
        }
        for (int i = 0; i < 6; ++i) prev_[i] = o[i];
        predInit_ = true;
        if (lead_ > 0) {
            for (int i = 0; i < 6; ++i) {
                const double lim = i < 3 ? 4.0 : 1.5;
                double add = vel_[i] * lead_;
                add = add < -lim ? -lim : (add > lim ? lim : add);
                o[i] += add;
            }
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
    Accela accRot_, accPos_;
    int mode_ = 0;
    double accRotThres_ = 1.7, accPosThres_ = 0.26, accRotDz_ = 0.1, accPosDz_ = 0.05;
    double lead_ = 0;
    bool predInit_ = false;
    double vel_[6] = {}, prev_[6] = {};
    double rotDz_ = 0.6, posDz_ = 0.4;
    HeadPose center_;
    bool hasCenter_ = false;
};
