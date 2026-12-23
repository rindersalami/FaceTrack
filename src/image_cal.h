#pragma once
// Bild einmal passend einstellen (Knopf "Calibrate image"), danach bleiben die Werte fest.
//
// Reihenfolge: so lange belichten, wie es die Bildrate zulässt, dann nur so viel Gain wie nötig.
// Ist es zu hell, wird kürzer belichtet. Reicht der Gain nicht (z. B. Fenster im
// Rücken), hellt Gamma die dunklen Stellen auf, zuletzt hilft Brightness etwas nach.
// Die Belichtung wird nie länger als die Zeit für ein Bild: sonst liefert die Kamera weniger fps.
// CamPropInfo::max der Belichtung muss dafür schon auf diese Grenze gesetzt sein.

#include <algorithm>
#include <cmath>
#include <functional>

#include "camera.h"

enum class CalState { kIdle, kRunning, kGood, kDark, kBright };

class ImageCalibrator {
public:
    std::function<bool(int, CamPropInfo&)> get;
    std::function<void(int, long)> set;

    static constexpr double kTarget = 125, kTooBright = 140, kClose = 6;
    static constexpr double kTooDark = 85;  // etwas über der Grenze der Anzeige "Too dark", damit sich beide nicht widersprechen

    void Start(double now, double fps) {
        repeats_ = 0;
        Begin(now, fps);
    }

    // Für jedes Bild aufrufen. level: Helligkeit im Gesicht, clipped: Anteil überstrahlter Punkte dort.
    void Frame(double now, double level, double clipped) {
        if (state != CalState::kRunning) return;
        // Die Kamera braucht ein paar Bilder, bis neue Werte im Bild ankommen
        if (++frames_ <= kSkipFrames || now - since_ < kSettle) {
            firstAt_ = now;
            return;
        }
        // überstrahltes Gesicht zählt als zu hell, auch wenn der Rest dunkel ist
        sum_ += clipped > 0.10 ? (std::max)(level, kTooBright + 1 + 60 * clipped) : level;
        ++n_;
        if (n_ < (phase_ == kRate || phase_ == kLast ? kRateFrames : kLevelFrames)) return;
        const double avg = sum_ / n_, interval = (now - firstAt_) / n_;
        if (now - started_ > kTimeout) phase_ = kLast;
        Next(now, avg, interval);
    }

    CalState state = CalState::kIdle;

private:
    enum Phase { kRate, kExposure, kGain, kGamma, kBright, kLast };
    static constexpr double kSettle = 0.25, kTimeout = 20;
    static constexpr int kSkipFrames = 6, kLevelFrames = 3, kRateFrames = 15;

    static long Clamp(const CamPropInfo& i, long v) { return (std::min)(i.max, (std::max)(i.min, v)); }
    static long Middle(const CamPropInfo& i, long lo, long hi) {
        return Clamp(i, lo + (hi - lo) / 2 / i.step * i.step);
    }

    void Begin(double now, double fps) {
        fps_ = fps > 1 ? fps : 30.0;
        for (int p : {kCamBrightness, kCamContrast, kCamGamma, kCamSharpness, kCamBacklight}) {
            CamPropInfo i;
            if (get(p, i)) set(p, Clamp(i, i.def));
        }
        hasExp_ = get(kCamExposure, exp_);
        hasGain_ = get(kCamGain, gain_);
        hasGamma_ = get(kCamGamma, gamma_);
        hasBri_ = get(kCamBrightness, bri_);
        if (hasGain_) set(kCamGain, gain_.min);
        state = CalState::kRunning;
        started_ = now;
        rateTry_ = 0;
        base_ = 255;
        phase_ = kRate;
        if (hasExp_) {
            limit_ = exp_.max;
            set(kCamExposure, limit_);
        }
        Probe(now);
    }

    void Probe(double now) {
        since_ = firstAt_ = now;
        sum_ = 0;
        n_ = frames_ = 0;
    }

    void Next(double now, double level, double interval) {
        switch (phase_) {
            case kRate: {
                // Manche Kameras brauchen trotzdem länger: dann eine Stufe kürzer, wenn das hilft
                const bool slow = interval > 1.15 / fps_;
                if (rateTry_ > 0 && interval > 0.9 * lastInterval_) {
                    limit_ = tryFrom_;  // lag nicht an der Belichtung (z. B. PC ausgelastet)
                    set(kCamExposure, limit_);
                    rateTry_ = 9;
                } else if (slow && rateTry_ < 2 && hasExp_ && exp_.min < 0 && limit_ - exp_.step >= exp_.min) {
                    ++rateTry_;
                    lastInterval_ = interval;
                    tryFrom_ = limit_;
                    limit_ -= exp_.step;
                    set(kCamExposure, limit_);
                    Probe(now);
                    return;
                } else {
                    rateTry_ = 9;
                }
                phase_ = kExposure;
                lo_ = hasExp_ ? exp_.min : 0;
                hi_ = limit_;
                cur_ = limit_;
                Probe(now);
                return;
            }
            case kExposure:
                if (!hasExp_ || (cur_ == limit_ && level <= kTooBright)) {
                    StartGain(now, level);
                    return;
                }
                // längste Belichtung suchen, die nicht zu hell ist
                if (level <= kTooBright) lo_ = cur_;
                else hi_ = cur_;
                if (hi_ - lo_ <= exp_.step) {
                    if (cur_ != lo_) {
                        cur_ = lo_;
                        set(kCamExposure, cur_);
                        hi_ = lo_;
                        Probe(now);
                        return;
                    }
                    StartGain(now, level);
                    return;
                }
                cur_ = Middle(exp_, lo_, hi_);
                set(kCamExposure, cur_);
                Probe(now);
                return;
            case kGain:
            case kGamma:
            case kBright: {
                const CamPropInfo& i = Info(phase_);
                const int p = Prop(phase_);
                if (level <= kTooBright && std::fabs(level - kTarget) < std::fabs(best_ - kTarget)) {
                    best_ = level;
                    bestVal_ = cur_;
                }
                if (level < kTarget) lo_ = cur_;
                else hi_ = cur_;
                if (std::fabs(level - kTarget) > kClose && hi_ - lo_ > i.step) {
                    cur_ = Middle(i, lo_, hi_);
                    set(p, cur_);
                    Probe(now);
                    return;
                }
                set(p, bestVal_);
                More(now, phase_, best_);
                return;
            }
            case kLast:
                // Kopf bewegt oder Licht geändert, während gemessen wurde: noch einmal
                if (std::fabs(level - expected_) > 25 && repeats_ < 2) {
                    ++repeats_;
                    Begin(now, fps_);
                    return;
                }
                // Fast schwarz trotz vollem Gain: Gamma hellt dann nur noch Rauschen auf
                state = level < kTooDark || base_ < 20 ? CalState::kDark : level > 180 ? CalState::kBright : CalState::kGood;
                return;
        }
    }

    void StartGain(double now, double level) { StartRaise(now, kGain, level); }

    const CamPropInfo& Info(Phase p) const { return p == kGain ? gain_ : p == kGamma ? gamma_ : bri_; }
    static int Prop(Phase p) { return p == kGain ? kCamGain : p == kGamma ? kCamGamma : kCamBrightness; }

    // Immer noch dunkel: mit dem nächsten Regler weitermachen
    void More(double now, Phase done, double level) {
        if (done == kGain) base_ = level;
        if (level >= kTarget - 25 || done == kBright) Last(now, level);
        else StartRaise(now, done == kGain ? kGamma : kBright, level);
    }

    // Gain, Gamma oder Brightness anheben, bis das Ziel erreicht ist. level: jetzt, ohne Anheben
    void StartRaise(double now, Phase phase, double level) {
        const CamPropInfo& i = Info(phase);
        const bool has = phase == kGain ? hasGain_ : phase == kGamma ? hasGamma_ : hasBri_;
        const long from = phase == kGain ? i.min : Clamp(i, i.def);
        if (!has || level >= kTarget - kClose || from >= i.max) {
            More(now, phase, level);
            return;
        }
        phase_ = phase;
        best_ = level;
        bestVal_ = from;
        lo_ = from;
        hi_ = i.max;
        // Gamma und Brightness nur bis zur Hälfte des Spielraums, mehr macht das Bild flau
        if (phase != kGain) hi_ = from + (i.max - from) / 2;
        cur_ = hi_;  // zuerst das Meiste: reicht das nicht, ist die Suche fertig
        set(Prop(phase), cur_);
        Probe(now);
    }

    void Last(double now, double level) {
        expected_ = level;
        phase_ = kLast;
        Probe(now);
    }

    double fps_ = 30, started_ = 0, since_ = 0, firstAt_ = 0, sum_ = 0, lastInterval_ = 0, best_ = 0, expected_ = 0, base_ = 255;
    int n_ = 0, frames_ = 0, rateTry_ = 0, repeats_ = 0;
    long limit_ = 0, tryFrom_ = 0, lo_ = 0, hi_ = 0, cur_ = 0, bestVal_ = 0;
    bool hasExp_ = false, hasGain_ = false, hasGamma_ = false, hasBri_ = false;
    CamPropInfo exp_, gain_, gamma_, bri_;
    Phase phase_ = kRate;
};
