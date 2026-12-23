cmake_minimum_required(VERSION 3.20)
project(FaceTracker CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
  add_compile_options(/W4 /utf-8 /permissive-)
  add_compile_definitions(UNICODE _UNICODE NOMINMAX)
endif()

# Etappe 1: Kamera-Test (Bild anzeigen, fps + CPU messen)
add_executable(camtest
  src/main.cpp
  src/camera.cpp src/dshow_camera.cpp src/ps3eye_camera.cpp
)
target_link_libraries(camtest PRIVATE mfplat mf mfreadwrite mfuuid ole32 gdi32 user32)

# FaceTrack: Oberfläche + Tracking (ONNX Runtime + OpenSeeFace-Modelle)
set(ORT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime)
add_executable(facetrack WIN32
  src/app_main.cpp
  src/tracking.cpp
  src/settings.cpp
  src/curve_editor.cpp
  src/ui.cpp
  src/profiles.cpp
  src/joystick.cpp
  src/camera.cpp src/dshow_camera.cpp src/ps3eye_camera.cpp
  src/face_tracker.cpp
  src/neural_tracker.cpp src/point_tracker.cpp
  src/pose.cpp
  src/dcs_output.cpp
)
target_include_directories(facetrack PRIVATE ${ORT_DIR}/include)
target_link_libraries(facetrack PRIVATE ${ORT_DIR}/lib/onnxruntime.lib mfplat mf mfreadwrite mfuuid ole32 gdi32 user32
  advapi32 comctl32 shell32 winmm dwmapi uxtheme comdlg32 dinput8 dxguid gdiplus)

# Etappe 4: eigene TrackIR-kompatible Schnittstelle für DCS
add_library(npclient SHARED src/npclient/npclient.cpp src/npclient/npclient.def)
set_target_properties(npclient PROPERTIES OUTPUT_NAME NPClient64)
# Statische Laufzeit: die DLL braucht im DCS-Prozess keine zusätzlichen DLLs
set_property(TARGET npclient PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# FreeTrack-Schnittstelle (64 Bit)
add_library(freetrackclient SHARED src/npclient/freetrackclient.cpp src/npclient/freetrackclient.def)
set_target_properties(freetrackclient PROPERTIES OUTPUT_NAME FreeTrackClient64)
set_property(TARGET freetrackclient PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# 32-Bit-DLLs für ältere Spiele (NPClient.dll, FreeTrackClient.dll): eigener Unter-Build mit -A Win32
include(ExternalProject)
set(DLL32_DIR ${CMAKE_BINARY_DIR}/dll32)
ExternalProject_Add(dll32
  SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/dll32
  BINARY_DIR ${DLL32_DIR}
  CMAKE_GENERATOR ${CMAKE_GENERATOR}
  CMAKE_GENERATOR_PLATFORM Win32
  BUILD_COMMAND ${CMAKE_COMMAND} --build ${DLL32_DIR} --config Release
  INSTALL_COMMAND ""
  BUILD_ALWAYS 1
  BUILD_BYPRODUCTS ${DLL32_DIR}/Release/NPClient.dll ${DLL32_DIR}/Release/FreeTrackClient.dll)
add_dependencies(facetrack dll32 freetrackclient npclient)

add_executable(npclient_test src/npclient/npclient_test.cpp)
target_link_libraries(npclient_test PRIVATE advapi32)

# PlayStation Eye: eigenes Programm unter GPLv2 (siehe ps3eye/README.md)
add_executable(ps3eye ps3eye/main.cpp)
set_target_properties(ps3eye PROPERTIES OUTPUT_NAME FaceTrackPS3Eye)
set_property(TARGET ps3eye PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_dependencies(facetrack ps3eye)
add_dependencies(camtest ps3eye)

# Installer: alle Dateien als Ressourcen in FaceTrack_Setup.exe
set(SETUP_FILES
  "app|facetrack.exe|$<TARGET_FILE:facetrack>"
  "app|NPClient64.dll|$<TARGET_FILE:npclient>"
  "app|NPClient.dll|${DLL32_DIR}/Release/NPClient.dll"
  "app|FreeTrackClient64.dll|$<TARGET_FILE:freetrackclient>"
  "app|FreeTrackClient.dll|${DLL32_DIR}/Release/FreeTrackClient.dll"
  "app|FaceTrackPS3Eye.exe|$<TARGET_FILE:ps3eye>"
  "app|FaceTrackPS3Eye_license.txt|${CMAKE_CURRENT_SOURCE_DIR}/ps3eye/COPYING.txt"
  "app|THIRD_PARTY_NOTICES.txt|${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
  "app|onnxruntime.dll|${ORT_DIR}/lib/onnxruntime.dll"
)
file(GLOB SETUP_MODELS ${CMAKE_CURRENT_SOURCE_DIR}/models/*.onnx)
foreach(m ${SETUP_MODELS})
  get_filename_component(n ${m} NAME)
  list(APPEND SETUP_FILES "app|models/${n}|${m}")
endforeach()
list(APPEND SETUP_FILES "profile|Default.ini|${CMAKE_CURRENT_SOURCE_DIR}/installer/Default.ini")
set(SETUP_MANIFEST "")
set(SETUP_RC "1 RCDATA \"${CMAKE_CURRENT_BINARY_DIR}/setup_manifest.txt\"\n")
set(SETUP_ID 100)
foreach(e ${SETUP_FILES})
  string(REPLACE "|" ";" parts "${e}")
  list(GET parts 0 kind)
  list(GET parts 1 rel)
  list(GET parts 2 src)
  string(APPEND SETUP_MANIFEST "${SETUP_ID} ${kind} ${rel}\n")
  string(APPEND SETUP_RC "${SETUP_ID} RCDATA \"${src}\"\n")
  math(EXPR SETUP_ID "${SETUP_ID} + 1")
endforeach()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/setup_manifest.txt "${SETUP_MANIFEST}")
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/setup_payload_$<CONFIG>.rc CONTENT "${SETUP_RC}")

add_executable(setup WIN32 installer/setup.cpp src/ui.cpp ${CMAKE_CURRENT_BINARY_DIR}/setup_payload_$<CONFIG>.rc)
set_target_properties(setup PROPERTIES OUTPUT_NAME FaceTrack_Setup)
# Statische Laufzeit: Setup läuft auch ohne installierte Visual-C++-Laufzeit
set_property(TARGET setup PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_link_libraries(setup PRIVATE gdi32 user32 advapi32 shell32 ole32 uuid comctl32 dwmapi uxtheme gdiplus)
add_dependencies(setup facetrack npclient freetrackclient dll32 ps3eye)
# Setup neu packen, wenn sich App, DLL oder Profil ändern
add_custom_command(TARGET facetrack POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_CURRENT_BINARY_DIR}/setup_payload_$<CONFIG>.rc)
add_custom_command(TARGET npclient POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_CURRENT_BINARY_DIR}/setup_payload_$<CONFIG>.rc)

# DLL und Modelle neben die .exe kopieren
add_custom_command(TARGET facetrack POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${ORT_DIR}/lib/onnxruntime.dll $<TARGET_FILE_DIR:facetrack>
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${DLL32_DIR}/Release/NPClient.dll ${DLL32_DIR}/Release/FreeTrackClient.dll $<TARGET_FILE_DIR:facetrack>
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/models $<TARGET_FILE_DIR:facetrack>/models
)

# Test für den Neuralnet-Tracker (nur Entwicklung)
add_executable(nntest tools/nntest.cpp src/camera.cpp src/dshow_camera.cpp src/ps3eye_camera.cpp src/neural_tracker.cpp src/point_tracker.cpp src/pose.cpp)
target_include_directories(nntest PRIVATE ${ORT_DIR}/include)
target_link_libraries(nntest PRIVATE ${ORT_DIR}/lib/onnxruntime.lib mfplat mf mfreadwrite mfuuid ole32 user32)

# Filter-Test (Regler, Face + Neural net)
add_executable(filtertest tools/filtertest.cpp src/settings.cpp)
target_include_directories(filtertest PRIVATE src)
add_executable(ps3test tools/ps3test.cpp)
target_include_directories(ps3test PRIVATE src)

# IR-Punkt-Tracker-Test (künstliche Bilder)
add_executable(pointtest tools/pointtest.cpp src/point_tracker.cpp)
