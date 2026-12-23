// Prüft den Filter (ein Regler: links direkt, rechts ruhig) und Face + Neural net zusammen
#include <cmath>
#include <cstdio>
#include <random>

#include "accela.h"
#include "fusion.h"
#include "head_filter.h"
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

// Kopf dreht 0 -> 60 -> 0; Face und Neuralnet haben einen festen Unterschied, Face wird ab 40 Grad schlecht
// und fällt zwischendurch ganz aus. Der Blick darf nicht springen.
static bool Fusion() {
    PoseFusion fu;
    Jitter jf, jn;
    jn.g.seed(11);
    double maxJump = 0, last = 0, errSide = 0, front = 0, frontFace = 0;
    int nf = 0;
    for (int i = 0; i < 600; ++i) {
        const double yaw = i < 200 ? 0 : 60 * std::sin((i - 200) / 400.0 * 3.14159265);
        const double noiseF = 0.3 * jf.Next(), noiseN = 0.3 * jn.Next();
        HeadPose face, net, o;
        net.valid = true;
        net.yaw = static_cast<float>(yaw - 5 + noiseN);
        net.z = 60;
        face.valid = !(yaw > 50 && i % 40 < 25);
        const double bad = yaw > 40 ? -(yaw - 40) * 0.8 : 0;
        face.yaw = static_cast<float>(yaw + bad + noiseF);
        face.z = 66;
        fu.Fuse(face, yaw > 40 ? 0.4 : 0.9, net, 1.0 / 30, o);
        if (i > 0) maxJump = (std::max)(maxJump, std::fabs(o.yaw - last));
        if (yaw > 55) errSide = (std::max)(errSide, std::fabs(o.yaw - yaw));
        if (i >= 60 && i < 200) {
            front += o.yaw * o.yaw;
            frontFace += face.yaw * face.yaw;
            ++nf;
        }
        last = o.yaw;
    }
    std::printf("Face + Neural net: groesster Schritt pro Bild %.2f Grad, Fehler bei 60 Grad %.2f, "
                "vorne %.3f (nur Face %.3f)\n", maxJump, errSide, std::sqrt(front / nf), std::sqrt(frontFace / nf));
    // leeres Bild: das Neuralnet meldet einen Kopf, Face nicht -> keine Ausgabe
    PoseFusion empty;
    HeadPose none, ghost, o;
    ghost.valid = true;
    const bool quiet = !empty.Fuse(none, 0, ghost, 1.0 / 30, o);
    // Kopf geht weg: das Neuralnet allein darf nicht endlos weiterlaufen
    HeadPose face = ghost;
    empty.Fuse(face, 0.9, ghost, 1.0 / 30, o);
    int alone = 0;
    while (alone < 600 && empty.Fuse(none, 0, ghost, 1.0 / 30, o)) ++alone;
    std::printf("Leeres Bild ruhig: %s, Neural net allein nach vorn hoechstens %d Bilder\n", quiet ? "ja" : "NEIN", alone);
    return maxJump < 2.0 && errSide < 3.0 && quiet && alone > 20 && alone < 60;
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
    Check("Gleiten davor: ruhiger, kaum mehr Rueckstand", rough[1] < rough[0] / 4 && lag[1] < lag[0] + 0.6);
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
    x.filterMode = 0;
    x.accela.deadRot = 0.07f;
    x.accela.smoothPos = 0.35f;
    x.Save(file);
    y.Load(file);
    Check("Werte und Easy bleiben gespeichert", y.filterMode == 0 && std::fabs(y.accela.deadRot - 0.07f) < 1e-4 && std::fabs(y.accela.smoothPos - 0.35f) < 1e-4);
    WritePrivateProfileStringW(L"Glaettung", L"AccelaRotSmoothing", nullptr, file);
    WritePrivateProfileStringW(L"Glaettung", L"AccelaDrehung", L"40", file);  // stand in ganz alten Dateien
    Settings z;
    z.Load(file);
    WritePrivateProfileStringW(L"Glaettung", L"FilterWahl", L"1", file);
    Settings c;
    c.Load(file);
    Check("alte Datei: Easy wird Accela, Custom bleibt", z.filterMode == 2 && c.filterMode == 1);
    DeleteFileW(file);
    return ok;
}

int main() {
    bool ok = Sweep(1);
    ok = Sweep(3) && ok;
    ok = Fusion() && ok;
    ok = CurveModes() && ok;
    ok = AccelaCheck() && ok;
    std::printf(ok ? "OK\n" : "FEHLER\n");
    return ok ? 0 : 1;
}
