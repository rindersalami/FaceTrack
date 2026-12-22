// PlayStation Eye (PS3): ist keine normale Webcam. FaceTrackPS3Eye.exe spricht sie über USB an und legt die
// Bilder in gemeinsamen Speicher; hier werden sie abgeholt. Dazu: USB-Kameras finden, denen ein Treiber fehlt.
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>

#include <algorithm>
#include <cstring>
#include <cwctype>

#include "camera_backend.h"
#include "ps3eye_shared.h"

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")

namespace {

std::wstring Upper(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(towupper(c));
    return s;
}

// Text oder Textliste (mit Leerzeichen getrennt)
std::wstring Prop(HDEVINFO set, SP_DEVINFO_DATA& d, DWORD prop) {
    wchar_t b[2048] = {};
    DWORD type = 0, len = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(set, &d, prop, &type, reinterpret_cast<BYTE*>(b), sizeof(b) - 4, &len)) return {};
    if (type == REG_MULTI_SZ)
        for (size_t i = 0; i + 1 < std::size(b) && (b[i] || b[i + 1]); ++i)
            if (!b[i]) b[i] = L' ';
    return b;
}

// Die USB-Treiber legen die GUID ihrer Schnittstelle in der Registry ab
std::wstring InterfacePath(HDEVINFO set, SP_DEVINFO_DATA& d) {
    HKEY k = SetupDiOpenDevRegKey(set, &d, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (k == INVALID_HANDLE_VALUE) return {};
    wchar_t text[256] = {};
    DWORD len = sizeof(text) - 4;
    if (RegQueryValueExW(k, L"DeviceInterfaceGUIDs", nullptr, nullptr, reinterpret_cast<BYTE*>(text), &len) != ERROR_SUCCESS) {
        len = sizeof(text) - 4;
        if (RegQueryValueExW(k, L"DeviceInterfaceGUID", nullptr, nullptr, reinterpret_cast<BYTE*>(text), &len) != ERROR_SUCCESS)
            text[0] = 0;
    }
    RegCloseKey(k);
    GUID g;
    wchar_t id[MAX_DEVICE_ID_LEN] = {};
    if (!text[0] || FAILED(CLSIDFromString(text, &g)) ||
        CM_Get_Device_IDW(d.DevInst, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS)
        return {};
    ULONG n = 0;
    if (CM_Get_Device_Interface_List_SizeW(&n, &g, id, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || n < 2) return {};
    std::vector<wchar_t> list(n);
    if (CM_Get_Device_Interface_ListW(&g, id, list.data(), n, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS) return {};
    return list.data();
}

class Ps3Eye final : public CameraBackend {
public:
    ~Ps3Eye() override {
        if (mem_) mem_->quit = 1;
        if (proc_) {
            if (WaitForSingleObject(proc_, 3000) == WAIT_TIMEOUT) TerminateProcess(proc_, 1);
            CloseHandle(proc_);
        }
        if (mem_) UnmapViewOfFile(mem_);
        if (map_) CloseHandle(map_);
        if (event_) CloseHandle(event_);
    }

    bool Open(const std::wstring& path, double wantFps, std::string& error) {
        for (double f : {30.0, 40.0, 50.0, 60.0, 75.0}) {
            CameraMode m;
            m.width = kPs3W;
            m.height = kPs3H;
            m.fps = f;
            m.format = "BAYER";
            modes.push_back(m);
        }
        fps = modes[ChooseMode(modes, kPs3W, kPs3H, wantFps)].fps;
        width = kPs3W;
        height = kPs3H;
        format = "BAYER";

        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir(exe);
        dir = dir.substr(0, dir.find_last_of(L"\\/"));
        const std::wstring helper = dir + L"\\FaceTrackPS3Eye.exe";
        const std::wstring name = L"Local\\FaceTrackPS3Eye_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                                  std::to_wstring(GetTickCount64());
        map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Ps3Shared), name.c_str());
        event_ = CreateEventW(nullptr, FALSE, FALSE, (name + L"_frame").c_str());
        if (map_) mem_ = static_cast<Ps3Shared*>(MapViewOfFile(map_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Ps3Shared)));
        if (!mem_ || !event_) {
            error = "Not enough memory for the camera";
            return false;
        }
        mem_->fps = static_cast<LONG>(fps);
        mem_->exposure = kDefExposure;
        mem_->gain = kDefGain;
        mem_->magic = kPs3Magic;
        std::wstring cmd = L"\"" + helper + L"\" \"" + name + L"\" " + std::to_wstring(GetCurrentProcessId()) + L" \"" + path + L"\"";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(helper.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            error = "FaceTrackPS3Eye.exe is missing next to facetrack.exe";
            return false;
        }
        CloseHandle(pi.hThread);
        proc_ = pi.hProcess;
        for (int i = 0; i < 160 && mem_->state == kPs3Starting; ++i)
            if (WaitForSingleObject(proc_, 50) != WAIT_TIMEOUT) break;
        if (mem_->state == kPs3Running) return true;
        error = mem_->error[0] ? std::string(mem_->error, strnlen(mem_->error, sizeof(mem_->error)))
                               : "The PlayStation Eye does not answer. Unplug it and plug it in again.";
        return false;
    }

    bool Read(Frame& f, int64_t& ts, std::string& error) override {
        const ULONGLONG until = GetTickCount64() + 3000;
        while (mem_->seq == seen_) {
            const HANDLE h[] = {event_, proc_};
            const DWORD r = WaitForMultipleObjects(2, h, FALSE, 200);
            if (r == WAIT_OBJECT_0 + 1 || GetTickCount64() > until) {
                error = "The PlayStation Eye was disconnected";
                return false;
            }
        }
        seen_ = mem_->seq;
        f.width = width;
        f.height = height;
        f.y.resize(kPs3W * kPs3H);
        std::memcpy(f.y.data(), mem_->frame[seen_ & 1], kPs3W * kPs3H);
        f.uv.assign(kPs3W * kPs3H / 2, 128);  // Graubild
        LARGE_INTEGER c, q;
        QueryPerformanceCounter(&c);
        QueryPerformanceFrequency(&q);
        ts = static_cast<int64_t>(static_cast<double>(c.QuadPart) / static_cast<double>(q.QuadPart) * 1e7);
        return true;
    }

    bool GetControl(int p, CamPropInfo& i) override {
        if (p != kCamExposure && p != kCamGain) return false;
        i.supported = true;
        i.min = 0;
        i.max = p == kCamExposure ? 255 : 63;
        i.def = p == kCamExposure ? kDefExposure : kDefGain;
        i.value = p == kCamExposure ? mem_->exposure : mem_->gain;
        return true;
    }
    bool SetControl(int p, long v) override {
        if (p == kCamExposure) mem_->exposure = (std::max)(0L, (std::min)(255L, v));
        else if (p == kCamGain) mem_->gain = (std::max)(0L, (std::min)(63L, v));
        else return false;
        return true;
    }

private:
    static constexpr long kDefExposure = 120, kDefGain = 20;
    HANDLE map_ = nullptr, event_ = nullptr, proc_ = nullptr;
    Ps3Shared* mem_ = nullptr;
    LONG seen_ = 0;
};

}  // namespace

std::vector<UsbCamera> ListUsbCameras() {
    std::vector<UsbCamera> out;
    HDEVINFO set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return out;
    SP_DEVINFO_DATA d{sizeof(d)};
    std::vector<UsbCamera> whole;  // PS3 Eye als ganzes Gerät, nur wenn es keinen Video-Teil (MI_00) gibt
    bool part = false;
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &d); ++i) {
        const std::wstring hw = Upper(Prop(set, d, SPDRP_HARDWAREID));
        const std::wstring service = Upper(Prop(set, d, SPDRP_SERVICE));
        ULONG status = 0, problem = 0;
        CM_Get_DevNode_Status(&status, &problem, d.DevInst, 0);
        const bool bare = problem != 0 || service.empty();
        if (hw.find(L"VID_1415&PID_2000") != std::wstring::npos) {
            const bool video = hw.find(L"&MI_00") != std::wstring::npos;
            if (!video && hw.find(L"&MI_") != std::wstring::npos) continue;  // Mikrofon
            UsbCamera c;
            c.name = L"PlayStation Eye";
            if (!problem) {
                const std::wstring path = InterfacePath(set, d);
                if (service == L"WINUSB" && !path.empty()) c.path = L"winusb:" + path;
                else if (service == L"LIBUSBK") c.path = L"libusbk:" + path;
                else if (service == L"LIBUSB0") c.path = L"libusb0:";
                else if (!service.empty() && service != L"WINUSB" && service != L"USBCCGP") continue;  // anderer Kameratreiber
            }
            if (c.path.empty()) {
                c.name += L"  (driver needed)";
                c.problem = "The PlayStation Eye needs a USB driver. Install it once with the free tool Zadig: "
                            "Options > List All Devices, choose the camera (Interface 0), libusbK, Install.";
            }
            part = part || video;
            if (video) out.push_back(c);
            else if (!c.path.empty() || service != L"USBCCGP") whole.push_back(c);
            continue;
        }
        if (!bare) continue;
        // andere Kameras ohne Treiber: wenigstens zeigen, dass sie da sind
        const wchar_t* name = nullptr;
        if (hw.find(L"VID_054C&PID_0154") != std::wstring::npos || hw.find(L"VID_054C&PID_0155") != std::wstring::npos)
            name = L"PlayStation 2 EyeToy";
        else if (hw.find(L"VID_05A9&PID_0580") != std::wstring::npos)
            name = L"PlayStation 4 Camera";
        else if (Upper(Prop(set, d, SPDRP_COMPATIBLEIDS)).find(L"CLASS_0E") != std::wstring::npos)
            name = L"USB camera";
        if (name)
            out.push_back({std::wstring(name) + L"  (no driver)", L"",
                           "Windows has no working driver for this camera. Install the driver from its manufacturer."});
    }
    if (!part) out.insert(out.end(), whole.begin(), whole.end());
    SetupDiDestroyDeviceInfoList(set);
    return out;
}

std::unique_ptr<CameraBackend> OpenPs3Eye(const std::wstring& path, double fps, std::string& error) {
    auto c = std::make_unique<Ps3Eye>();
    if (!c->Open(path, fps, error)) return nullptr;
    return c;
}
