#pragma once
// Gemeinsamer Speicher zwischen FaceTrack und dem Hilfsprogramm FaceTrackPS3Eye.exe
#include <windows.h>

constexpr LONG kPs3Magic = 0x45335346;
constexpr int kPs3W = 640, kPs3H = 480;

enum Ps3State : LONG { kPs3Starting = 0, kPs3Running = 1, kPs3Failed = 2 };

struct Ps3Shared {
    LONG magic;
    volatile LONG state;  // Ps3State
    volatile LONG quit;
    volatile LONG fps;
    volatile LONG exposure;  // 0..255
    volatile LONG gain;      // 0..63
    volatile LONG seq;       // fertige Bilder; das letzte liegt in frame[seq & 1]
    char error[128];
    unsigned char frame[2][kPs3W * kPs3H];
};
