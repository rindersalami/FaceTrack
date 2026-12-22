// Part of FaceTrackPS3Eye. SPDX-License-Identifier: GPL-2.0-or-later
// USB-Zugriff über den Treiber, der für die Kamera installiert ist: WinUSB, libusbK oder libusb-win32.
// Die beiden letzten bringen ihre DLL selbst mit (System32), sie wird erst bei Bedarf geladen.
#pragma once
#include <windows.h>
#include <winusb.h>

#include <cstdint>
#include <memory>
#include <string>

class UsbLink {
public:
    static constexpr int kReads = 5;
    virtual ~UsbLink() = default;
    virtual bool Control(uint8_t type, uint8_t request, uint16_t index, uint8_t& v) = 0;  // immer 1 Byte
    virtual void StartReading() = 0;
    virtual bool Submit(int i, uint8_t* buf, uint32_t size) = 0;
    virtual int Wait(int i, DWORD ms) = 0;  // Bytes, kTimeout oder kError
    virtual void CancelAll() = 0;           // kehrt erst zurück, wenn kein Lesevorgang mehr läuft
    enum { kTimeout = -1, kError = -2 };
};

inline HMODULE LoadUsbDll(const wchar_t* name) {
#ifdef PS3EYE_FAKE_DRIVERS  // nur Prüfprogramm: nachgebaute DLLs neben der exe
    return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
#else
    return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
#endif
}

// WinUSB; libusbK hat dieselben Funktionen unter anderem Namen
struct WinUsbApi {
    decltype(&WinUsb_Initialize) Initialize = nullptr;
    decltype(&WinUsb_Free) Free = nullptr;
    decltype(&WinUsb_ControlTransfer) ControlTransfer = nullptr;
    decltype(&WinUsb_QueryPipe) QueryPipe = nullptr;
    decltype(&WinUsb_SetPipePolicy) SetPipePolicy = nullptr;
    decltype(&WinUsb_ReadPipe) ReadPipe = nullptr;
    decltype(&WinUsb_ResetPipe) ResetPipe = nullptr;
    decltype(&WinUsb_AbortPipe) AbortPipe = nullptr;

    bool Load(bool libusbK) {
        if (!libusbK) {
            Initialize = WinUsb_Initialize;
            Free = WinUsb_Free;
            ControlTransfer = WinUsb_ControlTransfer;
            QueryPipe = WinUsb_QueryPipe;
            SetPipePolicy = WinUsb_SetPipePolicy;
            ReadPipe = WinUsb_ReadPipe;
            ResetPipe = WinUsb_ResetPipe;
            AbortPipe = WinUsb_AbortPipe;
            return true;
        }
        const HMODULE m = LoadUsbDll(L"libusbK.dll");
        if (!m) return false;
        auto Get = [&](auto& f, const char* name) {
            f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(reinterpret_cast<void*>(GetProcAddress(m, name)));
            return f != nullptr;
        };
        return Get(Initialize, "UsbK_Initialize") && Get(Free, "UsbK_Free") && Get(ControlTransfer, "UsbK_ControlTransfer") &&
               Get(QueryPipe, "UsbK_QueryPipe") && Get(SetPipePolicy, "UsbK_SetPipePolicy") && Get(ReadPipe, "UsbK_ReadPipe") &&
               Get(ResetPipe, "UsbK_ResetPipe") && Get(AbortPipe, "UsbK_AbortPipe");
    }
};

class WinUsbLink final : public UsbLink {
public:
    ~WinUsbLink() override {
        CancelAll();
        for (OVERLAPPED& o : ov_)
            if (o.hEvent) CloseHandle(o.hEvent);
        if (usb_) api_.Free(usb_);
        if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
    }
    bool Open(const std::wstring& path, bool libusbK) {
        if (!api_.Load(libusbK)) return false;
        for (OVERLAPPED& o : ov_)
            if (!(o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr))) return false;
        file_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
        if (file_ == INVALID_HANDLE_VALUE || !api_.Initialize(file_, &usb_)) return false;
        ULONG ms = 500;
        api_.SetPipePolicy(usb_, 0, PIPE_TRANSFER_TIMEOUT, sizeof(ms), &ms);
        WINUSB_PIPE_INFORMATION p{};
        for (UCHAR i = 0; i < 16 && api_.QueryPipe(usb_, 0, i, &p); ++i)
            if (p.PipeType == UsbdPipeTypeBulk && (p.PipeId & 0x80) && p.MaximumPacketSize) {
                pipe_ = p.PipeId;
                break;
            }
        return pipe_ != 0;
    }
    bool Control(uint8_t type, uint8_t request, uint16_t index, uint8_t& v) override {
        WINUSB_SETUP_PACKET s{};
        s.RequestType = type;
        s.Request = request;
        s.Index = index;
        s.Length = 1;
        ULONG n = 0;
        return api_.ControlTransfer(usb_, s, &v, 1, &n, nullptr) != 0;
    }
    void StartReading() override {
        api_.ResetPipe(usb_, pipe_);
        ULONG none = 0;
        api_.SetPipePolicy(usb_, pipe_, PIPE_TRANSFER_TIMEOUT, sizeof(none), &none);
    }
    bool Submit(int i, uint8_t* buf, uint32_t size) override {
        const HANDLE e = ov_[i].hEvent;
        ov_[i] = OVERLAPPED{};
        ov_[i].hEvent = e;
        ResetEvent(e);
        busy_[i] = api_.ReadPipe(usb_, pipe_, buf, size, nullptr, &ov_[i]) || GetLastError() == ERROR_IO_PENDING;
        return busy_[i];
    }
    int Wait(int i, DWORD ms) override {
        if (WaitForSingleObject(ov_[i].hEvent, ms) != WAIT_OBJECT_0) return kTimeout;
        busy_[i] = false;
        DWORD n = 0;
        return GetOverlappedResult(file_, &ov_[i], &n, FALSE) ? static_cast<int>(n) : kError;
    }
    void CancelAll() override {
        if (!usb_ || !pipe_) return;
        bool any = false;
        for (bool b : busy_) any |= b;
        if (!any) return;
        api_.AbortPipe(usb_, pipe_);
        CancelIoEx(file_, nullptr);
        for (int i = 0; i < kReads; ++i) {
            DWORD n = 0;
            if (busy_[i]) GetOverlappedResult(file_, &ov_[i], &n, TRUE);
            busy_[i] = false;
        }
    }

private:
    WinUsbApi api_;
    HANDLE file_ = INVALID_HANDLE_VALUE;
    WINUSB_INTERFACE_HANDLE usb_ = nullptr;
    UCHAR pipe_ = 0;
    OVERLAPPED ov_[kReads] = {};
    bool busy_[kReads] = {};
};

// libusb-win32 (libusb0.dll). Nur die Anfänge der Strukturen, die gebraucht werden.
class Libusb0Link final : public UsbLink {
public:
    ~Libusb0Link() override {
        CancelAll();
        for (void*& c : ctx_)
            if (c) FreeAsync(&c);
        if (dev_) {
            Release(dev_, 0);
            Close(dev_);
        }
    }
    bool Open(uint16_t vid, uint16_t pid) {
        if (!Load()) return false;
        Init();
        FindBusses();
        FindDevices();
        for (Bus* b = GetBusses(); b; b = b->next)
            for (Device* d = b->devices; d; d = d->next) {
                if (d->vendor != vid || d->product != pid) continue;
                dev_ = OpenDev(d);
                if (!dev_) continue;
                if (Claim(dev_, 0) >= 0 || (SetConfiguration(dev_, 1) >= 0 && Claim(dev_, 0) >= 0)) {
                    for (void*& c : ctx_)
                        if (SetupBulk(dev_, &c, kPipe) < 0) return false;
                    return true;
                }
                Close(dev_);
                dev_ = nullptr;
            }
        return false;
    }
    bool Control(uint8_t type, uint8_t request, uint16_t index, uint8_t& v) override {
        char c = static_cast<char>(v);
        const int r = ControlMsg(dev_, type, request, 0, index, &c, 1, 500);
        v = static_cast<uint8_t>(c);
        return r >= 0;
    }
    void StartReading() override { ClearHalt(dev_, kPipe); }
    bool Submit(int i, uint8_t* buf, uint32_t size) override {
        return busy_[i] = SubmitAsync(ctx_[i], reinterpret_cast<char*>(buf), static_cast<int>(size)) >= 0;
    }
    int Wait(int i, DWORD ms) override {
        const int r = Reap(ctx_[i], static_cast<int>(ms));
        if (r == kTimedOut) return kTimeout;
        busy_[i] = false;
        return r >= 0 ? r : kError;
    }
    void CancelAll() override {
        for (int i = 0; i < kReads; ++i)
            if (busy_[i]) Cancel(ctx_[i]);
        for (int i = 0; i < kReads; ++i) {
            if (busy_[i]) Reap(ctx_[i], 2000);
            busy_[i] = false;
        }
    }

private:
    static constexpr int kTimedOut = -116;  // -ETRANSFER_TIMEDOUT
    static constexpr unsigned char kPipe = 0x81;
#pragma pack(push, 1)
    struct Bus;
    struct Device {
        Device *next, *prev;
        char filename[512];
        Bus* bus;
        uint8_t length, type;
        uint16_t bcdUsb;
        uint8_t cls, sub, proto, packet0;
        uint16_t vendor, product;
    };
    struct Bus {
        Bus *next, *prev;
        char dirname[512];
        Device* devices;
    };
#pragma pack(pop)

    bool Load() {
        const HMODULE m = LoadUsbDll(L"libusb0.dll");
        if (!m) return false;
        auto Get = [&](auto& f, const char* name) {
            f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(reinterpret_cast<void*>(GetProcAddress(m, name)));
            return f != nullptr;
        };
        return Get(Init, "usb_init") && Get(FindBusses, "usb_find_busses") && Get(FindDevices, "usb_find_devices") &&
               Get(GetBusses, "usb_get_busses") && Get(OpenDev, "usb_open") && Get(Close, "usb_close") &&
               Get(Claim, "usb_claim_interface") && Get(Release, "usb_release_interface") &&
               Get(SetConfiguration, "usb_set_configuration") && Get(ClearHalt, "usb_clear_halt") &&
               Get(ControlMsg, "usb_control_msg") && Get(SetupBulk, "usb_bulk_setup_async") &&
               Get(SubmitAsync, "usb_submit_async") && Get(Reap, "usb_reap_async_nocancel") &&
               Get(Cancel, "usb_cancel_async") && Get(FreeAsync, "usb_free_async");
    }

    void(__cdecl* Init)() = nullptr;
    int(__cdecl* FindBusses)() = nullptr;
    int(__cdecl* FindDevices)() = nullptr;
    Bus*(__cdecl* GetBusses)() = nullptr;
    void*(__cdecl* OpenDev)(Device*) = nullptr;
    int(__cdecl* Close)(void*) = nullptr;
    int(__cdecl* Claim)(void*, int) = nullptr;
    int(__cdecl* Release)(void*, int) = nullptr;
    int(__cdecl* SetConfiguration)(void*, int) = nullptr;
    int(__cdecl* ClearHalt)(void*, unsigned) = nullptr;
    int(__cdecl* ControlMsg)(void*, int, int, int, int, char*, int, int) = nullptr;
    int(__cdecl* SetupBulk)(void*, void**, unsigned char) = nullptr;
    int(__cdecl* SubmitAsync)(void*, char*, int) = nullptr;
    int(__cdecl* Reap)(void*, int) = nullptr;
    int(__cdecl* Cancel)(void*) = nullptr;
    int(__cdecl* FreeAsync)(void**) = nullptr;

    void* dev_ = nullptr;
    void* ctx_[kReads] = {};
    bool busy_[kReads] = {};
};

// "winusb:<Pfad>", "libusbk:<Pfad>" oder "libusb0:"
inline std::unique_ptr<UsbLink> OpenUsbLink(const std::wstring& target, uint16_t vid, uint16_t pid) {
    const size_t c = target.find(L':');
    const std::wstring kind = target.substr(0, c), path = c == std::wstring::npos ? L"" : target.substr(c + 1);
    // Erst der gemeldete Treiber, dann die anderen: angesteckt und irgendwie erreichbar genügt
    if (!path.empty())
        for (const bool k : {kind == L"libusbk", kind != L"libusbk"}) {
            auto l = std::make_unique<WinUsbLink>();
            if (l->Open(path, k)) return l;
        }
    auto l = std::make_unique<Libusb0Link>();  // libusb0.dll kennt auch libusbK
    if (l->Open(vid, pid)) return l;
    return nullptr;
}
