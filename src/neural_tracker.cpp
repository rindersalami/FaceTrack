#include "neural_tracker.h"

#include <windows.h>

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <sstream>

namespace {

constexpr int kLocW = 288, kLocH = 224;  // Eingang des Kopffinders

double NowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

// Bilinear mit Randwiederholung (wie cv::getRectSubPix)
inline float At(const uint8_t* g, int w, int h, float x, float y) {
    x = (std::min)((std::max)(x, 0.0f), static_cast<float>(w - 1));
    y = (std::min)((std::max)(y, 0.0f), static_cast<float>(h - 1));
    const int x0 = static_cast<int>(x), y0 = static_cast<int>(y);
    const int x1 = (std::min)(x0 + 1, w - 1), y1 = (std::min)(y0 + 1, h - 1);
    const float fx = x - x0, fy = y - y0;
    const float a = g[y0 * w + x0] + (g[y0 * w + x1] - g[y0 * w + x0]) * fx;
    const float b = g[y1 * w + x0] + (g[y1 * w + x1] - g[y1 * w + x0]) * fx;
    return a + (b - a) * fy;
}

// Ausschnitt (sx, sy, sw, sh) auf outW x outH bringen. Beim Verkleinern wird über die
// Fläche gemittelt (wie INTER_AREA), sonst bilinear. Ergebnis 0..255.
void Sample(const Frame& f, float sx, float sy, float sw, float sh, int outW, int outH, std::vector<float>& out) {
    out.resize(static_cast<size_t>(outW) * outH);
    const int w = static_cast<int>(f.width), h = static_cast<int>(f.height);
    const uint8_t* g = f.y.data();
    const float stepX = sw / outW, stepY = sh / outH;
    const int kx = (std::max)(1, static_cast<int>(std::ceil(stepX - 1e-3f)));
    const int ky = (std::max)(1, static_cast<int>(std::ceil(stepY - 1e-3f)));
    const float inv = 1.0f / (kx * ky);
    for (int j = 0; j < outH; ++j) {
        for (int i = 0; i < outW; ++i) {
            float s = 0;
            for (int b = 0; b < ky; ++b) {
                const float y = sy + (j + (b + 0.5f) / ky) * stepY - 0.5f;
                for (int a = 0; a < kx; ++a) s += At(g, w, h, sx + (i + (a + 0.5f) / kx) * stepX - 0.5f, y);
            }
            out[static_cast<size_t>(j) * outW + i] = s * inv;
        }
    }
}

float Sigmoid(float x) { return 1.0f / (1.0f + std::exp(-x)); }

float IoU(float ax, float ay, float aw, float ah, float bx, float by, float bw, float bh) {
    const float x0 = (std::max)(ax, bx), y0 = (std::max)(ay, by);
    const float x1 = (std::min)(ax + aw, bx + bw), y1 = (std::min)(ay + ah, by + bh);
    const float in = (std::max)(0.0f, x1 - x0) * (std::max)(0.0f, y1 - y0);
    const float un = aw * ah + bw * bh - in;
    return un > 0 ? in / un : 0;
}

std::string ShapeStr(const std::vector<int64_t>& s) {
    std::ostringstream o;
    o << "[";
    for (size_t i = 0; i < s.size(); ++i) o << (i ? "," : "") << s[i];
    o << "]";
    return o.str();
}

}  // namespace

struct NeuralTracker::Impl {
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "facetrack-neuralnet"};
    Ort::SessionOptions opts;
    std::unique_ptr<Ort::Session> loc, pose;
    std::string locIn = "x", poseIn;
    std::vector<std::string> poseOut;
    int poseW = 129, poseH = 129;
    int64_t version = 1;
    // Index der bekannten Ausgänge in poseOut (-1 = fehlt)
    int iPosSize = -1, iQuat = -1, iBox = -1, iRotStd = -1, iRotTril = -1, iPosStd = -1, iPosTril = -1;
    Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
};

NeuralTracker::NeuralTracker() = default;
NeuralTracker::~NeuralTracker() = default;

std::wstring NeuralTracker::PoseFile(const std::wstring& dir, bool smallModel) {
    // bevorzugt das große 0.5er Modell, sonst irgendein head-pose*.onnx
    const wchar_t* pref[] = {L"head-pose-0.5-big.onnx", L"head-pose-0.5-small.onnx", L"head-pose-0.2-big.onnx",
                             L"head-pose-0.2-small.onnx"};
    if (smallModel) {
        std::swap(pref[0], pref[1]);
        std::swap(pref[2], pref[3]);
    }
    for (const wchar_t* n : pref) {
        const std::wstring p = dir + L"\\" + n;
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\head-pose*.onnx").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return L"";
    FindClose(h);
    return dir + L"\\" + fd.cFileName;
}

bool NeuralTracker::Installed(const std::wstring& dir) {
    return GetFileAttributesW((dir + L"\\head-localizer.onnx").c_str()) != INVALID_FILE_ATTRIBUTES &&
           !PoseFile(dir).empty();
}

bool NeuralTracker::Init(const std::wstring& dir, int threads, bool smallModel, std::string& error) {
    impl_.reset();
    Reset();
    if (!Installed(dir)) {
        error = "neuralnet models missing (models\\neuralnet)";
        return false;
    }
    try {
        auto im = std::make_unique<Impl>();
        auto& o = im->opts;
        o.SetIntraOpNumThreads(threads);
        o.SetInterOpNumThreads(1);
        o.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        o.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        o.AddConfigEntry("session.intra_op.allow_spinning", "0");
        o.AddConfigEntry("session.inter_op.allow_spinning", "0");
        o.AddConfigEntry("session.set_denormal_as_zero", "1");
        const std::wstring locPath = dir + L"\\head-localizer.onnx";
        const std::wstring posePath = PoseFile(dir, smallModel);
        im->loc = std::make_unique<Ort::Session>(im->env, locPath.c_str(), o);
        im->pose = std::make_unique<Ort::Session>(im->env, posePath.c_str(), o);

        Ort::AllocatorWithDefaultOptions alloc;
        std::ostringstream info;
        info << "Kopffinder: Eingang " << im->loc->GetInputNameAllocated(0, alloc).get() << " "
             << ShapeStr(im->loc->GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape()) << "\n";
        im->locIn = im->loc->GetInputNameAllocated(0, alloc).get();

        im->poseIn = im->pose->GetInputNameAllocated(0, alloc).get();
        const auto shp = im->pose->GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
        if (shp.size() == 4 && shp[2] > 0 && shp[3] > 0) {
            im->poseH = static_cast<int>(shp[2]);
            im->poseW = static_cast<int>(shp[3]);
        }
        try {
            im->version = im->pose->GetModelMetadata().GetVersion();
        } catch (...) {
            im->version = 1;
        }
        if (im->version <= 0 || im->version > 4) im->version = 1;
        info << "Pose-Netz (Version " << im->version << "): Eingang " << im->poseIn << " " << ShapeStr(shp) << "\n";
        for (size_t i = 0; i < im->pose->GetOutputCount(); ++i) {
            const std::string n = im->pose->GetOutputNameAllocated(i, alloc).get();
            info << "  Ausgang " << n << " " << ShapeStr(im->pose->GetOutputTypeInfo(i).GetTensorTypeAndShapeInfo().GetShape())
                 << "\n";
            const int k = static_cast<int>(im->poseOut.size());
            if (n == "pos_size") im->iPosSize = k;
            else if (n == "quat") im->iQuat = k;
            else if (n == "box") im->iBox = k;
            else if (n == "rotaxis_std") im->iRotStd = k;
            else if (n == "rotaxis_scales_tril") im->iRotTril = k;
            else if (n == "pos_size_std" || n == "pos_size_scales") im->iPosStd = k;
            else if (n == "pos_size_scales_tril") im->iPosTril = k;
            else continue;
            im->poseOut.push_back(n);
        }
        if (im->iPosSize < 0 || im->iQuat < 0 || im->iBox < 0) {
            error = "neuralnet pose model has unexpected outputs";
            return false;
        }
        modelInfo = info.str();
        impl_ = std::move(im);
        return true;
    } catch (const Ort::Exception& e) {
        error = e.what();
        return false;
    }
}

bool NeuralTracker::Localize(const Frame& f, Rect& r, float& p) {
    // Wie opentrack: auf 4:3 zuschneiden (mittig), dann auf 288 x 224 strecken
    const float W = static_cast<float>(f.width), H = static_cast<float>(f.height);
    float cw = W, ch = H;
    if (W * 3 > H * 4) cw = H * 4 / 3;
    else ch = W * 3 / 4;
    const float ox = (W - cw) / 2, oy = (H - ch) / 2;
    Sample(f, ox, oy, cw, ch, kLocW, kLocH, locIn_);
    for (float& v : locIn_) v = v / 255.0f - 0.5f;
    const int64_t shape[4] = {1, 1, kLocH, kLocW};
    Ort::Value t = Ort::Value::CreateTensor<float>(impl_->mem, locIn_.data(), locIn_.size(), shape, 4);
    const char* in[] = {impl_->locIn.c_str()};
    const char* out[] = {"logit_box"};
    auto res = impl_->loc->Run(Ort::RunOptions{nullptr}, in, &t, 1, out, 1);
    const float* v = res[0].GetTensorData<float>();
    p = Sigmoid(v[0]);
    auto un = [](float x) { return 0.5f * (x + 1.0f); };
    const float x0 = ox + un(v[1]) * cw, y0 = oy + un(v[2]) * ch;
    const float x1 = ox + un(v[3]) * cw, y1 = oy + un(v[4]) * ch;
    r = {x0, y0, x1 - x0, y1 - y0};
    const float minSize = 16.0f * cw / 320.0f;  // opentrack: 16 px auf der kleinsten Stufe
    if (r.w < minSize && r.h < minSize) p = 0;
    return true;
}

bool NeuralTracker::Pose(const Frame& f, const Rect& roi, NeuralResult& o, Rect& next) {
    Impl& im = *impl_;
    const float patch = (std::max)(roi.w, roi.h);
    if (patch < 2) return false;
    float pcx = roi.x + 0.5f * roi.w, pcy = roi.y + 0.5f * roi.h;
    pcx = (std::min)((std::max)(pcx, 0.0f), static_cast<float>(f.width));
    pcy = (std::min)((std::max)(pcy, 0.0f), static_cast<float>(f.height));
    Sample(f, pcx - patch / 2, pcy - patch / 2, patch, patch, im.poseW, im.poseH, poseIn_);

    // Helligkeit angleichen wie opentrack: 90-%-Wert des Ausschnitts
    int hist[256] = {};
    for (float v : poseIn_) ++hist[(std::min)(255, (std::max)(0, static_cast<int>(v)))];
    const int target = static_cast<int>(poseIn_.size() * 0.9);
    int acc = 0, b = 255;
    for (int i = 0; i < 256; ++i) {
        acc += hist[i];
        if (acc >= target) {
            b = i;
            break;
        }
    }
    const float alpha = b < 127 ? 0.9f * 0.5f / static_cast<float>((std::max)(5, b)) : 1.0f / 255.0f;
    for (float& v : poseIn_) v = v * alpha - 0.5f;

    const int64_t shape[4] = {1, 1, im.poseH, im.poseW};
    Ort::Value t = Ort::Value::CreateTensor<float>(im.mem, poseIn_.data(), poseIn_.size(), shape, 4);
    const char* in[] = {im.poseIn.c_str()};
    std::vector<const char*> outN;
    for (auto& n : im.poseOut) outN.push_back(n.c_str());
    auto res = im.pose->Run(Ort::RunOptions{nullptr}, in, &t, 1, outN.data(), outN.size());

    const float* ps = res[im.iPosSize].GetTensorData<float>();
    const float* q = res[im.iQuat].GetTensorData<float>();
    const float* bx = res[im.iBox].GetTensorData<float>();
    const float half = 0.5f * patch;
    o.cx = pcx + half * ps[0];
    o.cy = pcy + half * ps[1];
    o.size = half * ps[2];
    // Netz: (x, y, z, w)
    float w = q[3], x = q[0], y = q[1], z = q[2];
    if (im.version < 2) {  // alte Modelle rechnen im opentrack-Weltsystem
        const float nx = -z, ny = -y, nz = -x;
        x = nx;
        y = ny;
        z = nz;
    }
    const float n = std::sqrt(w * w + x * x + y * y + z * z);
    if (!(n > 1e-6f)) return false;
    o.q[0] = w / n;
    o.q[1] = x / n;
    o.q[2] = y / n;
    o.q[3] = z / n;
    next = {pcx + half * bx[0], pcy + half * bx[1], half * (bx[2] - bx[0]), half * (bx[3] - bx[1])};
    o.boxX = next.x;
    o.boxY = next.y;
    o.boxW = next.w;
    o.boxH = next.h;

    // Unsicherheit der Drehung (Standardabweichung in Radiant) -> 0..1
    o.conf = 1;
    float sd = -1;
    if (im.iRotStd >= 0) {
        const float* s = res[im.iRotStd].GetTensorData<float>();
        const auto cnt = res[im.iRotStd].GetTensorTypeAndShapeInfo().GetElementCount();
        if (cnt == 9) sd = (std::fabs(s[0]) + std::fabs(s[4]) + std::fabs(s[8])) / 3;
        else if (cnt >= 3) sd = (std::fabs(s[0]) + std::fabs(s[1]) + std::fabs(s[2])) / 3;
    } else if (im.iRotTril >= 0) {
        const float* s = res[im.iRotTril].GetTensorData<float>();
        sd = (std::fabs(s[0]) + std::fabs(s[4]) + std::fabs(s[8])) / 3;
    }
    if (sd >= 0) {
        // ~2° sicher, ab ~10° unsicher
        const float deg = sd * 57.2958f;
        o.conf = (std::min)(1.0f, (std::max)(0.0f, 1.0f - (deg - 2.0f) / 8.0f));
    }
    // Streuung für die Totzone (NeuralPose)
    const int rotOut = im.iRotTril >= 0 ? im.iRotTril : im.iRotStd;
    if (rotOut >= 0 && (im.iPosTril >= 0 || im.iPosStd >= 0) &&
        res[rotOut].GetTensorTypeAndShapeInfo().GetElementCount() == 9) {
        std::copy_n(res[rotOut].GetTensorData<float>(), 9, o.rotTril);
        const float* s = res[im.iPosTril >= 0 ? im.iPosTril : im.iPosStd].GetTensorData<float>();
        for (int i = 0; i < 9; ++i) o.posSizeTril[i] = half * (im.iPosTril >= 0 ? s[i] : i % 4 == 0 ? s[i / 4] : 0.0f);
        o.hasUncertainty = true;
    }
    return true;
}

NeuralResult NeuralTracker::Process(const Frame& f) {
    NeuralResult r;
    if (!impl_ || f.width == 0 || f.y.size() < static_cast<size_t>(f.width) * f.height) return r;
    const double t0 = NowMs();
    try {
        // Kopffinder nur, wenn kein Rahmen da ist oder der verfolgte Rahmen weit vom letzten Fund weg ist
        if (!haveRoi_ || !haveLocRoi_ ||
            IoU(locRoi_.x, locRoi_.y, locRoi_.w, locRoi_.h, roi_.x, roi_.y, roi_.w, roi_.h) < 0.25f) {
            Rect rc;
            float p = 0;
            Localize(f, rc, p);
            r.localizerRan = true;
            if (p > 0.5f) {
                if (haveRoi_ && IoU(rc.x, rc.y, rc.w, rc.h, roi_.x, roi_.y, roi_.w, roi_.h) >= 0.25f) {
                    locRoi_ = rc;
                } else {
                    roi_ = locRoi_ = rc;
                    haveRoi_ = true;
                }
                haveLocRoi_ = true;
            } else if (haveRoi_) {
                // Kopffinder unsicher (z. B. Blick nach unten): dem Pose-Netz vertrauen, nächstes Bild neu suchen
                haveLocRoi_ = false;
            } else {
                Reset();
                r.ms = static_cast<float>(NowMs() - t0);
                return r;
            }
        }
        Rect next;
        if (Pose(f, roi_, r, next)) {
            roi_ = next;
            haveRoi_ = next.w > 0 && next.h > 0;
            r.found = true;
        } else {
            Reset();
        }
    } catch (const Ort::Exception&) {
        Reset();
    }
    r.ms = static_cast<float>(NowMs() - t0);
    return r;
}
