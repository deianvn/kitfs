include(FetchContent)

function(kitfs_build_curl)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0126 NEW)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_STATIC_LIBS ON)
    set(BUILD_TESTING OFF)
    set(ENABLE_TESTING OFF)
    set(ENABLE_PROGRAMS OFF)
    set(MBEDTLS_FATAL_WARNINGS OFF)
    if(KITFS_INSTALL)
        set(DISABLE_PACKAGE_CONFIG_AND_INSTALL OFF)
    else()
        set(DISABLE_PACKAGE_CONFIG_AND_INSTALL ON)
        set(CURL_DISABLE_INSTALL ON)
    endif()
    FetchContent_Declare(kitfs_mbedtls
        GIT_REPOSITORY https://github.com/Mbed-TLS/mbedtls.git
        GIT_TAG mbedtls-3.6.8
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(kitfs_mbedtls)

    set(MBEDTLS_INCLUDE_DIR "${kitfs_mbedtls_SOURCE_DIR}/include")
    set(MBEDTLS_LIBRARY mbedtls)
    set(MBEDX509_LIBRARY mbedx509)
    set(MBEDCRYPTO_LIBRARY mbedcrypto)
    set(BUILD_CURL_EXE OFF)
    set(BUILD_LIBCURL_DOCS OFF)
    set(BUILD_MISC_DOCS OFF)
    set(ENABLE_CURL_MANUAL OFF)
    set(CURL_USE_MBEDTLS ON)
    set(CURL_USE_OPENSSL OFF)
    set(CURL_USE_LIBPSL OFF)
    set(CURL_USE_LIBSSH2 OFF)
    set(CURL_USE_PKGCONFIG OFF)
    set(CURL_ZLIB OFF)
    set(CURL_BROTLI OFF)
    set(CURL_ZSTD OFF)
    set(CURL_DISABLE_LDAP ON)
    set(CURL_DISABLE_LDAPS ON)
    set(USE_NGHTTP2 OFF)
    if(ANDROID)
        set(CURL_CA_BUNDLE "none")
        set(CURL_CA_PATH "/system/etc/security/cacerts")
    endif()
    FetchContent_Declare(kitfs_curl
        GIT_REPOSITORY https://github.com/curl/curl.git
        GIT_TAG curl-8_24_0
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(kitfs_curl)
    if(KITFS_INSTALL)
        install(FILES "${kitfs_curl_SOURCE_DIR}/COPYING"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/kitfs/curl")
        install(FILES "${kitfs_mbedtls_SOURCE_DIR}/LICENSE"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/kitfs/mbedtls")
    endif()
endfunction()
