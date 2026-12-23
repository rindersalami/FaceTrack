#include "profiles.h"

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

namespace {

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// ---------- opentrack-Datei (Qt QSettings, IniFormat) ----------

using Section = std::map<std::string, std::string>;
using Ini = std::map<std::string, Section>;  // Abschnitt (klein geschrieben) -> Schlüssel -> Rohwert

bool ReadIni(const std::wstring& path, Ini& ini) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::string line, sec;
    while (std::getline(f, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            sec = Lower(line.substr(1, line.size() - 2));
            ini[sec];
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        ini[sec][Lower(Trim(line.substr(0, eq)))] = Trim(line.substr(eq + 1));
    }
    return true;
}

const std::string* Get(const Ini& ini, const char* sec, const char* key) {
    auto s = ini.find(sec);
    if (s == ini.end()) return nullptr;
    auto k = s->second.find(key);
    return k == s->second.end() ? nullptr : &k->second;
}

bool GetNum(const Ini& ini, const char* sec, const char* key, double& v) {
    const std::string* s = Get(ini, sec, key);
    if (!s || s->empty()) return false;
    char* end = nullptr;
    v = std::strtod(s->c_str(), &end);
    return end != s->c_str() && std::isfinite(v);
}

bool GetBool(const Ini& ini, const char* sec, const char* key, bool def) {
    const std::string* s = Get(ini, sec, key);
    if (!s) return def;
    return Lower(*s) == "true" || *s == "1";
}

// "@Variant(...)" -> Bytes. Qt schreibt Steuerzeichen und Bytes >= 0x80 als \xHH bzw. \0.
bool UnescapeVariant(const std::string& v, std::vector<uint8_t>& out) {
    if (v.rfind("@Variant(", 0) != 0 || v.back() != ')') return false;
    const std::string s = v.substr(9, v.size() - 10);
    out.clear();
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c != '\\' || i + 1 >= s.size()) {
            out.push_back(static_cast<uint8_t>(c));
            continue;
        }
        const char e = s[++i];
        if (e == 'x') {
            unsigned val = 0;
            while (i + 1 < s.size() && isxdigit(static_cast<unsigned char>(s[i + 1]))) {
                const char h = s[++i];
                val = (val << 4) | static_cast<unsigned>(isdigit(static_cast<unsigned char>(h)) ? h - '0' : (tolower(h) - 'a' + 10));
            }
            out.push_back(static_cast<uint8_t>(val & 0xFF));
        } else if (e >= '0' && e <= '7') {
            unsigned val = static_cast<unsigned>(e - '0');
            for (int n = 0; n < 2 && i + 1 < s.size() && s[i + 1] >= '0' && s[i + 1] <= '7'; ++n)
                val = (val << 3) | static_cast<unsigned>(s[++i] - '0');
            out.push_back(static_cast<uint8_t>(val & 0xFF));
        } else {
            switch (e) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'a': out.push_back('\a'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'v': out.push_back('\v'); break;
                default: out.push_back(static_cast<uint8_t>(e)); break;  // \\ \" \' \?
            }
        }
    }
    return true;
}

struct Reader {
    const std::vector<uint8_t>& b;
    size_t p = 0;
    bool ok = true;
    uint32_t U32() {
        if (p + 4 > b.size()) {
            ok = false;
            return 0;
        }
        const uint32_t v = (uint32_t{b[p]} << 24) | (uint32_t{b[p + 1]} << 16) | (uint32_t{b[p + 2]} << 8) | b[p + 3];
        p += 4;
        return v;
    }
    double F64() {
        if (p + 8 > b.size()) {
            ok = false;
            return 0;
        }
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v = (v << 8) | b[p + i];
        p += 8;
        double d;
        std::memcpy(&d, &v, sizeof(d));
        return d;
    }
    // Qt-Benutzertyp: Typ 127, dann Name mit Länge (inkl. Nullbyte)
    bool UserType(const char* name) {
        if (U32() != 127) return false;
        const uint32_t n = U32();
        if (!ok || p + n > b.size()) return false;
        const std::string got(reinterpret_cast<const char*>(&b[p]), n ? n - 1 : 0);
        p += n;
        return got == name;
    }
};

// Kurvenpunkte (QList<QPointF>). false = nicht vorhanden/lesbar; leere Liste ist möglich.
bool ReadSpline(const Ini& ini, const std::string& sec, std::vector<CurvePoint>& pts) {
    const std::string* v = Get(ini, sec.c_str(), "points");
    if (!v) return false;
    std::vector<uint8_t> bytes;
    if (!UnescapeVariant(*v, bytes)) return false;
    Reader r{bytes};
    if (!r.UserType("QList<QPointF>")) return false;
    const uint32_t n = r.U32();
    pts.clear();
    for (uint32_t i = 0; i < n && r.ok && i < 1000; ++i) {
        const double x = r.F64(), y = r.F64();
        if (r.ok && std::isfinite(x) && std::isfinite(y) && x > 0) pts.push_back({static_cast<float>(x), static_cast<float>(y)});
    }
    return r.ok;
}

// Schieberegler (options::slider_value): aktueller Wert, Minimum, Maximum -> 0..1
bool ReadSlider(const Ini& ini, const char* sec, const char* key, double& t) {
    const std::string* v = Get(ini, sec, key);
    if (!v) return false;
    std::vector<uint8_t> bytes;
    if (!UnescapeVariant(*v, bytes)) return false;
    Reader r{bytes};
    if (!r.UserType("::options::slider_value")) return false;
    const double cur = r.F64(), lo = r.F64(), hi = r.F64();
    if (!r.ok || !(hi > lo)) return false;
    t = (std::max)(0.0, (std::min)(1.0, (cur - lo) / (hi - lo)));
    return true;
}

// opentrack-Tastenkürzel ("Ctrl+Shift+F", "F12") -> Hotkey
bool ParseKey(const std::string& s, Hotkey& h) {
    if (s.empty()) return false;
    h = Hotkey{};
    std::stringstream ss(s);
    std::string part;
    std::vector<std::string> parts;
    while (std::getline(ss, part, '+')) parts.push_back(Trim(part));
    for (size_t i = 0; i < parts.size(); ++i) {
        const std::string p = Lower(parts[i]);
        if (i + 1 < parts.size()) {
            if (p == "ctrl" || p == "control") h.mods |= MOD_CONTROL;
            else if (p == "shift") h.mods |= MOD_SHIFT;
            else if (p == "alt") h.mods |= MOD_ALT;
            continue;
        }
        if (p.size() == 1 && isalnum(static_cast<unsigned char>(p[0]))) h.vk = static_cast<UINT>(toupper(p[0]));
        else if (p.size() >= 2 && p[0] == 'f' && isdigit(static_cast<unsigned char>(p[1]))) {
            const int n = atoi(p.c_str() + 1);
            if (n >= 1 && n <= 24) h.vk = VK_F1 + static_cast<UINT>(n - 1);
        } else if (p == "home") h.vk = VK_HOME;
        else if (p == "end") h.vk = VK_END;
        else if (p == "ins" || p == "insert") h.vk = VK_INSERT;
        else if (p == "pgup") h.vk = VK_PRIOR;
        else if (p == "pgdown") h.vk = VK_NEXT;
        else if (p == "pause") h.vk = VK_PAUSE;
        else if (p == "scrolllock") h.vk = VK_SCROLL;
        else if (p == "space") h.vk = VK_SPACE;
    }
    return h.vk != 0;
}

std::wstring Num(float v) {
    wchar_t b[32];
    swprintf_s(b, L"%.0f", v);
    return b;
}

}  // namespace

std::wstring ProfilesDir() {
    PWSTR docs = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs))) dir = docs;
    CoTaskMemFree(docs);
    if (dir.empty()) {
        wchar_t p[MAX_PATH];
        GetModuleFileNameW(nullptr, p, MAX_PATH);
        dir = p;
        dir = dir.substr(0, dir.find_last_of(L"\\/"));
    }
    dir += L"\\FaceTrack";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring ProfilePath(const std::wstring& name) { return ProfilesDir() + L"\\" + name + L".ini"; }

std::vector<std::wstring> ListProfiles() {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((ProfilesDir() + L"\\*.ini").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring n = fd.cFileName;
            out.push_back(n.substr(0, n.size() - 4));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(out.begin(), out.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    return out;
}

std::wstring UniqueProfileName(const std::wstring& base) {
    std::wstring n = base;
    for (int i = 2; GetFileAttributesW(ProfilePath(n).c_str()) != INVALID_FILE_ATTRIBUTES; ++i)
        n = base + L" (" + std::to_wstring(i) + L")";
    return n;
}

bool ImportOpenTrack(const std::wstring& path, const Settings& base, const std::vector<std::wstring>& cameras,
                     Settings& out, std::wstring& notes, std::string& error) {
    Ini ini;
    if (!ReadIni(path, ini)) {
        error = "Could not read the file";
        return false;
    }
    if (!ini.count("opentrack-mappings") && !ini.count("opentrack-ui") && !ini.count("modules")) {
        error = "This does not look like an opentrack profile";
        return false;
    }
    out = base;
    const Settings def;
    std::wstring n;

    // Achsen: Namen in opentrack (Schlüssel klein, Kurven-Abschnitte teils groß)
    const char* key[kNumAxes] = {"yaw", "pitch", "roll", "x", "y", "z"};
    const char* spl[kNumAxes] = {"spline-yaw", "spline-pitch", "spline-roll", "spline-x", "spline-y", "spline-z"};
    for (int a = 0; a < kNumAxes; ++a) {
        AxisSettings& ax = out.axis[a];
        const AxisSettings& d = def.axis[a];
        const bool rot = IsRotation(a);
        const float hi = rot ? 180.0f : 100.0f;
        ax = d;

        double v;
        const std::string k = key[a];
        if (GetNum(ini, "opentrack-mappings", (k + "-max-value").c_str(), v) && v != 0)
            ax.maxIn = (std::min)(hi, static_cast<float>(std::fabs(v)));
        bool flip = false, haveOut = false;
        if (GetNum(ini, "opentrack-mappings", (k + "-max-output-value").c_str(), v) && v != 0) {
            ax.maxOut = (std::min)(hi, static_cast<float>(std::fabs(v)));
            flip = v < 0;  // negativer Höchstwert = Richtung gedreht
            haveOut = true;
        }
        ax.invert = GetBool(ini, "opentrack-ui", (k + "-invert-sign").c_str(), false) != flip;

        std::vector<CurvePoint> pts;
        const bool haveSpline = ReadSpline(ini, spl[a], pts);
        std::wstring how;
        if (haveSpline && pts.empty()) {
            ax.enabled = false;  // leere Kurve gibt in opentrack immer 0 aus
            ax.linear = true;
            ax.curve.SetSoft(ax.maxIn, ax.maxOut);
            how = L"off (empty curve)";
        } else if (haveSpline) {
            float maxY = 0;
            Curve c;
            for (const auto& p : pts) {
                if (p.in > ax.maxIn + 0.01f) continue;  // liegt außerhalb des Bereichs
                c.points.push_back({p.in, (std::min)(p.out, hi)});
                maxY = (std::max)(maxY, p.out);
            }
            if (!haveOut) ax.maxOut = (std::min)(hi, (std::max)(d.maxOut, std::ceil(maxY)));
            if (c.points.empty()) c.SetLinear(ax.maxIn, ax.maxOut);
            c.Sort();
            ax.linear = false;
            ax.curve = c;
            how = std::to_wstring(c.points.size()) + L" curve points";
        } else {
            if (!haveOut) ax.maxOut = ax.maxIn;  // keine Angaben: 1:1
            ax.linear = true;
            ax.curve.SetSoft(ax.maxIn, ax.maxOut);
            how = L"linear";
        }
        ax.MirrorToNeg();
        n += L"  " + std::wstring(AxisName(a)) + L": " + Num(ax.maxIn) + L" \u2192 " + Num(ax.maxOut) +
             (rot ? L"°" : L" cm") + L", " + how + (ax.invert ? L", inverted" : L"") + L"\n";
    }

    // Filter: Accela mit denselben Reglern
    const std::string* filter = Get(ini, "modules", "filter-dll");
    if (filter && Lower(*filter) == "accela") {
        double t;
        auto& ac = out.accela;
        if (ReadSlider(ini, "accela-sliders", "rotation-sensitivity", t)) ac.smoothRot = static_cast<float>(0.05 + 2.45 * t);
        if (ReadSlider(ini, "accela-sliders", "rotation-deadzone", t)) ac.deadRot = static_cast<float>(0.2 * t);
        if (ReadSlider(ini, "accela-sliders", "translation-sensitivity", t)) ac.smoothPos = static_cast<float>(0.05 + 1.45 * t);
        if (ReadSlider(ini, "accela-sliders", "translation-deadzone", t)) ac.deadPos = static_cast<float>(t);
        out.filterMode = 2;
        n += L"  Filter: Accela, same slider values\n";
    } else if (filter) {
        n += L"  Filter " + Widen(*filter) + L": not converted, kept current smoothing\n";
    }

    // Kamera und Bildwinkel aus dem aktiven Tracker
    const std::string* tracker = Get(ini, "modules", "tracker-dll");
    if (tracker) {
        const std::string sec = Lower(*tracker) + "-tracker";
        if (const std::string* cam = Get(ini, sec.c_str(), "camera-name")) {
            std::wstring name = Widen(*cam);
            const size_t br = name.find(L" [");
            if (br != std::wstring::npos) name = name.substr(0, br);
            for (size_t i = 0; i < cameras.size(); ++i) {
                if (_wcsicmp(cameras[i].c_str(), name.c_str()) == 0) {
                    out.device = static_cast<int>(i);
                    n += L"  Camera: " + name + L"\n";
                }
            }
        }
        double fov;
        if (GetNum(ini, sec.c_str(), "field-of-view", fov) && fov > 10 && fov < 170) {
            // opentrack: diagonal, FaceTrack: horizontal (4:3-Bild)
            const double rad = fov * 3.14159265358979 / 180.0;
            out.fov = static_cast<float>(std::lround(2.0 * std::atan(std::tan(rad / 2.0) * 0.8) * 180.0 / 3.14159265358979));
            n += L"  Field of view: " + Num(static_cast<float>(fov)) + L"° diagonal \u2192 " + Num(out.fov) + L"° horizontal\n";
        }
    }

    // Tasten
    Hotkey h;
    if (const std::string* kc = Get(ini, "opentrack-ui", "keycode-center"); kc && ParseKey(*kc, h)) {
        out.keyCenter = h;
        n += L"  Center key: " + Widen(*kc) + L"\n";
    }
    if (const std::string* kt = Get(ini, "opentrack-ui", "keycode-toggle-tracking"); kt && ParseKey(*kt, h)) {
        out.keyToggle = h;
        n += L"  Freeze key: " + Widen(*kt) + L"\n";
    }
    // Joystick-Knöpfe (opentrack: Knopf ab 0 + Geräte-GUID wie bei DirectInput)
    auto joy = [&](const char* btnKey, const char* guidKey, Hotkey& target, const wchar_t* what) {
        double b;
        const std::string* g = Get(ini, "opentrack-ui", guidKey);
        if (!GetNum(ini, "opentrack-ui", btnKey, b) || b < 0 || !g || g->empty()) return;
        Hotkey j;
        const std::wstring gs = Widen(*g);
        if (FAILED(CLSIDFromString(gs.c_str(), &j.joy))) return;
        j.button = static_cast<int>(b);
        target = j;
        n += std::wstring(L"  ") + what + L": joystick button " + std::to_wstring(j.button + 1) + L"\n";
    };
    joy("button-center", "guid-center", out.keyCenter2, L"Center (2nd binding)");
    joy("button-toggle-tracking", "guid-toggle-tracking", out.keyToggle2, L"Freeze (2nd binding)");

    notes = n;
    return true;
}
