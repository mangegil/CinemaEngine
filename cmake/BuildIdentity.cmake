function(cinema_generate_build_identity out_var)
    # M1 identity must cover the whole authored implementation surface, not a
    # stale hand-maintained F2 file list. Exclude extern/ and build outputs so
    # the fingerprint represents Cinema/BTS source + contracts + UI assets.
    set(_identity_files
        "CMakeLists.txt"
        "CMakePresets.json"
        "BUILD_M1.cmd"
        "M1_IMPLEMENTATION_LOCK.md"
        "M1_SOURCE_MANIFEST.sha256"
        "tools/Verify-M1Source.ps1"
        "tools/Verify-M1CompileSurface.ps1"
        "vcpkg.json"
    )

    file(GLOB_RECURSE _authored_files
        RELATIVE "${CMAKE_SOURCE_DIR}"
        CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/api/*"
        "${CMAKE_SOURCE_DIR}/bts/CMakeLists.txt"
        "${CMAKE_SOURCE_DIR}/bts/src/*"
        "${CMAKE_SOURCE_DIR}/bts/Data/*"
        "${CMAKE_SOURCE_DIR}/cinema/CMakeLists.txt"
        "${CMAKE_SOURCE_DIR}/cinema/include/*"
        "${CMAKE_SOURCE_DIR}/cinema/src/*"
        "${CMAKE_SOURCE_DIR}/cinema/Data/*"
        "${CMAKE_SOURCE_DIR}/ocinema/CMakeLists.txt"
        "${CMAKE_SOURCE_DIR}/ocinema/src/*"
        "${CMAKE_SOURCE_DIR}/ocinema/Data/*"
        "${CMAKE_SOURCE_DIR}/cmake/*"
        "${CMAKE_SOURCE_DIR}/schemas/*"
        "${CMAKE_SOURCE_DIR}/tests/*"
    )
    list(APPEND _identity_files ${_authored_files})
    list(REMOVE_DUPLICATES _identity_files)
    list(SORT _identity_files)

    set(_fingerprint_material "")
    foreach(_rel IN LISTS _identity_files)
        set(_abs "${CMAKE_SOURCE_DIR}/${_rel}")
        if(NOT EXISTS "${_abs}")
            message(FATAL_ERROR "Build identity input missing: ${_rel}")
        endif()
        file(SHA256 "${_abs}" _sha)
        string(APPEND _fingerprint_material "${_rel}:${_sha}\n")
    endforeach()
    string(SHA256 CINEMA_SOURCE_FINGERPRINT "${_fingerprint_material}")

    set(CINEMA_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
    file(MAKE_DIRECTORY "${CINEMA_GENERATED_DIR}")
    configure_file(
        "${CMAKE_SOURCE_DIR}/cmake/BuildIdentity.h.in"
        "${CINEMA_GENERATED_DIR}/BuildIdentity.h"
        @ONLY
    )

    set(${out_var} "${CINEMA_GENERATED_DIR}/BuildIdentity.h" PARENT_SCOPE)
    set(CINEMA_GENERATED_DIR "${CINEMA_GENERATED_DIR}" PARENT_SCOPE)
    set(CINEMA_SOURCE_FINGERPRINT "${CINEMA_SOURCE_FINGERPRINT}" PARENT_SCOPE)
endfunction()
