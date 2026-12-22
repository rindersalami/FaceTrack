// FaceTrackPS3Eye: liest die PlayStation Eye (OV534 / OV772x) über WinUSB und gibt FaceTrack Graubilder.
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Eigenes Programm, weil es auf GPL-Code beruht (FaceTrack selbst steht unter MIT). Registerwerte und Ablauf aus:
//   Linux-Treiber ov534.c  Copyright (C) 2008 Antonio Ospite <ospite@studenti.unina.it>
//                          Copyright (C) 2008 Jim Paris <jim@jtan.com>
//                          Copyright (C) 2009 Jean-Francois Moine http://moinejf.free.fr
//     Based on a prototype written by Mark Ferrell; PS3 Eye camera enhanced by Richard Kaswy;
//     brightness, contrast, awb, agc, aec controls added by Max Thrun
//   PS3EYEDriver           https://github.com/inspirit/PS3EYEDriver
// Changed for FaceTrack in 2026 (WinUSB statt libusb, Ausgabe über gemeinsamen Speicher).
//
// This program is free software; you can redistribute it and/or modify it under the terms of the GNU General Public
// License as published by the Free Software Foundation; either version 2 of the License, or (at your option) any later
// version. This program is distributed WITHOUT ANY WARRANTY. See COPYING.txt.
//
// Aufruf (macht FaceTrack): FaceTrackPS3Eye.exe <Speichername> <Prozess-ID> <Gerätepfad | test>

#include <windows.h>
#include <mmsystem.h>
#include <winusb.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "../src/ps3eye_shared.h"
#include "ps3eye_stream.h"

#pragma comment(lib, "winusb.lib")
#pragma comment(lib, "winmm.lib")

namespace {

Ps3Shared* g_mem = nullptr;
HANDLE g_event = nullptr, g_parent = nullptr;

int Fail(const char* text) {
    strcpy_s(g_mem->error, text);
    InterlockedExchange(&g_mem->state, kPs3Failed);
    return 1;
}
bool Stop() { return g_mem->quit || WaitForSingleObject(g_parent, 0) != WAIT_TIMEOUT; }

void Publish(const uint8_t* bayer) {
    const LONG next = g_mem->seq + 1;
    BayerToGray(bayer, g_mem->frame[next & 1], kPs3W, kPs3H);
    InterlockedExchange(&g_mem->seq, next);
    SetEvent(g_event);
}

using Reg = const uint8_t[2];
Reg ov534_reg_initdata[] = {
    { 0xe7, 0x3a },

    { 0xf1, 0x42 }, /* select OV772x sensor */

    { 0x92, 0x01 },
    { 0x93, 0x18 },
    { 0x94, 0x10 },
    { 0x95, 0x10 },
    { 0xE2, 0x00 },
    { 0xE7, 0x3E },
    
    { 0x96, 0x00 },
    { 0x97, 0x20 },
    { 0x97, 0x20 },
    { 0x97, 0x20 },
    { 0x97, 0x0A },
    { 0x97, 0x3F },
    { 0x97, 0x4A },
    { 0x97, 0x20 },
    { 0x97, 0x15 },
    { 0x97, 0x0B },

    { 0x8E, 0x40 },
    { 0x1F, 0x81 },
    { 0xC0, 0x50 },
    { 0xC1, 0x3C },
    { 0xC2, 0x01 },
    { 0xC3, 0x01 },
    { 0x50, 0x89 },
    { 0x88, 0x08 },
    { 0x8D, 0x00 },
    { 0x8E, 0x00 },

    { 0x1C, 0x00 },        /* video data start (V_FMT) */

    { 0x1D, 0x00 },        /* RAW8 mode */
    { 0x1D, 0x02 },        /* payload size 0x0200 * 4 = 2048 bytes */
    { 0x1D, 0x00 },        /* payload size */

    { 0x1D, 0x01 },        /* frame size = 0x012C00 * 4 = 307200 bytes (640 * 480 @ 8bpp) */
    { 0x1D, 0x2C },        /* frame size */
    { 0x1D, 0x00 },        /* frame size */

    { 0x1C, 0x0A },        /* video data start (V_CNTL0) */
    { 0x1D, 0x08 },        /* turn on UVC header */
    { 0x1D, 0x0E },

    { 0x34, 0x05 },
    { 0xE3, 0x04 },
    { 0x89, 0x00 },
    { 0x76, 0x00 },
    { 0xE7, 0x2E },
    { 0x31, 0xF9 },
    { 0x25, 0x42 },
    { 0x21, 0xF0 },
    { 0xE5, 0x04 }    
};

Reg ov772x_reg_initdata[] = {

    { 0x12, 0x80 },        /* reset */
    { 0x3D, 0x00 },

    { 0x12, 0x01 },        /* Processed Bayer RAW (8bit) */

    { 0x11, 0x01 },
    { 0x14, 0x40 },
    { 0x15, 0x00 },
    { 0x63, 0xAA },        // AWB    
    { 0x64, 0x87 },
    { 0x66, 0x00 },
    { 0x67, 0x02 },
    { 0x17, 0x26 },
    { 0x18, 0xA0 },
    { 0x19, 0x07 },
    { 0x1A, 0xF0 },
    { 0x29, 0xA0 },
    { 0x2A, 0x00 },
    { 0x2C, 0xF0 },
    { 0x20, 0x10 },
    { 0x4E, 0x0F },
    { 0x3E, 0xF3 },
    { 0x0D, 0x41 },
    { 0x32, 0x00 },
    { 0x13, 0xF0 },        // COM8  - jfrancois 0xf0    orig x0f7
    { 0x22, 0x7F },
    { 0x23, 0x03 },
    { 0x24, 0x40 },
    { 0x25, 0x30 },
    { 0x26, 0xA1 },
    { 0x2A, 0x00 },
    { 0x2B, 0x00 },
    { 0x13, 0xF7 },
    { 0x0C, 0xC0 },

    { 0x11, 0x00 },
    { 0x0D, 0x41 },

     { 0x8E, 0x00 },        // De-noise threshold - jfrancois 0x00 - orig 0x04
};

Reg bridge_start_vga[] = {
    {0x1c, 0x00},
    {0x1d, 0x00},
    {0x1d, 0x02},
    {0x1d, 0x00},
    {0x1d, 0x01},    /* frame size = 0x012C00 * 4 = 307200 bytes (640 * 480 @ 8bpp) */
    {0x1d, 0x2C},    /* frame size */
    {0x1d, 0x00},    /* frame size */
    {0xc0, 0x50},
    {0xc1, 0x3c},
};

Reg sensor_start_vga[] = {
    {0x12, 0x01},
    {0x17, 0x26},
    {0x18, 0xa0},
    {0x19, 0x07},
    {0x1a, 0xf0},
    {0x29, 0xa0},
    {0x2c, 0xf0},
    {0x65, 0x20},
};

struct Rate {
    int fps;
    uint8_t r11, r0d, re5;
};
const Rate kRates[] = {{75, 0x01, 0x81, 0x02}, {60, 0x00, 0x41, 0x04}, {50, 0x01, 0x41, 0x02},
                       {40, 0x02, 0xc1, 0x04}, {30, 0x04, 0x81, 0x02}};

class Eye {
public:
    ~Eye() {
        if (usb_) WinUsb_Free(usb_);
        if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
    }
    bool Open(const wchar_t* path) {
        file_ = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
        if (file_ == INVALID_HANDLE_VALUE || !WinUsb_Initialize(file_, &usb_)) return false;
        ULONG ms = 500;
        WinUsb_SetPipePolicy(usb_, 0, PIPE_TRANSFER_TIMEOUT, sizeof(ms), &ms);
        USB_INTERFACE_DESCRIPTOR d{};
        if (!WinUsb_QueryInterfaceSettings(usb_, 0, &d)) return false;
        for (UCHAR i = 0; i < d.bNumEndpoints; ++i) {
            WINUSB_PIPE_INFORMATION p{};
            if (WinUsb_QueryPipe(usb_, 0, i, &p) && p.PipeType == UsbdPipeTypeBulk && (p.PipeId & 0x80) && p.MaximumPacketSize) {
                pipe_ = p.PipeId;
                break;
            }
        }
        return pipe_ != 0;
    }

    bool Init() {
        if (!Write(0xe7, 0x3a) || !Write(0xe0, 0x08)) return false;
        Sleep(100);
        Write(0xf1, 0x42);        // Sensoradresse
        SensorWrite(0x12, 0x80);  // Sensor zurücksetzen
        Sleep(10);
        SensorRead(0x0a);
        int id = SensorRead(0x0a) << 8;
        SensorRead(0x0b);
        id |= SensorRead(0x0b);
        if ((id & 0xfff0) != 0x7720) return false;
        for (const auto& r : ov534_reg_initdata) Write(r[0], r[1]);
        Led(true);
        for (const auto& r : ov772x_reg_initdata) SensorWrite(r[0], r[1]);
        return Write(0xe0, 0x09);
    }

    bool Start(int fps) {
        for (const auto& r : bridge_start_vga) Write(r[0], r[1]);
        for (const auto& r : sensor_start_vga) SensorWrite(r[0], r[1]);
        const Rate* rate = &kRates[std::size(kRates) - 1];
        for (const Rate& r : kRates)
            if (fps >= r.fps) {
                rate = &r;
                break;
            }
        SensorWrite(0x11, rate->r11);
        SensorWrite(0x0d, rate->r0d);
        Write(0xe5, rate->re5);
        SensorWrite(0x13, 0xf0);  // keine Automatik (Verstärkung, Belichtung, Weißabgleich)
        SensorWrite(0x64, SensorRead(0x64) & 0xfc);
        SensorWrite(0x63, 0xaa);
        Gain(g_mem->gain);
        Exposure(g_mem->exposure);
        SensorWrite(0x01, 143);  // Farbton
        SensorWrite(0x9b, 20);   // Helligkeit
        SensorWrite(0x9c, 37);   // Kontrast
        SensorWrite(0x91, 0);    // Schärfe
        SensorWrite(0x8e, 0);
        for (int r = 0x42; r <= 0x44; ++r) SensorWrite(static_cast<uint8_t>(r), 128);
        SensorWrite(0x0c, static_cast<uint8_t>((SensorRead(0x0c) & ~0xc0) | 0xc0));  // nicht spiegeln
        Led(true);
        WinUsb_ResetPipe(usb_, pipe_);
        return Write(0xe0, 0x00);
    }

    // Bilder lesen, bis FaceTrack fertig ist
    int Run() {
        constexpr int kN = 5;
        constexpr ULONG kSize = 65536;
        std::vector<uint8_t> buf(static_cast<size_t>(kN) * kSize);
        OVERLAPPED ov[kN] = {};
        ULONG none = 0;
        WinUsb_SetPipePolicy(usb_, pipe_, PIPE_TRANSFER_TIMEOUT, sizeof(none), &none);
        bool ok = true;
        auto Submit = [&](int i) {
            const HANDLE e = ov[i].hEvent;
            ov[i] = OVERLAPPED{};
            ov[i].hEvent = e;
            ResetEvent(e);
            return WinUsb_ReadPipe(usb_, pipe_, &buf[static_cast<size_t>(i) * kSize], kSize, nullptr, &ov[i]) ||
                   GetLastError() == ERROR_IO_PENDING;
        };
        for (int i = 0; i < kN; ++i) {
            ov[i].hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            ok = Submit(i) && ok;
        }
        FrameAssembler frames(kPs3W * kPs3H);
        LONG gain = g_mem->gain, exposure = g_mem->exposure;
        ULONGLONG lastFrame = GetTickCount64();
        for (int i = 0; ok && !Stop();) {
            if (WaitForSingleObject(ov[i].hEvent, 100) == WAIT_OBJECT_0) {
                ULONG n = 0;
                if (!WinUsb_GetOverlappedResult(usb_, &ov[i], &n, FALSE)) {
                    ok = false;  // abgesteckt
                    break;
                }
                frames.Feed(&buf[static_cast<size_t>(i) * kSize], n, [&](const uint8_t* b) {
                    Publish(b);
                    lastFrame = GetTickCount64();
                    InterlockedCompareExchange(&g_mem->state, kPs3Running, kPs3Starting);
                });
                ok = Submit(i);
                i = (i + 1) % kN;
            }
            if (GetTickCount64() - lastFrame > 4000) ok = false;
            if (g_mem->gain != gain) Gain(gain = g_mem->gain);
            if (g_mem->exposure != exposure) Exposure(exposure = g_mem->exposure);
        }
        WinUsb_AbortPipe(usb_, pipe_);
        for (OVERLAPPED& o : ov) {
            ULONG n = 0;
            WinUsb_GetOverlappedResult(usb_, &o, &n, TRUE);
            CloseHandle(o.hEvent);
        }
        Write(0xe0, 0x09);
        Led(false);
        return ok ? 0 : Fail("The PlayStation Eye sends no image. Plug it directly into the PC, not into a hub.");
    }

private:
    bool Control(UCHAR type, uint8_t reg, uint8_t& v) {
        WINUSB_SETUP_PACKET s{};
        s.RequestType = type;
        s.Request = 1;
        s.Index = reg;
        s.Length = 1;
        ULONG n = 0;
        return WinUsb_ControlTransfer(usb_, s, &v, 1, &n, nullptr) != 0;
    }
    bool Write(uint8_t reg, uint8_t v) { return Control(0x40, reg, v); }
    uint8_t Read(uint8_t reg) {
        uint8_t v = 0;
        Control(0xc0, reg, v);
        return v;
    }
    void SensorWait() {
        for (int i = 0; i < 5; ++i) {
            const uint8_t s = Read(0xf6);
            if (s == 0x00 || s == 0x04) return;
        }
    }
    void SensorWrite(uint8_t reg, uint8_t v) {
        Write(0xf2, reg);
        Write(0xf3, v);
        Write(0xf5, 0x37);
        SensorWait();
    }
    uint8_t SensorRead(uint8_t reg) {
        Write(0xf2, reg);
        Write(0xf5, 0x33);
        SensorWait();
        Write(0xf5, 0xf9);
        SensorWait();
        return Read(0xf4);
    }
    void Led(bool on) {
        Write(0x21, Read(0x21) | 0x80);
        Write(0x23, static_cast<uint8_t>(on ? Read(0x23) | 0x80 : Read(0x23) & ~0x80));
        if (!on) Write(0x21, Read(0x21) & 0x7f);
    }
    void Gain(LONG v) {
        static const uint8_t high[] = {0x00, 0x30, 0x70, 0xf0};
        SensorWrite(0x00, static_cast<uint8_t>((v & 0x0f) | high[(v >> 4) & 3]));
    }
    void Exposure(LONG v) {
        SensorWrite(0x08, static_cast<uint8_t>(v >> 7));
        SensorWrite(0x10, static_cast<uint8_t>(v << 1));
    }

    HANDLE file_ = INVALID_HANDLE_VALUE;
    WINUSB_INTERFACE_HANDLE usb_ = nullptr;
    UCHAR pipe_ = 0;
};

// Künstliche Kamera zum Prüfen ohne Gerät: drei helle Punkte (wie der IR-Clip), Bilder als USB-Pakete
int RunTest() {
    std::vector<uint8_t> img(kPs3W * kPs3H), usb;
    FrameAssembler frames(img.size());
    timeBeginPeriod(1);
    for (uint32_t n = 1; !Stop(); ++n) {
        std::fill(img.begin(), img.end(), static_cast<uint8_t>(10 + g_mem->gain));
        const int x = 320 + static_cast<int>(n % 60) - 30;
        const int pts[3][2] = {{x, 200}, {x, 240}, {x, 310}};
        for (const auto& p : pts)
            for (int yy = -3; yy <= 3; ++yy)
                for (int xx = -3; xx <= 3; ++xx)
                    if (xx * xx + yy * yy <= 10) img[static_cast<size_t>(p[1] + yy) * kPs3W + p[0] + xx] = 255;
        usb.clear();
        for (size_t at = 0; at < img.size();) {
            const size_t body = (std::min)(img.size() - at, size_t{2036});
            uint8_t head[12] = {12, static_cast<uint8_t>(4 | (n & 1) | (at + body == img.size() ? 2 : 0))};
            std::memcpy(head + 2, &n, 4);
            usb.insert(usb.end(), head, head + 12);
            usb.insert(usb.end(), img.begin() + at, img.begin() + at + body);
            at += body;
        }
        if (n % 10 == 0) usb[5000] ^= 0xff, usb.erase(usb.begin() + 2048 * 20, usb.begin() + 2048 * 21);  // verlorenes Paket
        frames.Feed(usb.data(), usb.size(), [](const uint8_t* b) {
            Publish(b);
            InterlockedCompareExchange(&g_mem->state, kPs3Running, kPs3Starting);
        });
        Sleep(1000 / (std::max)(1L, static_cast<LONG>(g_mem->fps)));
    }
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 4) {
        std::printf("FaceTrackPS3Eye: helper for the PlayStation Eye camera, started by FaceTrack. License: GPLv2 or later.\n");
        return 2;
    }
    const std::wstring name = argv[1];
    HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
    if (map) g_mem = static_cast<Ps3Shared*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Ps3Shared)));
    g_event = OpenEventW(EVENT_MODIFY_STATE, FALSE, (name + L"_frame").c_str());
    g_parent = OpenProcess(SYNCHRONIZE, FALSE, wcstoul(argv[2], nullptr, 10));
    if (!g_mem || g_mem->magic != kPs3Magic || !g_event || !g_parent) return 2;
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    if (std::wstring(argv[3]) == L"test") return RunTest();
    Eye eye;
    if (!eye.Open(argv[3])) return Fail("Could not open the PlayStation Eye (in use by another program?)");
    if (!eye.Init() || !eye.Start(g_mem->fps)) return Fail("The PlayStation Eye does not answer. Unplug it and plug it in again.");
    return eye.Run();
}
