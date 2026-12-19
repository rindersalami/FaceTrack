#pragma once
// Kamera-Zugriff über Windows Media Foundation, ohne externe Bibliotheken.

#include <cstdint>
#include <string>
#include <vector>

struct IMFSourceReader;
struct IMFMediaSource;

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

class Camera {
public:
    Camera() = default;
    ~Camera();
    Camera(const Camera&) = delete;
    Camera& operator=(const Camera&) = delete;

    // Namen aller angeschlossenen Kameras.
    static std::vector<std::wstring> ListDevices();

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

private:
    IMFSourceReader* reader_ = nullptr;
    IMFMediaSource* source_ = nullptr;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    double fps_ = 0.0;
    bool isNV12_ = true;  // sonst YUY2
    std::string nativeFormat_;
    std::string outputFormat_;
    std::string error_;
    Frame scratch_;
};
