// Testet NPClient64.dll so, wie ein TrackIR-Spiel sie benutzt, ohne DCS.
//   npclient_test.exe [Ordner-der-DLL] [Sekunden]
// Ohne Ordner wird der Registry-Eintrag benutzt (wie DCS).

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#pragma pack(push, 1)
struct TirData {
    short status;
    short frame;
    unsigned cksum;
    float roll, pitch, yaw;
    float tx, ty, tz;
    float padding[9];
};
#pragma pack(pop)

struct TirSignature {
    char DllSignature[200];
    char AppSignature[200];
};

using GetSignatureFn = int(__stdcall*)(TirSignature*);
using QueryVersionFn = int(__stdcall*)(unsigned short*);
using RegisterIdFn = int(__stdcall*)(unsigned short);
using GetDataFn = int(__stdcall*)(TirData*);
using VoidFn = int(__stdcall*)();

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::wstring dir;
    if (argc > 1) {
        const int n = MultiByteToWideChar(CP_ACP, 0, argv[1], -1, nullptr, 0);
        dir.resize(static_cast<size_t>(n));
        MultiByteToWideChar(CP_ACP, 0, argv[1], -1, dir.data(), n);
        dir.resize(wcslen(dir.c_str()));
    } else {
        HKEY key;
        wchar_t buf[1024] = {};
        DWORD size = sizeof(buf);
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\NaturalPoint\\NATURALPOINT\\NPClient Location", 0, KEY_READ,
                          &key) == ERROR_SUCCESS) {
            RegQueryValueExW(key, L"Path", nullptr, nullptr, reinterpret_cast<BYTE*>(buf), &size);
            RegCloseKey(key);
        }
        dir = buf;
        std::printf("Registry-Eintrag: %ls\n", dir.empty() ? L"(keiner)" : dir.c_str());
    }
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir.push_back(L'\\');
    const std::wstring dll = dir + L"NPClient64.dll";
    const int seconds = argc > 2 ? std::atoi(argv[2]) : 5;

    HMODULE h = LoadLibraryW(dll.c_str());
    if (!h) {
        std::printf("FEHLER: %ls konnte nicht geladen werden (%lu)\n", dll.c_str(), GetLastError());
        return 1;
    }
    std::printf("Geladen: %ls\n", dll.c_str());

    auto getSig = reinterpret_cast<GetSignatureFn>(GetProcAddress(h, "NP_GetSignature"));
    auto queryVer = reinterpret_cast<QueryVersionFn>(GetProcAddress(h, "NP_QueryVersion"));
    auto regId = reinterpret_cast<RegisterIdFn>(GetProcAddress(h, "NP_RegisterProgramProfileID"));
    auto getData = reinterpret_cast<GetDataFn>(GetProcAddress(h, "NP_GetData"));
    auto startTx = reinterpret_cast<VoidFn>(GetProcAddress(h, "NP_StartDataTransmission"));
    if (!getSig || !queryVer || !regId || !getData || !startTx) {
        std::printf("FEHLER: Funktionen fehlen in der DLL\n");
        return 1;
    }

    TirSignature sig{};
    getSig(&sig);
    const bool sigOk = std::strstr(sig.DllSignature, "precise head tracking") == sig.DllSignature &&
                       std::strstr(sig.AppSignature, "hardware camera") == sig.AppSignature;
    unsigned short ver = 0;
    queryVer(&ver);
    std::printf("Signatur: %s   Version: 0x%04X\n", sigOk ? "OK" : "FALSCH", ver);
    regId(1001);
    startTx();

    std::printf("Lese %d Sekunden lang (5x pro Sekunde angezeigt, intern 60x/s):\n", seconds);
    for (int i = 0; i < seconds * 60; ++i) {
        TirData d{};
        const int st = getData(&d);
        if (i % 12 == 0) {
            std::printf("  Status %s  Frame %5d  Yaw %+7.0f  Pitch %+7.0f  Roll %+7.0f  X %+6.0f  Y %+6.0f  Z %+6.0f"
                        "   (= %+6.1f° %+6.1f° %+6.1f°)\n",
                        st == 0 ? "OK " : "AUS", d.frame, d.yaw, d.pitch, d.roll, d.tx, d.ty, d.tz,
                        d.yaw * 180.0 / 16383.0, d.pitch * 180.0 / 16383.0, d.roll * 180.0 / 16383.0);
        }
        Sleep(16);
    }
    FreeLibrary(h);
    return 0;
}
