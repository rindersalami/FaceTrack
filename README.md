# FaceTrack

Lightweight webcam head tracker for **DCS World**. No TrackIR hardware, no OpenTrack:
FaceTrack tracks your face with any webcam and DCS sees it as a TrackIR device.

## Features

- Face tracking on the CPU (OpenSeeFace models via ONNX Runtime), 4 model sizes
- Built-in TrackIR interface (own `NPClient64.dll`), registers itself in DCS on start
- 250 Hz smooth output, landmark pre-filter, adaptive smoothing with reaction control and anti-shake when still
- Response curves per axis (yaw, pitch, roll, X, Y, Z), separately for the - and + side or symmetric, invert, limits
- Hotkeys for keyboard, mouse buttons and joystick / HOTAS – also while DCS is in the foreground
- Camera resolution / frame rate selection and field-of-view calibration
- Start / stop tracking by button, hotkey or tray menu
- Profiles in `Documents\FaceTrack`
- Tray icon, single instance, installer with uninstaller

## Install

Download `FaceTrack_Setup.exe` from the [latest release](../../releases/latest) and run it.
Start FaceTrack, then start DCS – that is all.

## Build from source

Requirements: Windows 10/11, Visual Studio 2022 (C++), CMake 3.20+.

1. Download ONNX Runtime for Windows x64 (`onnxruntime-win-x64-*.zip`) from
   https://github.com/microsoft/onnxruntime/releases and extract it to
   `third_party/onnxruntime` (so that `third_party/onnxruntime/include` and `lib` exist).
2. Build:
   ```
   cmake -S . -B build
   cmake --build build --config Release
   ```
   `build/Release` then contains `facetrack.exe`, `NPClient64.dll` and `FaceTrack_Setup.exe`.

## License

MIT – see [LICENSE](LICENSE). Third-party parts: see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
