#pragma once
// Gemeinsamer Speicher zwischen facetrack.exe (schreibt) und NPClient64.dll (liest, in DCS).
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
};
