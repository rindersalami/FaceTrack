#include <winsock2.h>  // vor windows.h (über tracking.h)
#include "tracking.h"

#include <algorithm>
#include <cmath>

#include <windows.h>

#include <cstdio>
#include <cstring>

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

// Position nach den Kurven: in[] Kopf, out[] Spiel (beide noch ohne Vorzeichen-Umkehr).
// Lehnen folgt Blick: verstärkt die Kurve die Drehung (Kopf 45° -> Blick 180°), wird das Lehnen
// um den Unterschied mitgedreht, so geht "nach vorn lehnen" in die Richtung, in die man im Spiel schaut.
// Ruhig nach hinten: ab 100° Blick nach hinten blendet die Position bis 140° aus (kein Springen).
void ShapePosition(const Settings& cfg, const float in[kNumAxes], float out[kNumAxes]) {
    constexpr double kDeg = 3.14159265358979323846 / 180.0;
    if (cfg.leanFollowsView) {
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
    if (cfg.steadyBack && cfg.axis[0].enabled) {
        const double a = std::fabs(out[0]);
        const double keep = a <= 100.0 ? 1.0 : a >= 140.0 ? 0.0 : 1.0 - (a - 100.0) / 40.0;
        for (int i = 3; i < 6; ++i) out[i] = static_cast<float>(out[i] * keep);
    }
}

}  // namespace

bool TrackingEngine::Start(const Settings& s, std::string& error) {
    Stop();
    {
        std::lock_guard<std::mutex> lock(settingsMutex_);
        settings_ = s;
    }
    useNeural_ = s.tracker == 1;
    usePoints_ = s.tracker == 2;
    if (usePoints_) {
        // braucht kein Modell
    } else if (useNeural_) {
        if (!neural_.Init(ExeDir() + L"\\models\\neuralnet", 2, error)) {
            error = "Neuralnet: " + error;
            return false;
        }
    } else if (!tracker_.Init(ExeDir() + L"\\models", s.model, 1, error)) {
        error = "Models: " + error;
        return false;
    }
    const uint32_t cw = s.camWidth > 0 ? static_cast<uint32_t>(s.camWidth) : 640;
    const uint32_t ch = s.camHeight > 0 ? static_cast<uint32_t>(s.camHeight) : 480;
    if (!cam_.Open(s.device, cw, ch, s.camFps > 0 ? s.camFps : 30)) {
        error = cam_.Error();
        return false;
    }
    static_assert(Settings::kCamProps == kNumCamProps, "Kamera-Einstellungen");
    for (int p = 0; p < kNumCamProps; ++p)  // gespeicherte Bildeinstellungen anwenden
        if (s.camSet[p]) cam_.SetControl(p, s.camValue[p], s.camAuto[p]);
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
    if (s.tracker == 2) std::snprintf(mode, sizeof(mode), "IR points");
    else if (s.tracker == 1) std::snprintf(mode, sizeof(mode), "Neural net");
    else std::snprintf(mode, sizeof(mode), "Face %d", s.model);
    std::snprintf(info, sizeof(info), "%s  %ux%u @ %.0f fps  |  %s",
                  s.device < static_cast<int>(devices.size()) ? ToUtf8(devices[s.device]).c_str() : "?", cam_.Width(),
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
    uint64_t seenSeq = 0;
    double rampStart = NowSec(), rampDur = 1.0 / 30.0, lastTarget = 0, interval = 1.0 / 30.0;

    while (run_) {
        const double now = NowSec();
        {
            std::lock_guard<std::mutex> lock(targetMutex_);
            if (targetSeq_ != seenSeq) {
                seenSeq = targetSeq_;
                if (lastTarget > 0) {
                    const double gap = now - lastTarget;
                    if (gap > 0.005 && gap < 0.2) interval += (gap - interval) * 0.2;
                }
                lastTarget = now;
                std::memcpy(from, cur, sizeof(cur));
                std::memcpy(to, target_, sizeof(to));
                rampStart = now;
                // genau bis zum nächsten erwarteten Kamerabild gleiten
                rampDur = interval < 0.015 ? 0.015 : (interval > 0.08 ? 0.08 : interval);
            }
        }
        double f = (now - rampStart) / rampDur;
        if (f > 1.0) f = 1.0;
        for (int a = 0; a < kNumAxes; ++a) cur[a] = from[a] + (to[a] - from[a]) * static_cast<float>(f);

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

// opentrack "UDP over network": 6 double (x, y, z in cm, yaw, pitch, roll in Grad) an localhost.
// Gesendet wird die geglättete, zentrierte Kopfbewegung ohne unsere Kurven: die macht dann opentrack.
void TrackingEngine::SendUdp(const float in[6], int port) {
    if (udpSock_ == INVALID_SOCKET) {
        WSADATA wd;
        if (!udpWsa_) {
            if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return;
            udpWsa_ = true;
        }
        udpSock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (udpSock_ == INVALID_SOCKET) return;
    }
    // opentrack-Richtungen wie bei TrackIR (gleiche Vorzeichen wie unsere DCS-Ausgabe)
    double d[6] = {in[3] * kBaseSign[3], in[4] * kBaseSign[4], in[5] * kBaseSign[5],
                   in[0] * kBaseSign[0], in[1] * kBaseSign[1], in[2] * kBaseSign[2]};
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(static_cast<u_short>(port));
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sendto(udpSock_, reinterpret_cast<const char*>(d), sizeof(d), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
}

void TrackingEngine::Stop() {
    run_ = false;
    if (thread_.joinable()) thread_.join();
    if (outThread_.joinable()) outThread_.join();
    cam_.Close();
    if (udpSock_ != INVALID_SOCKET) {
        closesocket(udpSock_);
        udpSock_ = INVALID_SOCKET;
    }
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

    PoseEstimator estimator;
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
            {
                int sR = cfg.smoothRot, sP = cfg.smoothPos, rR = cfg.reactRot, rP = cfg.reactPos, st = cfg.steady;
                if (cfg.filterMode == 1) {  // Einfach: ein Regler für alles
                    sR = sP = cfg.simple;
                    rR = rP = 50;
                    st = cfg.simple * 4 / 5;
                }
                filter.SetParams(SmoothToMinCutoff(sR, true), FilterBeta(rR, true), SmoothToMinCutoff(sP, false),
                                 FilterBeta(rP, false), SteadyToDeadzone(st, true), SteadyToDeadzone(st, false));
                filter.SetMode(cfg.filterMode == 2 ? 1 : 0, 0.1 + cfg.accRot * 0.04, 0.02 + cfg.accPos * 0.006,
                               cfg.accDz * 0.01, cfg.accDz * 0.005);
                filter.SetPrediction(cfg.predict / 100.0 * 0.05);
                estimator.SetNeck(cfg.neck / 100.0f);
            }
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
                const float t = (cfg.steady < 0 ? 0 : (cfg.steady > 100 ? 100 : cfg.steady)) / 100.0f;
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
        const bool poseOk = r.found && (usePoints_    ? pointPose.Solve(pr, cfg.pointModel, raw)
                                        : useNeural_ ? estimator.FromNeural(nr.q, nr.cx, nr.cy, nr.size, raw)
                                                     : estimator.Estimate(r.lm, raw));
        if (poseOk) {
            // Nach kurzem Aussetzer läuft der Filter einfach weiter: kein Sprung
            const HeadPose smooth = filter.Smooth(raw, dt * (lostFrames + 1));
            lostFrames = 0;
            ++validStreak;
            // Erst zentrieren, wenn die Gesichtsform gelernt ist (sonst verschiebt sich die Mitte danach).
            // Schaut man am Anfang nicht zur Kamera, nach 4 s ohne Formlernen weiter.
            if (!estimator.ShapeReady() && validStreak >= 4 * kCenterAfter) estimator.SkipShape();
            if (!filter.HasCenter() && validStreak >= kCenterAfter && estimator.ShapeReady()) filter.SetCenter(smooth);
            if (centerRequest_.exchange(false)) filter.SetCenter(smooth);
            centered = filter.Centered(smooth);
        } else {
            ++lostFrames;
            if (!r.found && lostFrames > kMaxLostFrames) {
                // Gesicht länger weg: alles neu aufbauen
                estimator.Reset();
                neural_.Reset();
                pointPose.Reset();
                filter.Reset();
                validStreak = 0;
            }
        }

        // Kurven: Eingang -> Ausgang.
        float out[kNumAxes];
        std::memcpy(out, lastOut, sizeof(out));
        if (centered.valid) {
            const float in[kNumAxes] = {centered.yaw, centered.pitch, centered.roll,
                                        centered.x, centered.y, centered.z};
            if (cfg.udpOut) SendUdp(in, cfg.udpPort);
            for (int a = 0; a < kNumAxes; ++a) {
                const AxisSettings& ax = cfg.axis[a];
                out[a] = ax.enabled ? ax.Map(in[a]) : 0.0f;
            }
            ShapePosition(cfg, in, out);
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
            const float sign = kBaseSign[a] * (cfg.axis[a].invert ? -1.0f : 1.0f);
            float v = out[a] * sign;
            if (paused_) v = lastSent[a];
            if (zeroHeld_) v = 0.0f;
            send[a] = v;
            if (!paused_ && !zeroHeld_) lastSent[a] = v;
        }
        {
            std::lock_guard<std::mutex> lock(targetMutex_);
            std::memcpy(target_, send, sizeof(send));
            ++targetSeq_;
        }

        float axes[4][2] = {};
        bool axesOk = raw.valid && !usePoints_;
        if (axesOk) {
            const double pts[4][3] = {{0, 0, 0}, {0.3, 0, 0}, {0, 0.3, 0}, {0, 0, 0.3}};
            for (int i = 0; i < 4 && axesOk; ++i) axesOk = estimator.Project(pts[i], axes[i][0], axes[i][1]);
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
