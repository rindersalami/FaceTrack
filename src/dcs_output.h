#pragma once
// Ausgabe an DCS: schreibt die Pose in den gemeinsamen Speicher (für NPClient64.dll)
// und verwaltet den Registry-Eintrag, über den DCS die DLL findet.

#include <string>

#include "pose.h"
#include "shared_pose.h"

// Vorzeichen je Achse: +1 oder -1. Die Standardwerte drehen unsere Kamera-Achsen
// in TrackIR-Richtung; mit --flip-... in facetrack.exe einzeln umkehrbar.
struct AxisSigns {
    float yaw = -1, pitch = -1, roll = 1, x = -1, y = -1, z = 1;
};

class DcsOutput {
public:
    ~DcsOutput();
    bool Open(std::string& error);
    void Close();

    // Neue Pose schreiben (valid == false: letzte Pose halten, aber "lebt" melden)
    void Write(const HeadPose& p, const AxisSigns& s);
    // true, wenn das Spiel NP_ReCenter aufgerufen hat (setzt die Anfrage zurück)
    bool TakeRecenterRequest();
    long GameReads() const { return shm_ ? shm_->gameReads : 0; }
    long GameId() const { return shm_ ? shm_->gameId : 0; }

private:
    void* map_ = nullptr;
    FaceTrackShared* shm_ = nullptr;
};

// Registry: HKCU\Software\NaturalPoint\NATURALPOINT\NPClient Location, Wert "Path"
std::wstring ReadNpClientPath();
// Trägt dllDir ein; ein bisheriger fremder Eintrag wird in "FaceTrackPreviousPath" gesichert.
bool RegisterNpClient(const std::wstring& dllDir, std::wstring& previous, std::string& error);
// Stellt den gesicherten Eintrag wieder her (oder leert ihn).
bool UnregisterNpClient(std::wstring& restored, std::string& error);
