#include "dcs_output.h"

#include <windows.h>

#include <cstring>
#include <cwctype>

namespace {
const wchar_t kKey[] = L"Software\\NaturalPoint\\NATURALPOINT\\NPClient Location";
const wchar_t kBackup[] = L"FaceTrackPreviousPath";

std::wstring ReadValue(HKEY key, const wchar_t* name) {
    wchar_t buf[1024];
    DWORD size = sizeof(buf), type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(buf), &size) != ERROR_SUCCESS ||
        type != REG_SZ) {
        return {};
    }
    buf[(sizeof(buf) / sizeof(wchar_t)) - 1] = 0;
    return buf;
}

bool WriteValue(HKEY key, const wchar_t* name, const std::wstring& v) {
    return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()),
                          static_cast<DWORD>((v.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

bool SamePath(std::wstring a, std::wstring b) {
    for (auto* s : {&a, &b}) {
        for (auto& c : *s) c = (c == L'\\') ? L'/' : static_cast<wchar_t>(towlower(c));
        if (!s->empty() && s->back() != L'/') s->push_back(L'/');
    }
    return a == b;
}
}  // namespace

DcsOutput::~DcsOutput() { Close(); }

bool DcsOutput::Open(std::string& error) {
    Close();
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(FaceTrackShared),
                                  FACETRACK_SHM_NAME);
    if (!h) {
        error = "Could not create shared memory";
        return false;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // Ein zweiter facetrack.exe läuft schon
        CloseHandle(h);
        error = "facetrack.exe is already running";
        return false;
    }
    shm_ = static_cast<FaceTrackShared*>(MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(FaceTrackShared)));
    if (!shm_) {
        CloseHandle(h);
        error = "Could not map shared memory";
        return false;
    }
    map_ = h;
    std::memset(const_cast<FaceTrackShared*>(shm_), 0, sizeof(FaceTrackShared));
    shm_->magic = kFaceTrackMagic;
    shm_->version = kFaceTrackVersion;
    shm_->tickMs = GetTickCount64();
    InterlockedExchange(&shm_->alive, 1);
    return true;
}

void DcsOutput::Close() {
    if (shm_) {
        InterlockedExchange(&shm_->alive, 0);
        UnmapViewOfFile(shm_);
        shm_ = nullptr;
    }
    if (map_) {
        CloseHandle(static_cast<HANDLE>(map_));
        map_ = nullptr;
    }
}

void DcsOutput::Write(const HeadPose& p, const AxisSigns& s) {
    if (!shm_) return;
    InterlockedIncrement(&shm_->seq);  // ungerade: wird geschrieben
    MemoryBarrier();
    if (p.valid) {
        shm_->yaw = p.yaw * s.yaw;
        shm_->pitch = p.pitch * s.pitch;
        shm_->roll = p.roll * s.roll;
        shm_->x = p.x * s.x;
        shm_->y = p.y * s.y;
        shm_->z = p.z * s.z;
    }
    shm_->tickMs = GetTickCount64();
    MemoryBarrier();
    InterlockedIncrement(&shm_->seq);  // gerade: fertig
    InterlockedIncrement(&shm_->frame);
}

bool DcsOutput::TakeRecenterRequest() { return shm_ && InterlockedExchange(&shm_->recenter, 0) != 0; }

std::wstring ReadNpClientPath() {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kKey, 0, KEY_READ, &key) != ERROR_SUCCESS) return {};
    std::wstring v = ReadValue(key, L"Path");
    RegCloseKey(key);
    return v;
}

bool RegisterNpClient(const std::wstring& dllDir, std::wstring& previous, std::string& error) {
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kKey, 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS) {
        error = "Could not open registry key";
        return false;
    }
    std::wstring path = dllDir;
    for (auto& c : path)
        if (c == L'\\') c = L'/';
    if (path.empty() || path.back() != L'/') path.push_back(L'/');

    previous = ReadValue(key, L"Path");
    bool ok = true;
    // Fremden Eintrag (z. B. opentrack oder TrackIR) sichern, nur einmal
    if (!previous.empty() && !SamePath(previous, path) && ReadValue(key, kBackup).empty()) {
        ok = WriteValue(key, kBackup, previous);
    }
    ok = ok && WriteValue(key, L"Path", path);
    RegCloseKey(key);
    if (!ok) error = "Could not write registry value";
    return ok;
}

bool UnregisterNpClient(std::wstring& restored, std::string& error) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kKey, 0, KEY_READ | KEY_WRITE, &key) != ERROR_SUCCESS) {
        restored.clear();
        return true;  // nichts eingetragen
    }
    restored = ReadValue(key, kBackup);
    bool ok = WriteValue(key, L"Path", restored);
    RegDeleteValueW(key, kBackup);
    RegCloseKey(key);
    if (!ok) error = "Could not write registry value";
    return ok;
}
