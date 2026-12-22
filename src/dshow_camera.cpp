// Kameras über DirectShow: für alles, was Media Foundation nicht kennt (ältere Treiber, virtuelle Kameras).
#include <windows.h>
#include <dshow.h>
#include <dvdmedia.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>

#include "camera_backend.h"

#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "oleaut32.lib")

// qedit.h liegt dem Windows SDK nicht mehr bei, qedit.dll ist aber Teil von Windows
struct __declspec(uuid("0579154A-2B53-4994-B0D0-E773148EFF85")) ISampleGrabberCB : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SampleCB(double t, IMediaSample* s) = 0;
    virtual HRESULT STDMETHODCALLTYPE BufferCB(double t, BYTE* b, long len) = 0;
};
struct __declspec(uuid("6B652FFF-11FE-4fce-92AD-0266B5D7C78F")) ISampleGrabber : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetOneShot(BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetMediaType(const AM_MEDIA_TYPE*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetConnectedMediaType(AM_MEDIA_TYPE*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetBufferSamples(BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentBuffer(long*, long*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentSample(IMediaSample**) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCallback(ISampleGrabberCB*, long) = 0;
};

namespace {

const CLSID kSampleGrabber = {0xC1F400A0, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};
const CLSID kNullRenderer = {0xC1F400A4, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};

template <class T>
void Drop(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

void FreeType(AM_MEDIA_TYPE& t) {
    if (t.cbFormat) CoTaskMemFree(t.pbFormat);
    t.cbFormat = 0;
    t.pbFormat = nullptr;
    if (t.pUnk) t.pUnk->Release();
    t.pUnk = nullptr;
}

// Größe und Bildzeit; VIDEOINFOHEADER und VIDEOINFOHEADER2 beginnen gleich, nur bmiHeader liegt anders
bool VideoInfo(const AM_MEDIA_TYPE& t, BITMAPINFOHEADER*& b, REFERENCE_TIME*& frame) {
    if (t.formattype == FORMAT_VideoInfo && t.cbFormat >= sizeof(VIDEOINFOHEADER)) {
        auto* v = reinterpret_cast<VIDEOINFOHEADER*>(t.pbFormat);
        b = &v->bmiHeader;
        frame = &v->AvgTimePerFrame;
        return true;
    }
    if (t.formattype == FORMAT_VideoInfo2 && t.cbFormat >= sizeof(VIDEOINFOHEADER2)) {
        auto* v = reinterpret_cast<VIDEOINFOHEADER2*>(t.pbFormat);
        b = &v->bmiHeader;
        frame = &v->AvgTimePerFrame;
        return true;
    }
    return false;
}

std::string TypeName(const GUID& g) {
    if (g == MEDIASUBTYPE_RGB24) return "RGB24";
    if (g == MEDIASUBTYPE_RGB32) return "RGB32";
    char s[5] = {};
    std::memcpy(s, &g.Data1, 4);
    for (char& c : s)
        if (c && (c < 32 || c > 126)) c = '?';
    return s;
}

class DShowCamera final : public CameraBackend, public ISampleGrabberCB {
public:
    ~DShowCamera() override { Teardown(); }

    bool Open(const std::wstring& moniker, uint32_t w, uint32_t h, double wantFps, std::string& error) {
        const GUID want[] = {MEDIASUBTYPE_YUY2, MEDIASUBTYPE_RGB24};
        for (const GUID& sub : want) {
            Teardown();
            if (Build(moniker, w, h, wantFps, sub, error)) return true;
        }
        Teardown();
        return false;
    }

    bool Read(Frame& f, int64_t& ts, std::string& error) override {
        std::unique_lock<std::mutex> lock(m_);
        if (!cv_.wait_for(lock, std::chrono::seconds(3), [&] { return fresh_; })) {
            error = "The camera sends no image (in use by another program?)";
            return false;
        }
        fresh_ = false;
        raw_.swap(work_);
        ts = time_;
        lock.unlock();
        Convert(f);
        return true;
    }
    IUnknown* Controls() override { return source_; }

    // ISampleGrabberCB. Lebensdauer gehört DShowCamera, der Graph wird vorher abgebaut.
    STDMETHODIMP QueryInterface(REFIID id, void** p) override {
        if (id == __uuidof(IUnknown) || id == __uuidof(ISampleGrabberCB)) {
            *p = static_cast<ISampleGrabberCB*>(this);
            return S_OK;
        }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP SampleCB(double, IMediaSample*) override { return S_OK; }
    STDMETHODIMP BufferCB(double, BYTE* b, long len) override {
        if (len < static_cast<long>(need_)) return S_OK;  // unvollständiges Bild
        LARGE_INTEGER c, q;
        QueryPerformanceCounter(&c);
        QueryPerformanceFrequency(&q);
        {
            std::lock_guard<std::mutex> lock(m_);
            raw_.assign(b, b + need_);
            time_ = static_cast<int64_t>(static_cast<double>(c.QuadPart) / static_cast<double>(q.QuadPart) * 1e7);
            fresh_ = true;
        }
        cv_.notify_one();
        return S_OK;
    }

private:
    bool Build(const std::wstring& moniker, uint32_t w, uint32_t h, double wantFps, const GUID& sub, std::string& error) {
        error = "Could not open the camera (in use by another program?)";
        IBindCtx* bc = nullptr;
        IMoniker* mk = nullptr;
        ULONG eaten = 0;
        if (FAILED(CreateBindCtx(0, &bc))) return false;
        HRESULT hr = MkParseDisplayName(bc, moniker.c_str(), &eaten, &mk);
        if (SUCCEEDED(hr)) hr = mk->BindToObject(bc, nullptr, IID_PPV_ARGS(&source_));
        Drop(mk);
        Drop(bc);
        if (FAILED(hr)) return false;

        IBaseFilter *grab = nullptr, *null = nullptr;
        ICaptureGraphBuilder2* builder = nullptr;
        bool ok = SUCCEEDED(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&graph_))) &&
                  SUCCEEDED(CoCreateInstance(CLSID_CaptureGraphBuilder2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&builder))) &&
                  SUCCEEDED(CoCreateInstance(kSampleGrabber, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&grab))) &&
                  SUCCEEDED(CoCreateInstance(kNullRenderer, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&null))) &&
                  SUCCEEDED(grab->QueryInterface(IID_PPV_ARGS(&grabber_))) && SUCCEEDED(builder->SetFiltergraph(graph_)) &&
                  SUCCEEDED(graph_->AddFilter(source_, L"cam")) && SUCCEEDED(graph_->AddFilter(grab, L"grab")) &&
                  SUCCEEDED(graph_->AddFilter(null, L"null"));
        if (ok) {
            SelectMode(builder, w, h, wantFps);
            AM_MEDIA_TYPE t{};
            t.majortype = MEDIATYPE_Video;
            t.subtype = sub;
            t.formattype = FORMAT_VideoInfo;
            ok = SUCCEEDED(grabber_->SetMediaType(&t)) &&
                 SUCCEEDED(builder->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, source_, grab, null));
        }
        if (ok) {
            AM_MEDIA_TYPE t{};
            BITMAPINFOHEADER* b = nullptr;
            REFERENCE_TIME* ft = nullptr;
            ok = SUCCEEDED(grabber_->GetConnectedMediaType(&t)) && VideoInfo(t, b, ft) && b->biWidth > 0 && b->biHeight != 0;
            if (ok) {
                width = static_cast<uint32_t>(b->biWidth) & ~1u;
                height = static_cast<uint32_t>(std::abs(b->biHeight)) & ~1u;
                rows_ = static_cast<uint32_t>(std::abs(b->biHeight));
                yuy2_ = t.subtype == MEDIASUBTYPE_YUY2;
                bottomUp_ = !yuy2_ && b->biHeight > 0;
                stride_ = yuy2_ ? static_cast<size_t>(b->biWidth) * 2 : (static_cast<size_t>(b->biWidth) * 3 + 3) & ~size_t{3};
                need_ = stride_ * rows_;
                if (fps <= 0) fps = *ft > 0 ? 1e7 / static_cast<double>(*ft) : 30.0;
                if (modes.empty()) {
                    CameraMode m;
                    m.width = width;
                    m.height = height;
                    m.fps = fps;
                    m.format = TypeName(t.subtype);
                    modes.push_back(m);
                }
                if (format.empty()) format = TypeName(t.subtype);
            }
            FreeType(t);
        }
        if (ok) {
            grabber_->SetOneShot(FALSE);
            grabber_->SetBufferSamples(FALSE);
            IMediaFilter* mf = nullptr;  // ohne Takt: jedes Bild sofort durchreichen
            if (SUCCEEDED(graph_->QueryInterface(IID_PPV_ARGS(&mf)))) mf->SetSyncSource(nullptr);
            Drop(mf);
            ok = SUCCEEDED(grabber_->SetCallback(this, 1)) && SUCCEEDED(graph_->QueryInterface(IID_PPV_ARGS(&control_))) &&
                 SUCCEEDED(control_->Run());
        }
        Drop(grab);
        Drop(null);
        Drop(builder);
        if (ok) error.clear();
        return ok;
    }

    void SelectMode(ICaptureGraphBuilder2* builder, uint32_t w, uint32_t h, double wantFps) {
        modes.clear();
        format.clear();
        fps = 0;
        IAMStreamConfig* cfg = nullptr;
        if (FAILED(builder->FindInterface(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, source_, IID_IAMStreamConfig,
                                          reinterpret_cast<void**>(&cfg)))) {
            // erster Ausgang, der sich einstellen lässt
            IEnumPins* pins = nullptr;
            IPin* pin = nullptr;
            if (FAILED(source_->EnumPins(&pins))) return;
            while (!cfg && pins->Next(1, &pin, nullptr) == S_OK) {
                if (FAILED(pin->QueryInterface(IID_PPV_ARGS(&cfg)))) cfg = nullptr;
                pin->Release();
            }
            pins->Release();
            if (!cfg) return;
        }
        int n = 0, size = 0;
        cfg->GetNumberOfCapabilities(&n, &size);
        std::vector<BYTE> caps(static_cast<size_t>((std::max)(size, static_cast<int>(sizeof(VIDEO_STREAM_CONFIG_CAPS)))));
        for (int i = 0; i < n; ++i) {
            AM_MEDIA_TYPE* t = nullptr;
            if (cfg->GetStreamCaps(i, &t, caps.data()) != S_OK || !t) continue;
            BITMAPINFOHEADER* b = nullptr;
            REFERENCE_TIME* ft = nullptr;
            if (VideoInfo(*t, b, ft) && b->biWidth > 0 && b->biHeight != 0) {
                CameraMode m;
                m.width = static_cast<uint32_t>(b->biWidth);
                m.height = static_cast<uint32_t>(std::abs(b->biHeight));
                m.format = TypeName(t->subtype);
                m.index = static_cast<uint32_t>(i);
                const auto* c = reinterpret_cast<const VIDEO_STREAM_CONFIG_CAPS*>(caps.data());
                const LONGLONG avg = *ft, fast = c->MinFrameInterval;
                auto Add = [&](LONGLONG v) {
                    if (v <= 0) return;
                    m.fps = 1e7 / static_cast<double>(v);
                    modes.push_back(m);
                };
                Add(avg);
                if (avg <= 0 || std::llabs(fast - avg) >= 1000) Add(fast);
            }
            FreeType(*t);
            CoTaskMemFree(t);
        }
        if (!modes.empty()) {
            const CameraMode& m = modes[ChooseMode(modes, w, h, wantFps)];
            AM_MEDIA_TYPE* t = nullptr;
            if (cfg->GetStreamCaps(static_cast<int>(m.index), &t, caps.data()) == S_OK && t) {
                BITMAPINFOHEADER* b = nullptr;
                REFERENCE_TIME* ft = nullptr;
                if (VideoInfo(*t, b, ft)) *ft = static_cast<REFERENCE_TIME>(1e7 / m.fps);
                if (SUCCEEDED(cfg->SetFormat(t))) {
                    fps = m.fps;
                    format = m.format;
                }
                FreeType(*t);
                CoTaskMemFree(t);
            }
        }
        cfg->Release();
    }

    void Convert(Frame& f) const {
        const uint32_t w = width, h = height;
        f.width = w;
        f.height = h;
        f.y.resize(static_cast<size_t>(w) * h);
        f.uv.resize(static_cast<size_t>(w) * (h / 2));
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* s = work_.data() + stride_ * (bottomUp_ ? rows_ - 1 - y : y);
            uint8_t* d = &f.y[static_cast<size_t>(y) * w];
            uint8_t* uv = (y & 1) ? nullptr : &f.uv[static_cast<size_t>(y / 2) * w];
            if (yuy2_) {
                for (uint32_t x = 0; x < w; ++x) d[x] = s[2 * x];
                if (uv)
                    for (uint32_t x = 0; x < w; ++x) uv[x] = s[2 * x + 1];
            } else {
                for (uint32_t x = 0; x < w; ++x)
                    d[x] = static_cast<uint8_t>(((66 * s[3 * x + 2] + 129 * s[3 * x + 1] + 25 * s[3 * x] + 128) >> 8) + 16);
                if (uv)
                    for (uint32_t x = 0; x < w; x += 2) {
                        const int B = s[3 * x], G = s[3 * x + 1], R = s[3 * x + 2];
                        uv[x] = static_cast<uint8_t>(((-38 * R - 74 * G + 112 * B + 128) >> 8) + 128);
                        uv[x + 1] = static_cast<uint8_t>(((112 * R - 94 * G - 18 * B + 128) >> 8) + 128);
                    }
            }
        }
    }

    void Teardown() {
        if (control_) control_->Stop();
        if (grabber_) grabber_->SetCallback(nullptr, 1);
        Drop(control_);
        Drop(grabber_);
        Drop(graph_);
        Drop(source_);
        fresh_ = false;
    }

    IBaseFilter* source_ = nullptr;
    IGraphBuilder* graph_ = nullptr;
    ISampleGrabber* grabber_ = nullptr;
    IMediaControl* control_ = nullptr;
    bool yuy2_ = false, bottomUp_ = false;
    size_t stride_ = 0, need_ = 0;
    uint32_t rows_ = 0;
    std::mutex m_;
    std::condition_variable cv_;
    std::vector<uint8_t> raw_, work_;
    int64_t time_ = 0;
    bool fresh_ = false;
};

}  // namespace

std::vector<DShowDevice> ListDShow() {
    std::vector<DShowDevice> out;
    ICreateDevEnum* de = nullptr;
    IEnumMoniker* em = nullptr;
    if (FAILED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&de)))) return out;
    if (de->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &em, 0) == S_OK) {
        IMoniker* mk = nullptr;
        while (em->Next(1, &mk, nullptr) == S_OK) {
            DShowDevice d;
            IPropertyBag* bag = nullptr;
            if (SUCCEEDED(mk->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&bag)))) {
                for (auto [key, to] : {std::pair{L"FriendlyName", &d.name}, std::pair{L"DevicePath", &d.path}}) {
                    VARIANT v;
                    VariantInit(&v);
                    if (SUCCEEDED(bag->Read(key, &v, nullptr)) && v.vt == VT_BSTR) *to = v.bstrVal;
                    VariantClear(&v);
                }
                bag->Release();
            }
            LPOLESTR s = nullptr;
            if (SUCCEEDED(mk->GetDisplayName(nullptr, nullptr, &s))) {
                d.moniker = s;
                CoTaskMemFree(s);
            }
            if (!d.name.empty() && !d.moniker.empty()) out.push_back(d);
            mk->Release();
        }
        em->Release();
    }
    de->Release();
    return out;
}

std::unique_ptr<CameraBackend> OpenDShow(const std::wstring& moniker, uint32_t w, uint32_t h, double fps, std::string& error) {
    auto c = std::make_unique<DShowCamera>();
    if (!c->Open(moniker, w, h, fps, error)) return nullptr;
    return c;
}
