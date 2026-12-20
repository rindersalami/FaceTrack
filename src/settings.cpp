#include "settings.h"

#include <objbase.h>

#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string>

namespace {

void PutInt(const wchar_t* sec, const wchar_t* key, int v, const std::wstring& f) {
    WritePrivateProfileStringW(sec, key, std::to_wstring(v).c_str(), f.c_str());
}
void PutFloat(const wchar_t* sec, const wchar_t* key, float v, const std::wstring& f) {
    wchar_t b[64];
    swprintf_s(b, L"%.3f", v);
    WritePrivateProfileStringW(sec, key, b, f.c_str());
}
const wchar_t* const kCamKeys[Settings::kCamProps] = {L"Belichtung", L"Verstaerkung", L"Helligkeit", L"Kontrast",
                                                       L"Gamma",      L"Schaerfe",     L"Gegenlicht", L"Flimmerschutz"};
constexpr int kUnset = -2147483647;

int GetInt(const wchar_t* sec, const wchar_t* key, int def, const std::wstring& f) {
    return static_cast<int>(GetPrivateProfileIntW(sec, key, def, f.c_str()));
}
float GetFloat(const wchar_t* sec, const wchar_t* key, float def, const std::wstring& f) {
    wchar_t b[64];
    GetPrivateProfileStringW(sec, key, L"", b, 64, f.c_str());
    if (!b[0]) return def;
    return static_cast<float>(_wtof(b));
}
std::wstring GetStr(const wchar_t* sec, const wchar_t* key, const std::wstring& f) {
    wchar_t b[2048];
    GetPrivateProfileStringW(sec, key, L"", b, 2048, f.c_str());
    return b;
}
// Taste/Maus: "mods,vk"   Joystick: "joy,{GUID},knopf"
void PutHotkey(const wchar_t* key, const Hotkey& h, const std::wstring& f) {
    wchar_t b[96];
    if (h.IsJoy()) {
        wchar_t g[64] = {};
        StringFromGUID2(h.joy, g, 64);
        swprintf_s(b, L"joy,%s,%d", g, h.button);
    } else {
        swprintf_s(b, L"%u,%u", h.mods, h.vk);
    }
    WritePrivateProfileStringW(L"Tasten", key, b, f.c_str());
}
Hotkey GetHotkey(const wchar_t* key, const Hotkey& def, const std::wstring& f) {
    const std::wstring s = GetStr(L"Tasten", key, f);
    if (s.empty()) return def;
    Hotkey h;
    if (s.rfind(L"joy,", 0) == 0) {
        const size_t comma = s.find(L',', 4);
        if (comma == std::wstring::npos) return def;
        const std::wstring g = s.substr(4, comma - 4);
        if (FAILED(CLSIDFromString(g.c_str(), &h.joy))) return def;
        h.button = _wtoi(s.c_str() + comma + 1);
        return h.button >= 0 ? h : def;
    }
    if (swscanf_s(s.c_str(), L"%u,%u", &h.mods, &h.vk) != 2) return def;
    return h;
}

}  // namespace

Settings::Settings() {
    for (int a = 0; a < kNumAxes; ++a) ResetAxis(a);
}

void Settings::ResetAxis(int a) {
    AxisSettings& s = axis[a];
    s.enabled = true;
    s.invert = false;
    switch (a) {
        case kYaw:   s.maxIn = 45; s.maxOut = 180; break;  // 45° Kopf -> 180° Blick
        case kPitch: s.maxIn = 30; s.maxOut = 90; break;
        case kRoll:  s.maxIn = 30; s.maxOut = 30; break;   // 1:1
        default:     s.maxIn = 15; s.maxOut = 25; break;   // cm
    }
    // Leicht S-förmig: in der Mitte ruhig, außen schneller
    s.curve.points.clear();
    s.curve.points.push_back({s.maxIn * 0.25f, s.maxOut * 0.15f});
    s.curve.points.push_back({s.maxIn * 0.6f, s.maxOut * 0.55f});
    s.curve.points.push_back({s.maxIn, s.maxOut});
    s.MirrorToNeg();
}

bool Settings::Load(const std::wstring& f) {
    if (GetFileAttributesW(f.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    device = GetInt(L"Kamera", L"Geraet", device, f);
    model = GetInt(L"Kamera", L"Modell", model, f);
    tracker = GetInt(L"Kamera", L"Tracker", model == 4 ? 1 : tracker, f);
    if (model < 0 || model > 3) model = 1;  // früher war 4 das Neuralnet
    if (tracker < 0 || tracker > 2) tracker = 0;
    pointModel = GetInt(L"Kamera", L"PunktModell", pointModel, f) == 1 ? 1 : 0;
    pointThreshold = GetInt(L"Kamera", L"PunktSchwelle", pointThreshold, f);
    fov = GetFloat(L"Kamera", L"Bildwinkel", fov, f);
    camWidth = GetInt(L"Kamera", L"Breite", camWidth, f);
    camHeight = GetInt(L"Kamera", L"Hoehe", camHeight, f);
    camFps = GetInt(L"Kamera", L"Bildrate", camFps, f);
    smoothRot = GetInt(L"Glaettung", L"DrehungGlaettung", smoothRot, f);
    smoothPos = GetInt(L"Glaettung", L"PositionGlaettung", smoothPos, f);
    steady = GetInt(L"Glaettung", L"Ruhe", steady, f);
    reactRot = GetInt(L"Glaettung", L"DrehungDirekt", reactRot, f);
    reactPos = GetInt(L"Glaettung", L"PositionDirekt", reactPos, f);
    filterMode = GetInt(L"Glaettung", L"FilterArt", filterMode, f);
    if (filterMode < 0 || filterMode > 2) filterMode = 0;
    simple = GetInt(L"Glaettung", L"Einfach", simple, f);
    accRot = GetInt(L"Glaettung", L"AccelaDrehung", accRot, f);
    accPos = GetInt(L"Glaettung", L"AccelaPosition", accPos, f);
    accDz = GetInt(L"Glaettung", L"AccelaTotzone", accDz, f);
    predict = GetInt(L"Glaettung", L"Vorhersage", predict, f);
    neck = GetInt(L"Glaettung", L"Nacken", neck, f);
    leanFollowsView = GetInt(L"Glaettung", L"LehnenFolgtBlick", leanFollowsView, f) != 0;
    steadyBack = GetInt(L"Glaettung", L"RuhigHinten", steadyBack, f) != 0;
    hideCamera = GetInt(L"Anzeige", L"KameraAusblenden", hideCamera, f) != 0;
    compact = GetInt(L"Anzeige", L"Kompakt", compact, f) != 0;
    trayHintShown = GetInt(L"Anzeige", L"TrayHinweis", trayHintShown, f) != 0;
    autoProfile = GetInt(L"Anzeige", L"ProfilProSpiel", autoProfile, f) != 0;
    udpOut = GetInt(L"Ausgabe", L"OpenTrackUDP", udpOut, f) != 0;
    for (int p = 0; p < kCamProps; ++p) {
        const std::wstring k = std::wstring(kCamKeys[p]);
        const int v = GetInt(L"Bild", k.c_str(), kUnset, f);
        camSet[p] = v != kUnset;
        camValue[p] = camSet[p] ? v : 0;
        camAuto[p] = GetInt(L"Bild", (k + L"Auto").c_str(), 0, f) != 0;
    }
    udpPort = GetInt(L"Ausgabe", L"Port", udpPort, f);
    if (udpPort < 1 || udpPort > 65535) udpPort = 4242;
    keyCenter = GetHotkey(L"Zentrieren", keyCenter, f);
    keyToggle = GetHotkey(L"AnAus", keyToggle, f);
    keyCenter2 = GetHotkey(L"Zentrieren2", keyCenter2, f);
    keyToggle2 = GetHotkey(L"AnAus2", keyToggle2, f);
    for (int a = 0; a < kNumAxes; ++a) {
        const std::wstring sec = std::wstring(L"Achse_") + AxisName(a);
        AxisSettings& s = axis[a];
        s.enabled = GetInt(sec.c_str(), L"Aktiv", s.enabled, f) != 0;
        s.invert = GetInt(sec.c_str(), L"Umkehren", s.invert, f) != 0;
        s.maxIn = GetFloat(sec.c_str(), L"MaxEingang", s.maxIn, f);
        s.maxOut = GetFloat(sec.c_str(), L"MaxAusgang", s.maxOut, f);
        auto ReadPoints = [&](const wchar_t* key, Curve& into) {
            const std::wstring pts = GetStr(sec.c_str(), key, f);
            if (pts.empty()) return;
            Curve c;
            size_t pos = 0;
            while (pos < pts.size()) {
                const size_t end = pts.find(L';', pos);
                const std::wstring item = pts.substr(pos, end == std::wstring::npos ? std::wstring::npos : end - pos);
                float i = 0, o = 0;
                if (swscanf_s(item.c_str(), L"%f:%f", &i, &o) == 2) c.points.push_back({i, o});
                if (end == std::wstring::npos) break;
                pos = end + 1;
            }
            c.Sort();
            if (!c.points.empty()) into = c;
        };
        ReadPoints(L"Punkte", s.curve);
        // - Seite: ohne eigene Angaben wie die + Seite
        s.MirrorToNeg();
        s.linked = GetInt(sec.c_str(), L"Getrennt", 1, f) == 0;
        s.maxInNeg = GetFloat(sec.c_str(), L"MaxEingangMinus", s.maxInNeg, f);
        s.maxOutNeg = GetFloat(sec.c_str(), L"MaxAusgangMinus", s.maxOutNeg, f);
        ReadPoints(L"PunkteMinus", s.curveNeg);
    }
    return true;
}

bool Settings::Save(const std::wstring& f) const {
    PutInt(L"Kamera", L"Geraet", device, f);
    PutInt(L"Kamera", L"Modell", model, f);
    PutInt(L"Kamera", L"Tracker", tracker, f);
    PutInt(L"Kamera", L"PunktModell", pointModel, f);
    PutInt(L"Kamera", L"PunktSchwelle", pointThreshold, f);
    PutFloat(L"Kamera", L"Bildwinkel", fov, f);
    PutInt(L"Kamera", L"Breite", camWidth, f);
    PutInt(L"Kamera", L"Hoehe", camHeight, f);
    PutInt(L"Kamera", L"Bildrate", camFps, f);
    PutInt(L"Glaettung", L"DrehungGlaettung", smoothRot, f);
    PutInt(L"Glaettung", L"PositionGlaettung", smoothPos, f);
    PutInt(L"Glaettung", L"Ruhe", steady, f);
    PutInt(L"Glaettung", L"DrehungDirekt", reactRot, f);
    PutInt(L"Glaettung", L"PositionDirekt", reactPos, f);
    PutInt(L"Glaettung", L"FilterArt", filterMode, f);
    PutInt(L"Glaettung", L"Einfach", simple, f);
    PutInt(L"Glaettung", L"AccelaDrehung", accRot, f);
    PutInt(L"Glaettung", L"AccelaPosition", accPos, f);
    PutInt(L"Glaettung", L"AccelaTotzone", accDz, f);
    PutInt(L"Glaettung", L"Vorhersage", predict, f);
    PutInt(L"Glaettung", L"Nacken", neck, f);
    PutInt(L"Glaettung", L"LehnenFolgtBlick", leanFollowsView ? 1 : 0, f);
    PutInt(L"Glaettung", L"RuhigHinten", steadyBack ? 1 : 0, f);
    PutInt(L"Anzeige", L"KameraAusblenden", hideCamera ? 1 : 0, f);
    PutInt(L"Anzeige", L"Kompakt", compact ? 1 : 0, f);
    PutInt(L"Anzeige", L"TrayHinweis", trayHintShown ? 1 : 0, f);
    PutInt(L"Anzeige", L"ProfilProSpiel", autoProfile ? 1 : 0, f);
    PutInt(L"Ausgabe", L"OpenTrackUDP", udpOut ? 1 : 0, f);
    WritePrivateProfileSectionW(L"Bild", L"", f.c_str());  // nicht gesetzte Werte entfernen
    for (int p = 0; p < kCamProps; ++p) {
        if (!camSet[p]) continue;
        const std::wstring k = std::wstring(kCamKeys[p]);
        PutInt(L"Bild", k.c_str(), camValue[p], f);
        PutInt(L"Bild", (k + L"Auto").c_str(), camAuto[p] ? 1 : 0, f);
    }
    PutInt(L"Ausgabe", L"Port", udpPort, f);
    PutHotkey(L"Zentrieren", keyCenter, f);
    PutHotkey(L"AnAus", keyToggle, f);
    PutHotkey(L"Zentrieren2", keyCenter2, f);
    PutHotkey(L"AnAus2", keyToggle2, f);
    for (int a = 0; a < kNumAxes; ++a) {
        const std::wstring sec = std::wstring(L"Achse_") + AxisName(a);
        const AxisSettings& s = axis[a];
        PutInt(sec.c_str(), L"Aktiv", s.enabled ? 1 : 0, f);
        PutInt(sec.c_str(), L"Umkehren", s.invert ? 1 : 0, f);
        PutFloat(sec.c_str(), L"MaxEingang", s.maxIn, f);
        PutFloat(sec.c_str(), L"MaxAusgang", s.maxOut, f);
        auto WritePoints = [&](const wchar_t* key, const Curve& c) {
            std::wstring pts;
            for (const auto& p : c.points) {
                wchar_t b[64];
                swprintf_s(b, L"%.2f:%.2f;", p.in, p.out);
                pts += b;
            }
            WritePrivateProfileStringW(sec.c_str(), key, pts.c_str(), f.c_str());
        };
        WritePoints(L"Punkte", s.curve);
        PutInt(sec.c_str(), L"Getrennt", s.linked ? 0 : 1, f);
        PutFloat(sec.c_str(), L"MaxEingangMinus", s.maxInNeg, f);
        PutFloat(sec.c_str(), L"MaxAusgangMinus", s.maxOutNeg, f);
        WritePoints(L"PunkteMinus", s.curveNeg);
    }
    return true;
}

// Glättung 0 -> kaum (minCutoff hoch), 100 -> stark (minCutoff niedrig). Logarithmisch.
// Die Untergrenze ist höher als früher, weil die Totzone das Zittern im Stand übernimmt.
double SmoothToMinCutoff(int smooth, bool rotation) {
    const double t = (smooth < 0 ? 0 : (smooth > 100 ? 100 : smooth)) / 100.0;
    const double hi = rotation ? 6.0 : 8.0, lo = 0.25;
    return hi * std::pow(lo / hi, t);
}

// Fest: schnelle Bewegungen kommen sofort durch (wie früher "Reaktion" ~60)
// Reaktion 0..100: 50 = Standard, rechts kommen schnelle Bewegungen direkter durch (x4), links ruhiger (x1/4)
double FilterBeta(int react, bool rotation) {
    const double r = (react < 0 ? 0 : (react > 100 ? 100 : react)) / 100.0;
    return (rotation ? 0.055 : 0.083) * std::pow(2.0, (r - 0.5) * 4.0);
}

// Ruhe 0..100 -> Größe der weichen Totzone beim Stillhalten
double SteadyToDeadzone(int steady, bool rotation) {
    const double t = (steady < 0 ? 0 : (steady > 100 ? 100 : steady)) / 100.0;
    return t * (rotation ? 2.0 : 1.2);  // Grad bzw. cm
}