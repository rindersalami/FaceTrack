#pragma once
// Kamera-Zugriff über Windows Media Foundation, ohne externe Bibliotheken.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct IMFSourceReader;
struct IMFMediaSource;
struct IUnknown;
class CameraBackend;

struct CameraMode {
    uint32_t width = 0;
    uint32_t height = 0;
    double fps = 0.0;
    std::string format;   // z. B. "NV12", "YUY2", "MJPG"
    uint32_t index = 0;   // Index des nativen Modus in Media Foundation
};

// Ein Kamerabild im NV12-Layout:
//   y  = Helligkeit, width*height Bytes
//   uv = Farbe in halber Auflösung, (height/2) Zeilen zu je width Bytes (U,V,U,V,...)
struct Frame {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> y;
    std::vector<uint8_t> uv;
};

// Bildeinstellungen der Kamera (UVC über DirectShow-Schnittstellen der Media-Foundation-Quelle)
enum CamProp {
    kCamExposure,    // Belichtung (IAMCameraControl), meist log2 Sekunden, z. B. -6 = 1/64 s
    kCamGain,        // Verstärkung
    kCamBrightness,
    kCamContrast,
    kCamGamma,
    kCamSharpness,
    kCamBacklight,   // Gegenlichtausgleich
    kCamPowerLine,   // Flimmerschutz: 0 aus, 1 = 50 Hz, 2 = 60 Hz
    kNumCamProps
};

struct CamPropInfo {
    bool supported = false;
    long min = 0, max = 0, step = 1, def = 0, value = 0;
    bool canAuto = false, isAuto = false;
};

class Camera {
public:
    Camera();
    ~Camera();
    Camera(const Camera&) = delete;
    Camera& operator=(const Camera&) = delete;

    // Alle angeschlossenen Kameras: zuerst normale Webcams, dann ältere und virtuelle (DirectShow),
    // dann die PlayStation Eye und Kameras, denen der Treiber fehlt.
    static std::vector<std::wstring> ListDevices();
    // Nummer zu einem gemerkten Namen; die Reihenfolge ändert sich beim An- und Abstecken
    static int FindDevice(const std::wstring& name, int index);
    static bool testDevices;  // nur camtest: alles über DirectShow zeigen, dazu eine künstliche PS3 Eye

    // Öffnet die Kamera und wählt den nativen Modus, der am besten passt.
    bool Open(int deviceIndex, uint32_t wantWidth, uint32_t wantHeight, double wantFps);
    void Close();

    // Wartet auf das nächste Bild (Helligkeit + Farbe).
    bool ReadFrame(Frame& frame, int64_t& timestamp100ns);
    // Wartet auf das nächste Bild, nur Helligkeit (width*height Bytes).
    bool ReadGray(std::vector<uint8_t>& gray, int64_t& timestamp100ns);

    uint32_t Width() const { return width_; }
    uint32_t Height() const { return height_; }
    double Fps() const { return fps_; }
    const std::string& NativeFormat() const { return nativeFormat_; }
    const std::string& OutputFormat() const { return outputFormat_; }
    const std::string& Error() const { return error_; }

    std::vector<CameraMode> modes;  // alle Modi, die die Kamera anbietet

    // Bildeinstellungen lesen / setzen (nur bei offener Kamera)
    bool GetControl(int p, CamPropInfo& info) const;
    bool SetControl(int p, long value, bool autoMode);
    // Fester Startwert, wenn nichts eingestellt ist: Belichtung so lang, wie es die Bildrate zulässt
    long StartValue(int p, const CamPropInfo& i) const;
    // Längste Belichtung, bei der die Kamera noch die volle Bildrate liefert
    long MaxExposure(const CamPropInfo& i) const;
    // Eigenes Einstellungsfenster des Kameratreibers (alle Regler des Herstellers)
    void ShowDriverDialog(void* ownerHwnd);

private:
    IMFSourceReader* reader_ = nullptr;
    IMFMediaSource* source_ = nullptr;
    std::unique_ptr<CameraBackend> ext_;  // Kamera, die nicht über Media Foundation läuft
    IUnknown* Controls() const;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    double fps_ = 0.0;
    bool isNV12_ = true;  // sonst YUY2
    std::string nativeFormat_;
    std::string outputFormat_;
    std::string error_;
    Frame scratch_;
};
