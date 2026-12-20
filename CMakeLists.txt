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
  src/camera.cpp
)
target_link_libraries(camtest PRIVATE ws2_32 mfplat mf mfreadwrite mfuuid ole32 gdi32 user32)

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
  src/camera.cpp
  src/face_tracker.cpp
  src/neural_tracker.cpp
  src/pose.cpp
  src/dcs_output.cpp
)
target_include_directories(facetrack PRIVATE ${ORT_DIR}/include)
target_link_libraries(facetrack PRIVATE ${ORT_DIR}/lib/onnxruntime.lib ws2_32 mfplat mf mfreadwrite mfuuid ole32 gdi32 user32
  advapi32 comctl32 shell32 winmm dwmapi uxtheme comdlg32 dinput8 dxguid gdiplus)

# Etappe 4: eigene TrackIR-kompatible Schnittstelle für DCS
add_library(npclient SHARED src/npclient/npclient.cpp src/npclient/npclient.def)
set_target_properties(npclient PROPERTIES OUTPUT_NAME NPClient64)
# Statische Laufzeit: die DLL braucht im DCS-Prozess keine zusätzlichen DLLs
set_property(TARGET npclient PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(npclient_test src/npclient/npclient_test.cpp)
target_link_libraries(npclient_test PRIVATE advapi32)

# Installer: alle Dateien als Ressourcen in FaceTrack_Setup.exe
set(SETUP_FILES
  "app|facetrack.exe|$<TARGET_FILE:facetrack>"
  "app|NPClient64.dll|$<TARGET_FILE:npclient>"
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
add_dependencies(setup facetrack npclient)
# Setup neu packen, wenn sich App, DLL oder Profil ändern
add_custom_command(TARGET facetrack POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_CURRENT_BINARY_DIR}/setup_payload_$<CONFIG>.rc)
add_custom_command(TARGET npclient POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_CURRENT_BINARY_DIR}/setup_payload_$<CONFIG>.rc)

# DLL und Modelle neben die .exe kopieren
add_custom_command(TARGET facetrack POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${ORT_DIR}/lib/onnxruntime.dll $<TARGET_FILE_DIR:facetrack>
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/models $<TARGET_FILE_DIR:facetrack>/models
)

# Test für den Neuralnet-Tracker (nur Entwicklung)
add_executable(nntest tools/nntest.cpp src/camera.cpp src/neural_tracker.cpp src/pose.cpp)
target_include_directories(nntest PRIVATE ${ORT_DIR}/include)
target_link_libraries(nntest PRIVATE ${ORT_DIR}/lib/onnxruntime.lib mfplat mf mfreadwrite mfuuid ole32 user32)
