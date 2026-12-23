// FaceTrack Setup: installs FaceTrack for the current user (no admin rights needed)
// and uninstalls it again. All files are packed into this .exe as resources
// (list in resource 1 "setup_manifest.txt": "<id> <app|profile> <relative path>").
//
//   FaceTrack_Setup.exe                 installer window
//   uninstall.exe --uninstall           uninstall (copies itself to %TEMP% first)
//   FaceTrack_Setup.exe --extract DIR   only unpack the app files (for testing)

#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../src/ui.h"

namespace {

constexpr wchar_t kUninstKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\FaceTrack";
constexpr wchar_t kNpKey[] = L"Software\\NaturalPoint\\NATURALPOINT\\NPClient Location";
constexpr wchar_t kNpBackup[] = L"FaceTrackPreviousPath";
constexpr wchar_t kFtKey[] = L"Software\\Freetrack\\FreeTrackClient";  // FreeTrack-Spiele
constexpr wchar_t kAppClass[] = L"FaceTrackMain";
constexpr UINT kAppQuit = WM_APP + 3;  // wie in app_main.cpp
constexpr wchar_t kVersion[] = L"1.6.0";

constexpr UINT WM_SETUP_PROGRESS = WM_APP + 10;
constexpr UINT WM_SETUP_DONE = WM_APP + 11;

enum { IdPath = 100, IdBrowse, IdDesktop, IdLaunch, IdInstall, IdCancel, IdUninstall };

struct Entry {
    int id = 0;
    bool profile = false;
    std::wstring rel;
};

// ---------- Hilfen ----------

std::wstring Known(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p))) s = p;
    CoTaskMemFree(p);
    return s;
}

std::wstring SelfPath() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return p;
}

std::wstring Parent(const std::wstring& p) {
    const size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? std::wstring() : p.substr(0, s);
}

bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool MakeDirs(const std::wstring& d) {
    const int r = SHCreateDirectoryExW(nullptr, d.c_str(), nullptr);
    return r == ERROR_SUCCESS || r == ERROR_ALREADY_EXISTS || r == ERROR_FILE_EXISTS;
}

std::wstring Normal(std::wstring p) {
    for (auto& c : p) c = (c == L'/') ? L'\\' : static_cast<wchar_t>(towlower(c));
    while (!p.empty() && p.back() == L'\\') p.pop_back();
    return p;
}
bool SamePath(const std::wstring& a, const std::wstring& b) { return Normal(a) == Normal(b); }

std::vector<Entry> Manifest() {
    std::vector<Entry> out;
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(1), RT_RCDATA);
    if (!r) return out;
    const char* p = static_cast<const char*>(LockResource(LoadResource(nullptr, r)));
    const std::string text(p, SizeofResource(nullptr, r));
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const size_t a = line.find(' '), b = line.find(' ', a + 1);
        if (a == std::string::npos || b == std::string::npos) continue;
        Entry e;
        e.id = atoi(line.substr(0, a).c_str());
        e.profile = line.substr(a + 1, b - a - 1) == "profile";
        const std::string rel = line.substr(b + 1);
        e.rel.assign(rel.begin(), rel.end());
        for (auto& c : e.rel)
            if (c == L'/') c = L'\\';
        out.push_back(e);
    }
    return out;
}

bool Resource(int id, const void*& data, DWORD& size) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!r) return false;
    data = LockResource(LoadResource(nullptr, r));
    size = SizeofResource(nullptr, r);
    return data != nullptr;
}

// Schreibt eine Datei; wartet kurz, falls sie noch von einem beendeten Programm gesperrt ist.
bool WriteAll(const std::wstring& path, const void* data, DWORD size) {
    for (int attempt = 0; attempt < 30; ++attempt) {
        HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD done = 0;
            const BOOL ok = WriteFile(f, data, size, &done, nullptr);
            CloseHandle(f);
            if (ok && done == size) return true;
        }
        Sleep(100);
    }
    return false;
}

bool RemoveFile(const std::wstring& path) {
    if (!Exists(path)) return true;
    for (int attempt = 0; attempt < 30; ++attempt) {
        if (DeleteFileW(path.c_str())) return true;
        Sleep(100);
    }
    return false;
}

// Laufendes FaceTrack sauber beenden (Fenster bekommt die Beenden-Nachricht)
void QuitRunningApp() {
    for (int round = 0; round < 3; ++round) {
        HWND w = FindWindowW(kAppClass, nullptr);
        if (!w) return;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, pid);
        PostMessageW(w, kAppQuit, 0, 0);
        if (proc) {
            WaitForSingleObject(proc, 5000);
            CloseHandle(proc);
        } else {
            Sleep(1500);
        }
    }
}

// ---------- Registry ----------

std::wstring RegRead(HKEY root, const wchar_t* key, const wchar_t* name) {
    wchar_t buf[1024] = {};
    DWORD size = sizeof(buf) - sizeof(wchar_t);
    if (RegGetValueW(root, key, name, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return {};
    return buf;
}

void RegSz(HKEY k, const wchar_t* name, const std::wstring& v) {
    RegSetValueExW(k, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()),
                   static_cast<DWORD>((v.size() + 1) * sizeof(wchar_t)));
}
void RegDw(HKEY k, const wchar_t* name, DWORD v) {
    RegSetValueExW(k, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
}

// FaceTrack als TrackIR-Schnittstelle eintragen (fremden Eintrag einmal sichern) – wie die App selbst
void RegisterPath(const wchar_t* regKey, const std::wstring& dir) {
    std::wstring path = dir;
    for (auto& c : path)
        if (c == L'\\') c = L'/';
    if (path.back() != L'/') path.push_back(L'/');
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, regKey, 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return;
    const std::wstring prev = RegRead(HKEY_CURRENT_USER, regKey, L"Path");
    if (!prev.empty() && !SamePath(prev, path) && RegRead(HKEY_CURRENT_USER, regKey, kNpBackup).empty())
        RegSz(k, kNpBackup, prev);
    RegSz(k, L"Path", path);
    RegCloseKey(k);
}

// Nur zurücksetzen, wenn der Eintrag auf diese Installation zeigt
void UnregisterPath(const wchar_t* regKey, const std::wstring& dir) {
    if (!SamePath(RegRead(HKEY_CURRENT_USER, regKey, L"Path"), dir)) return;
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, regKey, 0, KEY_READ | KEY_WRITE, &k) != ERROR_SUCCESS) return;
    RegSz(k, L"Path", RegRead(HKEY_CURRENT_USER, regKey, kNpBackup));
    RegDeleteValueW(k, kNpBackup);
    RegCloseKey(k);
}

// ---------- Symbol und Verknüpfungen ----------

// Programmsymbol als .ico speichern (für Verknüpfungen und "Apps")
bool WriteIcon(const std::wstring& path) {
    const int sizes[] = {16, 32, 48, 256};
    std::vector<std::vector<BYTE>> images;
    HDC dc = GetDC(nullptr);
    for (int s : sizes) {
        HICON icon = ui::AppIcon(s);
        ICONINFO ii{};
        if (!icon || !GetIconInfo(icon, &ii)) continue;
        std::vector<BYTE> img(sizeof(BITMAPINFOHEADER));
        auto* h = reinterpret_cast<BITMAPINFOHEADER*>(img.data());
        BITMAPINFO bi{};
        bi.bmiHeader = {sizeof(BITMAPINFOHEADER), s, s, 1, 32, BI_RGB};
        std::vector<BYTE> color(static_cast<size_t>(s) * s * 4);
        GetDIBits(dc, ii.hbmColor, 0, s, color.data(), &bi, DIB_RGB_COLORS);
        struct {
            BITMAPINFOHEADER h;
            RGBQUAD c[2];
        } mi{};
        mi.h = {sizeof(BITMAPINFOHEADER), s, s, 1, 1, BI_RGB};
        const int maskRow = ((s + 31) / 32) * 4;
        std::vector<BYTE> mask(static_cast<size_t>(maskRow) * s);
        GetDIBits(dc, ii.hbmMask, 0, s, mask.data(), reinterpret_cast<BITMAPINFO*>(&mi), DIB_RGB_COLORS);
        // Alpha aus der Maske, damit der Rand weich und transparent ist
        bool hasAlpha = false;
        for (size_t i = 3; i < color.size(); i += 4) hasAlpha |= color[i] != 0;
        if (!hasAlpha) {
            for (int y = 0; y < s; ++y)
                for (int x = 0; x < s; ++x) {
                    const bool transparent = (mask[static_cast<size_t>(y) * maskRow + x / 8] >> (7 - x % 8)) & 1;
                    color[(static_cast<size_t>(y) * s + x) * 4 + 3] = transparent ? 0 : 255;
                }
        }
        h = reinterpret_cast<BITMAPINFOHEADER*>(img.data());
        *h = {sizeof(BITMAPINFOHEADER), s, s * 2, 1, 32, BI_RGB};
        img.insert(img.end(), color.begin(), color.end());
        img.insert(img.end(), mask.begin(), mask.end());
        images.push_back(std::move(img));
        DeleteObject(ii.hbmColor);
        DeleteObject(ii.hbmMask);
        DestroyIcon(icon);
    }
    ReleaseDC(nullptr, dc);
    if (images.empty()) return false;

    std::vector<BYTE> file(6 + 16 * images.size());
    auto put16 = [&](size_t at, WORD v) { memcpy(&file[at], &v, 2); };
    auto put32 = [&](size_t at, DWORD v) { memcpy(&file[at], &v, 4); };
    put16(2, 1);
    put16(4, static_cast<WORD>(images.size()));
    DWORD offset = static_cast<DWORD>(file.size());
    for (size_t i = 0; i < images.size(); ++i) {
        const auto* h = reinterpret_cast<const BITMAPINFOHEADER*>(images[i].data());
        const size_t e = 6 + 16 * i;
        file[e] = static_cast<BYTE>(h->biWidth >= 256 ? 0 : h->biWidth);
        file[e + 1] = static_cast<BYTE>(h->biWidth >= 256 ? 0 : h->biWidth);
        put16(e + 4, 1);
        put16(e + 6, 32);
        put32(e + 8, static_cast<DWORD>(images[i].size()));
        put32(e + 12, offset);
        offset += static_cast<DWORD>(images[i].size());
    }
    for (const auto& img : images) file.insert(file.end(), img.begin(), img.end());
    return WriteAll(path, file.data(), static_cast<DWORD>(file.size()));
}

bool Shortcut(const std::wstring& lnk, const std::wstring& target, const std::wstring& icon) {
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return false;
    link->SetPath(target.c_str());
    link->SetWorkingDirectory(Parent(target).c_str());
    link->SetDescription(L"Webcam head tracking for DCS");
    link->SetIconLocation(icon.c_str(), 0);
    IPersistFile* file = nullptr;
    bool ok = false;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
        ok = SUCCEEDED(file->Save(lnk.c_str(), TRUE));
        file->Release();
    }
    link->Release();
    return ok;
}

std::wstring StartMenuLink() { return Known(FOLDERID_Programs) + L"\\FaceTrack.lnk"; }
std::wstring DesktopLink() { return Known(FOLDERID_Desktop) + L"\\FaceTrack.lnk"; }
std::wstring ProfileDir() { return Known(FOLDERID_Documents) + L"\\FaceTrack"; }

// ---------- Installieren ----------

struct Options {
    std::wstring dir;
    bool desktop = true;
    bool registerAll = true;  // false = nur entpacken (--extract)
};

// Gibt eine Fehlermeldung zurück (leer = erfolgreich)
std::wstring Install(const Options& o, HWND progressTo) {
    const auto list = Manifest();
    if (list.empty()) return L"The setup file is damaged (no content).";
    if (o.registerAll) QuitRunningApp();
    if (!MakeDirs(o.dir)) return L"Could not create the folder:\n" + o.dir;

    ULONGLONG total = 0;
    for (size_t i = 0; i < list.size(); ++i) {
        const Entry& e = list[i];
        const void* data = nullptr;
        DWORD size = 0;
        if (!Resource(e.id, data, size)) return L"The setup file is damaged (" + e.rel + L").";
        if (e.profile) {
            if (o.registerAll) {
                const std::wstring p = ProfileDir() + L"\\" + e.rel;
                MakeDirs(Parent(p));
                if (!Exists(p)) WriteAll(p, data, size);  // eigene Profile bleiben erhalten
            }
        } else {
            const std::wstring p = o.dir + L"\\" + e.rel;
            MakeDirs(Parent(p));
            if (!WriteAll(p, data, size))
                return L"Could not write " + e.rel + L".\n\nIf DCS is running, close it and try again.";
            total += size;
        }
        if (progressTo) PostMessageW(progressTo, WM_SETUP_PROGRESS, (i + 1) * 100 / (list.size() + 1), 0);
    }
    const std::wstring exe = o.dir + L"\\facetrack.exe";
    const std::wstring ico = o.dir + L"\\FaceTrack.ico";
    WriteIcon(ico);
    if (!o.registerAll) return {};

    const std::wstring self = SelfPath(), uninst = o.dir + L"\\uninstall.exe";
    if (!SamePath(self, uninst) && !CopyFileW(self.c_str(), uninst.c_str(), FALSE))
        return L"Could not write uninstall.exe.";

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Shortcut(StartMenuLink(), exe, ico);
    if (o.desktop) Shortcut(DesktopLink(), exe, ico);
    CoUninitialize();

    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstKey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegSz(k, L"DisplayName", L"FaceTrack");
        RegSz(k, L"DisplayVersion", kVersion);
        RegSz(k, L"Publisher", L"FaceTrack");
        RegSz(k, L"DisplayIcon", ico);
        RegSz(k, L"InstallLocation", o.dir);
        RegSz(k, L"UninstallString", L"\"" + uninst + L"\" --uninstall");
        RegDw(k, L"NoModify", 1);
        RegDw(k, L"NoRepair", 1);
        RegDw(k, L"EstimatedSize", static_cast<DWORD>(total / 1024));
        RegCloseKey(k);
    }
    RegisterPath(kNpKey, o.dir);  // TrackIR-Spiele; die App prüft das zusätzlich bei jedem Start
    RegisterPath(kFtKey, o.dir);  // FreeTrack-Spiele
    if (progressTo) PostMessageW(progressTo, WM_SETUP_PROGRESS, 100, 0);
    return {};
}

// ---------- Deinstallieren ----------

int Uninstall(const std::wstring& dir, const std::wstring& launcher, bool selfDelete = true) {
    // Warten, bis die gestartete uninstall.exe beendet ist
    const std::wstring msgTitle = L"FaceTrack Uninstall";
    if (MessageBoxW(nullptr, L"Remove FaceTrack from this computer?", msgTitle.c_str(), MB_YESNO | MB_ICONQUESTION) != IDYES)
        return 0;
    const bool profiles =
        MessageBoxW(nullptr,
                    (L"Also delete your profiles?\n\n" + ProfileDir() + L"\n\nChoose No to keep them for a later install.").c_str(),
                    msgTitle.c_str(), MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;

    QuitRunningApp();
    UnregisterPath(kNpKey, dir);
    UnregisterPath(kFtKey, dir);

    std::vector<std::wstring> failed;
    auto del = [&](const std::wstring& p) {
        if (!RemoveFile(p)) failed.push_back(p);
    };
    for (const Entry& e : Manifest())
        if (!e.profile) del(dir + L"\\" + e.rel);
    for (const wchar_t* f : {L"settings.ini", L"FaceTrack.ico", L"FaceTrack_npclient.log"}) del(dir + L"\\" + f);
    del(launcher);
    RemoveDirectoryW((dir + L"\\models").c_str());
    RemoveDirectoryW(dir.c_str());

    DeleteFileW(StartMenuLink().c_str());
    DeleteFileW(DesktopLink().c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstKey);

    if (profiles) {
        const std::wstring pd = ProfileDir();
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((pd + L"\\*.ini").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do DeleteFileW((pd + L"\\" + fd.cFileName).c_str());
            while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        RemoveDirectoryW(pd.c_str());
    }

    std::wstring msg = L"FaceTrack was removed.";
    if (!failed.empty()) {
        msg = L"FaceTrack was removed, but some files are still in use (is DCS running?):\n";
        for (const auto& f : failed) msg += L"\n" + f;
        msg += L"\n\nYou can delete them by hand later.";
    }
    MessageBoxW(nullptr, msg.c_str(), msgTitle.c_str(), failed.empty() ? MB_ICONINFORMATION : MB_ICONWARNING);

    if (!selfDelete) return 0;
    // Diese temporäre Kopie löscht sich nach dem Beenden selbst
    std::wstring cmd = L"cmd.exe /c ping -n 3 127.0.0.1 >nul & del /f /q \"" + SelfPath() + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return 0;
}

// ---------- Fenster ----------

struct State {
    HWND wnd = nullptr, path = nullptr, desktop = nullptr, launch = nullptr, install = nullptr, cancel = nullptr,
         browse = nullptr, uninstall = nullptr;
    int progress = -1;  // -1 = noch nicht gestartet
    bool busy = false, done = false, update = false;
    std::wstring status;
} s;

using ui::S;

void Paint(HWND h) {
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    HDC dc = CreateCompatibleDC(wdc);
    HBITMAP bmp = CreateCompatibleBitmap(wdc, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(dc, bmp);
    HBRUSH bg = CreateSolidBrush(ui::C.bg);
    FillRect(dc, &rc, bg);
    DeleteObject(bg);

    HICON icon = ui::AppIcon(S(40));
    DrawIconEx(dc, S(28), S(24), icon, S(40), S(40), 0, nullptr, DI_NORMAL);
    DestroyIcon(icon);
    ui::Text(dc, L"FaceTrack Setup", {S(80), S(20), rc.right, S(50)}, ui::fTitle, ui::C.text, DT_LEFT | DT_SINGLELINE);
    ui::Text(dc, s.update ? L"Update the installed FaceTrack" : L"Webcam head tracking for DCS",
             {S(81), S(48), rc.right, S(70)}, ui::fSmall, ui::C.dim, DT_LEFT | DT_SINGLELINE);

    RECT card{S(20), S(86), rc.right - S(20), S(340)};
    ui::FillRound(dc, card, S(14), ui::C.card, ui::C.border);
    ui::Text(dc, L"Install folder", {S(40), S(102), S(400), S(122)}, ui::fSmall, ui::C.dim, DT_LEFT | DT_SINGLELINE);
    ui::FillRound(dc, {S(40), S(124), rc.right - S(140), S(156)}, S(10), ui::C.control, ui::C.border);
    ui::Text(dc,
             L"Installs the app, the TrackIR and FreeTrack interfaces for games, 4 AI models and the default profile.\n"
             L"No admin rights needed. Your own profiles in Documents\\FaceTrack are kept.\n"
             L"On every start FaceTrack checks that DCS uses it.",
             {S(40), S(212), rc.right - S(40), S(276)}, ui::fSmall, ui::C.dim, DT_LEFT | DT_WORDBREAK);

    if (s.progress >= 0) {
        RECT bar{S(40), S(290), rc.right - S(40), S(298)};
        ui::FillRound(dc, bar, (bar.bottom - bar.top) / 2, ui::C.control, ui::C.control);
        RECT fill = bar;
        fill.right = bar.left + (bar.right - bar.left) * s.progress / 100;
        if (fill.right > fill.left + S(8)) ui::FillRound(dc, fill, (fill.bottom - fill.top) / 2, ui::C.accent, ui::C.accent);
    }
    if (!s.status.empty())
        ui::Text(dc, s.status, {S(40), S(306), rc.right - S(40), S(330)}, ui::fSmall, s.done ? ui::C.good : ui::C.text,
                 DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);

    BitBlt(wdc, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(h, &ps);
}

void Browse() {
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return;
    DWORD opt = 0;
    d->GetOptions(&opt);
    d->SetOptions(opt | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    d->SetTitle(L"Choose the install folder");
    if (SUCCEEDED(d->Show(s.wnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(d->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                std::wstring dir = p;
                const std::wstring last = dir.substr(dir.find_last_of(L"\\/") + 1);
                if (_wcsicmp(last.c_str(), L"FaceTrack") != 0) dir += L"\\FaceTrack";
                SetWindowTextW(s.path, dir.c_str());
                CoTaskMemFree(p);
            }
            item->Release();
        }
    }
    d->Release();
}

std::wstring PathText() {
    wchar_t b[MAX_PATH] = {};
    GetWindowTextW(s.path, b, MAX_PATH);
    std::wstring p = b;
    while (!p.empty() && (p.back() == L'\\' || p.back() == L'/' || p.back() == L' ')) p.pop_back();
    return p;
}

void StartInstall() {
    Options o;
    o.dir = PathText();
    if (o.dir.size() < 3 || o.dir[1] != L':') {
        MessageBoxW(s.wnd, L"Please choose a full folder path, e.g. C:\\FaceTrack", L"FaceTrack Setup", MB_ICONWARNING);
        return;
    }
    o.desktop = ui::ToggleGet(s.desktop);
    s.busy = true;
    s.progress = 0;
    s.status = L"Installing …";
    for (HWND c : {s.install, s.cancel, s.browse, s.path, s.desktop, s.launch}) EnableWindow(c, FALSE);
    InvalidateRect(s.wnd, nullptr, FALSE);
    HWND w = s.wnd;
    std::thread([o, w] {
        auto* err = new std::wstring(Install(o, w));
        PostMessageW(w, WM_SETUP_DONE, 0, reinterpret_cast<LPARAM>(err));
    }).detach();
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_CREATE: {
            s.wnd = h;
            ui::DarkTitleBar(h);
            // ui::-Elemente bekommen unskalierte Werte (Fenster: 600 x 420)
            std::wstring dir = RegRead(HKEY_CURRENT_USER, kUninstKey, L"InstallLocation");
            s.update = !dir.empty();
            if (dir.empty()) dir = Known(FOLDERID_LocalAppData) + L"\\Programs\\FaceTrack";
            s.path = CreateWindowExW(0, L"EDIT", dir.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, S(52),
                                     S(131), S(396), S(20), h, reinterpret_cast<HMENU>(IdPath), nullptr, nullptr);
            SendMessageW(s.path, WM_SETFONT, reinterpret_cast<WPARAM>(ui::fText), TRUE);
            s.browse = ui::Button(h, IdBrowse, L"Browse …", 470, 124, 90, 32);
            s.desktop = ui::Toggle(h, IdDesktop, L"Desktop shortcut", 40, 168, 240, 30);
            s.launch = ui::Toggle(h, IdLaunch, L"Start FaceTrack when done", 290, 168, 270, 30);
            ui::ToggleSet(s.desktop, true);
            ui::ToggleSet(s.launch, true);
            s.cancel = ui::Button(h, IdCancel, L"Cancel", 350, 364, 110, 36);
            if (s.update) s.uninstall = ui::Button(h, IdUninstall, L"Uninstall", 20, 364, 120, 36);
            s.install = ui::Button(h, IdInstall, s.update ? L"Update" : L"Install", 470, 364, 110, 36, ui::kPrimary);
            return 0;
        }
        case WM_CTLCOLOREDIT:
            SetTextColor(reinterpret_cast<HDC>(wp), ui::C.text);
            SetBkColor(reinterpret_cast<HDC>(wp), ui::C.control);
            return reinterpret_cast<LRESULT>(ui::ControlBrush());
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IdBrowse: Browse(); break;
                case IdCancel: DestroyWindow(h); break;
                case IdUninstall: {
                    if (s.busy) break;
                    const std::wstring dir = RegRead(HKEY_CURRENT_USER, kUninstKey, L"InstallLocation");
                    const std::wstring un = dir + L"\\uninstall.exe";
                    ShowWindow(h, SW_HIDE);
                    if (Exists(un)) {
                        // Normaler Weg: die installierte uninstall.exe (kopiert sich nach %TEMP%)
                        SHELLEXECUTEINFOW ei{sizeof(ei)};
                        ei.fMask = SEE_MASK_NOCLOSEPROCESS;
                        ei.lpFile = un.c_str();
                        ei.lpParameters = L"--uninstall";
                        ei.lpDirectory = dir.c_str();
                        ei.nShow = SW_SHOWNORMAL;
                        if (ShellExecuteExW(&ei) && ei.hProcess) {
                            WaitForSingleObject(ei.hProcess, 5000);
                            CloseHandle(ei.hProcess);
                        }
                    } else {
                        Uninstall(dir, un, false);  // uninstall.exe fehlt: direkt hier entfernen
                    }
                    DestroyWindow(h);
                    break;
                }
                case IdInstall:
                    if (s.done) {
                        DestroyWindow(h);
                    } else if (!s.busy) {
                        StartInstall();
                    }
                    break;
            }
            return 0;
        case WM_SETUP_PROGRESS:
            s.progress = static_cast<int>(wp);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_SETUP_DONE: {
            std::unique_ptr<std::wstring> err(reinterpret_cast<std::wstring*>(lp));
            s.busy = false;
            if (!err->empty()) {
                s.progress = -1;
                s.status.clear();
                for (HWND c : {s.install, s.cancel, s.browse, s.path, s.desktop, s.launch}) EnableWindow(c, TRUE);
                InvalidateRect(h, nullptr, FALSE);
                MessageBoxW(h, err->c_str(), L"FaceTrack Setup", MB_ICONERROR);
                return 0;
            }
            s.done = true;
            s.progress = 100;
            s.status = L"FaceTrack is installed. Start it from the Start menu or the desktop.";
            ui::ButtonSetText(s.install, L"Finish");
            EnableWindow(s.install, TRUE);
            InvalidateRect(h, nullptr, FALSE);
            if (ui::ToggleGet(s.launch)) {
                const std::wstring dir = PathText();
                ShellExecuteW(nullptr, L"open", (dir + L"\\facetrack.exe").c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
            }
            return 0;
        }
        case WM_CLOSE:
            if (s.busy) return 0;  // während der Installation nicht schließen
            DestroyWindow(h);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            Paint(h);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

int RunWindow(HINSTANCE inst) {
    ui::Init(inst);
    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = ui::AppIcon(32);
    wc.lpszClassName = L"FaceTrackSetup";
    RegisterClassW(&wc);
    RECT r{0, 0, S(600), S(420)};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&r, style, FALSE);
    const int w = r.right - r.left, hgt = r.bottom - r.top;
    HWND wnd = CreateWindowExW(0, wc.lpszClassName, L"FaceTrack Setup", style, (GetSystemMetrics(SM_CXSCREEN) - w) / 2,
                               (GetSystemMetrics(SM_CYSCREEN) - hgt) / 2, w, hgt, nullptr, nullptr, inst, nullptr);
    ShowWindow(wnd, SW_SHOWNORMAL);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (IsDialogMessageW(wnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    ui::Shutdown();
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = 0;
    auto arg = [&](const wchar_t* name) {
        for (int i = 1; i < argc; ++i)
            if (_wcsicmp(argv[i], name) == 0) return i;
        return 0;
    };

    if (int i = arg(L"--extract"); i && i + 1 < argc) {
        ui::Init(inst);
        Options o;
        o.dir = argv[i + 1];
        o.registerAll = false;
        const std::wstring err = Install(o, nullptr);
        rc = err.empty() ? 0 : 1;
    } else if (int j = arg(L"--uninstall-run"); j && j + 2 < argc) {
        // temporäre Kopie: argv = Installationsordner, gestartete uninstall.exe
        rc = Uninstall(argv[j + 1], argv[j + 2]);
    } else if (arg(L"--uninstall") || (argc <= 1 && _wcsicmp(SelfPath().substr(SelfPath().find_last_of(L"\\/") + 1).c_str(), L"uninstall.exe") == 0)) {
        // Aus %TEMP% weiterlaufen, damit uninstall.exe selbst gelöscht werden kann
        const std::wstring self = SelfPath(), dir = Parent(self);
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        const std::wstring copy = std::wstring(tmp) + L"FaceTrack_Uninstall.exe";
        if (CopyFileW(self.c_str(), copy.c_str(), FALSE)) {
            std::wstring cmd = L"\"" + copy + L"\" --uninstall-run \"" + dir + L"\" \"" + self + L"\"";
            STARTUPINFOW si{sizeof(si)};
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        } else {
            rc = Uninstall(dir, self);
        }
    } else {
        rc = RunWindow(inst);
    }
    LocalFree(argv);
    CoUninitialize();
    return rc;
}
