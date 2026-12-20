#pragma once
// Gemeinsamer Speicher zwischen facetrack.exe (schreibt) und den Spiele-DLLs (lesen):
// NPClient.dll / NPClient64.dll (TrackIR) und FreeTrackClient.dll / FreeTrackClient64.dll (FreeTrack).
// Aufbau ist in 32 und 64 Bit gleich (nur feste Typen, keine Zeiger).
// Werte sind bereits in TrackIR-Richtung umgerechnet: Winkel in Grad, Position in cm.
//
// Schreibschutz per Sequenzzähler ("seqlock"): ungerade = wird gerade geschrieben.

#include <windows.h>

#include <cstdint>

#define FACETRACK_SHM_NAME L"FaceTrack_Pose_v1"

constexpr uint32_t kFaceTrackMagic = 0x4B525446;  // "FTRK"
constexpr uint32_t kFaceTrackVersion = 1;

struct FaceTrackShared {
    uint32_t magic;
    uint32_t version;
    volatile LONG seq;
    float yaw, pitch, roll;  // Grad
    float x, y, z;           // cm
    volatile LONG frame;     // erhöht sich mit jedem neuen Kamerabild
    volatile LONG alive;     // 1 solange facetrack.exe läuft
    uint64_t tickMs;         // GetTickCount64() beim letzten Schreiben
    volatile LONG gameId;    // vom Spiel gemeldet (NP_RegisterProgramProfileID), nur zur Info
    volatile LONG gameReads; // Anzahl NP_GetData-Aufrufe, nur zur Info
    volatile LONG recenter;  // Spiel ruft NP_ReCenter -> 1, der Tracker zentriert und setzt 0
    volatile LONG ftReads;   // Anzahl FTGetData-Aufrufe (FreeTrack-Spiele), nur zur Info
    volatile LONG ftGameId;  // von einem FreeTrack-Spiel gemeldet (FTReportName), nur zur Info
};
static_assert(sizeof(FaceTrackShared) == 80, "gleicher Aufbau in 32 und 64 Bit");

// FreeTrack-Speicher (wie opentrack freetrackclient/fttypes.h), für Programme, die ihn direkt lesen.
// Winkel in Radiant (Yaw/Roll positiv nach links, Pitch positiv nach oben), Position in mm.
#define FREETRACK_HEAP L"FT_SharedMem"
#define FREETRACK_MUTEX L"FT_Mutext"
struct FTData {
    uint32_t DataID;
    int32_t CamWidth;
    int32_t CamHeight;
    float Yaw, Pitch, Roll, X, Y, Z;
    float RawYaw, RawPitch, RawRoll, RawX, RawY, RawZ;
    float X1, Y1, X2, Y2, X3, Y3, X4, Y4;
};
struct FTHeap {
    FTData data;
    int32_t GameID;
    union {
        unsigned char table[8];
        int32_t table_ints[2];
    };
    int32_t GameID2;
};
