#include "tracking.h"

#include <algorithm>
#include <array>
#include <future>
#include <cmath>

#include <windows.h>

#include <cstdio>
#include <cstring>

#include "accela.h"
#include "head_filter.h"

namespace {

double NowSec() {
    static LARGE_INTEGER freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) / static_cast<double>(freq.QuadPart);
}

uint64_t ProcessCpu100ns() {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    auto toU64 = [](FILETIME f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
    return toU64(k) + toU64(u);
}

std::wstring ExeDir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p(path);
    return p.substr(0, p.find_last_of(L"\\/"));
}

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// Grundrichtung unserer Kamera-Achsen -> TrackIR (per "Umkehren" je Achse änderbar)
constexpr float kBaseSign[kNumAxes] = {-1, -1, 1, -1, -1, 1};

// Zusatz-Ruhe je Achse aus der letzten zentrierten Haltung (wirkt nur auf das Stillhalten):
// - Zoom: beim Vorlehnen (bis 10 cm) ruhigere Drehung, man schaut dann auf kleine Instrumente
// - Mitte: beim Blick geradeaus (bis 25° weich auslaufend) ruhigere Drehung
// - Kurve: wo die Kurve steiler ist als im Schnitt, verstärkt sie auch das Zittern -> stärker glätten
std::array<double, 6> CalmFactors(const Settings& cfg, const Settings::Custom& flt, const HeadPose& c) {
    std::array<double, 6> k{1, 1, 1, 1, 1, 1};
    if (!c.valid) return k;
    const double lean = (std::min)(1.0, (std::max)(0.0, -c.z / 10.0));
    const double off = (std::min)(1.0, std::hypot(c.yaw, c.pitch) / 25.0);
    const double center = 1.0 - off * off * (3 - 2 * off);
    for (int i = 0; i < 3; ++i) k[i] = (1.0 + flt.zoomCalm / 50.0 * lean) * (1.0 + flt.centerCalm / 50.0 * center);
    const float in[kNumAxes] = {c.yaw, c.pitch, c.roll, c.x, c.y, c.z};
    for (int a = 0; a < kNumAxes; ++a) {
        const AxisSettings& ax = cfg.axis[a];
        if (!ax.enabled) continue;
        const bool neg = in[a] < 0 && !ax.linked;
        const float maxIn = neg ? ax.maxInNeg : ax.maxIn, maxOut = neg ? ax.maxOutNeg : ax.maxOut;
        if (maxIn <= 0 || maxOut <= 0) continue;
        const float h = (std::max)(0.2f, maxIn * 0.02f);
        const double slope = std::fabs(ax.Map(in[a] + h) - ax.Map(in[a] - h)) / (2 * h);
        k[a] *= (std::min)(3.0, (std::max)(1.0, slope * maxIn / maxOut));
    }
    for (double& v : k) v = (std::min)(v, 6.0);
    return k;
}

// Mittlere Helligkeit im Gesicht (ohne Gesicht: Bildmitte)
int FaceBrightness(const Frame& f, const FaceResult& r) {
    float x0 = f.width * 0.25f, y0 = f.height * 0.2f, x1 = f.width * 0.75f, y1 = f.height * 0.8f;
    if (r.found && r.cropW > 8 && r.cropH > 8) {
        x0 = r.cropX + r.cropW * 0.25f;
        x1 = r.cropX + r.cropW * 0.75f;
        y0 = r.cropY + r.cropH * 0.25f;
        y1 = r.cropY + r.cropH * 0.75f;
    }
    const int ix0 = (std::max)(0, static_cast<int>(x0)), iy0 = (std::max)(0, static_cast<int>(y0));
    const int ix1 = (std::min)(static_cast<int>(f.width), static_cast<int>(x1));
    const int iy1 = (std::min)(static_cast<int>(f.height), static_cast<int>(y1));
    uint64_t sum = 0, n = 0;
    for (int y = iy0; y < iy1; y += 3)
        for (int x = ix0; x < ix1; x += 3, ++n) sum += f.y[static_cast<size_t>(y) * f.width + x];
    return n ? static_cast<int>(sum / n) : -1;
}

// Mit etwas Spielraum an den Grenzen, damit die Anzeige nicht hin und her springt
Light JudgeLight(double level, Light was) {
    const double dark = was == Light::kDark ? 78 : 70, bright = was == Light::kBright ? 180 : 190;
    return level < dark ? Light::kDark : level > bright ? Light::kBright : Light::kGood;
}

// Position nach den Kurven: in[] Kopf, out[] Spiel (beide noch ohne Vorzeichen-Umkehr).
// Lehnen folgt Blick: verstärkt die Kurve die Drehung (Kopf 45° -> Blick 180°), wird das Lehnen
// um den Unterschied mitgedreht, so geht "nach vorn lehnen" in die Richtung, in die man im Spiel schaut.
// Ruhig nach hinten: ab 100° Blick nach hinten blendet die Position bis 140° aus (kein Springen).
void ShapePosition(const Settings& cfg, const float in[kNumAxes], float out[kNumAxes]) {
    constexpr double kDeg = 3.14159265358979323846 / 180.0;
    {
        const double dy = cfg.axis[0].enabled ? (out[0] - in[0]) * kDeg : 0.0;
        const double dp = cfg.axis[1].enabled ? (out[1] - in[1]) * kDeg : 0.0;
        // t' = Ry(dy) * Rx(dp) * t   (Kamera-Achsen: x rechts, y unten, z weg)
        const double x = out[3], y = out[4], z = out[5];
        const double cy = std::cos(dy), sy = std::sin(dy), cp = std::cos(dp), sp = std::sin(dp);
        const double y1 = cp * y - sp * z, z1 = sp * y + cp * z;
        out[3] = static_cast<float>(cy * x + sy * z1);
        out[4] = static_cast<float>(y1);
        out[5] = static_cast<float>(-sy * x + cy * z1);
    }
    if (cfg.axis[0].enabled) {
        const double a = std::fabs(out[0]);
        const double keep = a <= 100.0 ? 1.0 : a >= 140.0 ? 0.0 : 1.0 - (a - 100.0) / 40.0;
        for (int i = 3; i < 6; ++i) out[i] = static_cast<float>(out[i] * keep);
    }
}

// Kurven: Kopf -> Spiel (noch ohne Vorzeichen-Umkehr)
void MapPose(const Settings& cfg, const float in[kNumAxes], float out[kNumAxes]) {
    for (int a = 0; a < kNumAxes; ++a) out[a] = cfg.axis[a].enabled ? cfg.axis[a].Map(in[a]) : 0.0f;
    ShapePosition(cfg, in, out);
}
float OutSign(const Settings& cfg, int a) { return kBaseSign[a] * (cfg.axis[a].invert ? -1.0f : 1.0f); }

}  // namespace

bool TrackingEngine::Start(const Settings& s, std::string& error) {
    Stop();
    {
        std::lock_guard<std::mutex> lock(settingsMutex_);
        settings_ = s;
    }
    useBoth_ = s.tracker == 3;
    useNeural_ = s.tracker == 1 || useBoth_;
    usePoints_ = s.tracker == 2;
    if (useNeural_ && !neural_.Init(ExeDir() + L"\\models\\neuralnet", 2, useBoth_, error)) {
        error = "Neuralnet: " + error;
        return false;
    }
    if ((s.tracker == 0 || useBoth_) && !tracker_.Init(ExeDir() + L"\\models", s.model, 1, error)) {
        error = "Models: " + error;
        return false;
    }
    const uint32_t cw = s.camWidth > 0 ? static_cast<uint32_t>(s.camWidth) : 640;
    const uint32_t ch = s.camHeight > 0 ? static_cast<uint32_t>(s.camHeight) : 480;
    const int device = Camera::FindDevice(s.deviceName, s.device);
    if (!cam_.Open(device, cw, ch, s.camFps > 0 ? s.camFps : 30)) {
        error = cam_.Error();
        return false;
    }
    static_assert(Settings::kCamProps == kNumCamProps, "Kamera-Einstellungen");
    // Bildeinstellungen anwenden. Keine Automatik: die senkt bei wenig Licht die Bildrate.
    for (int p = 0; p < kNumCamProps; ++p) {
        CamPropInfo i;
        camWasAuto_[p] = false;
        if (!cam_.GetControl(p, i)) continue;
        camWasAuto_[p] = i.isAuto;
        if (s.camSet[p]) cam_.SetControl(p, s.camValue[p], false);
        else if (i.isAuto || p == kCamExposure) {
            long v = cam_.StartValue(p, i);
            // IR: kurz belichten, damit nur die LEDs hell sind
            if (usePoints_ && p == kCamExposure && i.min < 0) v = (std::max)(i.min, (std::min)(v, -8L));
            if (usePoints_ && p == kCamExposure && i.min >= 0) v = i.min + (i.def - i.min) / 6;
            cam_.SetControl(p, v, false);
        }
    }
    {
        std::lock_guard<std::mutex> lock(modesMutex_);
        modes_ = cam_.modes;
    }
    if (!dcs_.Open(error)) {
        cam_.Close();
        return false;
    }
    const auto devices = Camera::ListDevices();
    char info[256];
    char mode[32];
    if (s.tracker == 2) std::snprintf(mode, sizeof(mode), "IR Track");
    else if (useBoth_) std::snprintf(mode, sizeof(mode), "Face %d + Neuralnet Track", s.model);
    else if (s.tracker == 1) std::snprintf(mode, sizeof(mode), "Neuralnet Track");
    else std::snprintf(mode, sizeof(mode), "Face Track %d", s.model);
    std::snprintf(info, sizeof(info), "%s  %ux%u @ %.0f fps  |  %s",
                  device < static_cast<int>(devices.size()) ? ToUtf8(devices[device]).c_str() : "?", cam_.Width(),
                  cam_.Height(), cam_.Fps(), mode);
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        state_ = LiveState{};
        state_.cameraInfo = info;
    }
    {
        std::lock_guard<std::mutex> lock(targetMutex_);
        std::memset(target_, 0, sizeof(target_));
        targetSeq_ = 0;
        targetIsPose_ = accelaReset_ = false;
    }
    run_ = true;
    thread_ = std::thread(&TrackingEngine::Loop, this);
    outThread_ = std::thread(&TrackingEngine::OutputLoop, this);
    return true;
}

void TrackingEngine::OutputLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    // Hochauflösender Timer (Windows 10 1803+), sonst normaler Timer mit 1 ms Auflösung
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    bool lowRes = false;
    if (!timer) {
        timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        timeBeginPeriod(1);
        lowRes = true;
    }
    constexpr double kTick = 0.004;  // 250 Hz

    float cur[kNumAxes] = {}, from[kNumAxes] = {}, to[kNumAxes] = {};
    float aim[kNumAxes] = {};  // Accela: gleitendes Ziel vor dem Filter
    uint64_t seenSeq = 0;
    double rampStart = NowSec(), rampDur = 1.0 / 30.0, lastTarget = 0, interval = 1.0 / 30.0;
    Accela accela;
    bool accelaOn = false;
    double lastTick = NowSec();
    Settings cfg;
    int cfgVersion = -1;

    while (run_) {
        const double now = NowSec();
        const double dt = (std::min)(0.1, now - lastTick);
        lastTick = now;
        if (settingsVersion_ != cfgVersion) {
            std::lock_guard<std::mutex> lock(settingsMutex_);
            cfg = settings_;
            cfgVersion = settingsVersion_;
            accela.SetParams(cfg.accela.smoothRot, cfg.accela.deadRot, cfg.accela.smoothPos, cfg.accela.deadPos);
        }
        bool pose = false;
        {
            std::lock_guard<std::mutex> lock(targetMutex_);
            pose = targetIsPose_;
            const bool fresh = pose && (accelaReset_ || !accelaOn);  // eingeschaltet oder neu zentriert
            accelaReset_ = false;
            if (fresh) {
                accela.Reset();
                std::memcpy(aim, target_, sizeof(aim));
            }
            if (targetSeq_ != seenSeq) {
                seenSeq = targetSeq_;
                if (lastTarget > 0) {
                    const double gap = now - lastTarget;
                    if (gap > 0.005 && gap < 0.2) interval += (gap - interval) * 0.2;
                }
                lastTarget = now;
                std::memcpy(from, pose ? aim : cur, sizeof(from));
                std::memcpy(to, target_, sizeof(to));
                rampStart = now;
                // genau bis zum nächsten erwarteten Kamerabild gleiten
                rampDur = interval < 0.015 ? 0.015 : (interval > 0.08 ? 0.08 : interval);
            }
        }
        double f = (now - rampStart) / rampDur;
        if (f > 1.0) f = 1.0;
        // Accela gleitet das Ziel statt der Ausgabe: Stufen von Bild zu Bild würden beim Drehen ruckeln
        float* glide = pose ? aim : cur;
        for (int a = 0; a < kNumAxes; ++a) glide[a] = from[a] + (to[a] - from[a]) * static_cast<float>(f);
        accelaOn = pose;
        if (pose) {
            double in[kNumAxes], flt[kNumAxes];
            float head[kNumAxes], out[kNumAxes];
            for (int a = 0; a < kNumAxes; ++a) in[a] = aim[a];
            accela.Filter(in, flt, dt);
            for (int a = 0; a < kNumAxes; ++a) head[a] = static_cast<float>(flt[a]);
            MapPose(cfg, head, out);
            // Angehalten: letzter Blick bleibt stehen.  Geradeaus halten: Mitte.
            const bool paused = paused_, zero = zeroHeld_;
            for (int a = 0; a < kNumAxes; ++a) {
                if (zero) cur[a] = 0;
                else if (!paused) cur[a] = out[a] * OutSign(cfg, a);
            }
            std::lock_guard<std::mutex> lock(targetMutex_);
            std::memcpy(accelaPose_, head, sizeof(head));
            std::memcpy(accelaOut_, out, sizeof(out));
        }

        HeadPose send;
        send.valid = true;
        send.yaw = cur[0];
        send.pitch = cur[1];
        send.roll = cur[2];
        send.x = cur[3];
        send.y = cur[4];
        send.z = cur[5];
        dcs_.Write(send, AxisSigns{1, 1, 1, 1, 1, 1});

        if (timer) {
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>(kTick * 1e7);
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, 50);
        } else {
            Sleep(4);
        }
    }
    if (timer) CloseHandle(timer);
    if (lowRes) timeEndPeriod(1);
}

void TrackingEngine::Stop() {
    run_ = false;
    if (thread_.joinable()) thread_.join();
    if (outThread_.joinable()) outThread_.join();
    for (int p = 0; p < kNumCamProps; ++p) {
        CamPropInfo i;
        if (camWasAuto_[p] && cam_.GetControl(p, i)) cam_.SetControl(p, i.value, true);
        camWasAuto_[p] = false;
    }
    cam_.Close();
    // DCS soll nicht auf dem letzten Blick stehen bleiben: Mitte senden
    HeadPose zero;
    zero.valid = true;
    dcs_.Write(zero, AxisSigns{1, 1, 1, 1, 1, 1});
    dcs_.Close();
}

void TrackingEngine::UpdateSettings(const Settings& s) {
    std::lock_guard<std::mutex> lock(settingsMutex_);
    settings_ = s;
    ++settingsVersion_;
}

LiveState TrackingEngine::Snapshot(bool withImage) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    LiveState s;
    if (withImage) {
        s = state_;
    } else {
        std::vector<uint8_t> keep;
        keep.swap(state_.gray);
        s = state_;
        state_.gray.swap(keep);
    }
    s.paused = paused_;
    s.zeroHeld = zeroHeld_;
    return s;
}

void TrackingEngine::Loop() {
    // Höhere Priorität, damit DCS unter Volllast das Tracking nicht ausbremst.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const double ncpu = static_cast<double>(si.dwNumberOfProcessors);

    PoseEstimator estimator, netEstimator;  // netEstimator: nur für Face + Neural net
    PoseFusion fusion;
    Settings::Custom flt;  // aktive Filterwerte
    Settings cfg;
    int cfgVersion = -1;
    HeadFilter filter;
    PointTracker points;
    PointPose pointPose;

    Frame frame;
    int64_t ts = 0, lastTs = 0;
    int validStreak = 0;
    int frames = 0, found = 0, detRuns = 0, lmRuns = 0;
    double lmSum = 0;
    double t0 = NowSec();
    uint64_t cpu0 = ProcessCpu100ns();
    long lastReads = dcs_.GameReads();
    long lastFtReads = dcs_.FtReads();
    float lastOut[kNumAxes] = {};
    float outVel[kNumAxes] = {};  // Änderung pro Bild, für die Vorhersage
    float lastSent[kNumAxes] = {};
    int lostFrames = 0;
    double lightAvg = -1;
    Light light = Light::kUnknown;
    HeadPose lastCentered;  // für die Zusatz-Ruhe (Zoom, Mitte, Kurve)
    std::array<Landmark, 66> lmPrev{};
    bool lmPrevValid = false;
    // Zeiten statt Bildzahlen, damit 30 und 60 fps gleich wirken
    const double camFps = cam_.Fps() > 1 ? cam_.Fps() : 30.0;
    const int kMaxLostFrames = (std::max)(6, static_cast<int>(std::lround(0.4 * camFps)));  // ~0,4 s
    const int kCenterAfter = (std::max)(10, static_cast<int>(std::lround(0.66 * camFps)));
    const float kVelDecay = static_cast<float>(std::pow(0.6, 30.0 / camFps));

    while (run_) {
        if (settingsVersion_ != cfgVersion) {
            std::lock_guard<std::mutex> lock(settingsMutex_);
            cfg = settings_;
            cfgVersion = settingsVersion_;
            estimator.SetCamera(static_cast<int>(cam_.Width()), static_cast<int>(cam_.Height()), cfg.fov);
            pointPose.SetCamera(cam_.Width() / 2.0 / std::tan(cfg.fov * 3.14159265358979323846 / 360.0),
                                cam_.Width() / 2.0, cam_.Height() / 2.0);
            netEstimator.SetCamera(static_cast<int>(cam_.Width()), static_cast<int>(cam_.Height()), cfg.fov);
            flt = cfg.ActiveFilter();
            // Easy: jeder Regler steuert auch die Ruhe seiner Achsen
            const int steadyPos = cfg.filterMode == 1 ? flt.steady : flt.smoothPos;
            filter.SetParams(SmoothToMinCutoff(flt.smoothRot, true), FilterBeta(flt.reactRot, true),
                             SmoothToMinCutoff(flt.smoothPos, false), FilterBeta(flt.reactPos, false),
                             SteadyToDeadzone(flt.steady, true), SteadyToDeadzone(steadyPos, false));
            filter.SetPrediction(flt.predict / 100.0 * 0.05);
        }

        if (!cam_.ReadFrame(frame, ts)) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            state_.error = cam_.Error();
            break;
        }
        FaceResult r;
        NeuralResult nr;
        PointResult pr;
        if (usePoints_) {
            pr = points.Detect(frame, cfg.pointThreshold);
            r.found = pr.found;
            r.hasLandmarks = false;
            r.landmarkMs = pr.ms;
            r.confidence = pr.found ? 1.0f : 0.0f;
            r.numPoints = pr.n;
            for (int i = 0; i < pr.n; ++i) {
                r.px[i] = pr.x[i];
                r.py[i] = pr.y[i];
            }
            estimator.SkipShape();
        } else if (useBoth_) {
            // beide gleichzeitig rechnen: dauert nur so lange wie der langsamere
            auto net = std::async(std::launch::async, [&] {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
                return neural_.Process(frame);
            });
            r = tracker_.Process(frame);
            nr = net.get();
            r.landmarkMs = (std::max)(r.landmarkMs, nr.ms);
        } else if (useNeural_) {
            nr = neural_.Process(frame);
            r.found = nr.found;
            r.detectorRan = nr.localizerRan;
            r.hasLandmarks = false;
            r.landmarkMs = nr.ms;
            r.confidence = nr.conf;
            r.cropX = nr.boxX;
            r.cropY = nr.boxY;
            r.cropW = nr.boxW;
            r.cropH = nr.boxH;
            estimator.SkipShape();  // keine Gesichtspunkte: nichts zu lernen
        } else {
            r = tracker_.Process(frame);
        }
        // Vorfilter auf den Gesichtspunkten (wie AITrack vor solvePnP): beim Stillhalten wird das
        // Zittern der einzelnen Punkte geglättet, bei Bewegung folgen sie sofort.
        if (r.found && r.hasLandmarks) {
            const float faceSize = (std::max)(1.0f, (std::max)(r.cropW, r.cropH));
            if (!lmPrevValid) {
                lmPrev = r.lm;
                lmPrevValid = true;
            } else {
                float move = 0;
                for (size_t i = 0; i < r.lm.size(); ++i)
                    move += std::hypot(r.lm[i].x - lmPrev[i].x, r.lm[i].y - lmPrev[i].y);
                move /= static_cast<float>(r.lm.size());
                const float t = (flt.steady < 0 ? 0 : (flt.steady > 100 ? 100 : flt.steady)) / 100.0f;
                const float minA = 0.6f - 0.4f * t;               // Anteil des neuen Bildes beim Stillhalten
                float a = minA + (1.0f - minA) * (std::min)(1.0f, move / (0.012f * faceSize));
                // Ist sich das Modell unsicher (schlechtes Licht, Hand im Gesicht, Kopf weit gedreht),
                // stärker glätten: unsichere Punkte zittern am meisten.
                float conf = 0;
                for (const Landmark& l : r.lm) conf += l.conf;
                conf /= static_cast<float>(r.lm.size());
                const float sure = (std::min)(1.0f, (std::max)(0.0f, (conf - 0.35f) / 0.4f));
                a *= 0.55f + 0.45f * sure;
                a = 1.0f - std::pow(1.0f - a, static_cast<float>(30.0 / camFps));  // 60 fps wirkt gleich
                for (size_t i = 0; i < r.lm.size(); ++i) {
                    lmPrev[i].x += (r.lm[i].x - lmPrev[i].x) * a;
                    lmPrev[i].y += (r.lm[i].y - lmPrev[i].y) * a;
                    lmPrev[i].conf = r.lm[i].conf;
                }
                r.lm = lmPrev;
            }
        } else {
            lmPrevValid = false;
        }

        HeadPose raw, centered;
        const double dtRaw = lastTs ? (ts - lastTs) / 1e7 : 1.0 / 30.0;
        lastTs = ts;
        const double dt = dtRaw > 0 && dtRaw < 1.0 ? dtRaw : 1.0 / 30.0;
        if (dcs_.TakeRecenterRequest()) centerRequest_ = true;  // Zentrieren-Taste in DCS
        bool poseOk = false, recentered = false;
        const bool accela = cfg.filterMode == 2;
        const PoseEstimator* shown = &estimator;  // für die Achsen im Bild
        if (useBoth_) {
            HeadPose face, net;
            double conf = 0;
            if (r.found && estimator.Estimate(r.lm, face)) {
                for (const Landmark& l : r.lm) conf += l.conf;
                conf /= static_cast<double>(r.lm.size());
            }
            if (nr.found) netEstimator.FromNeural(nr.q, nr.cx, nr.cy, nr.size, net);
            poseOk = fusion.Fuse(face, conf, net, dt, raw);
            if (!poseOk) {
                r.found = false;
            } else if (!face.valid) {  // nur das Neuralnet sieht den Kopf
                shown = &netEstimator;
                r.found = true;
                r.hasLandmarks = false;
                r.confidence = nr.conf;
                r.cropX = nr.boxX;
                r.cropY = nr.boxY;
                r.cropW = nr.boxW;
                r.cropH = nr.boxH;
            }
        } else if (usePoints_) {
            int led[3] = {};
            poseOk = pointPose.Solve(pr, cfg.pointModel, raw, led);
            r.found = poseOk;  // helle Flecken allein reichen nicht
            if (poseOk) {      // nur die benutzten LEDs anzeigen
                r.numPoints = 3;
                for (int i = 0; i < 3; ++i) {
                    r.px[i] = pr.x[led[i]];
                    r.py[i] = pr.y[led[i]];
                }
            }
        } else if (r.found) {
            poseOk = useNeural_ ? estimator.FromNeural(nr.q, nr.cx, nr.cy, nr.size, raw)
                                  : estimator.Estimate(r.lm, raw);
        }
        if (poseOk) {
            // Nach kurzem Aussetzer läuft der Filter einfach weiter: kein Sprung
            filter.SetCalm(CalmFactors(cfg, flt, lastCentered));
            const HeadPose smooth = filter.Smooth(raw, dt * (lostFrames + 1));
            lostFrames = 0;
            ++validStreak;
            // Erst zentrieren, wenn die Gesichtsform gelernt ist (sonst verschiebt sich die Mitte danach).
            // Schaut man am Anfang nicht zur Kamera, nach 4 s ohne Formlernen weiter.
            if (!estimator.ShapeReady() && validStreak >= 4 * kCenterAfter) estimator.SkipShape();
            if ((!filter.HasCenter() && validStreak >= kCenterAfter && estimator.ShapeReady()) || centerRequest_.exchange(false)) {
                filter.SetCenter(smooth);
                recentered = true;
            }
            // Accela bekommt die ungefilterte Haltung und glättet im Ausgabe-Thread
            centered = filter.Centered(accela ? raw : smooth);
            if (centered.valid) lastCentered = centered;
        } else {
            ++lostFrames;
            if (!r.found && lostFrames > kMaxLostFrames) {
                // Gesicht länger weg: alles neu aufbauen
                estimator.Reset();
                neural_.Reset();
                netEstimator.Reset();
                fusion.ResetOutput();
                pointPose.Reset();
                filter.Reset();
                validStreak = 0;
            }
        }

        // Kurven: Eingang -> Ausgang.
        float out[kNumAxes];
        std::memcpy(out, lastOut, sizeof(out));
        const float in[kNumAxes] = {centered.yaw, centered.pitch, centered.roll, centered.x, centered.y, centered.z};
        if (accela) {
            // Haltung weitergeben; ohne brauchbares Bild bleibt das letzte Ziel stehen
            std::lock_guard<std::mutex> lock(targetMutex_);
            if (centered.valid) {
                if (targetIsPose_ && !recentered) {  // Anzeige: was der Filter gerade ausgibt
                    centered.yaw = accelaPose_[0];
                    centered.pitch = accelaPose_[1];
                    centered.roll = accelaPose_[2];
                    centered.x = accelaPose_[3];
                    centered.y = accelaPose_[4];
                    centered.z = accelaPose_[5];
                    std::memcpy(out, accelaOut_, sizeof(out));
                }
                std::memcpy(target_, in, sizeof(in));
                targetIsPose_ = true;
                if (recentered) accelaReset_ = true;
                ++targetSeq_;
                std::memcpy(lastOut, out, sizeof(out));
            }
            for (float& v : outVel) v = 0;
        } else if (centered.valid) {
            MapPose(cfg, in, out);
            for (int a = 0; a < kNumAxes; ++a) outVel[a] = 0.5f * outVel[a] + 0.5f * (out[a] - lastOut[a]);
            std::memcpy(lastOut, out, sizeof(out));
        } else if (lostFrames <= kMaxLostFrames) {
            // Kurz kein brauchbares Bild (z. B. Kopf weit gedreht): Bewegung vorhersagen und
            // langsam auslaufen lassen, statt hart stehenzubleiben.
            for (int a = 0; a < kNumAxes; ++a) {
                outVel[a] *= kVelDecay;
                out[a] = lastOut[a] + outVel[a];
            }
            std::memcpy(lastOut, out, sizeof(out));
        } else {
            for (float& v : outVel) v = 0;
        }
        // An/Aus (wie opentrack "Toggle"): Blick bleibt an der letzten Stelle stehen.
        // Geradeaus halten: solange gedrückt, Blick nach vorn.
        float send[kNumAxes];
        for (int a = 0; a < kNumAxes; ++a) {
            float v = out[a] * OutSign(cfg, a);
            if (paused_) v = lastSent[a];
            if (zeroHeld_) v = 0.0f;
            send[a] = v;
            if (!paused_ && !zeroHeld_) lastSent[a] = v;
        }
        if (!accela) {
            std::lock_guard<std::mutex> lock(targetMutex_);
            targetIsPose_ = false;
            std::memcpy(target_, send, sizeof(send));
            ++targetSeq_;
        }

        float axes[4][2] = {};
        bool axesOk = raw.valid && !usePoints_;
        if (axesOk) {
            const double pts[4][3] = {{0, 0, 0}, {0.3, 0, 0}, {0, 0.3, 0}, {0, 0, 0.3}};
            for (int i = 0; i < 4 && axesOk; ++i) axesOk = shown->Project(pts[i], axes[i][0], axes[i][1]);
        }

        // Licht auf dem Gesicht beurteilen (bei IR-Punkten soll das Bild dunkel sein)
        if (!usePoints_) {
            const bool sure = r.found && (r.hasLandmarks || r.confidence >= 0.5f);
            const int b = FaceBrightness(frame, sure ? r : FaceResult{});
            if (b >= 0) {
                lightAvg = lightAvg < 0 ? b : lightAvg + (b - lightAvg) * (std::min)(1.0, dt / 0.4);
                light = JudgeLight(lightAvg, light);
                // ohne Gesicht nur melden, wenn das Bild so dunkel ist, dass man keins finden kann
                if (!sure && lightAvg > 45) light = Light::kUnknown;
            }
        }

        ++frames;
        if (r.found) ++found;
        if (r.detectorRan) ++detRuns;
        if (r.landmarkMs > 0) {
            ++lmRuns;
            lmSum += r.landmarkMs;
        }

        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            state_.gray.swap(frame.y);
            state_.w = frame.width;
            state_.h = frame.height;
            state_.face = r;
            state_.raw = raw;
            state_.centered = centered;
            std::memcpy(state_.output, out, sizeof(out));
            state_.axesOk = axesOk;
            state_.light = light;
            state_.lightLevel = static_cast<int>(lightAvg);
            std::memcpy(state_.axes, axes, sizeof(axes));
        }

        const double t = NowSec();
        if (t - t0 >= 1.0) {
            const uint64_t cpu = ProcessCpu100ns();
            const double span = t - t0;
            TrackStats s;
            s.fps = frames / span;
            s.cpuCore = 100.0 * (static_cast<double>(cpu - cpu0) / 1e7) / span;
            s.cpuTotal = s.cpuCore / ncpu;
            s.lmMs = lmRuns ? lmSum / lmRuns : 0;
            s.detRuns = detRuns;
            s.foundPct = frames ? 100.0 * found / frames : 0;
            const long reads = dcs_.GameReads();
            s.gameReadsPerSec = (reads - lastReads) / span;
            s.gameId = dcs_.GameId();
            lastReads = reads;
            const long ftReads = dcs_.FtReads();
            s.ftReadsPerSec = (ftReads - lastFtReads) / span;
            s.ftGameId = dcs_.FtGameId();
            lastFtReads = ftReads;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                state_.stats = s;
            }
            frames = found = detRuns = lmRuns = 0;
            lmSum = 0;
            t0 = t;
            cpu0 = cpu;
        }
    }
}
