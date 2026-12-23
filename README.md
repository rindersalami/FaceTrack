# FaceTrack

Lightweight webcam head tracker for **DCS World**. No TrackIR hardware needed:
FaceTrack tracks your face with any webcam and DCS sees it as a TrackIR device.

## Features

- Face tracking on the CPU (OpenSeeFace models via ONNX Runtime), 4 model sizes
- Optional second tracker: opentrack's neuralnet head-pose model (direct head pose, steady at big turns) – the model files are not included, see below
- Learns the shape of your face, ignores the chin while you talk, smooths more when the model is unsure
- Built-in TrackIR interface (own `NPClient.dll` / `NPClient64.dll`) and FreeTrack interface (`FreeTrackClient.dll` / `FreeTrackClient64.dll`), 32 and 64 bit, registered on start – works with DCS and other TrackIR / FreeTrack games; keys for ~60 encrypted TrackIR games from opentrack's game list
- Shows which game is connected, and loads that game's profile automatically
- Four trackers: Face, Neuralnet, Face + Neuralnet together, and IR (three infrared points on a clip or cap)
- Finds cameras through Media Foundation, DirectShow (older and virtual cameras) and the PlayStation Eye (PS3) directly over USB
- Three filters: Accela (default, smoothing and deadzone), Easy (rotation and movement) and Custom (all sliders)
- Fixed exposure, with a hint when the image is too dark or too bright; image settings (exposure, gain, brightness, contrast, anti-flicker …) with live picture
- 250 Hz smooth output, landmark pre-filter, adaptive smoothing with reaction control and anti-shake when still
- Response curves per axis (yaw, pitch, roll, X, Y, Z), separately for the - and + side or symmetric, invert, limits; switch between Linear and your own Custom curve, which is kept in the profile
- Hotkeys for keyboard, mouse buttons and joystick / HOTAS – also while DCS is in the foreground
- Camera resolution / frame rate selection and field-of-view calibration
- Start / stop tracking by button, hotkey or tray menu
- Profiles in `Documents\FaceTrack`
- Tray icon, single instance, installer with uninstaller

## Install

Download `FaceTrack_Setup.exe` from the [latest release](../../releases/latest) and run it.
Start FaceTrack, then start DCS – that is all.

## PlayStation Eye (PS3)

Windows has no driver for this camera. FaceTrack works with the usual ones: **libusbK**, **libusb-win32** and **WinUSB**.
If the camera already works in another head tracker, one of them is installed and nothing has to be changed.
Otherwise install it once with [Zadig](https://zadig.akeo.ie): *Options > List All Devices*, choose the camera
(Interface 0), *libusbK*, *Install*. The camera is in the list as soon as it is plugged in; without a driver it says "(driver needed)". For IR tracking its IR filter must be removed.
Only one program can use the camera at a time. Not yet tested with a real camera.

## Optional: neuralnet model

FaceTrack can also run the head-pose networks of opentrack's neuralnet tracker
(https://github.com/opentrack/opentrack/tree/master/tracker-neuralnet). The model files are **not** part of
this repository or the installer. To use them, copy `head-localizer.onnx` and one `head-pose-*.onnx`
(e.g. `head-pose-0.5-big.onnx`) from an opentrack installation or that repository into
`models\neuralnet` next to `facetrack.exe`, then pick a Neuralnet tracker in the main window. Check the terms of
those model files yourself before redistributing them.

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

MIT – see [LICENSE](LICENSE). The PlayStation Eye helper in [ps3eye](ps3eye) is a separate program under GPLv2 or later. Third-party parts: see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
