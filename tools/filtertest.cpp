// Prüft den Filter (ein Regler: links direkt, rechts ruhig) und Face + Neural net zusammen
#include <cmath>
#include <cstdio>
#include <random>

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

int main() {
    bool ok = Sweep(1);
    ok = Sweep(3) && ok;
    ok = Fusion() && ok;
    ok = CurveModes() && ok;
    std::printf(ok ? "OK\n" : "FEHLER\n");
    return ok ? 0 : 1;
}
