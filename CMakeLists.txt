cmake_minimum_required(VERSION 3.24)
project(kitfs VERSION 0.1.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(FetchContent)

# Determine whether kitfs is the top-level project
if(CMAKE_PROJECT_NAME STREQUAL PROJECT_NAME)
    set(KITFS_IS_TOP_LEVEL ON)
else()
    set(KITFS_IS_TOP_LEVEL OFF)
endif()

option(KITFS_BUILD_UI "Build the kit2d TV-first file browser UI library (KitFS::ui)" ON)
option(KITFS_BUILD_DEMO "Build the standalone kit2d TV/desktop file browser demo" ${KITFS_IS_TOP_LEVEL})
option(KITFS_BUILD_TESTS "Build the KitFS test suite" ${KITFS_IS_TOP_LEVEL})
option(KITFS_INSTALL "Generate KitFS install rules" ${KITFS_IS_TOP_LEVEL})
option(KITFS_ENABLE_CURL "Enable WebDAV, FTP/FTPS, and SMB fallback via libcurl" ON)
option(KITFS_ENABLE_LIBSMB2 "Enable full SMB2/SMB3 support via libsmb2 if available" ON)
option(KITFS_FETCH_LIBSMB2 "Fetch libsmb2 via FetchContent if not installed on the system" OFF)
set(KITFS_KIT2D_TAG "v0.7" CACHE STRING "Git tag of github.com/deianvn/kit2d to fetch if Kit2D is not already provided")
set(KITFS_KIT2D_SOURCE_DIR "" CACHE PATH "Optional local path to an existing kit2d checkout")
set(KITFS_LIBSMB2_SOURCE_DIR "" CACHE PATH "Optional local path to an existing libsmb2 checkout")

# ---------------------------------------------------------------------------
# Dependencies: Threads, ZLIB (built-in ZIP/RAR), optional LibArchive, libcurl, libsmb2
# ---------------------------------------------------------------------------
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)

set(KITFS_HAS_LIBARCHIVE 0)
find_package(LibArchive QUIET)
if(LibArchive_FOUND AND TARGET LibArchive::LibArchive)
    set(KITFS_HAS_LIBARCHIVE 1)
endif()

set(KITFS_HAS_CURL 0)
if(KITFS_ENABLE_CURL)
    if(ANDROID)
        find_package(CURL QUIET)
    else()
        find_package(CURL REQUIRED)
    endif()
    if(CURL_FOUND)
        set(KITFS_HAS_CURL 1)
    endif()
endif()

set(KITFS_HAS_LIBSMB2 0)
set(KITFS_LIBSMB2_TARGET "")
if(KITFS_ENABLE_LIBSMB2)
    if(NOT CMAKE_CROSSCOMPILING)
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(LIBSMB2 QUIET IMPORTED_TARGET libsmb2)
            if(LIBSMB2_FOUND)
                set(KITFS_HAS_LIBSMB2 1)
                set(KITFS_LIBSMB2_TARGET PkgConfig::LIBSMB2)
            endif()
        endif()
    endif()
    if(NOT KITFS_HAS_LIBSMB2)
        find_package(libsmb2 QUIET CONFIG)
        if(TARGET smb2::smb2)
            set(KITFS_HAS_LIBSMB2 1)
            set(KITFS_LIBSMB2_TARGET smb2::smb2)
        elseif(TARGET smb2)
            set(KITFS_HAS_LIBSMB2 1)
            set(KITFS_LIBSMB2_TARGET smb2)
        endif()
    endif()
    if(NOT KITFS_HAS_LIBSMB2 AND KITFS_FETCH_LIBSMB2)
        set(ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
        # Use libsmb2's built-in NTLMSSP auth cleanly across macOS, Android TV, tvOS, and Linux
        # without requiring platform-specific Kerberos/GSSAPI link flags.
        set(ENABLE_LIBKRB5 OFF CACHE BOOL "" FORCE)
        set(ENABLE_GSSAPI OFF CACHE BOOL "" FORCE)
        unset(HAVE_LIBKRB5 CACHE)
        unset(HAVE_GSSAPI_GSSAPI_H CACHE)
        set(_kitfs_had_shared OFF)
        if(DEFINED BUILD_SHARED_LIBS)
            set(_kitfs_had_shared ON)
            set(_kitfs_saved_shared "${BUILD_SHARED_LIBS}")
        endif()
        set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
        if(KITFS_LIBSMB2_SOURCE_DIR AND EXISTS "${KITFS_LIBSMB2_SOURCE_DIR}/CMakeLists.txt")
            FetchContent_Declare(libsmb2 SOURCE_DIR "${KITFS_LIBSMB2_SOURCE_DIR}")
        elseif(EXISTS "${CMAKE_BINARY_DIR}/_deps/libsmb2-src/CMakeLists.txt")
            FetchContent_Declare(libsmb2 SOURCE_DIR "${CMAKE_BINARY_DIR}/_deps/libsmb2-src")
        elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/build/_deps/libsmb2-src/CMakeLists.txt")
            FetchContent_Declare(libsmb2 SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/_deps/libsmb2-src")
        else()
            FetchContent_Declare(
                libsmb2
                GIT_REPOSITORY https://github.com/sahlberg/libsmb2.git
                GIT_TAG libsmb2-6.2
                GIT_SHALLOW TRUE
            )
        endif()
        FetchContent_MakeAvailable(libsmb2)
        if(_kitfs_had_shared)
            set(BUILD_SHARED_LIBS "${_kitfs_saved_shared}" CACHE BOOL "" FORCE)
        else()
            unset(BUILD_SHARED_LIBS CACHE)
        endif()
        if(TARGET smb2)
            set(KITFS_HAS_LIBSMB2 1)
            set(KITFS_LIBSMB2_TARGET $<BUILD_INTERFACE:smb2>)
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# Core VFS library: KitFS::kitfs
# ---------------------------------------------------------------------------
set(KITFS_CORE_SOURCES
    src/core/Types.cpp
    src/core/Uri.cpp
    src/core/Stream.cpp
    src/core/Archive.cpp
    src/core/ZipWriter.cpp
    src/core/Credentials.cpp
    src/core/Discovery.cpp
    src/core/Encoding.cpp
    src/core/Favourites.cpp
    src/core/Resource.cpp
    src/core/FileSystem.cpp
    src/backends/LocalBackend.cpp
    src/backends/SmbBackend.cpp
)

if(KITFS_HAS_CURL)
    list(APPEND KITFS_CORE_SOURCES
        src/backends/CurlSupport.cpp
        src/backends/WebDavBackend.cpp
        src/backends/FtpBackend.cpp
    )
endif()

add_library(kitfs ${KITFS_CORE_SOURCES})
add_library(KitFS::kitfs ALIAS kitfs)

target_compile_features(kitfs PUBLIC cxx_std_20)
set_target_properties(kitfs PROPERTIES
    CXX_EXTENSIONS OFF
    EXPORT_NAME kitfs
    WINDOWS_EXPORT_ALL_SYMBOLS ON
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(kitfs PRIVATE -Wall -Wextra)
endif()

target_include_directories(kitfs
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(kitfs PUBLIC Threads::Threads PRIVATE ZLIB::ZLIB)
target_compile_definitions(kitfs
    PUBLIC
        KITFS_HAS_CURL=${KITFS_HAS_CURL}
        KITFS_HAS_LIBSMB2=${KITFS_HAS_LIBSMB2}
        KITFS_HAS_LIBARCHIVE=${KITFS_HAS_LIBARCHIVE}
)

if(KITFS_HAS_LIBARCHIVE)
    target_link_libraries(kitfs PRIVATE LibArchive::LibArchive)
endif()

if(KITFS_HAS_CURL)
    target_link_libraries(kitfs PRIVATE CURL::libcurl)
endif()

if(KITFS_HAS_LIBSMB2 AND KITFS_LIBSMB2_TARGET)
    target_link_libraries(kitfs PRIVATE ${KITFS_LIBSMB2_TARGET})
endif()

# ---------------------------------------------------------------------------
# Optional kit2d UI library: KitFS::ui
# ---------------------------------------------------------------------------
if(KITFS_BUILD_UI)
    if(NOT TARGET Kit2D::scene)
        # Disable kit2d's own examples, host tools, and tests when embedding
        set(KIT2D_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
        set(KIT2D_BUILD_ATLAS OFF CACHE BOOL "" FORCE)
        set(KIT2D_BUILD_COLLISION_EDITOR OFF CACHE BOOL "" FORCE)
        set(_kitfs_had_build_testing OFF)
        if(DEFINED BUILD_TESTING)
            set(_kitfs_had_build_testing ON)
            set(_kitfs_saved_build_testing "${BUILD_TESTING}")
        endif()
        set(BUILD_TESTING OFF)

        # If using the SDL backend and system SDL3 + SDL3_image aren't both installed,
        # default to kit2d's bundled SDL3 sources unless the user explicitly configured it.
        if(NOT DEFINED KIT2D_BACKEND)
            set(KIT2D_BACKEND "sdl" CACHE STRING "Game runtime backend: sdl or external")
        endif()
        if(KIT2D_BACKEND STREQUAL "sdl" AND NOT DEFINED KIT2D_USE_BUNDLED_SDL3)
            find_package(SDL3 3.2.12 QUIET CONFIG)
            find_package(SDL3_image QUIET CONFIG)
            if(NOT (SDL3_FOUND AND SDL3_image_FOUND))
                set(KIT2D_USE_BUNDLED_SDL3 ON CACHE BOOL "Build Kit2D with its pinned SDL3 sources")
            endif()
        endif()

        if(KITFS_KIT2D_SOURCE_DIR AND EXISTS "${KITFS_KIT2D_SOURCE_DIR}/CMakeLists.txt")
            FetchContent_Declare(kit2d SOURCE_DIR "${KITFS_KIT2D_SOURCE_DIR}")
        elseif(EXISTS "${CMAKE_BINARY_DIR}/_deps/kit2d-src/CMakeLists.txt")
            FetchContent_Declare(kit2d SOURCE_DIR "${CMAKE_BINARY_DIR}/_deps/kit2d-src")
        elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/build/_deps/kit2d-src/CMakeLists.txt")
            FetchContent_Declare(kit2d SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/_deps/kit2d-src")
        else()
            FetchContent_Declare(
                kit2d
                GIT_REPOSITORY https://github.com/deianvn/kit2d.git
                GIT_TAG ${KITFS_KIT2D_TAG}
                GIT_SHALLOW TRUE
            )
        endif()
        FetchContent_MakeAvailable(kit2d)
        if(_kitfs_had_build_testing)
            set(BUILD_TESTING "${_kitfs_saved_build_testing}")
        else()
            unset(BUILD_TESTING)
        endif()
    endif()

    add_library(kitfs-ui
        src/ui/BitmapFont.cpp
        src/ui/BrowserController.cpp
        src/ui/BrowserOptions.cpp
        src/ui/BrowserActions.cpp
        src/ui/BrowserView.cpp
        src/ui/BrowserStage.cpp
    )
    add_library(KitFS::ui ALIAS kitfs-ui)

    target_compile_features(kitfs-ui PUBLIC cxx_std_20)
    set_target_properties(kitfs-ui PROPERTIES
        CXX_EXTENSIONS OFF
        EXPORT_NAME ui
        WINDOWS_EXPORT_ALL_SYMBOLS ON
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(kitfs-ui PRIVATE -Wall -Wextra)
    endif()

    target_include_directories(kitfs-ui
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(kitfs-ui PUBLIC KitFS::kitfs Kit2D::scene)
    if(TARGET Kit2D::text)
        target_link_libraries(kitfs-ui PUBLIC Kit2D::text)
        target_compile_definitions(kitfs-ui PUBLIC KITFS_UI_HAS_TTF=1)
        if(NOT ANDROID)
            target_compile_definitions(kitfs-ui PRIVATE
                KITFS_UI_FONT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/assets/kitfs/fonts/NotoSans-Regular.ttf")
        endif()
    else()
        target_compile_definitions(kitfs-ui PUBLIC KITFS_UI_HAS_TTF=0)
    endif()
endif()

# ---------------------------------------------------------------------------
# Standalone Demo (requires Kit2D SDL game runtime)
# ---------------------------------------------------------------------------
if(KITFS_BUILD_DEMO AND KITFS_BUILD_UI AND TARGET Kit2D::game-runtime)
    kit2d_add_game(kitfs-demo SOURCES demo/Main.cpp)
    target_compile_features(kitfs-demo PRIVATE cxx_std_20)
    target_link_libraries(kitfs-demo PRIVATE KitFS::ui)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(KITFS_BUILD_TESTS)
    enable_testing()
    include(CTest)

    function(kitfs_add_test target)
        add_executable(${target} ${ARGN})
        target_compile_features(${target} PRIVATE cxx_std_20)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
        target_link_libraries(${target} PRIVATE KitFS::kitfs)
        add_test(NAME ${target} COMMAND ${target})
    endfunction()

    kitfs_add_test(kitfs-uri-tests tests/UriAndTypesTests.cpp)
    kitfs_add_test(kitfs-local-transfer-tests tests/LocalVfsAndTransferTests.cpp)
    target_link_libraries(kitfs-local-transfer-tests PRIVATE ZLIB::ZLIB)
    kitfs_add_test(kitfs-reconnect-tests tests/ReconnectAndAuthTests.cpp)

    if(KITFS_HAS_CURL AND UNIX)
        kitfs_add_test(kitfs-live-protocol-tests tests/LiveProtocolTests.cpp)
    endif()

    if(KITFS_BUILD_UI)
        add_executable(kitfs-ui-tests tests/Kit2dUiTests.cpp)
        target_compile_features(kitfs-ui-tests PRIVATE cxx_std_20)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(kitfs-ui-tests PRIVATE -Wall -Wextra)
        endif()
        target_link_libraries(kitfs-ui-tests PRIVATE KitFS::ui)
        if(KIT2D_BACKEND STREQUAL "external")
            target_compile_definitions(kitfs-ui-tests PRIVATE KITFS_TEST_EXTERNAL_BACKEND=1)
        else()
            target_compile_definitions(kitfs-ui-tests PRIVATE KITFS_TEST_EXTERNAL_BACKEND=0)
        endif()
        add_test(NAME kitfs-ui-tests COMMAND kitfs-ui-tests)
    endif()
endif()

# ---------------------------------------------------------------------------
# Installation / CMake Package Config
# ---------------------------------------------------------------------------
if(KITFS_INSTALL)
    set(KITFS_EXPORT_TARGETS kitfs)
    if(KITFS_BUILD_UI)
        list(APPEND KITFS_EXPORT_TARGETS kitfs-ui)
    endif()

    set(kitfs_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/KitFS")
    install(TARGETS ${KITFS_EXPORT_TARGETS} EXPORT KitFSTargets)
    install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    install(EXPORT KitFSTargets NAMESPACE KitFS:: DESTINATION "${kitfs_package_dir}")

    configure_package_config_file(
        cmake/KitFSConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/KitFSConfig.cmake"
        INSTALL_DESTINATION "${kitfs_package_dir}"
    )
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/KitFSConfigVersion.cmake"
        COMPATIBILITY SameMinorVersion
    )
    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/KitFSConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/KitFSConfigVersion.cmake"
        DESTINATION "${kitfs_package_dir}"
    )
endif()
