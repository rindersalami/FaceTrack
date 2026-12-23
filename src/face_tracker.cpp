#include "face_tracker.h"

#include <windows.h>

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <cmath>
#include <sstream>

namespace {

constexpr int kRes = 224;          // Eingangsgröße beider Modelle
constexpr int kNumLm = 66;         // Anzahl Gesichtspunkte
constexpr int kOutRes = 28;        // Heatmap-Auflösung des Punkte-Modells
constexpr float kOutResF = 27.0f;  // wie OpenSeeFace: out_res
constexpr float kLogitFactor = 16.0f;
constexpr int kDetRes = 56;        // Heatmap-Auflösung des Gesichtsfinders
constexpr float kDetThreshold = 0.6f;
constexpr float kLmThreshold = 0.42f;      // neues Gesicht annehmen (AITrack prüft hier gar nicht)
constexpr float kLmKeepThreshold = 0.42f;  // bekanntes Gesicht weiter verfolgen (z. B. beim Drehen)

// ImageNet-Normalisierung wie in OpenSeeFace: (rgb/255 - mean) / std
constexpr float kMean[3] = {0.485f, 0.456f, 0.406f};
constexpr float kStd[3] = {0.229f, 0.224f, 0.225f};

double NowMs() {
    static LARGE_INTEGER freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return 1000.0 * static_cast<double>(c.QuadPart) / static_cast<double>(freq.QuadPart);
}

inline float Clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

float Logit(float p) {
    p = Clamp(p, 1e-7f, 1.0f - 1e-7f);
    return std::log(p / (1.0f - p)) / kLogitFactor;
}

// Schneidet [x1,x2) x [y1,y2) aus dem NV12-Bild aus, skaliert auf 224x224 (bilinear),
// wandelt in RGB um und schreibt normalisiert als NCHW-Float-Tensor.
void CropToTensor(const Frame& f, float x1, float y1, float x2, float y2, float* out) {
    const int w = static_cast<int>(f.width), h = static_cast<int>(f.height);
    const float sx = (x2 - x1) / kRes, sy = (y2 - y1) / kRes;
    float* outR = out;
    float* outG = out + kRes * kRes;
    float* outB = out + 2 * kRes * kRes;

    float scale[3], offset[3];
    for (int c = 0; c < 3; ++c) {
        scale[c] = 1.0f / (255.0f * kStd[c]);
        offset[c] = -kMean[c] / kStd[c];
    }

    for (int j = 0; j < kRes; ++j) {
        const float fy = Clamp(y1 + (j + 0.5f) * sy - 0.5f, 0.0f, static_cast<float>(h - 1));
        const int y0 = static_cast<int>(fy);
        const int y1i = (std::min)(y0 + 1, h - 1);
        const float ay = fy - y0;
        const uint8_t* row0 = &f.y[static_cast<size_t>(y0) * w];
        const uint8_t* row1 = &f.y[static_cast<size_t>(y1i) * w];
        const int cy = (std::min)(static_cast<int>(fy + 0.5f) / 2, h / 2 - 1);
        const uint8_t* uvRow = &f.uv[static_cast<size_t>(cy) * w];

        for (int i = 0; i < kRes; ++i) {
            const float fx = Clamp(x1 + (i + 0.5f) * sx - 0.5f, 0.0f, static_cast<float>(w - 1));
            const int x0 = static_cast<int>(fx);
            const int x1i = (std::min)(x0 + 1, w - 1);
            const float ax = fx - x0;
            const float top = row0[x0] + (row0[x1i] - row0[x0]) * ax;
            const float bot = row1[x0] + (row1[x1i] - row1[x0]) * ax;
            const float Y = top + (bot - top) * ay;

            const int cx = (std::min)(static_cast<int>(fx + 0.5f) / 2, w / 2 - 1) * 2;
            const float U = static_cast<float>(uvRow[cx]) - 128.0f;
            const float V = static_cast<float>(uvRow[cx + 1]) - 128.0f;
            const float C = 1.164f * (Y - 16.0f);  // BT.601
            const float R = Clamp(C + 1.596f * V, 0.0f, 255.0f);
            const float G = Clamp(C - 0.392f * U - 0.813f * V, 0.0f, 255.0f);
            const float B = Clamp(C + 2.017f * U, 0.0f, 255.0f);

            const int o = j * kRes + i;
            outR[o] = R * scale[0] + offset[0];
            outG[o] = G * scale[1] + offset[1];
            outB[o] = B * scale[2] + offset[2];
        }
    }
}

std::string ShapeStr(const std::vector<int64_t>& s) {
    std::ostringstream o;
    o << "[";
    for (size_t i = 0; i < s.size(); ++i) o << (i ? "," : "") << s[i];
    o << "]";
    return o.str();
}

}  // namespace

struct FaceTracker::Impl {
    Ort::Env env{ORT_LOGGING_LEVEL_WARNING, "facetracker"};
    Ort::SessionOptions opts;
    std::unique_ptr<Ort::Session> det, lm;
    std::vector<std::string> detIn, detOut, lmIn, lmOut;
    Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

    static void Names(Ort::Session& s, std::vector<std::string>& in, std::vector<std::string>& out,
                      std::ostringstream& info, const char* label) {
        Ort::AllocatorWithDefaultOptions alloc;
        info << label << ":\n";
        for (size_t i = 0; i < s.GetInputCount(); ++i) {
            in.emplace_back(s.GetInputNameAllocated(i, alloc).get());
            info << "  Eingang " << in.back() << " "
                 << ShapeStr(s.GetInputTypeInfo(i).GetTensorTypeAndShapeInfo().GetShape()) << "\n";
        }
        for (size_t i = 0; i < s.GetOutputCount(); ++i) {
            out.emplace_back(s.GetOutputNameAllocated(i, alloc).get());
            info << "  Ausgang " << out.back() << " "
                 << ShapeStr(s.GetOutputTypeInfo(i).GetTensorTypeAndShapeInfo().GetShape()) << "\n";
        }
    }

    std::vector<Ort::Value> Run(Ort::Session& s, const std::vector<std::string>& in,
                                const std::vector<std::string>& out, std::vector<float>& data) {
        const int64_t shape[4] = {1, 3, kRes, kRes};
        Ort::Value t = Ort::Value::CreateTensor<float>(mem, data.data(), data.size(), shape, 4);
        std::vector<const char*> inN, outN;
        for (auto& n : in) inN.push_back(n.c_str());
        for (auto& n : out) outN.push_back(n.c_str());
        return s.Run(Ort::RunOptions{nullptr}, inN.data(), &t, 1, outN.data(), outN.size());
    }
};

FaceTracker::FaceTracker() = default;
FaceTracker::~FaceTracker() = default;

bool FaceTracker::Init(const std::wstring& modelDir, int landmarkModel, int threads, std::string& error) {
    try {
        impl_ = std::make_unique<Impl>();
        auto& o = impl_->opts;
        o.SetIntraOpNumThreads(threads);
        o.SetInterOpNumThreads(1);
        o.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        o.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        // Kein "Spinning": Threads warten schlafend statt CPU zu verbrennen.
        o.AddConfigEntry("session.intra_op.allow_spinning", "0");
        o.AddConfigEntry("session.inter_op.allow_spinning", "0");

        const std::wstring detPath = modelDir + L"\\mnv3_detection_opt.onnx";
        const std::wstring lmPath = modelDir + L"\\lm_model" + std::to_wstring(landmarkModel) + L"_opt.onnx";
        impl_->det = std::make_unique<Ort::Session>(impl_->env, detPath.c_str(), o);
        impl_->lm = std::make_unique<Ort::Session>(impl_->env, lmPath.c_str(), o);

        std::ostringstream info;
        Impl::Names(*impl_->det, impl_->detIn, impl_->detOut, info, "Gesichtsfinder");
        Impl::Names(*impl_->lm, impl_->lmIn, impl_->lmOut, info, "Punkte-Modell");
        modelInfo = info.str();
        if (impl_->detIn.size() != 1 || impl_->lmIn.size() != 1 || impl_->detOut.empty() || impl_->lmOut.empty()) {
            error = "Unexpected model layout";
            return false;
        }
    } catch (const Ort::Exception& e) {
        error = std::string("ONNX Runtime: ") + e.what();
        return false;
    }
    input_.assign(static_cast<size_t>(3) * kRes * kRes, 0.0f);
    haveFace_ = false;
    return true;
}

bool FaceTracker::Detect(const Frame& f, float& x, float& y, float& w, float& h, float& ms) {
    const double t0 = NowMs();
    CropToTensor(f, 0, 0, static_cast<float>(f.width), static_cast<float>(f.height), input_.data());
    auto outs = impl_->Run(*impl_->det, impl_->detIn, impl_->detOut, input_);
    ms = static_cast<float>(NowMs() - t0);

    const size_t n = outs[0].GetTensorTypeAndShapeInfo().GetElementCount();
    if (n < static_cast<size_t>(2) * kDetRes * kDetRes) return false;
    const float* p = outs[0].GetTensorData<float>();
    const float* conf = p;                        // Kanal 0: Gesicht ja/nein
    const float* radius = p + kDetRes * kDetRes;  // Kanal 1: halbe Größe

    // Nur ein Gesicht nötig: das globale Maximum ist immer auch ein lokales Maximum.
    int best = 0;
    for (int i = 1; i < kDetRes * kDetRes; ++i) {
        if (conf[i] > conf[best]) best = i;
    }
    if (conf[best] < kDetThreshold) return false;
    const float cy = 4.0f * (best / kDetRes);
    const float cx = 4.0f * (best % kDetRes);
    const float r = radius[best] * 112.0f;
    const float sx = static_cast<float>(f.width) / kRes, sy = static_cast<float>(f.height) / kRes;
    x = (cx - r) * sx;
    y = (cy - r) * sy;
    w = 2 * r * sx;
    h = 2 * r * sy;
    return w > 4 && h > 4;
}

bool FaceTracker::Landmarks(const Frame& f, float bx, float by, float bw, float bh, float threshold,
                            FaceResult& r) {
    const double t0 = NowMs();
    // Rand wie OpenSeeFace: 10 % links/rechts, 12,5 % oben/unten
    const float W = static_cast<float>(f.width), H = static_cast<float>(f.height);
    const float x1 = Clamp(bx - bw * 0.1f, 0, W), y1 = Clamp(by - bh * 0.125f, 0, H);
    const float x2 = Clamp(bx + bw * 1.1f, 0, W), y2 = Clamp(by + bh * 1.125f, 0, H);
    if (x2 - x1 < 4 || y2 - y1 < 4) return false;
    r.cropX = x1;
    r.cropY = y1;
    r.cropW = x2 - x1;
    r.cropH = y2 - y1;

    CropToTensor(f, x1, y1, x2, y2, input_.data());
    auto outs = impl_->Run(*impl_->lm, impl_->lmIn, impl_->lmOut, input_);

    constexpr int cells = kOutRes * kOutRes;
    const size_t n = outs[0].GetTensorTypeAndShapeInfo().GetElementCount();
    if (n < static_cast<size_t>(3) * kNumLm * cells) return false;
    const float* heat = outs[0].GetTensorData<float>();
    const float* offRow = heat + kNumLm * cells;      // Kanäle 66..131
    const float* offCol = heat + 2 * kNumLm * cells;  // Kanäle 132..197

    const float res = kRes - 1.0f;
    const float scaleX = (x2 - x1) / kRes, scaleY = (y2 - y1) / kRes;
    float confSum = 0;
    for (int k = 0; k < kNumLm; ++k) {
        const float* hk = heat + k * cells;
        int m = 0;
        for (int i = 1; i < cells; ++i) {
            if (hk[i] > hk[m]) m = i;
        }
        const int row = m / kOutRes, col = m % kOutRes;
        const float oRow = res * Logit(offRow[k * cells + m]);
        const float oCol = res * Logit(offCol[k * cells + m]);
        Landmark& l = r.lm[k];
        l.y = y1 + scaleY * (res * row / kOutResF + oRow);
        l.x = x1 + scaleX * (res * col / kOutResF + oCol);
        l.conf = hk[m];
        if (!std::isfinite(l.x) || !std::isfinite(l.y)) l = Landmark{};
        confSum += l.conf;
    }
    r.confidence = confSum / kNumLm;
    r.landmarkMs = static_cast<float>(NowMs() - t0);
    return r.confidence >= threshold;
}

FaceResult FaceTracker::Process(const Frame& f) {
    FaceResult r;
    if (!impl_ || f.width == 0 || f.y.empty() || f.uv.empty()) return r;
    try {
        const bool tracking = haveFace_;
        if (haveFace_ && Landmarks(f, boxX_, boxY_, boxW_, boxH_, kLmKeepThreshold, r)) {
            r.found = true;
        } else {
            // Gesicht verloren oder noch nie gefunden: Gesichtsfinder laufen lassen.
            haveFace_ = false;
            float x, y, w, h;
            r.detectorRan = true;
            if (Detect(f, x, y, w, h, r.detectMs) && Landmarks(f, x, y, w, h, kLmThreshold, r)) {
                r.found = true;
            }
        }
        if (!tracking) velX_ = velY_ = 0;
    } catch (const Ort::Exception&) {
        r.found = false;
    }

    if (r.found) {
        // Rahmen um die Punkte: Grundlage für den Ausschnitt im nächsten Bild.
        float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
        for (const auto& l : r.lm) {
            minX = (std::min)(minX, l.x);
            minY = (std::min)(minY, l.y);
            maxX = (std::max)(maxX, l.x);
            maxY = (std::max)(maxY, l.y);
        }
        const float cx = (minX + maxX) * 0.5f, cy = (minY + maxY) * 0.5f;
        // Bewegung schätzen und den Ausschnitt dorthin legen, wo das Gesicht im nächsten Bild sein wird
        if (haveFace_) {
            velX_ = 0.5f * velX_ + 0.5f * (cx - lastCx_);
            velY_ = 0.5f * velY_ + 0.5f * (cy - lastCy_);
        }
        lastCx_ = cx;
        lastCy_ = cy;
        // Quadratisch: beim Drehen wird das Gesicht schmal, der Ausschnitt soll trotzdem den ganzen Kopf fassen
        const float bw = maxX - minX, bh = maxY - minY;
        const float side = (std::max)(bw, bh);
        const float speed = std::sqrt(velX_ * velX_ + velY_ * velY_);
        const float grow = 1.0f + (std::min)(speed / (side + 1.0f), 0.3f);  // schnell: etwas größer
        const float s = side * grow;
        boxX_ = cx + velX_ - s * 0.5f;
        boxY_ = cy + velY_ - s * 0.5f;
        boxW_ = s;
        boxH_ = s;
        haveFace_ = bw > 4 && bh > 4;
    } else {
        haveFace_ = false;
    }
    return r;
}
