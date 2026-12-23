#include "camera.h"
#include "camera_backend.h"

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <strmif.h>
#include <olectl.h>

#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "oleaut32.lib")

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>

namespace {

constexpr DWORD kStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);

template <class T>
void SafeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

std::string SubtypeName(const GUID& g) {
    if (g == MFVideoFormat_NV12) return "NV12";
    if (g == MFVideoFormat_YUY2) return "YUY2";
    if (g == MFVideoFormat_MJPG) return "MJPG";
    if (g == MFVideoFormat_RGB24) return "RGB24";
    if (g == MFVideoFormat_RGB32) return "RGB32";
    if (g == MFVideoFormat_I420) return "I420";
    if (g == MFVideoFormat_H264) return "H264";
    char s[5] = {};
    std::memcpy(s, &g.Data1, 4);
    for (char& c : s) {
        if (c != 0 && (c < 32 || c > 126)) c = '?';
    }
    return s;
}

HRESULT EnumVideoDevices(IMFActivate*** devices, UINT32* count) {
    IMFAttributes* attr = nullptr;
    HRESULT hr = MFCreateAttributes(&attr, 1);
    if (SUCCEEDED(hr)) {
        hr = attr->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                           MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    }
    if (SUCCEEDED(hr)) hr = MFEnumDeviceSources(attr, devices, count);
    SafeRelease(attr);
    return hr;
}

void FreeDevices(IMFActivate** devs, UINT32 n) {
    for (UINT32 i = 0; i < n; ++i) SafeRelease(devs[i]);
    CoTaskMemFree(devs);
}

}  // namespace

Camera::Camera() = default;
Camera::~Camera() { Close(); }
bool Camera::testDevices = false;

namespace {
enum class Way { kMf, kDShow, kPs3, kNone };
struct Device {
    Way way;
    std::wstring name;
    std::wstring id;      // MF: symbolischer Link, DirectShow: Moniker, PS3: Gerätepfad
    std::string problem;
};

// Gerätepfad ohne die Kategorie am Ende: Media Foundation und DirectShow hängen verschiedene an
std::wstring PathKey(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(towlower(c));
    return s.substr(0, s.find(L"#{"));
}

std::vector<Device> Enumerate() {
    std::vector<Device> out;
    IMFActivate** devs = nullptr;
    UINT32 n = 0;
    if (!Camera::testDevices && SUCCEEDED(EnumVideoDevices(&devs, &n))) {
        for (UINT32 i = 0; i < n; ++i) {
            auto Text = [&](const GUID& key) {
                WCHAR* s = nullptr;
                UINT32 len = 0;
                std::wstring r;
                if (SUCCEEDED(devs[i]->GetAllocatedString(key, &s, &len))) r = s;
                CoTaskMemFree(s);
                return r;
            };
            Device d{Way::kMf, Text(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME),
                     Text(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK), {}};
            if (d.name.empty()) d.name = L"Camera";
            out.push_back(d);
        }
        FreeDevices(devs, n);
    }
    const size_t mf = out.size();
    for (const DShowDevice& s : ListDShow()) {
        bool known = false;  // dieselbe Kamera nicht doppelt zeigen
        for (size_t i = 0; i < mf; ++i)
            known |= s.path.empty() ? out[i].name == s.name : PathKey(out[i].id) == PathKey(s.path);
        if (!known) out.push_back({Way::kDShow, s.name, s.moniker, {}});
    }
    bool eyeListed = false;  // PS3 Eye mit eigenem Kameratreiber (z. B. CL-Eye) steht schon als Webcam da
    for (const Device& d : out) {
        const std::wstring t = PathKey(d.name + L" " + d.id);
        eyeListed |= t.find(L"ps3") != std::wstring::npos || t.find(L"vid_1415&pid_2000") != std::wstring::npos;
    }
    for (const UsbCamera& u : ListUsbCameras())
        if (!(u.otherDriver && eyeListed)) out.push_back({u.path.empty() ? Way::kNone : Way::kPs3, u.name, u.path, u.problem});
    if (Camera::testDevices) out.push_back({Way::kPs3, L"PlayStation Eye (test)", L"test", {}});
    return out;
}
}  // namespace

std::vector<std::wstring> Camera::ListDevices() {
    std::vector<std::wstring> out;
    for (const Device& d : Enumerate()) out.push_back(d.name);
    return out;
}

int Camera::FindDevice(const std::wstring& name, int index) {
    if (name.empty()) return index;
    const auto list = ListDevices();
    if (index >= 0 && index < static_cast<int>(list.size()) && list[index] == name) return index;
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i] == name) return static_cast<int>(i);
    return index;
}

IUnknown* Camera::Controls() const { return ext_ ? ext_->Controls() : source_; }

namespace {
// kCam* -> (Kamerasteuerung?, Eigenschaft)
bool PropTarget(int p, bool& camCtl, long& id) {
    camCtl = false;
    switch (p) {
        case kCamExposure: camCtl = true; id = CameraControl_Exposure; return true;
        case kCamGain: id = VideoProcAmp_Gain; return true;
        case kCamBrightness: id = VideoProcAmp_Brightness; return true;
        case kCamContrast: id = VideoProcAmp_Contrast; return true;
        case kCamGamma: id = VideoProcAmp_Gamma; return true;
        case kCamSharpness: id = VideoProcAmp_Sharpness; return true;
        case kCamBacklight: id = VideoProcAmp_BacklightCompensation; return true;
        case kCamPowerLine: id = 13; return true;  // KSPROPERTY_VIDEOPROCAMP_POWERLINE_FREQUENCY
    }
    return false;
}
}  // namespace

bool Camera::GetControl(int p, CamPropInfo& info) const {
    info = CamPropInfo{};
    if (ext_ && ext_->GetControl(p, info)) return true;
    IUnknown* const ctl = Controls();
    if (!ctl) return false;
    bool camCtl;
    long id;
    if (!PropTarget(p, camCtl, id)) return false;
    long mn = 0, mx = 0, st = 0, df = 0, caps = 0, val = 0, flags = 0;
    HRESULT hr;
    if (camCtl) {
        IAMCameraControl* c = nullptr;
        if (FAILED(ctl->QueryInterface(IID_PPV_ARGS(&c)))) return false;
        hr = c->GetRange(id, &mn, &mx, &st, &df, &caps);
        if (SUCCEEDED(hr)) hr = c->Get(id, &val, &flags);
        c->Release();
        if (FAILED(hr)) return false;
        info.canAuto = (caps & CameraControl_Flags_Auto) != 0;
        info.isAuto = (flags & CameraControl_Flags_Auto) != 0;
    } else {
        IAMVideoProcAmp* a = nullptr;
        if (FAILED(ctl->QueryInterface(IID_PPV_ARGS(&a)))) return false;
        hr = a->GetRange(id, &mn, &mx, &st, &df, &caps);
        if (SUCCEEDED(hr)) hr = a->Get(id, &val, &flags);
        a->Release();
        if (FAILED(hr)) return false;
        info.canAuto = (caps & VideoProcAmp_Flags_Auto) != 0;
        info.isAuto = (flags & VideoProcAmp_Flags_Auto) != 0;
    }
    if (mx <= mn) return false;
    info.supported = true;
    info.min = mn;
    info.max = mx;
    info.step = st > 0 ? st : 1;
    info.def = df;
    info.value = val;
    return true;
}

long Camera::StartValue(int p, const CamPropInfo& i) const {
    if (p != kCamExposure || i.min >= 0) return i.def;
    // log2 Sekunden: bei 30 fps höchstens 1/32 s, sonst liefert die Kamera weniger Bilder
    const long v = static_cast<long>(-std::ceil(std::log2(Fps() > 1 ? Fps() : 30.0)));
    return (std::min)(i.max, (std::max)(i.min, v));
}

long Camera::MaxExposure(const CamPropInfo& i) const {
    if (i.min < 0) return (std::max)(i.min + 1, StartValue(kCamExposure, i));
    CamPropInfo own;  // PlayStation Eye: belichtet nie länger als ein Bild
    return ext_ && ext_->GetControl(kCamExposure, own) ? i.max : (std::min)(i.max, (std::max)(i.min + 1, i.def));
}

bool Camera::SetControl(int p, long value, bool autoMode) {
    if (ext_ && ext_->SetControl(p, value)) return true;
    IUnknown* const ctl = Controls();
    if (!ctl) return false;
    bool camCtl;
    long id;
    if (!PropTarget(p, camCtl, id)) return false;
    HRESULT hr;
    if (camCtl) {
        IAMCameraControl* c = nullptr;
        if (FAILED(ctl->QueryInterface(IID_PPV_ARGS(&c)))) return false;
        hr = c->Set(id, value, autoMode ? CameraControl_Flags_Auto : CameraControl_Flags_Manual);
        c->Release();
    } else {
        IAMVideoProcAmp* a = nullptr;
        if (FAILED(ctl->QueryInterface(IID_PPV_ARGS(&a)))) return false;
        hr = a->Set(id, value, autoMode ? VideoProcAmp_Flags_Auto : VideoProcAmp_Flags_Manual);
        a->Release();
    }
    return SUCCEEDED(hr);
}

void Camera::ShowDriverDialog(void* owner) {
    IUnknown* unk = Controls();
    if (!unk) return;
    ISpecifyPropertyPages* pp = nullptr;
    if (FAILED(unk->QueryInterface(IID_PPV_ARGS(&pp)))) return;
    CAUUID pages{};
    if (SUCCEEDED(pp->GetPages(&pages)) && pages.cElems > 0) {
        OleCreatePropertyFrame(static_cast<HWND>(owner), 0, 0, L"Camera", 1, &unk, pages.cElems, pages.pElems, 0, 0,
                               nullptr);
        CoTaskMemFree(pages.pElems);
    }
    pp->Release();
}

void Camera::Close() {
    ext_.reset();
    SafeRelease(reader_);
    if (source_) source_->Shutdown();
    SafeRelease(source_);
}

size_t ChooseMode(const std::vector<CameraMode>& modes, uint32_t wantWidth, uint32_t wantHeight, double wantFps) {
    // Besten Modus wählen: Auflösung möglichst nah, fps nicht unter dem Wunsch,
    // unkomprimiert (NV12/YUY2) bevorzugt, weil dann nichts dekodiert werden muss.
    const double wantArea = static_cast<double>(wantWidth) * wantHeight;
    size_t best = 0;
    double bestScore = -1e300;
    for (size_t k = 0; k < modes.size(); ++k) {
        const CameraMode& m = modes[k];
        const double area = static_cast<double>(m.width) * m.height;
        if (area <= 0) continue;
        double score = -std::fabs(std::log(area / wantArea)) * 1000.0;
        if (m.fps >= wantFps - 0.5) {
            score -= (m.fps - wantFps);
        } else {
            score -= (wantFps - m.fps) * 20.0;
        }
        if (m.format == "NV12" || m.format == "YUY2") score += 5.0;
        if (score > bestScore) {
            bestScore = score;
            best = k;
        }
    }
    return best;
}

bool Camera::Open(int deviceIndex, uint32_t wantWidth, uint32_t wantHeight, double wantFps) {
    Close();
    error_.clear();
    modes.clear();

    const std::vector<Device> all = Enumerate();
    if (all.empty()) {
        error_ = "No camera found";
        return false;
    }
    if (deviceIndex < 0 || static_cast<size_t>(deviceIndex) >= all.size()) {
        error_ = "This camera is not connected";
        return false;
    }
    const Device& dev = all[static_cast<size_t>(deviceIndex)];
    if (dev.way == Way::kNone) {
        error_ = dev.problem;
        return false;
    }
    if (dev.way != Way::kMf) {
        ext_ = dev.way == Way::kPs3 ? OpenPs3Eye(dev.id, wantFps, error_)
                                    : OpenDShow(dev.id, wantWidth, wantHeight, wantFps, error_);
        if (!ext_) return false;
        width_ = ext_->width;
        height_ = ext_->height;
        fps_ = ext_->fps;
        modes = ext_->modes;
        nativeFormat_ = ext_->format;
        outputFormat_ = "NV12";
        return true;
    }
    HRESULT hr = E_FAIL;
    IMFActivate** devs = nullptr;
    UINT32 n = 0;
    if (SUCCEEDED(EnumVideoDevices(&devs, &n))) {
        if (static_cast<UINT32>(deviceIndex) < n) hr = devs[deviceIndex]->ActivateObject(IID_PPV_ARGS(&source_));
        FreeDevices(devs, n);
    }
    if (FAILED(hr)) {
        error_ = "Could not open the camera (wrong device or in use by another program?)";
        return false;
    }

    // Lässt Media Foundation bei Bedarf MJPG dekodieren und das Format umwandeln.
    IMFAttributes* attr = nullptr;
    hr = MFCreateAttributes(&attr, 2);
    if (SUCCEEDED(hr)) hr = attr->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    // Kleinere Puffer im Kamera-Weg: Bilder kommen früher an, am Bild selbst ändert sich nichts.
    if (SUCCEEDED(hr)) attr->SetUINT32(MF_LOW_LATENCY, TRUE);
    if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromMediaSource(source_, attr, &reader_);
    SafeRelease(attr);
    if (FAILED(hr)) {
        error_ = "Could not read from the camera";
        Close();
        return false;
    }
    reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader_->SetStreamSelection(kStream, TRUE);

    // Alle nativen Modi der Kamera auflisten.
    for (DWORD i = 0;; ++i) {
        IMFMediaType* t = nullptr;
        hr = reader_->GetNativeMediaType(kStream, i, &t);
        if (FAILED(hr)) break;  // MF_E_NO_MORE_TYPES
        GUID sub{};
        t->GetGUID(MF_MT_SUBTYPE, &sub);
        UINT32 w = 0, h = 0, num = 0, den = 1;
        MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
        MFGetAttributeRatio(t, MF_MT_FRAME_RATE, &num, &den);
        CameraMode m;
        m.width = w;
        m.height = h;
        m.fps = den ? static_cast<double>(num) / den : 0.0;
        m.format = SubtypeName(sub);
        m.index = i;
        modes.push_back(m);
        t->Release();
    }
    if (modes.empty()) {
        error_ = "The camera offers no video modes";
        Close();
        return false;
    }

    const size_t best = ChooseMode(modes, wantWidth, wantHeight, wantFps);
    const CameraMode& chosen = modes[best];

    IMFMediaType* native = nullptr;
    hr = reader_->GetNativeMediaType(kStream, chosen.index, &native);
    if (SUCCEEDED(hr)) hr = reader_->SetCurrentMediaType(kStream, nullptr, native);
    SafeRelease(native);
    if (FAILED(hr)) {
        error_ = "Could not set the camera mode";
        Close();
        return false;
    }

    // Ausgabeformat: YUY2 bleibt YUY2, alles andere wird NV12 (Y-Ebene = Graubild).
    const GUID outSub = (chosen.format == "YUY2") ? MFVideoFormat_YUY2 : MFVideoFormat_NV12;
    IMFMediaType* out = nullptr;
    hr = MFCreateMediaType(&out);
    if (SUCCEEDED(hr)) hr = out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = out->SetGUID(MF_MT_SUBTYPE, outSub);
    if (SUCCEEDED(hr)) hr = reader_->SetCurrentMediaType(kStream, nullptr, out);
    SafeRelease(out);
    if (FAILED(hr)) {
        error_ = "Camera output format (NV12/YUY2) not supported";
        Close();
        return false;
    }

    IMFMediaType* cur = nullptr;
    hr = reader_->GetCurrentMediaType(kStream, &cur);
    if (FAILED(hr)) {
        error_ = "Could not read the camera format";
        Close();
        return false;
    }
    GUID curSub{};
    cur->GetGUID(MF_MT_SUBTYPE, &curSub);
    UINT32 w = 0, h = 0, num = 0, den = 1;
    MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &w, &h);
    MFGetAttributeRatio(cur, MF_MT_FRAME_RATE, &num, &den);
    SafeRelease(cur);

    width_ = w;
    height_ = h;
    fps_ = den ? static_cast<double>(num) / den : 0.0;
    isNV12_ = (curSub == MFVideoFormat_NV12);
    nativeFormat_ = chosen.format;
    outputFormat_ = SubtypeName(curSub);
    return true;
}

bool Camera::ReadGray(std::vector<uint8_t>& gray, int64_t& timestamp100ns) {
    scratch_.y.swap(gray);
    const bool ok = ReadFrame(scratch_, timestamp100ns);
    gray.swap(scratch_.y);
    return ok;
}

bool Camera::ReadFrame(Frame& frame, int64_t& timestamp100ns) {
    if (ext_) return ext_->Read(frame, timestamp100ns, error_);
    if (!reader_) {
        error_ = "Camera not open";
        return false;
    }
    for (;;) {
        DWORD streamIndex = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample* sample = nullptr;
        HRESULT hr = reader_->ReadSample(kStream, 0, &streamIndex, &flags, &ts, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR)) {
            SafeRelease(sample);
            error_ = "The camera was disconnected";
            return false;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            SafeRelease(sample);
            error_ = "The camera stopped sending";
            return false;
        }
        if (!sample) continue;  // z. B. Stream-Tick ohne Bild

        IMFMediaBuffer* buf = nullptr;
        hr = sample->ConvertToContiguousBuffer(&buf);
        SafeRelease(sample);
        if (FAILED(hr)) continue;

        const uint32_t w = width_, h = height_;
        frame.width = w;
        frame.height = h;
        frame.y.resize(static_cast<size_t>(w) * h);
        frame.uv.resize(static_cast<size_t>(w) * (h / 2));

        IMF2DBuffer* buf2d = nullptr;
        BYTE* data = nullptr;
        LONG pitch = 0;
        DWORD len = 0;
        bool locked2d = false;
        bool locked = false;
        if (SUCCEEDED(buf->QueryInterface(IID_PPV_ARGS(&buf2d))) && SUCCEEDED(buf2d->Lock2D(&data, &pitch))) {
            locked2d = true;
        } else {
            SafeRelease(buf2d);
            if (SUCCEEDED(buf->Lock(&data, nullptr, &len))) {
                locked = true;
                pitch = static_cast<LONG>(isNV12_ ? w : 2 * w);
                const size_t need = isNV12_ ? static_cast<size_t>(pitch) * h * 3 / 2 : static_cast<size_t>(pitch) * h;
                if (len < need) {  // Puffer zu klein: Bild verwerfen
                    buf->Unlock();
                    SafeRelease(buf);
                    continue;
                }
            }
        }
        if (!locked2d && !locked) {
            SafeRelease(buf);
            continue;
        }

        uint8_t* dst = frame.y.data();
        uint8_t* dstUV = frame.uv.data();
        if (isNV12_) {
            for (uint32_t y = 0; y < h; ++y) {
                std::memcpy(dst + static_cast<size_t>(y) * w, data + static_cast<ptrdiff_t>(y) * pitch, w);
            }
            const BYTE* uvPlane = data + static_cast<ptrdiff_t>(h) * pitch;  // UV-Ebene folgt der Y-Ebene
            for (uint32_t y = 0; y < h / 2; ++y) {
                std::memcpy(dstUV + static_cast<size_t>(y) * w, uvPlane + static_cast<ptrdiff_t>(y) * pitch, w);
            }
        } else {
            // YUY2: Y0 U Y1 V
            for (uint32_t y = 0; y < h; ++y) {
                const BYTE* row = data + static_cast<ptrdiff_t>(y) * pitch;
                uint8_t* d = dst + static_cast<size_t>(y) * w;
                for (uint32_t x = 0; x < w; ++x) d[x] = row[2 * x];
                if ((y & 1) == 0) {
                    uint8_t* duv = dstUV + static_cast<size_t>(y / 2) * w;
                    for (uint32_t x = 0; x + 1 < w; x += 2) {
                        duv[x] = row[2 * x + 1];      // U
                        duv[x + 1] = row[2 * x + 3];  // V
                    }
                }
            }
        }

        if (locked2d) {
            buf2d->Unlock2D();
            SafeRelease(buf2d);
        } else {
            buf->Unlock();
        }
        SafeRelease(buf);
        timestamp100ns = ts;
        return true;
    }
}
