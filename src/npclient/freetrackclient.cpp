// Eigene FreeTrack-Schnittstelle (FreeTrackClient.dll / FreeTrackClient64.dll) für FaceTrack.
// FreeTrack-Spiele (z. B. ARMA, ältere Simulatoren) laden diese DLL über
//   HKCU\Software\Freetrack\FreeTrackClient  ->  Path
// und rufen FTGetData auf. Die Werte kommen aus dem gemeinsamen Speicher von facetrack.exe.
// Schnittstelle wie opentrack freetrackclient/freetrackclient.c (ISC-Lizenz).

#include <windows.h>

#include <cstring>

#include "../shared_pose.h"

namespace {

HANDLE g_map = nullptr;
FaceTrackShared* g_shm = nullptr;
bool g_writable = false;
ULONGLONG g_lastOpenTry = 0;
uint32_t g_dataId = 0;
LONG g_lastFrame = -1;
FTData g_last{};
constexpr float kDegToRad = 3.14159265358979f / 180.0f;

bool OpenShared() {
    if (g_shm) return true;
    const ULONGLONG now = GetTickCount64();
    if (now - g_lastOpenTry < 1000) return false;
    g_lastOpenTry = now;
    g_writable = true;
    g_map = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, FACETRACK_SHM_NAME);
    if (!g_map) {
        g_writable = false;
        g_map = OpenFileMappingW(FILE_MAP_READ, FALSE, FACETRACK_SHM_NAME);
    }
    if (!g_map) return false;
    g_shm = static_cast<FaceTrackShared*>(
        MapViewOfFile(g_map, g_writable ? (FILE_MAP_READ | FILE_MAP_WRITE) : FILE_MAP_READ, 0, 0, sizeof(FaceTrackShared)));
    if (!g_shm || g_shm->magic != kFaceTrackMagic || g_shm->version != kFaceTrackVersion) {
        if (g_shm) UnmapViewOfFile(g_shm);
        CloseHandle(g_map);
        g_shm = nullptr;
        g_map = nullptr;
        return false;
    }
    return true;
}

void CloseShared() {
    if (g_shm) UnmapViewOfFile(g_shm);
    if (g_map) CloseHandle(g_map);
    g_shm = nullptr;
    g_map = nullptr;
}

}  // namespace

#ifdef _WIN64
#define FT_EXPORT(t) extern "C" t
#else
#define FT_EXPORT(t) extern "C" t __stdcall
#endif

FT_EXPORT(BOOL) FTGetData(FTData* data) {
    if (!data) return FALSE;
    if (OpenShared()) {
        if (g_writable) InterlockedIncrement(&g_shm->ftReads);
        float v[6] = {};
        LONG frame = 0;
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
            frame = g_shm->frame;
            MemoryBarrier();
            ok = (g_shm->seq == s1);
        }
        const bool fresh = g_shm->alive && (GetTickCount64() - g_shm->tickMs) < 1000;
        if (!g_shm->alive) CloseShared();
        if (ok && fresh) {
            // gleiche Richtung wie TrackIR (opentrack: NPClient = FreeTrack * 16383 / pi)
            g_last.Yaw = g_last.RawYaw = v[0] * kDegToRad;
            g_last.Pitch = g_last.RawPitch = v[1] * kDegToRad;
            g_last.Roll = g_last.RawRoll = v[2] * kDegToRad;
            g_last.X = g_last.RawX = v[3] * 10.0f;  // cm -> mm
            g_last.Y = g_last.RawY = v[4] * 10.0f;
            g_last.Z = g_last.RawZ = v[5] * 10.0f;
            if (frame != g_lastFrame) {
                g_lastFrame = frame;
                if (++g_dataId > (1u << 29)) g_dataId = 1;
            }
        }
    }
    g_last.DataID = g_dataId;
    g_last.CamWidth = 100;  // wie opentrack
    g_last.CamHeight = 250;
    std::memcpy(data, &g_last, sizeof(FTData));
    return TRUE;
}

FT_EXPORT(void) FTReportName(int id) {
    if (OpenShared() && g_writable) InterlockedExchange(&g_shm->ftGameId, id);
}
FT_EXPORT(void) FTReportID(int id) { FTReportName(id); }
FT_EXPORT(const char*) FTGetDllVersion() { return "1.0.0.0"; }
FT_EXPORT(const char*) FTProvider() { return "FreeTrack"; }

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(inst);
    if (reason == DLL_PROCESS_DETACH) CloseShared();
    return TRUE;
}
