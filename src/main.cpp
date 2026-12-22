// Etappe 1: Kamera-Test.
// Zeigt das Graubild der Webcam und misst echte fps und CPU-Last des Programms.
//
// Aufruf:
//   camtest.exe                         Fenster mit Kamerabild
//   camtest.exe --test 5                5 Sekunden ohne Fenster messen
//   camtest.exe --device 0 --width 640 --height 480 --fps 60

#include <windows.h>
#include <mfapi.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "camera.h"

namespace {

struct Shared {
    std::mutex m;
    std::vector<uint8_t> frame;
    uint32_t w = 0, h = 0;
    double fps = 0.0;
    double cpuCore = 0.0;   // % eines CPU-Kerns
    double cpuTotal = 0.0;  // % der gesamten CPU
};

Shared g;
std::atomic<bool> g_run{true};
std::atomic<HWND> g_hwnd{nullptr};
std::string g_info;

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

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

void CaptureLoop(Camera* cam, bool printEachSecond) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const double ncpu = static_cast<double>(si.dwNumberOfProcessors);

    std::vector<uint8_t> buf;
    int64_t ts = 0;
    int frames = 0;
    double t0 = NowSec();
    uint64_t cpu0 = ProcessCpu100ns();

    while (g_run) {
        if (!cam->ReadGray(buf, ts)) {
            std::fprintf(stderr, "Fehler: %s\n", cam->Error().c_str());
            g_run = false;
            if (HWND h = g_hwnd.load()) PostMessage(h, WM_CLOSE, 0, 0);
            break;
        }
        ++frames;
        {
            std::lock_guard<std::mutex> lock(g.m);
            g.frame.swap(buf);
            g.w = cam->Width();
            g.h = cam->Height();
        }
        const double t = NowSec();
        if (t - t0 >= 1.0) {
            const uint64_t cpu = ProcessCpu100ns();
            const double dt = t - t0;
            const double core = 100.0 * (static_cast<double>(cpu - cpu0) / 1e7) / dt;
            {
                std::lock_guard<std::mutex> lock(g.m);
                g.fps = frames / dt;
                g.cpuCore = core;
                g.cpuTotal = core / ncpu;
            }
            if (printEachSecond) {
                std::printf("  fps: %5.1f   CPU: %4.1f %% eines Kerns  (%4.2f %% gesamt)\n", frames / dt, core, core / ncpu);
                std::fflush(stdout);
            }
            frames = 0;
            t0 = t;
            cpu0 = cpu;
        }
        if (HWND h = g_hwnd.load()) InvalidateRect(h, nullptr, FALSE);
    }
}

struct GrayBitmapInfo {
    BITMAPINFOHEADER hdr;
    RGBQUAD pal[256];
};

void Paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    const int cw = rc.right - rc.left, ch = rc.bottom - rc.top;

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, cw, ch);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    FillRect(mem, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));

    std::vector<uint8_t> img;
    uint32_t w = 0, h = 0;
    double fps = 0, core = 0, total = 0;
    {
        std::lock_guard<std::mutex> lock(g.m);
        w = g.w;
        h = g.h;
        fps = g.fps;
        core = g.cpuCore;
        total = g.cpuTotal;
        if (w && h && g.frame.size() >= static_cast<size_t>(w) * h) {
            const uint32_t stride = (w + 3) & ~3u;  // DIB-Zeilen müssen 4-Byte-ausgerichtet sein
            img.resize(static_cast<size_t>(stride) * h);
            for (uint32_t y = 0; y < h; ++y) {
                std::memcpy(&img[static_cast<size_t>(y) * stride], &g.frame[static_cast<size_t>(y) * w], w);
            }
        }
    }

    if (!img.empty()) {
        static GrayBitmapInfo bi = [] {
            GrayBitmapInfo b{};
            for (int i = 0; i < 256; ++i) {
                b.pal[i].rgbRed = b.pal[i].rgbGreen = b.pal[i].rgbBlue = static_cast<BYTE>(i);
            }
            return b;
        }();
        bi.hdr.biSize = sizeof(BITMAPINFOHEADER);
        bi.hdr.biWidth = static_cast<LONG>(w);
        bi.hdr.biHeight = -static_cast<LONG>(h);  // von oben nach unten
        bi.hdr.biPlanes = 1;
        bi.hdr.biBitCount = 8;
        bi.hdr.biCompression = BI_RGB;
        bi.hdr.biClrUsed = 256;

        // Seitenverhältnis beibehalten
        const double scale = (std::min)(static_cast<double>(cw) / w, static_cast<double>(ch) / h);
        const int dw = static_cast<int>(w * scale), dh = static_cast<int>(h * scale);
        const int dx = (cw - dw) / 2, dy = (ch - dh) / 2;
        SetStretchBltMode(mem, COLORONCOLOR);
        StretchDIBits(mem, dx, dy, dw, dh, 0, 0, static_cast<int>(w), static_cast<int>(h), img.data(),
                      reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, SRCCOPY);
    }

    wchar_t line1[256], line2[256];
    std::wstring info(g_info.begin(), g_info.end());
    swprintf_s(line1, L"%ls", info.c_str());
    swprintf_s(line2, L"fps: %.1f   CPU: %.1f %% eines Kerns (%.2f %% gesamt)", fps, core, total);
    SetBkMode(mem, OPAQUE);
    SetBkColor(mem, RGB(0, 0, 0));
    SetTextColor(mem, RGB(0, 255, 0));
    TextOutW(mem, 8, 8, line1, static_cast<int>(wcslen(line1)));
    TextOutW(mem, 8, 28, line2, static_cast<int>(wcslen(line2)));

    BitBlt(hdc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT:
            Paint(hwnd);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            g_run = false;
            g_hwnd = nullptr;
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int ArgInt(int argc, char** argv, const char* name, int def) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], name) == 0) return std::atoi(argv[i + 1]);
    }
    return def;
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || FAILED(MFStartup(MF_VERSION))) {
        std::fprintf(stderr, "Media Foundation konnte nicht gestartet werden\n");
        return 1;
    }

    const int device = ArgInt(argc, argv, "--device", 0);
    const int wantW = ArgInt(argc, argv, "--width", 640);
    const int wantH = ArgInt(argc, argv, "--height", 480);
    const int wantFps = ArgInt(argc, argv, "--fps", 60);
    const int testSec = ArgInt(argc, argv, "--test", 0);

    // --all-paths: Kameras über DirectShow öffnen, dazu die künstliche PS3 Eye
    for (int i = 1; i < argc; ++i) Camera::testDevices |= std::strcmp(argv[i], "--all-paths") == 0;
    const auto devices = Camera::ListDevices();
    std::printf("Kameras:\n");
    for (size_t i = 0; i < devices.size(); ++i) {
        std::printf("  [%zu] %s\n", i, ToUtf8(devices[i]).c_str());
    }

    Camera cam;
    if (!cam.Open(device, static_cast<uint32_t>(wantW), static_cast<uint32_t>(wantH), wantFps)) {
        std::fprintf(stderr, "Fehler: %s\n", cam.Error().c_str());
        MFShutdown();
        CoUninitialize();
        return 1;
    }

    std::printf("\nModi von Kamera [%d]:\n", device);
    for (const auto& m : cam.modes) {
        std::printf("  %4ux%-4u  %5.1f fps  %s\n", m.width, m.height, m.fps, m.format.c_str());
    }

    char info[256];
    std::snprintf(info, sizeof(info), "%ux%u @ %.0f fps  (Kamera: %s -> %s)", cam.Width(), cam.Height(), cam.Fps(),
                  cam.NativeFormat().c_str(), cam.OutputFormat().c_str());
    g_info = info;
    std::printf("\nGewählt: %s\n", info);
    std::fflush(stdout);

    if (testSec > 0) {
        std::printf("\nMessung über %d Sekunden (ohne Fenster):\n", testSec);
        std::thread t(CaptureLoop, &cam, true);
        const double end = NowSec() + testSec;
        while (g_run && NowSec() < end) Sleep(50);
        g_run = false;
        t.join();
    } else {
        WNDCLASSW wc{};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = L"FaceTrackerCamTest";
        RegisterClassW(&wc);
        HWND hwnd = CreateWindowW(wc.lpszClassName, L"FaceTracker - Etappe 1: Kamera-Test (ESC = Beenden)",
                                  WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, 820, 660, nullptr,
                                  nullptr, wc.hInstance, nullptr);
        g_hwnd = hwnd;
        std::thread t(CaptureLoop, &cam, false);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        g_run = false;
        t.join();
    }

    cam.Close();
    MFShutdown();
    CoUninitialize();
    return 0;
}
