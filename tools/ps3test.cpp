// Prüft, ob eine angesteckte PlayStation Eye bei jedem Treiber richtig in der Liste steht.
#include <cstdio>

#include "ps3eye_pick.h"

int main() {
    const std::wstring dev = L"USB\\VID_1415&PID_2000", cam = dev + L"&MI_00", mic = dev + L"&MI_01", p = L"\\\\?\\x";
    int bad = 0;
    auto Check = [&](const char* what, std::vector<Ps3Node> n, std::vector<std::wstring> want, bool other = false) {
        const auto r = PickPs3(n);
        bool ok = r.size() == want.size();
        for (size_t i = 0; ok && i < r.size(); ++i)
            ok = r[i].path == want[i] && r[i].problem.empty() == !want[i].empty() && r[i].otherDriver == other;
        printf("%-42s %s\n", what, ok ? "OK" : "FALSCH");
        bad += !ok;
    };
    const Ps3Node parent{L"A", dev, L"USBCCGP", L"", L"", false}, sound{L"A", mic, L"USBAUDIO", L"", L"", false};
    Check("libusbK", {parent, {L"A", cam, L"LIBUSBK", L"", p, false}, sound}, {L"libusbk:" + p});
    Check("libusbK ohne Schnittstelle", {parent, {L"A", cam, L"LIBUSBK", L"", L"", false}, sound}, {L"libusbk:"});
    Check("libusb-win32", {parent, {L"A", cam, L"LIBUSB0", L"", L"", false}, sound}, {L"libusb0:"});
    Check("WinUSB", {parent, {L"A", cam, L"WINUSB", L"", p, false}, sound}, {L"winusb:" + p});
    Check("WinUSB auf dem ganzen Geraet", {{L"A", dev, L"WINUSB", L"", p, false}}, {L"winusb:" + p});
    Check("libusb0 als Filter, Kamerateil ohne Treiber",
          {{L"A", dev, L"USBCCGP", L" LIBUSB0", L"", false}, {L"A", cam, L"", L"", L"", true}, sound}, {L"libusb0:"});
    Check("kein Treiber", {parent, {L"A", cam, L"", L"", L"", true}, sound}, {L""});
    Check("nur das ganze Geraet, kein Treiber", {{L"A", dev, L"", L"", L"", true}}, {L""});
    Check("nur Hauptgeraet und Mikrofon", {parent, sound}, {L""});
    Check("CL-Eye", {parent, {L"A", cam, L"CLEYE", L"", L"", false}, sound}, {L""}, true);
    Check("zwei Kameras, eine ohne Treiber",
          {parent, {L"A", cam, L"LIBUSBK", L"", p, false}, {L"B", dev, L"USBCCGP", L"", L"", false}, {L"B", cam, L"", L"", L"", true}},
          {L"libusbk:" + p, L""});
    printf(bad ? "%d FALSCH\n" : "alles OK\n", bad);
    return bad != 0;
}
