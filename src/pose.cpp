#include "pose.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kCmPerUnit = 15.0;  // Modell: Gesichtsbreite ~0,91 Einheiten ~ 14 cm

// 3D-Gesichtsmodell aus OpenSeeFace (BSD-2-Clause), Punkte 0..65.
// Achsen dort: +x = linke Bildseite, +y oben, +z zur Kamera hin.
const float kFace3d[66][3] = {
    {0.4551769692672f, 0.300895790030204f, -0.764429433974752f},
    {0.448998827123556f, 0.166995837790733f, -0.765143004071253f},
    {0.437431554952677f, 0.022655479179981f, -0.739267175112735f},
    {0.415033422928434f, -0.088941454648772f, -0.747947437846473f},
    {0.389123587370091f, -0.232380029794684f, -0.704788385327458f},
    {0.334630113904382f, -0.361265387599081f, -0.615587579236862f},
    {0.263725112132858f, -0.460009725616771f, -0.491479221041573f},
    {0.16241621322721f, -0.558037146073869f, -0.339445180872282f},
    {0.0f, -0.621079019321682f, -0.287294770748887f},
    {-0.16241621322721f, -0.558037146073869f, -0.339445180872282f},
    {-0.263725112132858f, -0.460009725616771f, -0.491479221041573f},
    {-0.334630113904382f, -0.361265387599081f, -0.615587579236862f},
    {-0.389123587370091f, -0.232380029794684f, -0.704788385327458f},
    {-0.415033422928434f, -0.088941454648772f, -0.747947437846473f},
    {-0.437431554952677f, 0.022655479179981f, -0.739267175112735f},
    {-0.448998827123556f, 0.166995837790733f, -0.765143004071253f},
    {-0.4551769692672f, 0.300895790030204f, -0.764429433974752f},
    {0.385529968662985f, 0.402800553948697f, -0.310031082540741f},
    {0.322196658344302f, 0.464439136821772f, -0.250558059367669f},
    {0.25409760441282f, 0.46420381416882f, -0.208177722146526f},
    {0.186875436782135f, 0.44706071961879f, -0.145299823706503f},
    {0.120880983543622f, 0.423566314072968f, -0.110757158774771f},
    {-0.120880983543622f, 0.423566314072968f, -0.110757158774771f},
    {-0.186875436782135f, 0.44706071961879f, -0.145299823706503f},
    {-0.25409760441282f, 0.46420381416882f, -0.208177722146526f},
    {-0.322196658344302f, 0.464439136821772f, -0.250558059367669f},
    {-0.385529968662985f, 0.402800553948697f, -0.310031082540741f},
    {0.0f, 0.293332603215811f, -0.137582088779393f},
    {0.0f, 0.194828701837823f, -0.069158109325951f},
    {0.0f, 0.103844017393155f, -0.009151819844964f},
    {0.0f, 0.0f, 0.0f},
    {0.080626352317973f, -0.041276068128093f, -0.134161035564826f},
    {0.046439347377934f, -0.057675223874769f, -0.102990627164664f},
    {0.0f, -0.068753126205604f, -0.090545348482397f},
    {-0.046439347377934f, -0.057675223874769f, -0.102990627164664f},
    {-0.080626352317973f, -0.041276068128093f, -0.134161035564826f},
    {0.315905195966084f, 0.298337502555443f, -0.285107407636464f},
    {0.275252345439353f, 0.312721904921771f, -0.244558251170671f},
    {0.176394511553111f, 0.311907184376107f, -0.219205360345231f},
    {0.131229723798772f, 0.284447361805627f, -0.234239149487417f},
    {0.184124948330084f, 0.260179585304867f, -0.226590776513707f},
    {0.279433549294448f, 0.267363071770222f, -0.248441437111633f},
    {-0.131229723798772f, 0.284447361805627f, -0.234239149487417f},
    {-0.176394511553111f, 0.311907184376107f, -0.219205360345231f},
    {-0.275252345439353f, 0.312721904921771f, -0.244558251170671f},
    {-0.315905195966084f, 0.298337502555443f, -0.285107407636464f},
    {-0.279433549294448f, 0.267363071770222f, -0.248441437111633f},
    {-0.184124948330084f, 0.260179585304867f, -0.226590776513707f},
    {0.121155252430729f, -0.208988660580347f, -0.160606287940521f},
    {0.041356305910044f, -0.194484199722098f, -0.096159882202821f},
    {0.0f, -0.205180167345702f, -0.083299217789729f},
    {-0.041356305910044f, -0.194484199722098f, -0.096159882202821f},
    {-0.121155252430729f, -0.208988660580347f, -0.160606287940521f},
    {-0.132325402795928f, -0.290857984604968f, -0.187067868218105f},
    {-0.064137791831655f, -0.325377847425684f, -0.158924039726607f},
    {0.0f, -0.343742581679188f, -0.113925986025684f},
    {0.064137791831655f, -0.325377847425684f, -0.158924039726607f},
    {0.132325402795928f, -0.290857984604968f, -0.187067868218105f},
    {0.181481567104525f, -0.243239316141725f, -0.231284988892766f},
    {0.083999507750469f, -0.239717753728704f, -0.155256465640701f},
    {0.0f, -0.256058040176369f, -0.0950619498899f},
    {-0.083999507750469f, -0.239717753728704f, -0.155256465640701f},
    {-0.181481567104525f, -0.243239316141725f, -0.231284988892766f},
    {-0.074036069749345f, -0.250689938345682f, -0.177346470406188f},
    {0.0f, -0.264945854681568f, -0.112349967428413f},
    {0.074036069749345f, -0.250689938345682f, -0.177346470406188f},
};

// Punkte für die Pose: Kiefer außen, Kinn, Nasenrücken, Nase unten (wie OpenSeeFace)
// plus die vier Augenwinkel, die beim Drehen sehr stabil sind.
const int kPosePts[] = {0, 1, 8, 15, 16, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 39, 42, 45};
constexpr int kNumPosePts = sizeof(kPosePts) / sizeof(kPosePts[0]);

// R0: frontale Kopfhaltung. Wir spiegeln das Modell in x (dann +x = rechte Bildseite),
// danach dreht R0 = diag(1,-1,-1) es in die Kamera (y nach unten, z von der Kamera weg).
const double kR0[9] = {1, 0, 0, 0, -1, 0, 0, 0, -1};

void MatMul(const double a[9], const double b[9], double out[9]) {
    double r[9];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
    std::memcpy(out, r, sizeof(r));
}

void Transpose(const double a[9], double out[9]) {
    double r[9] = {a[0], a[3], a[6], a[1], a[4], a[7], a[2], a[5], a[8]};
    std::memcpy(out, r, sizeof(r));
}

// Rodrigues: Rotationsvektor -> Matrix
void ExpRot(const double w[3], double R[9]) {
    const double th = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
    if (th < 1e-12) {
        const double I[9] = {1, -w[2], w[1], w[2], 1, -w[0], -w[1], w[0], 1};
        std::memcpy(R, I, sizeof(I));
        return;
    }
    const double kx = w[0] / th, ky = w[1] / th, kz = w[2] / th;
    const double c = std::cos(th), s = std::sin(th), v = 1 - c;
    R[0] = c + kx * kx * v;
    R[1] = kx * ky * v - kz * s;
    R[2] = kx * kz * v + ky * s;
    R[3] = ky * kx * v + kz * s;
    R[4] = c + ky * ky * v;
    R[5] = ky * kz * v - kx * s;
    R[6] = kz * kx * v - ky * s;
    R[7] = kz * ky * v + kx * s;
    R[8] = c + kz * kz * v;
}

// Löst das 6x6-System A x = b (Gauss mit Pivotsuche). false, wenn singulär.
bool Solve6(double A[6][6], double b[6], double x[6]) {
    int idx[6] = {0, 1, 2, 3, 4, 5};
    for (int c = 0; c < 6; ++c) {
        int p = c;
        for (int r = c + 1; r < 6; ++r)
            if (std::fabs(A[r][c]) > std::fabs(A[p][c])) p = r;
        if (std::fabs(A[p][c]) < 1e-12) return false;
        if (p != c) {
            for (int k = 0; k < 6; ++k) std::swap(A[c][k], A[p][k]);
            std::swap(b[c], b[p]);
            std::swap(idx[c], idx[p]);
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

void PoseEstimator::SetCamera(int width, int height, float hfovDeg) {
    fx_ = (width / 2.0) / std::tan(hfovDeg * kPi / 360.0);
    cx_ = width / 2.0;
    cy_ = height / 2.0;
    have_ = false;
}

double PoseEstimator::Residuals(const double R[9], const double t[3], double* r) const {
    double sum = 0;
    for (int i = 0; i < n_; ++i) {
        const double* p = obj_[i];
        const double X = R[0] * p[0] + R[1] * p[1] + R[2] * p[2] + t[0];
        const double Y = R[3] * p[0] + R[4] * p[1] + R[5] * p[2] + t[1];
        double Z = R[6] * p[0] + R[7] * p[1] + R[8] * p[2] + t[2];
        if (Z < 1e-3) Z = 1e-3;
        const double ru = (fx_ * X / Z + cx_ - img_[i][0]) * w_[i];
        const double rv = (fx_ * Y / Z + cy_ - img_[i][1]) * w_[i];
        if (r) {
            r[2 * i] = ru;
            r[2 * i + 1] = rv;
        }
        sum += ru * ru + rv * rv;
    }
    return sum;
}

void PoseEstimator::LearnShape(const std::array<Landmark, 66>& lm, const double R[9], const double t[3],
                               double yawDeg, double pitchDeg, double rollDeg) {
    // Nur ziemlich frontal und ruhig lernen: dann ist die Abweichung im Bild vor allem Gesichtsform.
    if (std::fabs(yawDeg) > 10 || std::fabs(pitchDeg) > 12 || std::fabs(rollDeg) > 10) return;
    constexpr int kFrames = 24;
    for (int k = 0; k < n_; ++k) {
        const int i = idx_[k];
        const double* p = obj_[k];
        // Punkt in Kamerakoordinaten, dann den Bildpunkt auf gleicher Tiefe zurückprojizieren
        const double X = R[0] * p[0] + R[1] * p[1] + R[2] * p[2] + t[0];
        const double Y = R[3] * p[0] + R[4] * p[1] + R[5] * p[2] + t[1];
        const double Z = R[6] * p[0] + R[7] * p[1] + R[8] * p[2] + t[2];
        const double dx = (lm[i].x - cx_) * Z / fx_ - X, dy = (lm[i].y - cy_) * Z / fx_ - Y;
        // zurück ins Kopfsystem (R transponiert), nur x/y
        adjSum_[i][0] += R[0] * dx + R[3] * dy;
        adjSum_[i][1] += R[1] * dx + R[4] * dy;
    }
    if (++adjFrames_ < kFrames) return;
    for (int k = 0; k < n_; ++k) {
        const int i = idx_[k];
        for (int c = 0; c < 2; ++c) {
            double v = adj_[i][c] + 0.8 * adjSum_[i][c] / kFrames;
            v = v < -0.06 ? -0.06 : (v > 0.06 ? 0.06 : v);  // höchstens ~7 % der Gesichtsbreite
            adj_[i][c] = v;
        }
    }
    shapeDone_ = true;
}

bool PoseEstimator::Estimate(const std::array<Landmark, 66>& lm, HeadPose& out) {
    out = HeadPose{};
    n_ = 0;
    double wSum = 0;
    for (int k = 0; k < kNumPosePts; ++k) {
        const int i = kPosePts[k];
        obj_[n_][0] = -kFace3d[i][0] + adj_[i][0];  // gespiegelt, siehe kR0; plus gelernte Form
        obj_[n_][1] = kFace3d[i][1] + adj_[i][1];
        obj_[n_][2] = kFace3d[i][2];
        idx_[n_] = i;
        img_[n_][0] = lm[i].x;
        img_[n_][1] = lm[i].y;
        double w = lm[i].conf > 0.05f ? lm[i].conf : 0.05f;
        // Kinn bewegt sich beim Reden und Mundöffnen mit: nur schwach zählen,
        // sonst nickt der Blick beim Sprechen (Funk!) mit.
        if (i == 8) w *= 0.2;
        // Kieferpunkte auf der abgewandten Seite sind beim Drehen verdeckt und nur geraten:
        // je weiter der Kopf weg dreht, desto weniger zählen sie (Richtung aus dem letzten Bild).
        if (have_ && (i <= 2 || (i >= 14 && i <= 16))) {
            const double side = obj_[n_][0] > 0 ? 1.0 : -1.0;
            const double nz = R_[6] * side;  // z-Anteil der nach außen zeigenden Richtung (Kamera: z weg)
            double vis = 1.0 - 3.0 * nz;     // nz > 0: zeigt von der Kamera weg
            if (vis > 1.0) vis = 1.0;
            if (vis < 0.03) vis = 0.03;
            w *= vis;
        }
        w_[n_] = w;
        wSum += w_[n_];
        ++n_;
    }
    if (wSum <= 0) return false;
    double prevR[9];
    const bool hadPrev = have_;
    std::memcpy(prevR, R_, sizeof(prevR));

    if (!have_) {
        // Startwert: frontal, Abstand aus der Breite Kiefer links-rechts (Punkte 0 und 16)
        std::memcpy(R_, kR0, sizeof(R_));
        const double dx = lm[16].x - lm[0].x, dy = lm[16].y - lm[0].y;
        const double pix = std::sqrt(dx * dx + dy * dy);
        if (pix < 5) return false;
        t_[2] = fx_ * 0.91 / pix;
        t_[0] = (lm[30].x - cx_) * t_[2] / fx_;
        t_[1] = (lm[30].y - cy_) * t_[2] / fx_;
    }

    // Levenberg-Marquardt, Startwert = Pose aus dem letzten Bild
    double R[9], t[3];
    std::memcpy(R, R_, sizeof(R));
    std::memcpy(t, t_, sizeof(t));
    double r0[2 * kMaxPts], r1[2 * kMaxPts], J[2 * kMaxPts][6];
    double err = Residuals(R, t, r0);
    double lambda = 1e-3;
    const int m = 2 * n_;
    for (int it = 0; it < 20; ++it) {
        // Numerische Jacobi-Matrix
        const double eps = 1e-6;
        for (int k = 0; k < 6; ++k) {
            double Rk[9], tk[3] = {t[0], t[1], t[2]};
            std::memcpy(Rk, R, sizeof(Rk));
            if (k < 3) {
                double w[3] = {0, 0, 0};
                w[k] = eps;
                double dR[9];
                ExpRot(w, dR);
                MatMul(dR, R, Rk);
            } else {
                tk[k - 3] += eps;
            }
            Residuals(Rk, tk, r1);
            for (int i = 0; i < m; ++i) J[i][k] = (r1[i] - r0[i]) / eps;
        }
        double A[6][6] = {}, g[6] = {};
        for (int i = 0; i < m; ++i)
            for (int a = 0; a < 6; ++a) {
                g[a] -= J[i][a] * r0[i];
                for (int b = 0; b < 6; ++b) A[a][b] += J[i][a] * J[i][b];
            }

        bool improved = false;
        for (int tries = 0; tries < 8 && !improved; ++tries) {
            double Ad[6][6], gd[6], d[6];
            std::memcpy(Ad, A, sizeof(A));
            std::memcpy(gd, g, sizeof(g));
            for (int a = 0; a < 6; ++a) Ad[a][a] += lambda * (A[a][a] + 1e-9);
            if (!Solve6(Ad, gd, d)) {
                lambda *= 10;
                continue;
            }
            double dR[9], Rn[9], tn[3] = {t[0] + d[3], t[1] + d[4], t[2] + d[5]};
            ExpRot(d, dR);
            MatMul(dR, R, Rn);
            const double e = Residuals(Rn, tn, r1);
            if (e < err && tn[2] > 0.5) {
                std::memcpy(R, Rn, sizeof(R));
                std::memcpy(t, tn, sizeof(t));
                std::memcpy(r0, r1, sizeof(double) * m);
                const double gain = err - e;
                err = e;
                lambda = (std::max)(lambda * 0.3, 1e-7);
                improved = true;
                if (gain < 1e-6 * (err + 1e-9)) it = 100;  // konvergiert
            } else {
                lambda *= 10;
            }
        }
        if (!improved) break;
    }

    // Plausibilität: Kopf vor der Kamera
    if (!(t[2] > 0.5 && t[2] < 100.0)) {
        have_ = false;
        return false;
    }
    // Ausreißer: Punkte passen schlecht zusammen oder der Kopf "springt" in einem Bild
    // unmöglich weit. Dann dieses Bild verwerfen und die alte Pose behalten.
    // Bleibt es mehrere Bilder so, wird die neue Pose doch übernommen.
    {
        const double rms = std::sqrt(err / (wSum > 0 ? wSum : 1));
        double jumpDeg = 0;
        if (hadPrev) {
            double Pt[9], D[9];
            Transpose(prevR, Pt);
            MatMul(R, Pt, D);
            double c = (D[0] + D[4] + D[8] - 1.0) * 0.5;
            c = c < -1 ? -1 : (c > 1 ? 1 : c);
            jumpDeg = std::acos(c) * 180.0 / kPi;
        }
        const double faceW = fx_ * 0.91 / t[2];  // Gesichtsbreite in Pixeln
        const bool bad = rms > 0.06 * faceW + 3.0 || jumpDeg > 25.0;
        if (bad && hadPrev && rejects_ < 3) {
            ++rejects_;
            return false;
        }
    }
    rejects_ = 0;
    std::memcpy(R_, R, sizeof(R_));
    std::memcpy(t_, t, sizeof(t_));
    have_ = true;

    // Drehung relativ zur Frontalhaltung: Rrel = R * R0^T
    double R0t[9], Rrel[9];
    Transpose(kR0, R0t);
    MatMul(R, R0t, Rrel);
    // Zerlegung Rrel = Ry(yaw) * Rx(pitch) * Rz(roll), Kamera-Achsen (x rechts, y unten, z weg)
    const double sp = -Rrel[5];
    const double pitch = std::asin(sp < -1 ? -1 : (sp > 1 ? 1 : sp));
    const double yaw = std::atan2(Rrel[2], Rrel[8]);
    const double roll = std::atan2(Rrel[3], Rrel[4]);

    if (!shapeDone_) LearnShape(lm, R, t, yaw * 180.0 / kPi, pitch * 180.0 / kPi, roll * 180.0 / kPi);

    out.valid = true;
    out.yaw = static_cast<float>(yaw * 180.0 / kPi);
    out.pitch = static_cast<float>(pitch * 180.0 / kPi);
    out.roll = static_cast<float>(roll * 180.0 / kPi);
    out.x = static_cast<float>(t[0] * kCmPerUnit);
    out.y = static_cast<float>(t[1] * kCmPerUnit);
    out.z = static_cast<float>(t[2] * kCmPerUnit);
    out.rmsPx = static_cast<float>(std::sqrt(err / (wSum > 0 ? wSum : 1)));
    AddNeck(Rrel, 6.0, 10.0, out);  // Nasenspitze -> Nacken: ~6 cm tiefer, ~10 cm weiter hinten
    return true;
}

bool PoseEstimator::FromNeural(const float q[4], float cxPx, float cyPx, float halfSizePx, HeadPose& out) {
    out = HeadPose{};
    if (!(halfSizePx > 1)) return false;
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    const double Rr[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - w * z),     2 * (x * z + w * y),
                          2 * (x * y + w * z),     1 - 2 * (x * x + z * z), 2 * (y * z - w * x),
                          2 * (x * z - w * y),     2 * (y * z + w * x),     1 - 2 * (x * x + y * y)};
    // gleiche Zerlegung wie bei den Gesichtspunkten: Rr = Ry(yaw) * Rx(pitch) * Rz(roll)
    const double sp = -Rr[5];
    const double pitch = std::asin(sp < -1 ? -1 : (sp > 1 ? 1 : sp));
    const double yaw = std::atan2(Rr[2], Rr[8]);
    const double roll = std::atan2(Rr[3], Rr[4]);
    const double zc = fx_ * 20.0 / (2.0 * halfSizePx);  // cm
    const double xc = (cxPx - cx_) * zc / fx_, yc = (cyPx - cy_) * zc / fx_;
    // für die Achsen-Anzeige (Project): Modell -> Kamera = Rr * R0
    MatMul(Rr, kR0, R_);
    t_[0] = xc / kCmPerUnit;
    t_[1] = yc / kCmPerUnit;
    t_[2] = zc / kCmPerUnit;
    have_ = true;
    out.valid = true;
    out.yaw = static_cast<float>(yaw * 180.0 / kPi);
    out.pitch = static_cast<float>(pitch * 180.0 / kPi);
    out.roll = static_cast<float>(roll * 180.0 / kPi);
    out.x = static_cast<float>(xc);
    out.y = static_cast<float>(yc);
    out.z = static_cast<float>(zc);
    AddNeck(Rr, 6.0, 1.0, out);  // Kopfmitte -> Nacken: ~6 cm tiefer, kaum weiter hinten
    return true;
}

bool PoseEstimator::Project(const double p[3], float& u, float& v) const {
    if (!have_) return false;
    const double* R = R_;
    const double X = R[0] * p[0] + R[1] * p[1] + R[2] * p[2] + t_[0];
    const double Y = R[3] * p[0] + R[4] * p[1] + R[5] * p[2] + t_[1];
    const double Z = R[6] * p[0] + R[7] * p[1] + R[8] * p[2] + t_[2];
    if (Z < 1e-3) return false;
    u = static_cast<float>(fx_ * X / Z + cx_);
    v = static_cast<float>(fx_ * Y / Z + cy_);
    return true;
}
