// Eigene TrackIR-kompatible Schnittstelle (NPClient64.dll) für FaceTrack.
// DCS (und andere TrackIR-Spiele) laden diese DLL über den Registry-Eintrag
//   HKCU\Software\NaturalPoint\NATURALPOINT\NPClient Location  ->  Path
// und fragen mit NP_GetData die Kopfpose ab. Die Werte kommen aus dem gemeinsamen
// Speicher, den facetrack.exe beschreibt.
//
// Aufbau der Schnittstelle (Strukturen, Skalierung, Prüfsumme) wie im quelloffenen
// opentrack-NPClient (contrib/npclient/npclient.c, ISC-Lizenz).

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include "../shared_pose.h"

namespace {

constexpr float kAxisMax = 16383.0f;

enum NpStatus : short { kStatusOk = 0, kStatusDisabled = 1 };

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
static_assert(sizeof(TirData) == 68, "tir_data_t muss 68 Bytes haben");

struct TirSignature {
    char DllSignature[200];
    char AppSignature[200];
};

const char kDllSig[] =
    "precise head tracking\n put your head into the game\n now go look around\n\n Copyright EyeControl Technologies";
const char kAppSig[] =
    "hardware camera\n software processing data\n track user movement\n\n Copyright EyeControl Technologies";

HANDLE g_map = nullptr;
FaceTrackShared* g_shm = nullptr;
ULONGLONG g_lastOpenTry = 0;
short g_frame = 0;
LONG g_lastSrcFrame = -1;
TirData g_last{};

// ---------- Verschlüsselung pro Spiel ----------
// Schlüssel aus der Spieleliste "FaceTrackNoIR Supported Games.csv" (Spalte FTN_ID),
// umgerechnet wie in opentrack csv/csv.cpp (Bytes 3..10, umsortiert).
struct GameKey {
    unsigned short id;
    unsigned char table[8];
};
const GameKey kGameKeys[] = {
    {1003, {0x5F, 0xD1, 0xDC, 0xB6, 0x65, 0x2F, 0x57, 0x5A}},  // DCS (A-10C / DCS World)
    {1006, {0x9B, 0xFC, 0x88, 0xF6, 0x8F, 0x86, 0x56, 0x05}},  // DCS: Black Shark
    {1005, {0x79, 0xD2, 0xB0, 0xAF, 0x22, 0xF7, 0xA6, 0xF3}},  // LockOn: Flaming Cliffs 2
};
bool g_encrypt = false;
unsigned char g_table[8] = {};

// wie enhance() im opentrack-NPClient
void Encrypt(unsigned char* buf, unsigned size, const unsigned char* table, unsigned tableSize) {
    unsigned tp = 0;
    unsigned char var = 0x88;
    while (size != 0) {
        const unsigned char tmp = buf[--size];
        buf[size] = static_cast<unsigned char>(tmp ^ table[tp] ^ var);
        var = static_cast<unsigned char>(var + size + tmp);
        if (++tp >= tableSize) tp -= tableSize;
    }
}

// ---------- Protokoll: FaceTrack_npclient.log neben der DLL ----------
HINSTANCE g_inst = nullptr;

void Log(const char* fmt, ...) {
    static bool first = true;
    wchar_t dll[MAX_PATH] = {};
    if (!GetModuleFileNameW(g_inst, dll, MAX_PATH)) return;
    std::wstring path(dll);
    path = path.substr(0, path.find_last_of(L"\\/") + 1) + L"FaceTrack_npclient.log";
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), first ? L"w" : L"a") != 0 || !f) return;
    first = false;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(f, "%02d:%02d:%02d.%03d  ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);
    std::fputc('\n', f);
    std::fclose(f);
}

bool g_writable = false;
DWORD g_lastOpenError = 0;

bool OpenShared() {
    if (g_shm) return true;
    const ULONGLONG now = GetTickCount64();
    if (now - g_lastOpenTry < 1000) return false;  // nicht bei jedem Aufruf neu versuchen
    g_lastOpenTry = now;
    g_writable = true;
    g_map = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, FACETRACK_SHM_NAME);
    if (!g_map) {
        // z. B. wenn facetrack.exe mit anderen Rechten läuft: nur lesen
        g_writable = false;
        g_map = OpenFileMappingW(FILE_MAP_READ, FALSE, FACETRACK_SHM_NAME);
    }
    if (!g_map) {
        const DWORD e = GetLastError();
        if (e != g_lastOpenError) Log("Gemeinsamer Speicher nicht gefunden (Fehler %lu) - läuft facetrack.exe?", e);
        g_lastOpenError = e;
        return false;
    }
    g_shm = static_cast<FaceTrackShared*>(
        MapViewOfFile(g_map, g_writable ? (FILE_MAP_READ | FILE_MAP_WRITE) : FILE_MAP_READ, 0, 0, sizeof(FaceTrackShared)));
    if (!g_shm || g_shm->magic != kFaceTrackMagic || g_shm->version != kFaceTrackVersion) {
        Log("Gemeinsamer Speicher ungültig (Fehler %lu)", GetLastError());
        if (g_shm) UnmapViewOfFile(g_shm);
        CloseHandle(g_map);
        g_shm = nullptr;
        g_map = nullptr;
        return false;
    }
    g_lastOpenError = 0;
    Log("Mit facetrack.exe verbunden (%s)", g_writable ? "lesen+schreiben" : "nur lesen");
    return true;
}

void CloseShared() {
    if (g_shm) UnmapViewOfFile(g_shm);
    if (g_map) CloseHandle(g_map);
    g_shm = nullptr;
    g_map = nullptr;
}

float ClampAxis(float v) { return v < -kAxisMax ? -kAxisMax : (v > kAxisMax ? kAxisMax : v); }

// Prüfsumme, die TrackIR-5-Spiele erwarten (wie opentrack npclient.c)
unsigned Cksum(const unsigned char* buf, unsigned size) {
    int rounds = static_cast<int>(size >> 2);
    const int rem = static_cast<int>(size % 4);
    int c = static_cast<int>(size);
    int a0, a2 = 0;
    if (size == 0 || buf == nullptr) return 0;
    while (rounds != 0) {
        a0 = *reinterpret_cast<const short*>(buf);
        a2 = *reinterpret_cast<const short*>(buf + 2);
        buf += 4;
        c += a0;
        a2 ^= (c << 5);
        a2 <<= 11;
        c ^= a2;
        c += (c >> 11);
        --rounds;
    }
    switch (rem) {
        case 3:
            a0 = *reinterpret_cast<const short*>(buf);
            a2 = *reinterpret_cast<const signed char*>(buf + 2);
            c += a0;
            a2 = (a2 << 2) ^ c;
            c ^= (a2 << 16);
            a2 = (c >> 11);
            break;
        case 2:
            a2 = *reinterpret_cast<const short*>(buf);
            c += a2;
            c ^= (c << 11);
            a2 = (c >> 17);
            break;
        case 1:
            a2 = *reinterpret_cast<const signed char*>(buf);
            c += a2;
            c ^= (c << 10);
            a2 = (c >> 1);
            break;
        default:
            break;
    }
    if (rem != 0) c += a2;
    c ^= (c << 3);
    c += (c >> 5);
    c ^= (c << 4);
    c += (c >> 17);
    c ^= (c << 25);
    c += (c >> 6);
    return static_cast<unsigned>(c);
}

}  // namespace

#define NP_EXPORT(t) extern "C" t __stdcall

NP_EXPORT(int) NP_GetSignature(TirSignature* sig) {
    Log("NP_GetSignature");
    if (!sig) return 1;
    std::memset(sig, 0, sizeof(*sig));
    std::memcpy(sig->DllSignature, kDllSig, sizeof(kDllSig));
    std::memcpy(sig->AppSignature, kAppSig, sizeof(kAppSig));
    return 0;
}

NP_EXPORT(int) NP_QueryVersion(unsigned short* version) {
    Log("NP_QueryVersion");
    if (version) *version = 0x0500;
    return 0;
}

NP_EXPORT(int) NP_ReCenter() {
    Log("NP_ReCenter");
    if (OpenShared() && g_writable) InterlockedExchange(&g_shm->recenter, 1);
    return 0;
}

NP_EXPORT(int) NP_RegisterWindowHandle(HWND) {
    Log("NP_RegisterWindowHandle");
    return 0;
}
NP_EXPORT(int) NP_UnregisterWindowHandle() {
    Log("NP_UnregisterWindowHandle");
    return 0;
}

NP_EXPORT(int) NP_RegisterProgramProfileID(unsigned short id) {
    g_encrypt = false;
    for (const GameKey& k : kGameKeys) {
        if (k.id == id) {
            std::memcpy(g_table, k.table, sizeof(g_table));
            g_encrypt = true;
        }
    }
    Log("NP_RegisterProgramProfileID %u (%s)", id, g_encrypt ? "verschluesselt" : "unverschluesselt");
    g_lastOpenTry = 0;
    if (OpenShared() && g_writable) InterlockedExchange(&g_shm->gameId, id);
    return 0;
}

NP_EXPORT(int) NP_RequestData(unsigned short req) {
    Log("NP_RequestData %u", req);
    return 0;
}
NP_EXPORT(int) NP_GetParameter(int, int) { return 0; }
NP_EXPORT(int) NP_SetParameter(int, int) { return 0; }
NP_EXPORT(int) NP_StartCursor() { return 0; }
NP_EXPORT(int) NP_StopCursor() { return 0; }
NP_EXPORT(int) NP_StartDataTransmission() {
    Log("NP_StartDataTransmission");
    return 0;
}
NP_EXPORT(int) NP_StopDataTransmission() {
    Log("NP_StopDataTransmission");
    return 0;
}

NP_EXPORT(int) NP_GetData(TirData* data) {
    static long calls = 0;
    static int lastStatus = -1;
    if (++calls == 1) Log("NP_GetData: erster Aufruf");
    if (!data) return kStatusDisabled;

    bool running = false;
    if (OpenShared()) {
        if (g_writable) InterlockedIncrement(&g_shm->gameReads);
        float v[6] = {};
        LONG srcFrame = 0;
        bool ok = false;
        for (int tries = 0; tries < 8 && !ok; ++tries) {  // seqlock lesen
            const LONG s1 = g_shm->seq;
            if (s1 & 1) {
                YieldProcessor();
                continue;
            }
            MemoryBarrier();
            v[0] = g_shm->yaw;
            v[1] = g_shm->pitch;
            v[2] = g_shm->roll;
            v[3] = g_shm->x;
            v[4] = g_shm->y;
            v[5] = g_shm->z;
            srcFrame = g_shm->frame;
            MemoryBarrier();
            ok = (g_shm->seq == s1);
        }
        const bool fresh = g_shm->alive && (GetTickCount64() - g_shm->tickMs) < 1000;
        if (!g_shm->alive) CloseShared();  // Tracker beendet: beim nächsten Start neu verbinden
        if (ok && fresh) {
            running = true;
            g_lastSrcFrame = srcFrame;
            // Grad -> ±16383 für ±180°, cm -> mm -> ±16383 für ±500 mm (wie opentrack)
            g_last.yaw = ClampAxis(v[0] * kAxisMax / 180.0f);
            g_last.pitch = ClampAxis(v[1] * kAxisMax / 180.0f);
            g_last.roll = ClampAxis(v[2] * kAxisMax / 180.0f);
            g_last.tx = ClampAxis(v[3] * 10.0f * kAxisMax / 500.0f);
            g_last.ty = ClampAxis(v[4] * 10.0f * kAxisMax / 500.0f);
            g_last.tz = ClampAxis(v[5] * 10.0f * kAxisMax / 500.0f);
        }
    }

    // Wie opentrack: Bildnummer steigt mit jedem Aufruf
    ++g_frame;
    TirData d{};
    d.status = running ? kStatusOk : kStatusDisabled;
    d.frame = g_frame;
    if (lastStatus != d.status) {
        Log("NP_GetData: Status %s (Aufruf %ld)", running ? "OK - Daten fliessen" : "AUS - keine frischen Daten", calls);
        lastStatus = d.status;
    }
    if (running) {
        d.yaw = g_last.yaw;
        d.pitch = g_last.pitch;
        d.roll = g_last.roll;
        d.tx = g_last.tx;
        d.ty = g_last.ty;
        d.tz = g_last.tz;
    }
    d.cksum = 0;
    d.cksum = Cksum(reinterpret_cast<const unsigned char*>(&d), sizeof(d));
    if (g_encrypt) Encrypt(reinterpret_cast<unsigned char*>(&d), sizeof(d), g_table, sizeof(g_table));
    *data = d;
    return running ? kStatusOk : kStatusDisabled;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        g_inst = inst;
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        char a[MAX_PATH * 3] = {};
        WideCharToMultiByte(CP_UTF8, 0, exe, -1, a, sizeof(a), nullptr, nullptr);
        Log("NPClient64.dll geladen von: %s", a);
    }
    if (reason == DLL_PROCESS_DETACH) CloseShared();
    return TRUE;
}
