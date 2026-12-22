// Part of FaceTrackPS3Eye. SPDX-License-Identifier: GPL-2.0-or-later
// Based on the Linux driver ov534.c, Copyright (C) 2008 Antonio Ospite, 2008 Jim Paris, 2009 Jean-Francois Moine,
// and on PS3EYEDriver (https://github.com/inspirit/PS3EYEDriver). See COPYING.txt. Changed for FaceTrack in 2026.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

// Setzt die Kamerabilder aus den USB-Paketen zusammen (2048-Byte-Pakete mit 12 Byte UVC-Kopf)
class FrameAssembler {
public:
    explicit FrameAssembler(size_t frameSize) : size_(frameSize), buf_(frameSize) {}

    // ruft done(const uint8_t* bayer) für jedes vollständige Bild auf
    template <class F>
    void Feed(const uint8_t* data, size_t len, F&& done) {
        while (len > 0) {
            const size_t n = (std::min)(len, size_t{2048});
            Payload(data, n, done);
            data += n;
            len -= n;
        }
    }

private:
    enum { kEof = 1 << 1, kPts = 1 << 2, kErr = 1 << 6, kFid = 1 };

    template <class F>
    void Payload(const uint8_t* d, size_t n, F&& done) {
        if (n < 12 || d[0] != 12 || (d[1] & kErr) || !(d[1] & kPts)) {
            active_ = false;  // bis zum nächsten Bildanfang verwerfen
            return;
        }
        const uint32_t pts = static_cast<uint32_t>(d[5]) << 24 | static_cast<uint32_t>(d[4]) << 16 |
                             static_cast<uint32_t>(d[3]) << 8 | d[2];
        const int fid = d[1] & kFid;
        if (!known_ || pts != pts_ || fid != fid_) {  // neues Bild
            known_ = true;
            pts_ = pts;
            fid_ = fid;
            fill_ = 0;
            active_ = true;
        }
        if (!active_) return;
        const size_t body = n - 12;
        if (fill_ + body > size_) {
            active_ = false;
            return;
        }
        std::memcpy(buf_.data() + fill_, d + 12, body);
        fill_ += body;
        if (d[1] & kEof) {
            if (fill_ == size_) done(static_cast<const uint8_t*>(buf_.data()));
            active_ = false;
            known_ = false;
        }
    }

    size_t size_, fill_ = 0;
    std::vector<uint8_t> buf_;
    bool active_ = false, known_ = false;
    uint32_t pts_ = 0;
    int fid_ = 0;
};

// Bayer -> Graubild: jedes 2x2-Feld enthält Rot, Blau und zweimal Grün
inline void BayerToGray(const uint8_t* in, uint8_t* out, int w, int h) {
    for (int y = 0; y < h; ++y) {
        const uint8_t* a = in + static_cast<size_t>(y) * w;
        const uint8_t* b = y + 1 < h ? a + w : a - w;
        uint8_t* o = out + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            const int r = x + 1 < w ? x + 1 : x - 1;
            o[x] = static_cast<uint8_t>((a[x] + a[r] + b[x] + b[r] + 2) >> 2);
        }
    }
}
