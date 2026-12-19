#pragma once
// Joysticks / HOTAS / Gamepads über DirectInput 8 (wie opentrack). Liest die Knöpfe
// auch, wenn FaceTrack im Hintergrund ist (DISCL_BACKGROUND | DISCL_NONEXCLUSIVE).

#include <windows.h>

#include <string>
#include <vector>

struct IDirectInput8W;
struct IDirectInputDevice8W;

class Joysticks {
public:
    ~Joysticks();
    bool Init(HWND wnd);  // wnd: Hauptfenster (für DirectInput nötig)
    void Rescan();        // Geräte neu suchen (z. B. nach dem Anstecken)
    void Poll();          // Knöpfe aller Geräte lesen, ~30-mal pro Sekunde

    bool Down(const GUID& dev, int button) const;
    // Seit dem letzten Poll neu gedrückter Knopf (für das Belegen)
    bool NewPress(GUID& dev, int& button) const;
    std::wstring Name(const GUID& dev) const;  // leer = nicht angeschlossen
    size_t Count() const { return devs_.size(); }
    std::vector<std::wstring> Names() const {
        std::vector<std::wstring> n;
        for (const auto& d : devs_) n.push_back(d.name);
        return n;
    }

private:
    struct Dev {
        GUID guid{};
        std::wstring name;
        IDirectInputDevice8W* d = nullptr;
        BYTE prev[128] = {};
        BYTE cur[128] = {};
    };
    void Release();
    IDirectInput8W* di_ = nullptr;
    HWND wnd_ = nullptr;
    std::vector<Dev> devs_;
};
