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

float Clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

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
    s.linear = false;
    s.curve.SetSoft(s.maxIn, s.maxOut);
    s.MirrorToNeg();
}

bool Settings::Load(const std::wstring& f) {
    if (GetFileAttributesW(f.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    device = GetInt(L"Kamera", L"Geraet", device, f);
    deviceName = GetStr(L"Kamera", L"GeraetName", f);
    model = GetInt(L"Kamera", L"Modell", model, f);
    tracker = GetInt(L"Kamera", L"Tracker", model == 4 ? 1 : tracker, f);
    if (model < 0 || model > 3) model = 1;  // früher war 4 das Neuralnet
    if (tracker < 0 || tracker > 3) tracker = 0;
    pointModel = GetInt(L"Kamera", L"PunktModell", pointModel, f) == 1 ? 1 : 0;
    pointThreshold = GetInt(L"Kamera", L"PunktSchwelle", pointThreshold, f);
    fov = GetFloat(L"Kamera", L"Bildwinkel", fov, f);
    camWidth = GetInt(L"Kamera", L"Breite", camWidth, f);
    camHeight = GetInt(L"Kamera", L"Hoehe", camHeight, f);
    camFps = GetInt(L"Kamera", L"Bildrate", camFps, f);
    smoothRot = GetInt(L"Glaettung", L"DrehungGlaettung", smoothRot, f);
    smoothPos = GetInt(L"Glaettung", L"PositionGlaettung", smoothPos, f);
    filterMode = GetInt(L"Glaettung", L"FilterWahl", filterMode, f);
    if (filterMode < 0 || filterMode > 2) filterMode = 2;
    // Ältere Datei ohne Accela: Easy war dort die Vorgabe, jetzt ist es Accela. Custom war gewählt und bleibt.
    if (filterMode == 0 && GetStr(L"Glaettung", L"AccelaRotSmoothing", f).empty()) filterMode = 2;
    accela.smoothRot = Clamp(GetFloat(L"Glaettung", L"AccelaRotSmoothing", accela.smoothRot, f), 0.05f, 2.5f);
    accela.deadRot = Clamp(GetFloat(L"Glaettung", L"AccelaRotDeadzone", accela.deadRot, f), 0.0f, 0.2f);
    accela.smoothPos = Clamp(GetFloat(L"Glaettung", L"AccelaPosSmoothing", accela.smoothPos, f), 0.05f, 1.5f);
    accela.deadPos = Clamp(GetFloat(L"Glaettung", L"AccelaPosDeadzone", accela.deadPos, f), 0.0f, 1.0f);
    // Custom beginnt beim ersten Mal mit den Werten von Easy
    custom.smoothRot = GetInt(L"Glaettung", L"EigenDrehung", smoothRot, f);
    custom.reactRot = GetInt(L"Glaettung", L"EigenDrehungReaktion", custom.reactRot, f);
    custom.smoothPos = GetInt(L"Glaettung", L"EigenPosition", smoothPos, f);
    custom.reactPos = GetInt(L"Glaettung", L"EigenPositionReaktion", custom.reactPos, f);
    custom.steady = GetInt(L"Glaettung", L"EigenRuhe", smoothRot, f);
    custom.zoomCalm = GetInt(L"Glaettung", L"EigenRuheZoom", custom.zoomCalm, f);
    custom.centerCalm = GetInt(L"Glaettung", L"EigenRuheMitte", custom.centerCalm, f);
    custom.predict = GetInt(L"Glaettung", L"EigenVorhersage", custom.predict, f);
    hideCamera = GetInt(L"Anzeige", L"KameraAusblenden", hideCamera, f) != 0;
    compact = GetInt(L"Anzeige", L"Kompakt", compact, f) != 0;
    trayHintShown = GetInt(L"Anzeige", L"TrayHinweis", trayHintShown, f) != 0;
    autoProfile = GetInt(L"Anzeige", L"ProfilProSpiel", autoProfile, f) != 0;
    for (int p = 0; p < kCamProps; ++p) {
        const std::wstring k = std::wstring(kCamKeys[p]);
        const int v = GetInt(L"Bild", k.c_str(), kUnset, f);
        // frühere Automatik-Werte zählen nicht: die hat die Kamera gewählt, nicht der Nutzer
        camSet[p] = v != kUnset && GetInt(L"Bild", (k + L"Auto").c_str(), 0, f) == 0;
        camValue[p] = camSet[p] ? v : 0;
    }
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
        const int lin = GetInt(sec.c_str(), L"Linear", -1, f);
        s.linear = lin == 1;
        // Ältere Datei: eine gerade Linie war dort die Kurve selbst. Custom beginnt dann mit der weichen Form.
        if (lin < 0 && s.curve.IsLinear(s.maxIn, s.maxOut) && s.curveNeg.IsLinear(s.maxInNeg, s.maxOutNeg)) {
            s.linear = true;
            s.curve.SetSoft(s.maxIn, s.maxOut);
            s.curveNeg.SetSoft(s.maxInNeg, s.maxOutNeg);
        }
    }
    return true;
}

bool Settings::Save(const std::wstring& f) const {
    PutInt(L"Kamera", L"Geraet", device, f);
    WritePrivateProfileStringW(L"Kamera", L"GeraetName", deviceName.c_str(), f.c_str());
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
    PutInt(L"Glaettung", L"FilterWahl", filterMode, f);
    PutFloat(L"Glaettung", L"AccelaRotSmoothing", accela.smoothRot, f);
    PutFloat(L"Glaettung", L"AccelaRotDeadzone", accela.deadRot, f);
    PutFloat(L"Glaettung", L"AccelaPosSmoothing", accela.smoothPos, f);
    PutFloat(L"Glaettung", L"AccelaPosDeadzone", accela.deadPos, f);
    PutInt(L"Glaettung", L"EigenDrehung", custom.smoothRot, f);
    PutInt(L"Glaettung", L"EigenDrehungReaktion", custom.reactRot, f);
    PutInt(L"Glaettung", L"EigenPosition", custom.smoothPos, f);
    PutInt(L"Glaettung", L"EigenPositionReaktion", custom.reactPos, f);
    PutInt(L"Glaettung", L"EigenRuhe", custom.steady, f);
    PutInt(L"Glaettung", L"EigenRuheZoom", custom.zoomCalm, f);
    PutInt(L"Glaettung", L"EigenRuheMitte", custom.centerCalm, f);
    PutInt(L"Glaettung", L"EigenVorhersage", custom.predict, f);
    PutInt(L"Anzeige", L"KameraAusblenden", hideCamera ? 1 : 0, f);
    PutInt(L"Anzeige", L"Kompakt", compact ? 1 : 0, f);
    PutInt(L"Anzeige", L"TrayHinweis", trayHintShown ? 1 : 0, f);
    PutInt(L"Anzeige", L"ProfilProSpiel", autoProfile ? 1 : 0, f);
    WritePrivateProfileSectionW(L"Bild", L"", f.c_str());  // nicht gesetzte Werte entfernen
    for (int p = 0; p < kCamProps; ++p) {
        if (!camSet[p]) continue;
        const std::wstring k = std::wstring(kCamKeys[p]);
        PutInt(L"Bild", k.c_str(), camValue[p], f);
    }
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
        PutInt(sec.c_str(), L"Linear", s.linear ? 1 : 0, f);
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

// Reaktion 0..100: 50 = Standard, rechts kommen schnelle Bewegungen direkter durch (x4), links ruhiger (x1/4).
// Bei Easy fest auf 50: mit mehr Reaktion lässt starkes Zittern (wenig Licht) den Blick gerade bei
// "ganz ruhig" wieder wackeln (siehe filtertest). So wird der Regler nach rechts immer ruhiger.
double FilterBeta(int react, bool rotation) {
    const double r = (react < 0 ? 0 : (react > 100 ? 100 : react)) / 100.0;
    return (rotation ? 0.055 : 0.083) * std::pow(2.0, (r - 0.5) * 4.0);
}

Settings::Custom Settings::ActiveFilter() const {
    if (filterMode == 1) return custom;
    Custom c;
    if (filterMode == 2) return c;  // Accela: nur der Vorfilter der Gesichtspunkte nutzt davon etwas
    c.smoothRot = smoothRot;
    c.smoothPos = smoothPos;
    c.steady = smoothRot;
    return c;
}

// Ruhe 0..100 -> Größe der weichen Totzone beim Stillhalten
double SteadyToDeadzone(int steady, bool rotation) {
    const double t = (steady < 0 ? 0 : (steady > 100 ? 100 : steady)) / 100.0;
    return t * (rotation ? 2.0 : 1.2);  // Grad bzw. cm
}