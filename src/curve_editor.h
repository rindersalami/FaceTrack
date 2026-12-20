#pragma once
// Kurven-Editor (eigenes Steuerelement):
//   Linksklick = Punkt setzen oder greifen und ziehen
//   Rechtsklick auf Punkt = Punkt löschen
// Zeigt Raster, Kurve, Punkte und den aktuellen Live-Wert (roter Punkt).

#include <windows.h>

#include "settings.h"

constexpr UINT WM_CURVE_CHANGED = WM_APP + 10;  // an das Elternfenster, wenn der Nutzer etwas ändert

void RegisterCurveEditorClass(HINSTANCE inst);
HWND CreateCurveEditor(HWND parent, int id, int x, int y, int w, int h);

// Achse, die angezeigt/bearbeitet wird (Zeiger bleibt gültig, solange das Fenster lebt)
// negativeSide: bearbeitet die - Seite (curveNeg, maxInNeg, maxOutNeg), gespiegelt gezeichnet
void CurveEditorSetAxis(HWND editor, AxisSettings* axis, bool rotation, bool negativeSide = false);
// Live-Eingang (Grad/cm) für den roten Punkt; valid == false blendet ihn aus
void CurveEditorSetLive(HWND editor, float input, bool valid);
