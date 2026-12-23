// Prüft den Filter (ein Regler: links direkt, rechts ruhig) und die Haltung aus dem Neuralnet
#include <cmath>
#include <cstdio>
#include <random>

#include "accela.h"
#include "neural_pose.h"
#include "head_filter.h"
#include "image_cal.h"
#include "settings.h"

// Zittern: Rauschen pro Bild plus langsames Wandern (wie echte Gesichtspunkte)
struct Jitter {
    std::mt19937 g{3};
    std::normal_distribution<double> n{0.0, 1.0};
    double w = 0, scale = 1;
    double Next() {
        w += -w * 0.1 + 0.12 * n(g);
        return scale * (w + 0.25 * n(g));
    }
};

// true, wenn der Regler nach rechts nie mehr zittert
static bool Sweep(double noise) {
    std::printf("Zittern x%.0f\n", noise);
    bool ok = true;
    double before = 1e9;
    for (int v : {0, 25, 50, 75, 100}) {
        HeadFilter f;
        f.SetParams(SmoothToMinCutoff(v, true), FilterBeta(50, true), SmoothToMinCutoff(v, false), FilterBeta(50, false),
                    SteadyToDeadzone(v, true), SteadyToDeadzone(v, false));
        Jitter j[3];
        for (auto& k : j) k.scale = noise;
        j[1].g.seed(5);
        j[2].g.seed(7);
        HeadPose p, o;
        p.valid = true;
        double sum = 0, sq = 0, step = 0, last = 0;
        const int kN = 900;
        for (int i = 0; i < kN + 60; ++i) {
            p.yaw = static_cast<float>(20 + j[0].Next());
            p.pitch = static_cast<float>(j[1].Next());
            p.roll = static_cast<float>(j[2].Next());
            o = f.Smooth(p, 1.0 / 30);
            if (i >= 60) {
                sum += o.yaw;
                sq += o.yaw * o.yaw;
                step += (o.yaw - last) * (o.yaw - last);
            }
            last = o.yaw;
        }
        const double sd = std::sqrt((std::max)(0.0, sq / kN - sum / kN * sum / kN));
        // schnelle Drehung: 40 Grad in 0,33 s, wie weit hängt der Blick am Ende hinterher?
        double lag = 0;
        for (int i = 1; i <= 10; ++i) {
            p.yaw = static_cast<float>(20 + 4.0 * i);
            p.pitch = p.roll = 0;
            lag = p.yaw - f.Smooth(p, 1.0 / 30).yaw;
        }
        std::printf("  %3d: Schwankung %.3f  Zittern pro Bild %.4f  Rueckstand nach schneller Drehung %.1f Grad\n", v, sd,
                    std::sqrt(step / kN), lag);
        ok = ok && step <= before;
        before = step;
    }
    return ok;
}

// Neuralnet: Totzone aus der Unsicherheit und Korrektur neben der Bildmitte
static bool Neural() {
    bool ok = true;
    auto Check = [&](const char* what, bool good) {
        std::printf("  %-44s %s\n", what, good ? "ok" : "FEHLER");
        ok = ok && good;
    };
    auto Make = [](double yaw, double pitch, double cx, double sdDeg) {
        NeuralResult n;
        const double e[3] = {yaw, pitch, 0};
        double q[4];
        QuatOneEuro::FromEuler(e, q);
        for (int i = 0; i < 4; ++i) n.q[i] = static_cast<float>(q[i]);
        n.found = n.hasUncertainty = true;
        n.cx = static_cast<float>(cx);
        n.cy = 240;
        n.size = 80;
        for (int i = 0; i < 9; i += 4) {
            n.rotTril[i] = static_cast<float>(sdDeg * 3.14159265 / 180);
            n.posSizeTril[i] = 1.0f;
        }
        return n;
    };
    std::mt19937 g{9};
    std::normal_distribution<double> noise{0, 1};
    double sd[2] = {}, still[2] = {};
    for (int m = 0; m < 2; ++m) {  // sicher (1 Grad) und unsicher (4 Grad, Blick nach unten)
        NeuralPose np;
        np.SetCamera(500, 320, 240);
        const double s = m ? 4 : 1;
        double sq = 0;
        HeadPose o;
        for (int i = 0; i < 600; ++i) {
            np.Estimate(Make(0.3 * s * noise(g), 0, 320, s), o);
            if (i > 60) sq += o.yaw * o.yaw;
        }
        still[m] = std::sqrt(sq / 539);
        sd[m] = 0.3 * s;
    }
    std::printf("Neuralnet: Zittern %.2f -> %.2f Grad, unsicher %.2f -> %.2f Grad\n", sd[0], still[0], sd[1], still[1]);
    Check("Zittern wird gedaempft", still[0] < sd[0] * 0.5 && still[1] < sd[1] * 0.5);
    NeuralPose np;
    np.SetCamera(500, 320, 240);
    HeadPose o;
    double lag = 0;
    for (int i = 0; i <= 60; ++i) {  // 60 Grad nach unten in 2 s
        np.Estimate(Make(0, i, 320, 1.5), o);
        lag = (std::max)(lag, std::fabs(static_cast<double>(o.pitch) - i));
    }
    std::printf("  60 Grad kippen: Rueckstand hoechstens %.2f Grad\n", lag);
    Check("Bewegung kommt durch", lag < 3);
    // 20 Grad neben der Kameraachse, Netz sagt "schaut zur Kamera": der Kopf ist wirklich um 20 Grad gedreht
    np.SetCamera(500, 320, 240);
    np.Estimate(Make(0, 0, 320 + 500 * std::tan(20 * 3.14159265 / 180), 1), o);
    Check("Korrektur neben der Bildmitte", std::fabs(o.yaw - 20) < 0.01 && std::fabs(o.pitch) < 0.01);
    // Mitte bei geneigter Kamera: Kopf dreht um seine eigene Achse -> nur Yaw
    HeadFilter f;
    HeadPose c;
    c.valid = true;
    c.pitch = 20;
    f.SetCenter(c);
    const double e0[3] = {0, 20, 0}, e1[3] = {40, 0, 0};
    double q0[4], q1[4], q[4], e[3];
    QuatOneEuro::FromEuler(e0, q0);
    QuatOneEuro::FromEuler(e1, q1);
    QuatOneEuro::Mul(q0, q1, q);
    QuatOneEuro::ToEuler(q, e);
    HeadPose p = c;
    p.yaw = static_cast<float>(e[0]);
    p.pitch = static_cast<float>(e[1]);
    p.roll = static_cast<float>(e[2]);
    const HeadPose r = f.Centered(p);
    std::printf("  Kamera 20 Grad geneigt, 40 Grad drehen: yaw %.1f pitch %.1f roll %.1f\n", r.yaw, r.pitch, r.roll);
    Check("Drehen kippt den Blick kaum", std::fabs(r.yaw - 40) < 3 && std::fabs(r.pitch) < 6);
    return ok;
}

// Linear / Custom: die eigene Kurve bleibt beim Umschalten und im Profil erhalten
static bool CurveModes() {
    wchar_t dir[MAX_PATH], file[MAX_PATH];
    GetTempPathW(MAX_PATH, dir);
    GetTempFileNameW(dir, L"ftk", 0, file);
    bool ok = true;
    auto Check = [&](const char* what, bool good) {
        std::printf("  %-44s %s\n", what, good ? "ok" : "FEHLER");
        ok = ok && good;
    };
    auto Near = [](float a, float b) { return std::fabs(a - b) < 0.1f; };
    Settings a;
    AxisSettings& y = a.axis[kYaw];
    y.curve.points = {{14, 22}, {45, 180}};
    y.curveNeg.points = {{20, 10}, {45, 180}};
    const float plus = y.Map(14), minus = y.Map(-20);
    y.linear = true;
    Check("Linear: gerade Linie, begrenzt", Near(y.Map(22.5f), 90) && Near(y.Map(-22.5f), -90) && Near(y.Map(99), 180));
    a.Save(file);
    Settings b;
    b.Load(file);
    AxisSettings& z = b.axis[kYaw];
    Check("Linear im Profil gespeichert", z.linear && Near(z.Map(22.5f), 90));
    z.linear = false;
    Check("Custom kommt aus dem Profil zurueck", Near(z.Map(14), plus) && Near(z.Map(-20), minus) && z.curve.points.size() == 2);
    // ältere Profile kennen "Linear" nicht
    for (const wchar_t* sec : {L"Achse_Yaw", L"Achse_Pitch"}) WritePrivateProfileStringW(sec, L"Linear", nullptr, file);
    for (const wchar_t* key : {L"Punkte", L"PunkteMinus"}) WritePrivateProfileStringW(L"Achse_Pitch", key, L"30.00:90.00;", file);
    Settings c;
    c.Load(file);
    Check("altes Profil: eigene Kurve bleibt", !c.axis[kYaw].linear && Near(c.axis[kYaw].Map(14), plus));
    Check("altes Profil: gerade Linie wird Linear", c.axis[kPitch].linear && Near(c.axis[kPitch].Map(-15), -45));
    DeleteFileW(file);
    return ok;
}

// Accela bei 250 Hz: Kennlinie, Stillhalten, Drehen; zum Vergleich Easy 80 mit Gleiten zwischen den Bildern
static bool AccelaCheck() {
    bool ok = true;
    auto Check = [&](const char* what, bool good) {
        std::printf("  %-44s %s\n", what, good ? "ok" : "FEHLER");
        ok = ok && good;
    };
    const std::vector<GainSpline::Pt> pts{{.5, .4}, {1, 1.5}, {1.5, 8}, {2.5, 35}, {5, 100}, {8, 200}, {9, 300}};
    const GainSpline sp(pts);
    bool hit = std::fabs(sp(0)) < 1e-6 && std::fabs(sp(20) - 300) < 1e-6, up = true;
    for (const auto& p : pts) hit = hit && std::fabs(sp(p.x) - p.y) < 0.1;
    for (double x = 0; x < 9; x += 0.01) up = up && sp(x + 0.01) >= sp(x) - 1e-6 && sp(x + 0.01) - sp(x) < 2;
    Check("Kennlinie trifft alle Punkte", hit);
    Check("Kennlinie steigt ohne Spruenge", up);

    constexpr double kDt = 0.004;
    double still[3], rough[3], lag[3];
    for (int m = 0; m < 3; ++m) {  // 0 = Accela, 1 = Accela mit Gleiten davor, 2 = Easy 80
        Accela a;
        HeadFilter h;
        h.SetParams(SmoothToMinCutoff(80, true), FilterBeta(50, true), SmoothToMinCutoff(80, false), FilterBeta(50, false),
                    SteadyToDeadzone(80, true), SteadyToDeadzone(80, false));
        Jitter j;
        j.scale = 0.5;
        double from = 0, to = 0, cur = 0, out = 0, l1 = 0, l2 = 0, nextCam = 0, sq = 0, sum = 0, acc = 0, lg = 0;
        int ns = 0, nm = 0;
        for (int i = 0; i < 7500; ++i) {  // 15 s still, 15 s hin und her (30 Grad, 5 s je Runde)
            const double t = i * kDt, w = 2 * 3.14159265 / 5;
            const double head = t < 15 ? 0 : 30 * std::sin(w * (t - 15));
            if (t >= nextCam) {
                nextCam += 1.0 / 30;
                HeadPose p;
                p.valid = true;
                p.yaw = static_cast<float>(head + j.Next());
                from = cur;
                to = m == 2 ? h.Smooth(p, 1.0 / 30).yaw : p.yaw;
            }
            cur = from + (to - from) * (std::min)(1.0, 1 - (nextCam - t) * 30);
            if (m == 2) out = cur;
            else {
                const double in[6] = {m == 0 ? to : cur};
                double o[6];
                a.Filter(in, o, kDt);
                out = o[0];
            }
            if (t > 2 && t < 15) sum += out, sq += out * out, ++ns;
            if (t > 16) {
                const double c = (out - 2 * l1 + l2) / (kDt * kDt);
                acc += c * c;
                lg += (head - out) * (std::cos(w * (t - 15)) > 0 ? 1 : -1);
                ++nm;
            }
            l2 = l1;
            l1 = out;
        }
        still[m] = std::sqrt((std::max)(0.0, sq / ns - sum / ns * sum / ns));
        rough[m] = std::sqrt(acc / nm);
        lag[m] = lg / nm;
        const char* n[] = {"Accela", "Accela mit Gleiten davor", "Easy 80"};
        std::printf("  %-26s still %.3f Grad, Ruckeln beim Drehen %.0f Grad/s2, Rueckstand %.2f Grad\n", n[m], still[m], rough[m], lag[m]);
    }
    // kleinstes Smoothing darf nicht ueberschwingen
    Accela s;
    s.SetParams(0.05, 0, 0.05, 0);
    double in[6] = {}, o[6], top = 0;
    s.Filter(in, o, kDt);
    in[0] = in[3] = 10;
    for (int i = 0; i < 500; ++i) s.Filter(in, o, kDt), top = (std::max)(top, (std::max)(o[0], o[3]));
    Check("Kleinstes Smoothing schwingt nicht ueber", top <= 10 + 1e-9 && o[0] > 9.9);
    // ueber die Rueckseite: kurzer Weg
    Accela wr;
    double b[6] = {179}, bo[6];
    wr.Filter(b, bo, kDt);
    b[0] = -179;
    bool shortWay = true;
    for (int i = 0; i < 500; ++i) wr.Filter(b, bo, kDt), shortWay = shortWay && std::fabs(bo[0]) > 178;
    Check("180 Grad: kurzer Weg", shortWay);

    // Einstellungen: speichern, alte Datei mit Easy -> Accela, Custom bleibt
    wchar_t dir[MAX_PATH], file[MAX_PATH];
    GetTempPathW(MAX_PATH, dir);
    GetTempFileNameW(dir, L"ftk", 0, file);
    Settings x, y;
    Check("Accela ist die Vorgabe", x.filterMode == 2);
    x.filterMode = 1;
    x.tracker = 1;
    Check("Neuralnet und IR immer mit Accela", x.Filter() == 2);
    x.tracker = 0;
    x.accela.deadRot = 0.07f;
    x.accela.smoothPos = 0.35f;
    x.Save(file);
    y.Load(file);
    Check("Werte und Custom bleiben gespeichert", y.Filter() == 1 && std::fabs(y.accela.deadRot - 0.07f) < 1e-4 && std::fabs(y.accela.smoothPos - 0.35f) < 1e-4);
    WritePrivateProfileStringW(L"Glaettung", L"FilterWahl", L"0", file);
    WritePrivateProfileStringW(L"Kamera", L"Tracker", L"3", file);  // Face + Neuralnet gibt es nicht mehr
    Settings z;
    z.Load(file);
    WritePrivateProfileStringW(L"Glaettung", L"FilterWahl", L"1", file);
    Settings c;
    c.Load(file);
    Check("alte Datei: Easy wird Accela, Custom bleibt", z.filterMode == 2 && z.tracker == 0 && c.filterMode == 1);
    DeleteFileW(file);
    return ok;
}

// Künstliche Kamera: neue Werte kommen 3 Bilder später an, lange Belichtung senkt die Bildrate
bool ImageCheck() {
    bool ok = true;
    std::printf("\nBild einstellen (Kalibrierung)\n");
    struct Scene {
        const char* name;
        double light;     // Helligkeit im Raum
        double fps;
        bool linear;      // Belichtung 0..255 (PS3 Eye) statt 2^n Sekunden
        double slowBelow; // Kamera schafft die Bildrate erst ab dieser Belichtung (Sekunden), 0 = normal
        double cpuFps;    // PC ausgelastet: höchstens so viele Bilder, 0 = normal
        CalState want;
        double moveAt = 0;  // Kopf bewegt sich dann ins Dunklere
    };
    const Scene scenes[] = {{"dunkles Zimmer", 900, 30, false, 0, 0, CalState::kGood},
                            {"Fenster hinten", 190, 30, false, 0, 0, CalState::kDark},
                            {"sehr dunkel", 5, 30, false, 0, 0, CalState::kDark},
                            {"Kopf bewegt", 900, 30, false, 0, 0, CalState::kGood, 1.6},
                            {"Tageslicht", 9000, 30, false, 0, 0, CalState::kGood},
                            {"Sonne", 200000, 30, false, 0, 0, CalState::kGood},
                            {"60 fps", 2500, 60, false, 0, 0, CalState::kGood},
                            {"PS3 Eye", 3000, 60, true, 0, 0, CalState::kGood},
                            {"langsame Kamera", 3000, 30, false, 1 / 60.0, 0, CalState::kGood},
                            {"PC ausgelastet", 3000, 30, false, 0, 20, CalState::kGood}};
    for (const Scene& s : scenes) {
        CamPropInfo c[kNumCamProps];
        auto prop = [&](int p, long mn, long mx, long df, long v) { c[p] = {true, mn, mx, 1, df, v, false, false}; };
        const long maxExp = s.linear ? 255 : -static_cast<long>(std::ceil(std::log2(s.fps)));
        prop(kCamExposure, s.linear ? 0 : -13, maxExp, s.linear ? 120 : -6, s.linear ? 10 : -9);
        prop(kCamGain, 0, s.linear ? 63 : 100, 20, 77);
        if (!s.linear) prop(kCamBrightness, -64, 64, 0, 50);
        if (!s.linear) prop(kCamGamma, 72, 500, 110, 140);
        ImageCalibrator cal;
        long longest = -1000;
        cal.get = [&](int p, CamPropInfo& i) { i = c[p]; return i.supported; };
        cal.set = [&](int p, long v) {
            c[p].value = v;
            if (p == kCamExposure) longest = (std::max)(longest, v);
        };
        auto seconds = [&](long e) { return s.linear ? e / 255.0 / s.fps : std::pow(2.0, static_cast<double>(e)); };
        double t = 0;
        auto raw = [&] {
            const double light = s.moveAt > 0 && t > s.moveAt ? s.light * 0.35 : s.light;
            const double g = 1.0 + 7.0 * c[kCamGain].value / c[kCamGain].max;
            const double v = (std::min)(255.0, 10 + light * seconds(c[kCamExposure].value) * g);
            if (s.linear) return v;
            return (std::min)(255.0, 255 * std::pow(v / 255, 110.0 / c[kCamGamma].value) + c[kCamBrightness].value);
        };
        double delay[3] = {raw(), raw(), raw()};
        std::mt19937 rng(7);
        std::normal_distribution<double> noise(0, 1.5);
        cal.Start(t, s.fps);
        double frame = 0;
        while (cal.state == CalState::kRunning && t < 60) {
            frame = 1 / s.fps;
            const double e = seconds(c[kCamExposure].value);
            if (s.slowBelow > 0 && e > s.slowBelow) frame *= 2;
            if (s.cpuFps > 0) frame = (std::max)(frame, 1 / s.cpuFps);
            t += frame;
            const double level = delay[0] + noise(rng);
            delay[0] = delay[1];
            delay[1] = delay[2];
            delay[2] = raw();
            cal.Frame(t, level, delay[0] >= 250 ? 1.0 : 0.0);
        }
        const double level = raw();
        const bool rateOk = s.cpuFps > 0 ? c[kCamExposure].value == maxExp || s.light > 4000 : frame < 1.1 / s.fps;
        const bool plain = s.linear || (c[kCamGamma].value == c[kCamGamma].def && c[kCamBrightness].value == c[kCamBrightness].def);
        const bool good = cal.state == s.want && plain && longest <= maxExp && rateOk && t < 12 &&
                          (s.want != CalState::kGood || ((level > 95 || (level > ImageCalibrator::kTooDark && c[kCamGain].value >= c[kCamGain].max - 1)) && level < 145));  // heller geht es ohne Gamma nicht
        std::printf("  %-16s Belichtung %4ld  Gain %3ld  Gamma %3ld  Helligkeit %3ld  -> %3.0f  in %4.1f s  %s\n", s.name,
                    c[kCamExposure].value, c[kCamGain].value, c[kCamGamma].value, c[kCamBrightness].value, level, t, good ? "ok" : "FEHLER");
        ok = ok && good;
    }
    return ok;
}

int main() {
    bool ok = Sweep(1);
    ok = Sweep(3) && ok;
    ok = Neural() && ok;
    ok = CurveModes() && ok;
    ok = AccelaCheck() && ok;
    ok = ImageCheck() && ok;
    std::printf(ok ? "OK\n" : "FEHLER\n");
    return ok ? 0 : 1;
}
