vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO videolan/dav1d
    REF "${VERSION}"
    SHA512 1bd117c17b6cb0a40278d87c068e76bffef80baa196662b08711b9fa4b10b8ac37fecb2ba00c77cfac9c3d1d94eb3e942663f7bf0fa3e4168723e4d08d937152
    HEAD_REF master
)

if(VCPKG_TARGET_ARCHITECTURE STREQUAL "x64")
    vcpkg_find_acquire_program(NASM)
    get_filename_component(NASM_EXE_PATH ${NASM} DIRECTORY)
    vcpkg_add_to_path(${NASM_EXE_PATH})
endif()

# FluidMotion overlay: building for Android on Windows, Meson refuses an install folder that starts with a
# drive letter. Without the letter it is absolute for both, on the drive vcpkg works on.
set(packages "${CURRENT_PACKAGES_DIR}")
string(REGEX REPLACE "^[A-Za-z]:" "" CURRENT_PACKAGES_DIR "${CURRENT_PACKAGES_DIR}")
vcpkg_configure_meson(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        --default-library=static
        -Denable_tests=false
        -Denable_tools=false
)
vcpkg_install_meson()
set(CURRENT_PACKAGES_DIR "${packages}")
vcpkg_fixup_pkgconfig()

file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/COPYING")
