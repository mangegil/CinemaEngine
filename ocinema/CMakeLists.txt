if(CINEMA_BUILD_SKSE_PLUGINS)
    add_commonlibsse_plugin(
        OCinema
        NAME "OCinema"
        AUTHOR "Egil"
        VERSION ${PROJECT_VERSION}
        MINIMUM_SKSE_VERSION ${CINEMA_TARGET_SKSE}
        COMPATIBLE_RUNTIMES ${CINEMA_TARGET_RUNTIME}
        SOURCES
            src/Plugin.cpp
            src/PCH.h
            src/CinemaClient.cpp
            src/CinemaClient.h
            src/OStimAPI.h
            src/OStimBridge.cpp
            src/OStimBridge.h
            src/ThreadEventQueue.h
            src/ThreadOwnershipPolicy.h
            src/ProviderUpdatePolicy.h
            src/NodeHotPathPolicy.h
            src/NavigationSemantics.h
            src/Settings.cpp
            src/Settings.h
            "${CINEMA_BUILD_IDENTITY_HEADER}"
    )

    target_precompile_headers(OCinema PRIVATE src/PCH.h)
    target_include_directories(OCinema PRIVATE
        "${CINEMA_GENERATED_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(OCinema PRIVATE CinemaAPIHeaders)
    target_compile_options(OCinema PRIVATE /W4 /permissive- /Zc:preprocessor /EHsc /MP)
    target_compile_definitions(OCinema PRIVATE _CRT_SECURE_NO_WARNINGS)
    # C8 hot-path rebuild fence: exact actor/session fast-path + buffered
    # diagnostics flush policy must never reuse a stale C7 OCinema object.
    target_compile_definitions(OCinema PRIVATE OCINEMA_TRANSITION_REV=0x0102)

    set_target_properties(OCinema PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CINEMA_PLUGIN_OUTPUT_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CINEMA_PLUGIN_OUTPUT_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CINEMA_PLUGIN_OUTPUT_DIR}"
        PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/symbols"
        PDB_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/symbols"
        PDB_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/symbols"
    )

    add_custom_command(TARGET OCinema POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/package/Data/SKSE/Plugins"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:OCinema>"
            "${CMAKE_BINARY_DIR}/package/Data/SKSE/Plugins/$<TARGET_FILE_NAME:OCinema>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/Data/SKSE/Plugins/OCinema.ini"
            "${CMAKE_BINARY_DIR}/package/Data/SKSE/Plugins/OCinema.ini"
        VERBATIM
    )

    if(CINEMA_DEV_RUNTIME_DIR)
        add_custom_command(TARGET OCinema POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CINEMA_PLUGIN_OUTPUT_DIR}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:OCinema>"
                "${CMAKE_BINARY_DIR}/$<TARGET_FILE_NAME:OCinema>"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/Data/SKSE/Plugins/OCinema.ini"
                "${CINEMA_PLUGIN_OUTPUT_DIR}/OCinema.ini"
            COMMENT "Deploying OCinema runtime assets to MO2 development mod"
            VERBATIM
        )
    endif()
endif()
