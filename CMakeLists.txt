cmake_minimum_required(VERSION 3.24)
project(kitfs VERSION 0.2.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(FetchContent)

option(KITFS_BUILD_UI "Build the Kit2D file browser (KitFS::ui)" ${PROJECT_IS_TOP_LEVEL})
option(KITFS_BUILD_DEMO "Build the Kit2D browser demo" ${PROJECT_IS_TOP_LEVEL})
option(KITFS_BUILD_TESTS "Build the KitFS test suite" ${PROJECT_IS_TOP_LEVEL})
option(KITFS_INSTALL "Generate KitFS install rules" ${PROJECT_IS_TOP_LEVEL})
option(KITFS_ENABLE_CURL "Enable WebDAV, FTP/FTPS, and SMB fallback via libcurl" ON)
option(KITFS_FETCH_CURL "Build libcurl with Mbed TLS when no target libcurl is installed" ${ANDROID})
option(KITFS_ENABLE_LIBSMB2 "Enable full SMB2/SMB3 support via libsmb2 if available" ON)
option(KITFS_FETCH_LIBSMB2 "Fetch libsmb2 via FetchContent if not installed on the system" OFF)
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
    if(TARGET CURL::libcurl)
        set(CURL_FOUND TRUE)
    elseif(KITFS_FETCH_CURL OR ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "tvOS")
        find_package(CURL QUIET)
    else()
        find_package(CURL REQUIRED)
    endif()
    if(NOT CURL_FOUND AND KITFS_FETCH_CURL)
        enable_language(C)
        include(cmake/KitFSCurl.cmake)
        kitfs_build_curl()
        set(CURL_FOUND TRUE)
    endif()
    if(CURL_FOUND)
        set(KITFS_HAS_CURL 1)
    else()
        message(WARNING "KitFS: no target libcurl, omitting WebDAV and FTP. Set KITFS_FETCH_CURL=ON to build it.")
    endif()
endif()

set(KITFS_HAS_LIBSMB2 0)
set(KITFS_BUNDLED_SMB2 OFF)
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
            set(KITFS_BUNDLED_SMB2 ON)
            set(KITFS_LIBSMB2_TARGET smb2)
            # Upstream's standalone install uses absolute paths. Only export the
            # private archive needed to link a static KitFS installation.
            set_property(DIRECTORY "${libsmb2_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
            if(KITFS_INSTALL)
                get_target_property(_smb2_includes smb2 INTERFACE_INCLUDE_DIRECTORIES)
                set_property(TARGET smb2 PROPERTY INTERFACE_INCLUDE_DIRECTORIES
                    "$<BUILD_INTERFACE:${_smb2_includes}>")
            endif()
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
    src/core/archive/ZipReader.cpp
    src/core/archive/RarReader.cpp
    src/core/archive/CompressedRar.cpp
    src/core/archive/ZipWriter.cpp
    src/core/Credentials.cpp
    src/core/Discovery.cpp
    src/core/discovery/ServiceRecords.cpp
    src/core/discovery/Multicast.cpp
    src/core/discovery/LocalNetwork.cpp
    src/core/Encoding.cpp
    src/core/Favourites.cpp
    src/core/Resource.cpp
    src/core/FileSystem.cpp
    src/core/FileOperations.cpp
    src/core/Transfers.cpp
    src/core/Materialize.cpp
    src/core/RecycleBin.cpp
    src/backends/LocalBackend.cpp
)

if(KITFS_HAS_LIBSMB2)
    list(APPEND KITFS_CORE_SOURCES src/backends/SmbBackend.cpp)
else()
    list(APPEND KITFS_CORE_SOURCES src/backends/SmbFallback.cpp)
endif()

if(KITFS_HAS_CURL)
    list(APPEND KITFS_CORE_SOURCES
        src/backends/CurlSupport.cpp
        src/backends/WebDavBackend.cpp
        src/backends/WebDavListing.cpp
        src/backends/WebDavStream.cpp
        src/backends/FtpBackend.cpp
        src/backends/FtpListing.cpp
    )
endif()

add_library(kitfs ${KITFS_CORE_SOURCES})
add_library(KitFS::core ALIAS kitfs)
add_library(KitFS::kitfs ALIAS kitfs)

target_compile_features(kitfs PUBLIC cxx_std_20)
set_target_properties(kitfs PROPERTIES
    CXX_EXTENSIONS OFF
    EXPORT_NAME core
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
set(KITFS_NATIVE_RECYCLE_BIN 0)
set(KITFS_HAS_GIO 0)
if(APPLE AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    enable_language(OBJCXX)
    target_sources(kitfs PRIVATE src/platform/MacRecycleBin.mm)
    set_source_files_properties(src/platform/MacRecycleBin.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    set_property(TARGET kitfs PROPERTY OBJCXX_STANDARD 20)
    target_link_libraries(kitfs PRIVATE "-framework Foundation")
    set(KITFS_NATIVE_RECYCLE_BIN 1)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(GIO QUIET IMPORTED_TARGET gio-2.0)
        if(GIO_FOUND)
            target_sources(kitfs PRIVATE src/platform/GioRecycleBin.cpp)
            target_link_libraries(kitfs PRIVATE PkgConfig::GIO)
            set(KITFS_NATIVE_RECYCLE_BIN 1)
            set(KITFS_HAS_GIO 1)
        endif()
    endif()
endif()
target_compile_definitions(kitfs PRIVATE KITFS_NATIVE_RECYCLE_BIN=${KITFS_NATIVE_RECYCLE_BIN})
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
    include(cmake/KitFSBrowser.cmake)

    add_library(kitfs-ui
        src/ui/UiAtlas.cpp
        src/ui/BrowserController.cpp
        src/ui/BrowserOptions.cpp
        src/ui/BrowserActions.cpp
        src/ui/BrowserView.cpp
        src/ui/BrowserStage.cpp
        src/ui/controller/ActionPolicy.cpp
        src/ui/controller/Archives.cpp
        src/ui/controller/ContextMenu.cpp
        src/ui/controller/Credentials.cpp
        src/ui/controller/Directory.cpp
        src/ui/controller/Jobs.cpp
        src/ui/controller/Navigation.cpp
        src/ui/controller/Selection.cpp
        src/ui/controller/RecycleBin.cpp
        src/ui/controller/Removal.cpp
        src/ui/controller/Sources.cpp
        src/ui/controller/Transfers.cpp
        src/ui/view/Actions.cpp
        src/ui/view/Dialogs.cpp
        src/ui/view/DeleteConfirmation.cpp
        src/ui/view/FileList.cpp
        src/ui/view/FrameInput.cpp
        src/ui/view/HeaderFooter.cpp
        src/ui/view/HitTesting.cpp
        src/ui/view/Input.cpp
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
    target_link_libraries(kitfs-ui PUBLIC KitFS::core Kit2D::scene)
    if(APPLE)
        target_link_libraries(kitfs-ui PRIVATE "-framework CoreText" "-framework CoreGraphics" "-framework CoreFoundation")
    endif()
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
# Standalone demo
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
        target_link_libraries(${target} PRIVATE KitFS::core)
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
        add_executable(kitfs-ui-tests
            tests/Kit2dUiTests.cpp
            tests/BrowserActionTests.cpp
            tests/BrowserArchiveTests.cpp
            tests/BrowserAuthTests.cpp
            tests/BrowserListingTests.cpp
            tests/BrowserRecycleBinTests.cpp
        )
        target_compile_features(kitfs-ui-tests PRIVATE cxx_std_20)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(kitfs-ui-tests PRIVATE -Wall -Wextra)
        endif()
        target_link_libraries(kitfs-ui-tests PRIVATE KitFS::ui)
        if(NOT TARGET Kit2D::game-runtime)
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
    set(kitfs_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/KitFS")
    if(KITFS_BUNDLED_SMB2)
        install(TARGETS smb2 EXPORT KitFSCoreTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
        install(FILES "${libsmb2_SOURCE_DIR}/COPYING" "${libsmb2_SOURCE_DIR}/LICENCE-LGPL-2.1.txt"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/kitfs/libsmb2")
    endif()
    install(TARGETS kitfs EXPORT KitFSCoreTargets)
    install(FILES LICENSE DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/kitfs")
    install(EXPORT KitFSCoreTargets NAMESPACE KitFS:: DESTINATION "${kitfs_package_dir}")
    install(DIRECTORY include/kitfs DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" PATTERN "ui" EXCLUDE)
    if(KITFS_BUILD_UI)
        install(TARGETS kitfs-ui EXPORT KitFSBrowserTargets)
        install(EXPORT KitFSBrowserTargets NAMESPACE KitFS:: DESTINATION "${kitfs_package_dir}")
        install(DIRECTORY include/kitfs/ui DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/kitfs")
        install(DIRECTORY assets/kitfs DESTINATION "${CMAKE_INSTALL_DATADIR}")
    endif()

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
