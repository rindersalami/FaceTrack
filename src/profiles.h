#pragma once
// Profile (wie bei opentrack): jede .ini in Dokumente\FaceTrack ist ein Profil.
// Dazu der Import einer opentrack-Profildatei (.ini) in ein FaceTrack-Profil.

#include <string>
#include <vector>

#include "settings.h"

std::wstring ProfilesDir();                     // Dokumente\FaceTrack (wird angelegt)
std::vector<std::wstring> ListProfiles();       // Namen ohne .ini, sortiert
std::wstring ProfilePath(const std::wstring& name);
std::wstring UniqueProfileName(const std::wstring& base);  // "DCS", "DCS (2)", ...

// Liest eine opentrack-Profildatei und rechnet sie in FaceTrack-Einstellungen um.
// base: Ausgangswerte (z. B. aktuelle Einstellungen), cameras: Namen der Kameras.
// notes: Zusammenfassung, was übernommen wurde und was nicht.
bool ImportOpenTrack(const std::wstring& path, const Settings& base, const std::vector<std::wstring>& cameras,
                     Settings& out, std::wstring& notes, std::string& error);
