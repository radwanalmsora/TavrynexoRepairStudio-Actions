cmake_minimum_required(VERSION 3.20)
project(TavrynexoRepairStudio VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
# Static C/C++ runtime: no Visual C++ redistributable / framework dependency inside the MSIX package
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(MSVC)
  add_compile_options(/utf-8 /W3 /permissive- /EHsc /Zc:__cplusplus /MP)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
endif()

# ----------------------------------------------------------------- core library (platform independent)
add_library(trs_core STATIC
  src/core/binio.cpp
  src/core/repair.cpp
  src/core/mp4.cpp
  src/core/mkv.cpp
  src/core/zip.cpp
  src/core/inflate.cpp
  src/core/json.cpp
  src/core/platform.cpp
  src/core/leftovers.cpp
  src/core/i18n.cpp
  src/core/strings_data.cpp)
target_include_directories(trs_core PUBLIC src/core)
if(WIN32)
  target_compile_definitions(trs_core PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00)
  target_link_libraries(trs_core PUBLIC advapi32 ole32 shell32)
endif()

# ----------------------------------------------------------------- command line tool (used by the tests)
add_executable(trs-cli src/cli/main.cpp)
target_link_libraries(trs-cli PRIVATE trs_core)

# ----------------------------------------------------------------- GUI (Windows only)
if(WIN32)
  enable_language(RC)
  add_executable(TavrynexoRepairStudio WIN32 src/gui/main.cpp src/gui/resources.rc)
  target_link_libraries(TavrynexoRepairStudio PRIVATE trs_core comctl32 shell32 ole32 uxtheme user32 gdi32 advapi32 uuid)
  if(MSVC)
    target_link_options(TavrynexoRepairStudio PRIVATE /MANIFEST:NO /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup)
  else()
    target_link_options(TavrynexoRepairStudio PRIVATE -municode -mwindows -static)
  endif()
  set_source_files_properties(src/gui/resources.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/gui/app.manifest")
  set_target_properties(TavrynexoRepairStudio PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin")
  set_target_properties(trs-cli PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin")
else()
  set_target_properties(trs-cli PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()
