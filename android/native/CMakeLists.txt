cmake_minimum_required(VERSION 3.25)
project(FluidMotionAndroid LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# scripts/android-deps.ps1 compiles these.
set(arch_arm64-v8a arm64)
set(arch_x86_64 x64)
set(arch ${arch_${ANDROID_ABI}})
set(root "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(deps "${root}/build/android-deps/${arch}/${arch}-fluidmotion")
if(NOT EXISTS "${deps}/lib/libavcodec.a")
    message(FATAL_ERROR "FFmpeg and OpenCV for ${ANDROID_ABI} are missing. Run scripts\\android-deps.ps1 first.")
endif()

set(core "${root}/src/core")
add_library(fluidmotion SHARED
    ${core}/AudioSource.cpp ${core}/AudioStretcher.cpp ${core}/AutoSettings.cpp ${core}/BlockMatcher.cpp ${core}/Encoder.cpp
    ${core}/ExportRender.cpp ${core}/FrameFeed.cpp ${core}/Interpolator.cpp ${core}/RenderPipeline.cpp ${core}/SpeedCurve.cpp
    ${core}/ThreadPool.cpp ${core}/TimeMap.cpp ${core}/Types.cpp ${core}/VideoReader.cpp
    src/AudioOutput.cpp src/ExportJob.cpp src/MediaProbe.cpp src/PreviewPlayer.cpp src/jni.cpp)
target_include_directories(fluidmotion PRIVATE ${core} src)
target_compile_definitions(fluidmotion PRIVATE FLUIDMOTION_NO_QT)
# Like /fp:fast on the desktop, except that checks for NaN keep working. Optimised in debug builds too: the preview
# would not run in real time otherwise.
target_compile_options(fluidmotion PRIVATE -Wall -O3 -ffast-math -fno-finite-math-only)

set(OpenCV_STATIC ON)
list(PREPEND CMAKE_FIND_ROOT_PATH "${deps}")      # OpenCV looks for its own dependencies there
list(PREPEND CMAKE_PREFIX_PATH "${deps}")
find_package(OpenCV REQUIRED COMPONENTS core imgproc video PATHS "${deps}" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
target_include_directories(fluidmotion SYSTEM PRIVATE ${OpenCV_INCLUDE_DIRS} "${deps}/include")
set(ffmpeg "")
foreach(name avformat avcodec swscale swresample avutil x264 x265 dav1d)
    list(APPEND ffmpeg "${deps}/lib/lib${name}.a")
endforeach()
target_link_libraries(fluidmotion PRIVATE ${OpenCV_LIBS} -Wl,--start-group ${ffmpeg} -Wl,--end-group "${deps}/lib/libz.a"
    aaudio android mediandk jnigraphics log dl m)
# Newer phones have memory pages of 16 KB. -Bsymbolic: the assembler parts of FFmpeg are not position independent otherwise.
target_link_options(fluidmotion PRIVATE -Wl,-Bsymbolic -Wl,-z,max-page-size=16384 -Wl,--gc-sections -Wl,--exclude-libs,ALL)
