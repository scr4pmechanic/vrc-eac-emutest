message(STATUS "Configuring trimmed static OpenSSL...")

include(FetchContent)

# Pinned to the 3.x line: OpenSSL 4.x uses its own CMake build which bypasses Configure.
set(EOSEMULATOR_OPENSSL_VERSION "3.5.1" CACHE STRING "OpenSSL version to build")
set(_openssl_url
    "https://github.com/openssl/openssl/releases/download/openssl-${EOSEMULATOR_OPENSSL_VERSION}/openssl-${EOSEMULATOR_OPENSSL_VERSION}.tar.gz")
set(_openssl_hash "529043b15cffa5f36077a4d0af83f3de399807181d607441d734196d889b641f")

# Short paths outside _deps to stay well clear of Windows MAX_PATH
set(_openssl_src "${CMAKE_BINARY_DIR}/openssl-src")
set(_openssl_subbuild "${CMAKE_BINARY_DIR}/_deps/openssl_source-subbuild")
set(_openssl_install "${CMAKE_BINARY_DIR}/openssl-install")
set(_openssl_crypto "${_openssl_install}/lib/libcrypto.lib")
set(_openssl_ssl "${_openssl_install}/lib/libssl.lib")

# Ensure include directory exists at configure time so INTERFACE_INCLUDE_DIRECTORIES
# passes CMake validation before ExternalProject_Add executes.
file(MAKE_DIRECTORY "${_openssl_install}/include")

# ---- Perl -------------------------------------------------------------------
option(EOSEMULATOR_DOWNLOAD_PERL "Download portable Perl when none is found" ON)
set(_portable_perl "${CMAKE_BINARY_DIR}/perl-portable/perl/bin/perl.exe")

if(NOT EOSEMULATOR_PERL)
    foreach(_candidate "C:/Strawberry/perl/bin/perl.exe"
                       "$ENV{ProgramW6432}/Strawberry/perl/bin/perl.exe"
                       "$ENV{ProgramFiles}/Strawberry/perl/bin/perl.exe")
        if(EXISTS "${_candidate}")
            set(EOSEMULATOR_PERL "${_candidate}")
            break()
        endif()
    endforeach()
endif()

if(NOT EOSEMULATOR_PERL)
    find_program(_path_perl NAMES perl.exe perl)
    if(_path_perl AND NOT _path_perl MATCHES "[/\\](msys64|msys32|cygwin64|cygwin)[/\\]")
        set(EOSEMULATOR_PERL "${_path_perl}")
    endif()
endif()

if(NOT EOSEMULATOR_PERL AND EOSEMULATOR_DOWNLOAD_PERL)
    set(_perl_url
        "https://github.com/StrawberryPerl/Perl-Dist-Strawberry/releases/download/SP_5380_5361/strawberry-perl-5.38.0.1-64bit-portable.zip")
    set(_perl_zip "${CMAKE_BINARY_DIR}/perl-portable.zip")

    if(NOT EXISTS "${_portable_perl}")
        message(STATUS "No usable Perl found, downloading portable Strawberry Perl...")
        file(DOWNLOAD "${_perl_url}" "${_perl_zip}" SHOW_PROGRESS TLS_VERIFY ON STATUS _download_status)
        list(GET _download_status 0 _download_code)
        if(NOT _download_code EQUAL 0)
            list(GET _download_status 1 _download_message)
            message(FATAL_ERROR "Portable Perl could not be downloaded: ${_download_message}")
        endif()
        file(ARCHIVE_EXTRACT INPUT "${_perl_zip}" DESTINATION "${CMAKE_BINARY_DIR}/perl-portable")
    endif()

    if(EXISTS "${_portable_perl}")
        set(EOSEMULATOR_PERL "${_portable_perl}")
    endif()
endif()

if(NOT EOSEMULATOR_PERL)
    find_program(_msys_perl NAMES perl.exe perl)
    if(_msys_perl)
        set(EOSEMULATOR_PERL "${_msys_perl}")
        message(WARNING "${_msys_perl} is an MSYS2/Cygwin perl; it usually works but is the least reliable option.")
    endif()
endif()

if(NOT EOSEMULATOR_PERL)
    message(FATAL_ERROR
        "No Perl could be found or downloaded.\n"
        "Set one explicitly with -DEOSEMULATOR_PERL=<path to perl.exe>, or build your own "
        "static OpenSSL and configure with -DEOSEMULATOR_BUNDLE_OPENSSL=OFF")
endif()

execute_process(
    COMMAND "${EOSEMULATOR_PERL}" -e "print $]"
    RESULT_VARIABLE _perl_result
    OUTPUT_VARIABLE _perl_version
    ERROR_VARIABLE _perl_error
    TIMEOUT 30)

if(NOT _perl_result EQUAL 0)
    message(FATAL_ERROR
        "perl at ${EOSEMULATOR_PERL} could not be executed (result ${_perl_result}).\n"
        "${_perl_error}\n"
        "Set a working one with -DEOSEMULATOR_PERL=<path to perl.exe>")
endif()

message(STATUS "Using perl ${_perl_version} at ${EOSEMULATOR_PERL}")

# ---- MSVC environment -------------------------------------------------------
set(_vcvars "${EOSEMULATOR_VCVARS}")

if(NOT _vcvars AND MSVC AND CMAKE_CXX_COMPILER)
    get_filename_component(_toolset "${CMAKE_CXX_COMPILER}" DIRECTORY) # .../bin/Hostx64/x64
    get_filename_component(_toolset "${_toolset}" DIRECTORY)            # .../bin/Hostx64
    get_filename_component(_toolset "${_toolset}" DIRECTORY)            # .../bin
    get_filename_component(_toolset "${_toolset}" DIRECTORY)            # .../MSVC/<version>
    get_filename_component(_toolset "${_toolset}" DIRECTORY)            # .../MSVC
    get_filename_component(_toolset "${_toolset}" DIRECTORY)            # .../Tools
    get_filename_component(_vc_dir "${_toolset}" DIRECTORY)             # .../VC

    if(EXISTS "${_vc_dir}/Auxiliary/Build/vcvars64.bat")
        set(_vcvars "${_vc_dir}/Auxiliary/Build/vcvars64.bat")
    endif()
endif()

if(NOT _vcvars AND EXISTS "$ENV{VSINSTALLDIR}/VC/Auxiliary/Build/vcvars64.bat")
    set(_vcvars "$ENV{VSINSTALLDIR}/VC/Auxiliary/Build/vcvars64.bat")
endif()

if(NOT _vcvars)
    foreach(_vswhere
            "C:/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe"
            "$ENV{ProgramW6432}/Microsoft Visual Studio/Installer/vswhere.exe")
        if(EXISTS "${_vswhere}")
            execute_process(
                COMMAND "${_vswhere}" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64
                        -property installationPath
                OUTPUT_VARIABLE _vs_path
                OUTPUT_STRIP_TRAILING_WHITESPACE
                RESULT_VARIABLE _vswhere_result)
            if(NOT _vswhere_result AND _vs_path AND EXISTS "${_vs_path}/VC/Auxiliary/Build/vcvars64.bat")
                set(_vcvars "${_vs_path}/VC/Auxiliary/Build/vcvars64.bat")
                break()
            endif()
        endif()
    endforeach()
endif()

if(NOT _vcvars)
    message(FATAL_ERROR
        "vcvars64.bat could not be located.\n"
        "  compiler: ${CMAKE_CXX_COMPILER}\n"
        "Set it by hand with -DEOSEMULATOR_VCVARS=<path to vcvars64.bat>.")
endif()

message(STATUS "Building OpenSSL with the toolchain from ${_vcvars}")

# ---- Fetch OpenSSL source ---------------------------------------------------
if(EXISTS "${_openssl_src}" AND NOT EXISTS "${_openssl_src}/Configure")
    message(STATUS "Clearing stale OpenSSL source tree at ${_openssl_src}")
    file(CHMOD_RECURSE "${_openssl_src}" PERMISSIONS
        OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
    file(REMOVE_RECURSE "${_openssl_src}" "${_openssl_subbuild}")
endif()

FetchContent_Declare(
    openssl_source
    URL "${_openssl_url}"
    URL_HASH "SHA256=${_openssl_hash}"
    SOURCE_DIR "${_openssl_src}"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(openssl_source)

if(NOT EXISTS "${openssl_source_SOURCE_DIR}/Configure")
    message(FATAL_ERROR
        "${openssl_source_SOURCE_DIR} does not look like an OpenSSL source tree (no Configure).")
endif()

# ---- Parallel Build Helper (jom / Ninja / Multi-core cl.exe) ----------------
# Standard nmake is strictly single-threaded, which makes OpenSSL take 5-10+ minutes.
# 1. Prefer jom if installed (or auto-download it) for true parallel Makefile execution.
# 2. Fall back to injecting /MP into CL environment variable so MSVC compiles multiple files per batch.
option(EOSEMULATOR_DOWNLOAD_JOM "Download jom for parallel OpenSSL builds on Windows" ON)
find_program(EOSEMULATOR_JOM NAMES jom jom.exe
    HINTS "${CMAKE_BINARY_DIR}/jom" "C:/Qt/Tools/QtCreator/bin/jom" "C:/Qt/Tools/QtCreator/bin")

if(NOT EOSEMULATOR_JOM AND EOSEMULATOR_DOWNLOAD_JOM)
    set(_jom_dir "${CMAKE_BINARY_DIR}/jom")
    set(_jom_exe "${_jom_dir}/jom.exe")
    if(NOT EXISTS "${_jom_exe}")
        set(_jom_zip "${CMAKE_BINARY_DIR}/jom.zip")
        message(STATUS "Downloading jom for parallel OpenSSL compilation...")
        file(DOWNLOAD "https://download.qt.io/official_releases/jom/jom_1_1_4.zip" "${_jom_zip}"
             TLS_VERIFY ON STATUS _jom_dl_status)
        list(GET _jom_dl_status 0 _jom_dl_code)
        if(_jom_dl_code EQUAL 0)
            file(ARCHIVE_EXTRACT INPUT "${_jom_zip}" DESTINATION "${_jom_dir}")
        endif()
    endif()
    if(EXISTS "${_jom_exe}")
        set(EOSEMULATOR_JOM "${_jom_exe}")
    endif()
endif()

function(_openssl_write_step name body)
    set(path "${CMAKE_BINARY_DIR}/openssl-${name}.bat")
    file(WRITE "${path}"
        "@echo off\r\n"
        "setlocal\r\n"
        "call \"${_vcvars}\" >nul || (echo [openssl] vcvars64 failed & exit /b 1)\r\n"
        "cd /d \"${openssl_source_SOURCE_DIR}\" || (echo [openssl] cd failed & exit /b 1)\r\n"
        "set \"CL=/FS /MP %CL%\"\r\n"
        "${body}\r\n"
        "set _openssl_rc=%ERRORLEVEL%\r\n"
        "exit /b %_openssl_rc%\r\n")
    set(_step_${name} "${path}" PARENT_SCOPE)
endfunction()

_openssl_write_step(configure "\"${EOSEMULATOR_PERL}\" %*")

if(EOSEMULATOR_JOM)
    message(STATUS "Using jom at ${EOSEMULATOR_JOM} for parallel OpenSSL build")
    _openssl_write_step(build "\"${EOSEMULATOR_JOM}\" /nologo build_libs")
else()
    message(STATUS "jom unavailable; falling back to nmake with CL=/MP")
    _openssl_write_step(build "nmake /nologo build_libs")
endif()

# install_dev copies headers and static libs without generating HTML manpages/docs
_openssl_write_step(install "nmake /nologo install_dev")

# ---- Configure OpenSSL (Aggressively Trimmed) -------------------------------
# Disables unused algorithms (SM2, SM3, SM4, SLH-DSA, ML-DSA, ML-KEM, Whirlpool,
# Camellia, SEED, ARIA, Blowfish, CAST, DES, RC2, RC4, MD2, MD4, RMD160, TS, CMS,
# OCSP, CT, SRP, GOST, etc.) to cut OpenSSL build time by ~50-60%.
set(_configure_args
    Configure VC-WIN64A
    no-shared no-tests no-apps no-docs no-asm no-makedepend
    "--prefix=${_openssl_install}" --libdir=lib
    no-legacy no-engine no-dso no-comp no-ssl3 no-weak-ssl-ciphers no-autoload-config
    no-ec2m no-srp no-unit-test no-idea no-mdc2 no-rc5 no-capieng
    no-sm2 no-sm3 no-sm4 no-whirlpool no-camellia no-seed no-aria
    no-bf no-cast no-des no-rc2 no-rc4 no-md2 no-md4 no-rmd160
    no-cms no-ts no-ocsp no-ct no-gost no-psk no-nextprotoneg
    no-ml-dsa no-ml-kem no-slh-dsa)

# Only re-run Configure if Makefile doesn't exist yet or CMakeLists.txt changed
if(NOT EXISTS "${openssl_source_SOURCE_DIR}/Makefile"
   OR "${CMAKE_CURRENT_LIST_FILE}" IS_NEWER_THAN "${openssl_source_SOURCE_DIR}/Makefile")
    set(_configure_attempt 0)
    while(TRUE)
        math(EXPR _configure_attempt "${_configure_attempt} + 1")

        execute_process(
            COMMAND cmd /c "${_step_configure}" ${_configure_args}
            RESULT_VARIABLE _configure_result
            OUTPUT_VARIABLE _configure_out
            ERROR_VARIABLE _configure_err)

        if(_configure_result EQUAL 0)
            break()
        endif()

        if("${_configure_out}${_configure_err}" MATCHES "Unsupported options: ([^\r\n]+)"
           AND _configure_attempt LESS 12)
            string(STRIP "${CMAKE_MATCH_1}" _unsupported)
            separate_arguments(_unsupported_list UNIX_COMMAND "${_unsupported}")
            message(STATUS "OpenSSL rejected ${_unsupported_list}, retrying without them")
            foreach(_rejected IN LISTS _unsupported_list)
                list(REMOVE_ITEM _configure_args "${_rejected}")
            endforeach()
            continue()
        endif()

        message(FATAL_ERROR
            "OpenSSL Configure failed (${_configure_result}).\n"
            "--- stdout ---\n${_configure_out}\n--- stderr ---\n${_configure_err}")
    endwhile()
    message(STATUS "OpenSSL configured with: ${_configure_args}")
else()
    message(STATUS "OpenSSL Makefile already up-to-date; skipping Configure")
endif()

include(ExternalProject)
ExternalProject_Add(openssl_build
    SOURCE_DIR "${openssl_source_SOURCE_DIR}"
    CONFIGURE_COMMAND ""
    BUILD_COMMAND cmd /c "${_step_build}"
    INSTALL_COMMAND cmd /c "${_step_install}"
    BUILD_IN_SOURCE TRUE
    BUILD_BYPRODUCTS "${_openssl_crypto}" "${_openssl_ssl}"
    INSTALL_DIR "${_openssl_install}"
    UPDATE_DISCONNECTED TRUE
    USES_TERMINAL_BUILD TRUE
    USES_TERMINAL_INSTALL TRUE
    LOG_CONFIGURE TRUE
    LOG_CONFIGURE ON
    LOG_BUILD ON
    LOG_INSTALL ON
    LOG_OUTPUT_ON_FAILURE ON)

# ---- Imported Targets -------------------------------------------------------
add_library(OpenSSL::Crypto STATIC IMPORTED GLOBAL)
set_target_properties(OpenSSL::Crypto PROPERTIES
    IMPORTED_LOCATION "${_openssl_crypto}"
    INTERFACE_INCLUDE_DIRECTORIES "${_openssl_install}/include")
add_dependencies(OpenSSL::Crypto openssl_build)

add_library(OpenSSL::SSL STATIC IMPORTED GLOBAL)
set_target_properties(OpenSSL::SSL PROPERTIES
    IMPORTED_LOCATION "${_openssl_ssl}"
    INTERFACE_INCLUDE_DIRECTORIES "${_openssl_install}/include"
    INTERFACE_LINK_LIBRARIES OpenSSL::Crypto)
add_dependencies(OpenSSL::SSL openssl_build)

add_library(eosemulator_openssl INTERFACE)
target_link_libraries(eosemulator_openssl INTERFACE
    OpenSSL::SSL OpenSSL::Crypto
    ws2_32 crypt32 advapi32 user32 gdi32 bcrypt)
add_dependencies(eosemulator_openssl openssl_build)
