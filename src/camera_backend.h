#pragma once
// Weitere Wege zu einer Kamera neben Media Foundation: DirectShow (ältere und virtuelle Kameras)
// und die PlayStation Eye direkt über USB.

#include <memory>
#include <string>
#include <vector>

#include "camera.h"

struct IUnknown;

class CameraBackend {
public:
    virtual ~CameraBackend() = default;
    virtual bool Read(Frame& f, int64_t& ts, std::string& error) = 0;
    // Objekt mit IAMCameraControl / IAMVideoProcAmp / ISpecifyPropertyPages, sonst nullptr
    virtual IUnknown* Controls() { return nullptr; }
    virtual bool GetControl(int, CamPropInfo&) { return false; }
    virtual bool SetControl(int, long) { return false; }

    uint32_t width = 0, height = 0;
    double fps = 0;
    std::string format;
    std::vector<CameraMode> modes;
};

struct DShowDevice {
    std::wstring name, path;  // path: Gerätepfad, leer bei virtuellen Kameras
    std::wstring moniker;
};
std::vector<DShowDevice> ListDShow();
std::unique_ptr<CameraBackend> OpenDShow(const std::wstring& moniker, uint32_t w, uint32_t h, double fps, std::string& error);

struct UsbCamera {
    std::wstring name;
    std::wstring path;   // leer: kein passender Treiber
    std::string problem; // was dann zu tun ist
    bool ps3 = false;
    bool otherDriver = false;  // ein anderer Kameratreiber (z. B. CL-Eye) hat sie, sie kann schon als Webcam in der Liste stehen
};
std::vector<UsbCamera> ListUsbCameras();
std::unique_ptr<CameraBackend> OpenPs3Eye(const std::wstring& path, double fps, std::string& error);

// Modus, der dem Wunsch am nächsten kommt (Index in modes)
size_t ChooseMode(const std::vector<CameraMode>& modes, uint32_t w, uint32_t h, double fps);
