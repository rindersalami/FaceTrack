#pragma once
// Face + Neural net zusammen: vorne führen die Gesichtspunkte (genau), bei weit gedrehtem Kopf das
// Neuralnet (stabil). Der feste Unterschied zwischen beiden wird beim Blick nach vorn gelernt und
// abgezogen, damit der Übergang nicht springt.

#include <algorithm>
#include <cmath>

#include "pose.h"

class PoseFusion {
public:
    void Reset() {
        learned_ = 0;
        w_ = kFrontWeight;
        for (double& o : off_) o = 0;
        ResetOutput();
    }
    // Kopf war weg: gelernter Unterschied bleibt, nur der Übergang beginnt neu
    void ResetOutput() {
        sources_ = 0;
        alone_ = aloneFront_ = 0;
        for (double& r : rest_) r = 0;
    }

    // face / net dürfen ungültig sein; faceConf = mittlere Sicherheit der Gesichtspunkte
    bool Fuse(const HeadPose& face, double faceConf, const HeadPose& net, double dt, HeadPose& out) {
        out = HeadPose{};
        if (!face.valid && !net.valid) return false;
        // Das Neuralnet sieht auch im leeren Bild manchmal einen Kopf. Allein zählt es nur, wenn vorher
        // ein Gesicht da war, und nicht lange: schaut der Kopf nach vorn, müsste Face ihn auch finden.
        if (face.valid) {
            alone_ = aloneFront_ = 0;
        } else {
            alone_ += dt;
            aloneFront_ = std::hypot(net.yaw, net.pitch) < 25 ? aloneFront_ + dt : 0;
            if (sources_ == 0 || alone_ > 15.0 || aloneFront_ > 1.5) {
                ResetOutput();
                return false;
            }
        }
        double f[6], n[6], o[6];
        Get(face, f);
        Get(net, n);
        if (face.valid && net.valid && faceConf > 0.6 && std::fabs(n[0]) < 20 && std::fabs(n[1]) < 20) {
            // am Anfang schnell, danach langsam lernen
            const double tau = learned_ < 0.5 ? 0.1 : 2.0;
            const double a = learned_ == 0 && sources_ == 0 ? 1.0 : 1.0 - std::exp(-dt / tau);
            for (int i = 0; i < 6; ++i) off_[i] += a * (f[i] - n[i] - off_[i]);
            learned_ += dt;
        }
        for (int i = 0; i < 6; ++i) n[i] += off_[i];

        // Anteil des Neuralnets: vorne wenig, ab 20° mehr, ab 40° (oder bei unsicheren Punkten) alles
        const double turn = Smooth((std::hypot(n[0], n[1]) - 20.0) / 20.0);
        const double unsure = Smooth((0.6 - faceConf) / 0.25);
        const double want = kFrontWeight + (1.0 - kFrontWeight) * (std::max)(turn, unsure);
        const double maxStep = dt / 0.25;
        w_ += (std::max)(-maxStep, (std::min)(maxStep, want - w_));

        const int sources = (face.valid ? 1 : 0) | (net.valid ? 2 : 0);
        const double w = sources == 3 ? w_ : (sources == 2 ? 1.0 : 0.0);
        for (int i = 0; i < 6; ++i) o[i] = f[i] * (1.0 - w) + n[i] * w;

        // Fällt einer weg oder kommt zurück: Rest-Unterschied weich auslaufen lassen
        if (sources_ && sources != sources_)
            for (int i = 0; i < 6; ++i) rest_[i] = last_[i] - o[i];
        else
            for (double& r : rest_) r *= std::exp(-dt / 0.15);
        sources_ = sources;
        for (int i = 0; i < 6; ++i) last_[i] = o[i] += rest_[i];

        out.valid = true;
        out.yaw = static_cast<float>(o[0]);
        out.pitch = static_cast<float>(o[1]);
        out.roll = static_cast<float>(o[2]);
        out.x = static_cast<float>(o[3]);
        out.y = static_cast<float>(o[4]);
        out.z = static_cast<float>(o[5]);
        out.rmsPx = face.rmsPx;
        return true;
    }

private:
    static constexpr double kFrontWeight = 0.3;
    static double Smooth(double t) {
        t = t < 0 ? 0 : (t > 1 ? 1 : t);
        return t * t * (3 - 2 * t);
    }
    static void Get(const HeadPose& p, double v[6]) {
        const float s[6] = {p.yaw, p.pitch, p.roll, p.x, p.y, p.z};
        for (int i = 0; i < 6; ++i) v[i] = p.valid ? s[i] : 0.0;
    }
    double off_[6] = {}, rest_[6] = {}, last_[6] = {};
    double learned_ = 0;  // Sekunden, in denen beide gleichzeitig nach vorn geschaut haben
    double w_ = kFrontWeight;
    double alone_ = 0, aloneFront_ = 0;  // Sekunden ohne Face
    int sources_ = 0;     // zuletzt benutzt: 1 = Face, 2 = Neuralnet, 3 = beide
};
