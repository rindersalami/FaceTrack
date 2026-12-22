#pragma once
// Entscheidet, wie jede angesteckte PlayStation Eye erreichbar ist. Ohne Windows-Aufrufe, damit prüfbar.
#include <map>
#include <string>
#include <vector>

#include "camera_backend.h"

struct Ps3Node {               // ein Eintrag im Geräte-Manager (alles in Großbuchstaben, außer path)
    std::wstring camera;       // gemeinsamer Schlüssel aller Teile derselben Kamera
    std::wstring hardware, service, filters;
    std::wstring path;         // Schnittstelle des Treibers, leer: keine
    bool broken = false;       // Windows meldet ein Problem
};

inline std::vector<UsbCamera> PickPs3(const std::vector<Ps3Node>& nodes) {
    struct Best {
        int rank = 0;  // 0 kein Treiber, 1 fremder Kameratreiber, 2 benutzbar
        UsbCamera cam;
    };
    std::map<std::wstring, Best> cams;
    for (const Ps3Node& n : nodes) {
        Best& b = cams[n.camera];  // auch ohne Treiber: angesteckt heißt sichtbar
        if (n.hardware.find(L"&MI_") != std::wstring::npos && n.hardware.find(L"&MI_00") == std::wstring::npos) continue;  // Mikrofon
        if (n.broken) continue;
        std::wstring path;
        if (n.service == L"WINUSB" && !n.path.empty()) path = L"winusb:" + n.path;
        else if (n.service == L"LIBUSBK") path = L"libusbk:" + n.path;
        else if (n.service == L"LIBUSB0" || n.filters.find(L"LIBUSB0") != std::wstring::npos) path = L"libusb0:";
        if (!path.empty() && b.rank < 2) {
            b.rank = 2;
            b.cam.path = path;
        } else if (b.rank < 1 && !n.service.empty() && n.service != L"USBCCGP" && n.service != L"WINUSB") {
            b.rank = 1;
        }
    }
    std::vector<UsbCamera> out;
    for (auto& [key, b] : cams) {
        b.cam.name = L"PlayStation Eye";
        b.cam.ps3 = true;
        b.cam.otherDriver = b.rank == 1;
        if (b.rank < 2) {
            b.cam.name += L"  (driver needed)";
            b.cam.problem = "The PlayStation Eye needs a USB driver. Install it once with the free tool Zadig: "
                            "Options > List All Devices, choose the camera (Interface 0), libusbK, Install.";
        }
        out.push_back(b.cam);
    }
    return out;
}
