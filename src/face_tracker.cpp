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
constexpr int kDetRes = 114;       // Eingang des Gesichtsfinders
constexpr float kDetScore = 0.8f;  // ab hier ist es ein Gesicht
constexpr float kDetKeep = 0.4f;   // dasselbe Gesicht wie im letzten Bild: hier reicht weniger
constexpr float kDetOverlap = 0.5f;
constexpr float kLmKeep = 0.6f;    // ohne Gesichtsfinder: so sicher müssen Brauen, Nase und Augen sein (Kinn und Mund sind beim Blick nach unten verdeckt)
constexpr int kNose = 30;          // Nasenspitze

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

// Schneidet [x1,x2) x [y1,y2) aus dem NV12-Bild aus, skaliert auf res x res (bilinear) und schreibt es als
// NCHW-Float-Tensor. raw = false: RGB, normalisiert (Punkte-Modell). raw = true: BGR 0..255 (Gesichtsfinder).
void CropToTensor(const Frame& f, float x1, float y1, float x2, float y2, int res, bool raw, float* out) {
    const int w = static_cast<int>(f.width), h = static_cast<int>(f.height);
    const float sx = (x2 - x1) / res, sy = (y2 - y1) / res;
    float* outR = raw ? out + 2 * res * res : out;
    float* outG = out + res * res;
    float* outB = raw ? out : out + 2 * res * res;

    float scale[3], offset[3];
    for (int c = 0; c < 3; ++c) {
        scale[c] = raw ? 1.0f : 1.0f / (255.0f * kStd[c]);
        offset[c] = raw ? 0.0f : -kMean[c] / kStd[c];
    }

    for (int j = 0; j < res; ++j) {
        const float fy = Clamp(y1 + (j + 0.5f) * sy - 0.5f, 0.0f, static_cast<float>(h - 1));
        const int y0 = static_cast<int>(fy);
        const int y1i = (std::min)(y0 + 1, h - 1);
        const float ay = fy - y0;
        const uint8_t* row0 = &f.y[static_cast<size_t>(y0) * w];
        const uint8_t* row1 = &f.y[static_cast<size_t>(y1i) * w];
        const int cy = (std::min)(static_cast<int>(fy + 0.5f) / 2, h / 2 - 1);
        const uint8_t* uvRow = &f.uv[static_cast<size_t>(cy) * w];

        for (int i = 0; i < res; ++i) {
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

            const int o = j * res + i;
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
                                const std::vector<std::string>& out, std::vector<float>& data, int res) {
        const int64_t shape[4] = {1, 3, res, res};
        Ort::Value t = Ort::Value::CreateTensor<float>(mem, data.data(), static_cast<size_t>(3) * res * res, shape, 4);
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

        const std::wstring detPath = modelDir + L"\\face_detection.onnx";
        const std::wstring lmPath = modelDir + L"\\lm_model" + std::to_wstring(landmarkModel) + L"_opt.onnx";
        impl_->det = std::make_unique<Ort::Session>(impl_->env, detPath.c_str(), o);
        impl_->lm = std::make_unique<Ort::Session>(impl_->env, lmPath.c_str(), o);

        std::ostringstream info;
        Impl::Names(*impl_->det, impl_->detIn, impl_->detOut, info, "Gesichtsfinder");
        Impl::Names(*impl_->lm, impl_->lmIn, impl_->lmOut, info, "Punkte-Modell");
        modelInfo = info.str();
        if (impl_->detIn.size() != 1 || impl_->lmIn.size() != 1 || impl_->detOut.size() != 3 || impl_->lmOut.empty()) {
            error = "Unexpected model layout";
            return false;
        }
    } catch (const Ort::Exception& e) {
        error = std::string("ONNX Runtime: ") + e.what();
        return false;
    }
    input_.assign(static_cast<size_t>(3) * kRes * kRes, 0.0f);
    impl_->detOut = {"loc", "conf", "iou"};  // feste Reihenfolge
    return true;
}

// Gesichtsfinder (YuNet) auf dem ganzen Bild. Auswertung wie FaceDetectorYN in OpenCV.
bool FaceTracker::Detect(const Frame& f, float& x, float& y, float& w, float& h, float& ms) {
    const double t0 = NowMs();
    const float W = static_cast<float>(f.width), H = static_cast<float>(f.height);
    CropToTensor(f, 0, 0, W, H, kDetRes, true, input_.data());
    auto outs = impl_->Run(*impl_->det, impl_->detIn, impl_->detOut, input_, kDetRes);
    ms = static_cast<float>(NowMs() - t0);

    struct Box {
        float x, y, w, h, score;
    };
    std::vector<Box> boxes;
    const float *loc = outs[0].GetTensorData<float>(), *conf = outs[1].GetTensorData<float>(),
                *iou = outs[2].GetTensorData<float>();
    const size_t n = outs[2].GetTensorTypeAndShapeInfo().GetElementCount();
    static const std::vector<float> kSizes[4] = {{10, 16, 24}, {32, 48}, {64, 96}, {128, 192, 256}};
    size_t i = 0;
    int map = (kDetRes + 1) / 2 / 2;
    for (int m = 0, step = 8; m < 4; ++m, step *= 2) {
        map /= 2;
        for (int r = 0; r < map; ++r)
            for (int c = 0; c < map; ++c)
                for (const float s : kSizes[m]) {
                    if (i >= n) return false;
                    const float score = std::sqrt(conf[2 * i + 1] * Clamp(iou[i], 0, 1));
                    if (score >= (tracking_ ? kDetKeep : kDetScore)) {
                        const float* l = loc + 14 * i;
                        const float bw = s * std::exp(l[2] * 0.1f), bh = s * std::exp(l[3] * 0.2f);
                        boxes.push_back({(c + 0.5f) * step + l[0] * 0.1f * s - bw / 2,
                                         (r + 0.5f) * step + l[1] * 0.1f * s - bh / 2, bw, bh, score});
                    }
                    ++i;
                }
    }
    if (tracking_) {
        // schwache Treffer nur dort, wo das Gesicht eben noch war und ähnlich groß
        const float nx = noseX_ * kDetRes / W, ny = noseY_ * kDetRes / H, lw = boxW_ * kDetRes / W, lh = boxH_ * kDetRes / H;
        boxes.erase(std::remove_if(boxes.begin(), boxes.end(), [&](const Box& b) {
            return b.score < kDetScore && !(nx > b.x && nx < b.x + b.w && ny > b.y && ny < b.y + b.h && b.w > lw * 0.6f &&
                                            b.w < lw * 1.6f && b.h > lh * 0.5f && b.h < lh * 1.6f);
        }), boxes.end());
    }
    if (boxes.empty()) return false;
    // Pro Gesicht nur der beste Rahmen; bei mehreren Gesichtern das, das am nächsten zur Bildmitte ist
    std::sort(boxes.begin(), boxes.end(), [](const Box& a, const Box& b) { return a.score > b.score; });
    std::vector<Box> keep;
    for (const Box& b : boxes) {
        const bool same = std::any_of(keep.begin(), keep.end(), [&](const Box& k) {
            const float iw = (std::min)(b.x + b.w, k.x + k.w) - (std::max)(b.x, k.x);
            const float ih = (std::min)(b.y + b.h, k.y + k.h) - (std::max)(b.y, k.y);
            const float in = (std::max)(0.0f, iw) * (std::max)(0.0f, ih);
            return in > kDetOverlap * (b.w * b.h + k.w * k.h - in);
        });
        if (!same) keep.push_back(b);
    }
    auto Off = [](const Box& b) { return std::hypot(b.x + b.w / 2 - kDetRes / 2.0f, b.y + b.h / 2 - kDetRes / 2.0f); };
    const Box& b = *std::min_element(keep.begin(), keep.end(), [&](const Box& p, const Box& q) { return Off(p) < Off(q); });
    x = b.x * W / kDetRes;
    y = b.y * H / kDetRes;
    w = b.w * W / kDetRes;
    h = b.h * H / kDetRes;
    return w > 4 && h > 4;
}

bool FaceTracker::Landmarks(const Frame& f, float bx, float by, float bw, float bh, FaceResult& r) {
    const double t0 = NowMs();
    // Rand 10 % auf allen Seiten, ganze Pixel
    const float W = static_cast<float>(f.width), H = static_cast<float>(f.height);
    const float x1 = Clamp(std::trunc(bx - bw * 0.1f), 0, W), y1 = Clamp(std::trunc(by - bh * 0.1f), 0, H);
    const float x2 = Clamp(std::trunc(bx + bw * 1.1f), 0, W), y2 = Clamp(std::trunc(by + bh * 1.1f), 0, H);
    if (x2 - x1 < 4 || y2 - y1 < 4) return false;
    r.cropX = x1;
    r.cropY = y1;
    r.cropW = x2 - x1;
    r.cropH = y2 - y1;

    CropToTensor(f, x1, y1, x2, y2, kRes, false, input_.data());
    auto outs = impl_->Run(*impl_->lm, impl_->lmIn, impl_->lmOut, input_, kRes);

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
        const float oRow = std::floor(res * Logit(offRow[k * cells + m]) + 0.1f);
        const float oCol = std::floor(res * Logit(offCol[k * cells + m]) + 0.1f);
        Landmark& l = r.lm[k];
        l.y = y1 + scaleY * (res * row / kOutResF + oRow);
        l.x = x1 + scaleX * (res * col / kOutResF + oCol);
        l.conf = hk[m];
        if (!std::isfinite(l.x) || !std::isfinite(l.y)) l = Landmark{};
        confSum += l.conf;
    }
    r.confidence = confSum / kNumLm;
    r.landmarkMs = static_cast<float>(NowMs() - t0);
    return true;
}

FaceResult FaceTracker::Process(const Frame& f) {
    FaceResult r;
    if (!impl_ || f.width == 0 || f.y.empty() || f.uv.empty()) return r;
    try {
        float x, y, w, h;
        r.detectorRan = true;
        const bool seen = Detect(f, x, y, w, h, r.detectMs);
        if (!seen && tracking_) {
            x = noseX_ + boxDx_;
            y = noseY_ + boxDy_;
            w = boxW_;
            h = boxH_;
        }
        r.found = (seen || tracking_) && Landmarks(f, x, y, w, h, r);
        if (r.found && !seen) {
            float upper = 0;
            for (int k = 17; k < 48; ++k) upper += r.lm[k].conf / 31;
            const float jump = std::hypot(r.lm[kNose].x - noseX_, r.lm[kNose].y - noseY_);
            r.found = upper >= kLmKeep && jump < 0.4f * boxW_;
        }
        tracking_ = r.found;
        if (r.found) {
            noseX_ = r.lm[kNose].x;
            noseY_ = r.lm[kNose].y;
            if (seen) {
                boxW_ = w;
                boxH_ = h;
                boxDx_ = x - noseX_;
                boxDy_ = y - noseY_;
            }
        }
    } catch (const Ort::Exception&) {
        r.found = tracking_ = false;
    }
    return r;
}
