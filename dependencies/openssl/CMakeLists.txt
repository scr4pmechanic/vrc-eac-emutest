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
    if(_path_perl AND NOT _path_perl MATCHES "[/\\\\](msys64|msys32|cygwin64|cygwin)[/\\\\]")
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

# libhv runs find_package(OpenSSL) at configure time, when nothing has been built yet, so
# the lookup validates against a directory that is still empty and resolves nothing. Stage
# the public headers into the install prefix now: it costs one directory copy, it lets the
# lookup succeed, and the build install step overwrites them with the same files later.
file(COPY "${openssl_source_SOURCE_DIR}/include/openssl" DESTINATION "${_openssl_install}/include")

# ---- Parallel Build Helper (jom / Ninja / Multi-core cl.exe) ----------------
option(EOSEMULATOR_DOWNLOAD_JOM "Download jom for parallel OpenSSL builds on Windows" ON)
find_program(EOSEMULATOR_JOM NAMES jom jom.exe
    HINTS "${CMAKE_BINARY_DIR}/jom" "C:/Qt/Tools/QtCreator/bin/jom" "C:/Qt/Tools/QtCreator/bin")

if(NOT EOSEMULATOR_JOM AND EOSEMULATOR_DOWNLOAD_JOM)
    set(_jom_dir "${CMAKE_BINARY_DIR}/jom")
    set(_jom_exe "${_jom_dir}/jom.exe")
    set(_jom_hash "d533c1ef49214229681e90196ed2094691e8c4a0a0bef0b2c901debcb562682b")

    if(NOT EXISTS "${_jom_exe}")
        set(_jom_zip "${CMAKE_BINARY_DIR}/jom.zip")

        # download.qt.io alone is a single host with no retry: previously a transient
        # failure there (DNS hiccup, a slow/blocked connection, anything short of a
        # correctable HTTP error) left jom "unavailable" with no indication why, since the
        # old code checked only the status code and said nothing on failure. Try a couple
        # of independent mirrors with a short timeout each, and report the real reason
        # whenever every one of them fails so the next log explains it instead of just
        # falling back silently.
        set(_jom_mirrors
            "https://download.qt.io/official_releases/jom/jom_1_1_4.zip"
            "https://mirror.accum.se/mirror/qt.io/qtproject/official_releases/jom/jom_1_1_4.zip"
            "https://www.nic.funet.fi/pub/mirrors/download.qt-project.org/official_releases/jom/jom_1_1_4.zip")

        set(_jom_dl_ok FALSE)
        foreach(_mirror IN LISTS _jom_mirrors)
            message(STATUS "Downloading jom for parallel OpenSSL compilation (${_mirror})...")
            file(DOWNLOAD "${_mirror}" "${_jom_zip}"
                 TLS_VERIFY ON
                 TIMEOUT 30
                 EXPECTED_HASH "SHA256=${_jom_hash}"
                 STATUS _jom_dl_status)
            list(GET _jom_dl_status 0 _jom_dl_code)
            if(_jom_dl_code EQUAL 0)
                set(_jom_dl_ok TRUE)
                break()
            endif()

            list(GET _jom_dl_status 1 _jom_dl_message)
            message(STATUS "jom download from ${_mirror} failed: ${_jom_dl_message}")
            file(REMOVE "${_jom_zip}")
        endforeach()

        if(_jom_dl_ok)
            file(ARCHIVE_EXTRACT INPUT "${_jom_zip}" DESTINATION "${_jom_dir}")
        else()
            message(WARNING
                "Could not download jom from any mirror; building OpenSSL with nmake "
                "/MP instead (slower, not fatal). Set -DEOSEMULATOR_DOWNLOAD_JOM=OFF to "
                "silence this, or -DEOSEMULATOR_JOM=<path to jom.exe> to use one already "
                "installed (e.g. the copy bundled with Qt Creator).")
        endif()
    endif()

    if(EXISTS "${_jom_exe}")
        set(EOSEMULATOR_JOM "${_jom_exe}")
    endif()
endif()

# ---- Dead-code granularity --------------------------------------------------
# /Gy puts every function in its own COMDAT and /Gw does the same for data, which is what
# lets the final /OPT:REF discard the libcrypto/libssl code nothing calls. Without them the
# linker can only drop whole objects, so one referenced symbol keeps an entire file alive.
#
# /Zc:inline drops unreferenced COMDATs at compile time instead, which keeps the archive
# smaller and shortens the link.
set(_openssl_cl_extra "/Gy /Gw /Zc:inline /GS-")

# /GL goes further: the linker sees IL for the whole archive and eliminates across objects
# rather than within them. Costs link time and is occasionally fussy, so it is a switch.
option(EOSEMULATOR_OPENSSL_LTCG "Compile OpenSSL with /GL for whole-program elimination" ON)
if(EOSEMULATOR_OPENSSL_LTCG)
    list(APPEND _openssl_cl_extra /GL)
endif()

# /Z7 puts a full debug stream in every .obj. With /GL the IL is stored beside it and both
# end up in the archive, so leaving it out is most of the intermediate size and link time.
if(EOSEMULATOR_DEBUG_INFO)
    list(APPEND _openssl_cl_extra /Z7)
endif()

# Optimise for size. /O2 inlines aggressively and the inlined copies are the bulk of the
# code; /O1 mostly stops. A single localhost handshake does not need /O2's throughput.
option(EOSEMULATOR_OPENSSL_SIZE "Compile OpenSSL with /O1 instead of the default /O2" ON)
if(EOSEMULATOR_OPENSSL_SIZE)
    list(APPEND _openssl_cl_extra /O1)
endif()

# The C fallbacks are the big table-driven ones (AES T-tables, ChaCha, SHA-512). This swaps
# them for loop-based code: meaningful libcrypto size, modest speed cost.
option(EOSEMULATOR_OPENSSL_SMALL "Favour libcrypto size over speed" ON)
if(EOSEMULATOR_OPENSSL_SMALL)
    list(APPEND _openssl_cl_extra /DOPENSSL_SMALL_FOOTPRINTS)
endif()

function(_openssl_write_step name body)
    set(path "${CMAKE_BINARY_DIR}/openssl-${name}.bat")
    file(WRITE "${path}"
        "@echo off\r\n"
        "setlocal\r\n"
        "call \"${_vcvars}\" >nul || (echo [openssl] vcvars64 failed & exit /b 1)\r\n"
        "cd /d \"${openssl_source_SOURCE_DIR}\" || (echo [openssl] cd failed & exit /b 1)\r\n"
        "set \"CL=/FS /MP ${_openssl_cl_extra} %CL%\"\r\n"
        "${body}\r\n"
        "set _openssl_rc=%ERRORLEVEL%\r\n"
        "exit /b %_openssl_rc%\r\n")
    set(_step_${name} "${path}" PARENT_SCOPE)
endfunction()

_openssl_write_step(configure "\"${EOSEMULATOR_PERL}\" %*")
# `nmake clean` on a Makefile that does not exist yet is expected to fail; the caller
# ignores the status.
_openssl_write_step(clean "if exist Makefile (nmake /nologo clean)")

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
# The transport is TLS over TCP for a local WebSocket listener. Everything below that is
# not on that path is compiled out entirely rather than linked and discarded:
#
#   no-quic no-dtls no-dgram no-srtp   no QUIC/H3 stack, no datagram TLS, no SRTP profile
#   no-engine no-dso no-module no-hw   no provider/ENGINE/DSO loading, no hw-accelerator API
#   no-async no-ssl-trace              no ASYNC job machinery, no trace text
#   no-dsa no-dh no-psk no-srp         no key exchange families the client cannot offer
#   no-err no-filenames                no error string table, no source file names in errors
#   no-legacy no-comp no-ssl3          no legacy provider, no compression, no SSLv3
#   no-weak-ssl-ciphers no-autoload-config no-multiblock
#   no-sm2 no-sm3 no-sm4 no-whirlpool no-camellia no-seed no-aria no-blake2
#   no-bf no-cast no-des no-rc2 no-rc4 no-md2 no-md4 no-rmd160 no-idea no-mdc2 no-rc5
#   no-cms no-ts no-ocsp no-ct no-gost no-nextprotoneg no-ec2m no-capieng
#   no-ml-dsa no-ml-kem no-slh-dsa     no post-quantum algorithms
#   no-stdio                           no BIO over FILE*: every BIO in use is in memory
#   no-cmp no-http                     no CMP protocol, no HTTP client for CRL/OCSP
#   no-ui no-ui-console                no prompt/UI layer; nothing here takes a passphrase
#   no-ssl3-method no-tls1-method      no per-version accessors; only TLS_method is called
#     no-tls1_1-method no-tls1_2-method
#   no-fips no-afalgeng                no FIPS provider, no AF_ALG engine
#
# Verified against 3.5.1: `no-md5` and `no-tls1_3-method` are not accepted, everything else
# above is. MD5 therefore stays compiled in and is reachable from the TLS 1.2 PRF, which is
# fine since nothing here negotiates below 1.3 anyway.
#
# asm is deliberately OFF, which is counter-intuitive for a speed target but right for a
# size one. Two reasons: the C fallbacks are compiled regardless (they serve CPUs without
# AES-NI), so asm means carrying both implementations; and MASM objects carry no COMDATs,
# so /Gy cannot give /OPT:REF anything to work with and one referenced symbol links the
# whole perlasm blob.
#
# no-err and no-dh are the only ones with a behavioural cost: errors become numeric codes
# rather than strings, and a client that only offers finite-field DHE cannot negotiate.
# no-stdio additionally requires the libhv patch in dependencies/libhv, which removes its
# four file-based SSL_CTX loaders.
option(EOSEMULATOR_OPENSSL_MINIMAL
    "Also drop error strings, deprecated 1.x shims and TLS 1.0/1.1" ON)

# Drops RSA entirely. ECDSA P-256 is the only certificate path left, so the RSA-2048
# fallback in self_signed_cert.cpp compiles out too (it is guarded on OPENSSL_NO_RSA).
option(EOSEMULATOR_OPENSSL_EC_ONLY "Drop RSA; ECDSA P-256 only" OFF)

set(_configure_args
    Configure VC-WIN64A
    no-shared no-tests no-apps no-docs no-asm no-makedepend no-unit-test
    "--prefix=${_openssl_install}" --libdir=lib
    no-legacy no-engine no-dso no-module no-hw no-comp no-ssl3 no-weak-ssl-ciphers
    no-autoload-config
    no-quic no-dtls no-dgram no-srtp no-ssl-trace no-async no-ui no-ui-console
    no-err no-filenames no-multiblock no-stdio
    no-dsa no-dh no-psk no-srp no-nextprotoneg no-capieng no-ec2m
    no-sm2 no-sm3 no-sm4 no-whirlpool no-camellia no-seed no-aria no-blake2
    no-bf no-cast no-des no-rc2 no-rc4 no-md2 no-md4 no-rmd160 no-idea no-mdc2 no-rc5
    no-cms no-ts no-ocsp no-ct no-gost
    no-cmp no-http
    no-ssl3-method no-tls1-method no-tls1_1-method no-tls1_2-method
    no-fips no-afalgeng
    no-ml-dsa no-ml-kem no-slh-dsa)

if(EOSEMULATOR_OPENSSL_MINIMAL)
    list(APPEND _configure_args no-deprecated no-tls1 no-tls1_1)
endif()

if(EOSEMULATOR_OPENSSL_EC_ONLY)
    list(APPEND _configure_args no-rsa)
endif()

# /W0 /WX- from the top-level file, so OpenSSL's own warnings stay out of the build log.
if(EOSEMULATOR_OPENSSL_EXTRA_CFLAGS)
    separate_arguments(_openssl_extra_args UNIX_COMMAND "${EOSEMULATOR_OPENSSL_EXTRA_CFLAGS}")
    list(APPEND _configure_args ${_openssl_extra_args})
endif()

# The Makefile alone is not enough to know the tree is current: editing the flag list
# regenerates it but leaves every existing .obj built with the old options, which is how a
# flag change can look applied and change nothing. Stamp the exact argument set *and* the
# CL flags (the CL set carries /GL, /Z7, /O1 and the small-footprints define) and clean
# whenever either differs.
string(SHA256 _args_hash "${_configure_args}${_openssl_cl_extra}")
set(_args_stamp "${CMAKE_BINARY_DIR}/openssl-configure.sha256")

set(_needs_configure FALSE)
if(NOT EXISTS "${openssl_source_SOURCE_DIR}/Makefile" OR NOT EXISTS "${_args_stamp}")
    set(_needs_configure TRUE)
else()
    file(READ "${_args_stamp}" _stamp_hash)
    if(NOT _stamp_hash STREQUAL _args_hash)
        message(STATUS "OpenSSL configure flags changed; rebuilding from clean")
        set(_needs_configure TRUE)
    endif()
endif()

if(_needs_configure)
    execute_process(COMMAND cmd /c "${_step_clean}"
        OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE _clean_result)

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

        set(_configure_output "${_configure_out}${_configure_err}")

        if("${_configure_output}" MATCHES "Unsupported options: ([^\r\n]+)"
           AND _configure_attempt LESS 12)
            string(STRIP "${CMAKE_MATCH_1}" _unsupported)
            separate_arguments(_unsupported_list UNIX_COMMAND "${_unsupported}")

            # Configure separates the names with ", ". separate_arguments splits on the
            # space, so the commas survive on every element but the last and the entries
            # would never match the ones in _configure_args — the same rejection then
            # repeated until the attempt cap. Strip the separators here.
            set(_rejected_list "")
            foreach(_rejected IN LISTS _unsupported_list)
                string(REGEX REPLACE "[,;]+$" "" _rejected "${_rejected}")
                if(_rejected)
                    list(APPEND _rejected_list "${_rejected}")
                endif()
            endforeach()

            if(_rejected_list)
                message(STATUS "OpenSSL rejected ${_rejected_list}, retrying without them")
                foreach(_rejected IN LISTS _rejected_list)
                    list(REMOVE_ITEM _configure_args "${_rejected}")
                endforeach()
                continue()
            endif()

            # Nothing parsed out: retrying unchanged would spin, so fall through.
            message(WARNING "OpenSSL reported unsupported options but none parsed: ${_unsupported}")
        endif()

        message(FATAL_ERROR
            "OpenSSL Configure failed (${_configure_result}).\n"
            "--- stdout ---\n${_configure_out}\n--- stderr ---\n${_configure_err}")
    endwhile()

    file(WRITE "${_args_stamp}" "${_args_hash}")
    message(STATUS "OpenSSL configured with: ${_configure_args}")
else()
    message(STATUS "OpenSSL Makefile up-to-date; skipping Configure")
endif()

include(ExternalProject)
ExternalProject_Add(openssl_build
    SOURCE_DIR "${openssl_source_SOURCE_DIR}"
    CONFIGURE_COMMAND ""
    BUILD_COMMAND cmd /c "${_step_build}"
    INSTALL_COMMAND cmd /c "${_step_install}"
    BUILD_IN_SOURCE TRUE
    BUILD_BYPRODUCTS "${_openssl_crypto}" "${_openssl_ssl}"
    UPDATE_DISCONNECTED TRUE
    USES_TERMINAL_BUILD TRUE
    USES_TERMINAL_INSTALL TRUE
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
    ws2_32 crypt32 advapi32 bcrypt)
add_dependencies(eosemulator_openssl openssl_build)

# libhv installs an export set (install(EXPORT libhvConfig)) that carries hv_static, and
# hv_static now names this target. Generate fails on "requires target eosemulator_openssl
# that is not in any export set" unless the target joins the same set. The imported
# OpenSSL::SSL/Crypto below it are exempt from the check.
install(TARGETS eosemulator_openssl EXPORT libhvConfig)