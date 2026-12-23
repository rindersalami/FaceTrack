#include "dcs_output.h"

#include "game_data.h"

#include <windows.h>

#include <cstring>
#include <cwctype>

namespace {
const wchar_t kKey[] = L"Software\\NaturalPoint\\NATURALPOINT\\NPClient Location";
const wchar_t kFtKey[] = L"Software\\Freetrack\\FreeTrackClient";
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
    const bool existed = GetLastError() == ERROR_ALREADY_EXISTS;
    shm_ = static_cast<FaceTrackShared*>(MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(FaceTrackShared)));
    if (!shm_) {
        CloseHandle(h);
        error = "Could not map shared memory";
        return false;
    }
    // Den Speicher gibt es schon: entweder schreibt gerade ein zweites facetrack.exe (250-mal pro Sekunde),
    // oder ein laufendes Spiel hält ihn vom letzten Mal offen. Dann einfach weiterbenutzen.
    if (existed && shm_->alive && GetTickCount64() - shm_->tickMs < 1000) {
        UnmapViewOfFile(shm_);
        shm_ = nullptr;
        CloseHandle(h);
        error = "facetrack.exe is already running";
        return false;
    }
    map_ = h;
    if (existed && shm_->magic == kFaceTrackMagic && shm_->version == kFaceTrackVersion) {
        // Spiele-Nummer und Zähler behalten: das Spiel meldet sich nur einmal an
        if (shm_->seq & 1) InterlockedIncrement(&shm_->seq);  // beim Schreiben abgebrochen
        InterlockedIncrement(&shm_->seq);
        shm_->yaw = shm_->pitch = shm_->roll = shm_->x = shm_->y = shm_->z = 0;
        InterlockedIncrement(&shm_->seq);
        InterlockedExchange(&shm_->recenter, 0);
    } else {
        std::memset(const_cast<FaceTrackShared*>(shm_), 0, sizeof(FaceTrackShared));
    }
    shm_->magic = kFaceTrackMagic;
    shm_->version = kFaceTrackVersion;
    shm_->tickMs = GetTickCount64();
    InterlockedExchange(&shm_->alive, 1);

    // FreeTrack-Speicher (für Programme, die ihn direkt lesen); Fehler hier sind nicht schlimm
    if (HANDLE fm = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(FTHeap), FREETRACK_HEAP)) {
        ft_ = static_cast<FTHeap*>(MapViewOfFile(fm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(FTHeap)));
        if (ft_) {
            ftMap_ = fm;
            ftMutex_ = CreateMutexW(nullptr, FALSE, FREETRACK_MUTEX);
            ft_->data.DataID = 1;
            ft_->data.CamWidth = 100;
            ft_->data.CamHeight = 250;
            ft_->GameID2 = 0;
            ft_->table_ints[0] = ft_->table_ints[1] = 0;
        } else {
            CloseHandle(fm);
        }
    }
    return true;
}

void DcsOutput::Close() {
    if (ft_) {
        UnmapViewOfFile(ft_);
        ft_ = nullptr;
    }
    if (ftMutex_) {
        CloseHandle(static_cast<HANDLE>(ftMutex_));
        ftMutex_ = nullptr;
    }
    if (ftMap_) {
        CloseHandle(static_cast<HANDLE>(ftMap_));
        ftMap_ = nullptr;
    }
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

    if (ft_) {
        constexpr float d2r = 3.14159265358979f / 180.0f;
        const bool locked = ftMutex_ && WaitForSingleObject(static_cast<HANDLE>(ftMutex_), 4) == WAIT_OBJECT_0;
        FTData& d = ft_->data;
        d.Yaw = d.RawYaw = shm_->yaw * d2r;
        d.Pitch = d.RawPitch = shm_->pitch * d2r;
        d.Roll = d.RawRoll = shm_->roll * d2r;
        d.X = d.RawX = shm_->x * 10.0f;
        d.Y = d.RawY = shm_->y * 10.0f;
        d.Z = d.RawZ = shm_->z * 10.0f;
        if (++d.DataID > (1u << 29)) d.DataID = 1;
        // Spiele-ID-Abgleich wie opentrack: Schlüssel eintragen, dann GameID2 setzen
        const int32_t id = ft_->GameID;
        if (id != ft_->GameID2) {
            const GameInfo* gi = FindGame(id);
            for (int i = 0; i < 8; ++i) ft_->table[i] = gi && gi->hasKey ? gi->key[i] : 0;
            MemoryBarrier();
            ft_->GameID2 = id;
        }
        if (locked) ReleaseMutex(static_cast<HANDLE>(ftMutex_));
    }
}

bool DcsOutput::TakeRecenterRequest() { return shm_ && InterlockedExchange(&shm_->recenter, 0) != 0; }

namespace {
std::wstring ReadPath(const wchar_t* regKey) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, regKey, 0, KEY_READ, &key) != ERROR_SUCCESS) return {};
    std::wstring v = ReadValue(key, L"Path");
    RegCloseKey(key);
    return v;
}

bool RegisterPath(const wchar_t* regKey, const std::wstring& dllDir, std::wstring& previous, std::string& error) {
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, regKey, 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &key, nullptr) !=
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

bool UnregisterPath(const wchar_t* regKey, std::wstring& restored, std::string& error) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, regKey, 0, KEY_READ | KEY_WRITE, &key) != ERROR_SUCCESS) {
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
}  // namespace

std::wstring ReadNpClientPath() { return ReadPath(kKey); }
bool RegisterNpClient(const std::wstring& d, std::wstring& p, std::string& e) { return RegisterPath(kKey, d, p, e); }
bool UnregisterNpClient(std::wstring& r, std::string& e) { return UnregisterPath(kKey, r, e); }
std::wstring ReadFreeTrackPath() { return ReadPath(kFtKey); }
bool RegisterFreeTrack(const std::wstring& d, std::wstring& p, std::string& e) { return RegisterPath(kFtKey, d, p, e); }
bool UnregisterFreeTrack(std::wstring& r, std::string& e) { return UnregisterPath(kFtKey, r, e); }
