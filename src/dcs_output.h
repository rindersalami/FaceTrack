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
    long FtReads() const { return shm_ ? shm_->ftReads : 0; }
    long FtGameId() const { return shm_ ? shm_->ftGameId : 0; }

private:
    void* map_ = nullptr;
    FaceTrackShared* shm_ = nullptr;
    void* ftMap_ = nullptr;  // FreeTrack-Speicher "FT_SharedMem"
    void* ftMutex_ = nullptr;
    FTHeap* ft_ = nullptr;
};

// Registry: HKCU\Software\NaturalPoint\NATURALPOINT\NPClient Location, Wert "Path"
std::wstring ReadNpClientPath();
// Trägt dllDir ein; ein bisheriger fremder Eintrag wird in "FaceTrackPreviousPath" gesichert.
bool RegisterNpClient(const std::wstring& dllDir, std::wstring& previous, std::string& error);
// Stellt den gesicherten Eintrag wieder her (oder leert ihn).
bool UnregisterNpClient(std::wstring& restored, std::string& error);

// Dasselbe für FreeTrack-Spiele: HKCU\Software\Freetrack\FreeTrackClient, Wert "Path"
std::wstring ReadFreeTrackPath();
bool RegisterFreeTrack(const std::wstring& dllDir, std::wstring& previous, std::string& error);
bool UnregisterFreeTrack(std::wstring& restored, std::string& error);
