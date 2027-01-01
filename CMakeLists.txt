cmake_minimum_required(VERSION 3.25)

# Locate vcpkg unless a toolchain was given. The copy bundled with Visual Studio is skipped because
# it has no classic ports tree at the pinned baseline.
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(_vcpkg "C:/vcpkg")
    if(DEFINED ENV{VCPKG_ROOT} AND NOT "$ENV{VCPKG_ROOT}" MATCHES "Microsoft Visual Studio")
        file(TO_CMAKE_PATH "$ENV{VCPKG_ROOT}" _vcpkg)
    endif()
    if(NOT EXISTS "${_vcpkg}/scripts/buildsystems/vcpkg.cmake")
        message(FATAL_ERROR "vcpkg was not found at ${_vcpkg}.\n"
            "Run scripts\\setup.ps1 to install every dependency, or set VCPKG_ROOT to an existing vcpkg clone.")
    endif()
    set(CMAKE_TOOLCHAIN_FILE "${_vcpkg}/scripts/buildsystems/vcpkg.cmake" CACHE FILEPATH "vcpkg toolchain")
endif()

project(FluidMotion VERSION 1.5.3 LANGUAGES C CXX RC)

if(NOT MSVC)
    message(FATAL_ERROR "FluidMotion is built with MSVC. Run scripts\\setup.ps1, then scripts\\build.ps1.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

option(FLUIDMOTION_TESTS "Build the engine tests and the command-line tool" ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets)
find_package(OpenCV REQUIRED COMPONENTS core imgproc video)
find_package(FFMPEG REQUIRED)

add_compile_options(/utf-8 /W4 /permissive- /MP /wd4244 /wd4267 /wd4127)
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS
    FLUIDMOTION_VERSION="${PROJECT_VERSION}")
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options(/O2 /fp:fast)
endif()

add_library(engine STATIC
    src/core/AudioSource.cpp src/core/AudioStretcher.cpp src/core/AutoSettings.cpp src/core/BlockMatcher.cpp src/core/Encoder.cpp
    src/core/ExportJob.cpp src/core/ExportRender.cpp src/core/FrameFeed.cpp src/core/Interpolator.cpp src/core/MediaProbe.cpp src/core/RenderPipeline.cpp src/core/SpeedCurve.cpp
    src/core/ThreadPool.cpp src/core/TimeMap.cpp src/core/Types.cpp src/core/VideoReader.cpp)
target_include_directories(engine PUBLIC src/core)
target_include_directories(engine SYSTEM PUBLIC ${FFMPEG_INCLUDE_DIRS} ${OpenCV_INCLUDE_DIRS})
target_link_directories(engine PUBLIC ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(engine PUBLIC Qt6::Core ${OpenCV_LIBS} ${FFMPEG_LIBRARIES})

if(EXISTS "${CMAKE_SOURCE_DIR}/src/app/main.cpp")
    file(GLOB APP_SOURCES CONFIGURE_DEPENDS src/app/*.cpp src/app/*.h)
    qt_add_executable(FluidMotion WIN32 ${APP_SOURCES} resources/app.rc)
    set_target_properties(FluidMotion PROPERTIES AUTOMOC ON)
    qt_add_resources(FluidMotion app_resources PREFIX "/" FILES resources/app.png)
    target_link_libraries(FluidMotion PRIVATE engine Qt6::Gui Qt6::Widgets winmm dwmapi)
endif()

if(FLUIDMOTION_TESTS)
    add_executable(fluidmotion-cli src/cli/main.cpp)
    target_link_libraries(fluidmotion-cli PRIVATE engine)
    add_executable(engine_tests tests/tests.cpp)
    target_link_libraries(engine_tests PRIVATE engine)
    enable_testing()
    foreach(name timemap speedcurve autosettings interpolation artifacts scenecuts evenmotion reader export formats)
        add_test(NAME ${name} COMMAND engine_tests ${name})
    endforeach()
endif()

# vcpkg copies linked DLLs next to each executable. Qt plugins and ffprobe load at run time instead.
set(_installed "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
add_custom_target(runtime_files ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/bin/platforms"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_installed}/Qt6/plugins/platforms/qwindows.dll" "${CMAKE_BINARY_DIR}/bin/platforms"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_installed}/tools/ffmpeg/ffprobe.exe" "${CMAKE_BINARY_DIR}/bin"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${_installed}/bin" "${CMAKE_BINARY_DIR}/bin"
    COMMENT "Copying Qt plugins, ffprobe and libraries")

if(FLUIDMOTION_TESTS AND TARGET FluidMotion)
    set(GUI_SOURCES ${APP_SOURCES})
    list(FILTER GUI_SOURCES EXCLUDE REGEX "main\\.cpp$")
    add_executable(gui_test tests/gui_test.cpp ${GUI_SOURCES})
    set_target_properties(gui_test PROPERTIES AUTOMOC ON)
    target_include_directories(gui_test PRIVATE src/app)
    target_link_libraries(gui_test PRIVATE engine Qt6::Gui Qt6::Widgets winmm dwmapi)
endif()
