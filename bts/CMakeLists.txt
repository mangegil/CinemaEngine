add_library(BTSCore STATIC
    src/Model/F0BTSCore.cpp
)
target_compile_features(BTSCore PUBLIC cxx_std_23)
target_link_libraries(BTSCore PUBLIC CinemaAPIHeaders)

if(MSVC)
    target_compile_options(BTSCore PRIVATE /W4 /permissive- /Zc:preprocessor /EHsc /MP)
endif()

if(CINEMA_BUILD_SKSE_PLUGINS)
    add_commonlibsse_plugin(
        BehindTheScene
        NAME "BehindTheScene"
        AUTHOR "Egil"
        VERSION ${PROJECT_VERSION}
        MINIMUM_SKSE_VERSION ${CINEMA_TARGET_SKSE}
        COMPATIBLE_RUNTIMES ${CINEMA_TARGET_RUNTIME}
        SOURCES
            src/Plugin.cpp
            src/PCH.h
            src/Interop/CinemaClient.cpp
            src/Interop/CinemaClient.h
            src/UI/BehindTheSceneMenu.cpp
            src/UI/BehindTheSceneMenu.h
            "${CINEMA_BUILD_IDENTITY_HEADER}"
    )

    target_precompile_headers(BehindTheScene PRIVATE src/PCH.h)
    target_include_directories(BehindTheScene PRIVATE "${CINEMA_GENERATED_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(BehindTheScene PRIVATE BTSCore)
    target_compile_options(BehindTheScene PRIVATE /W4 /permissive- /Zc:preprocessor /EHsc /MP)
    target_compile_definitions(BehindTheScene PRIVATE _CRT_SECURE_NO_WARNINGS)

    set_target_properties(BehindTheScene PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CINEMA_PLUGIN_OUTPUT_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CINEMA_PLUGIN_OUTPUT_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CINEMA_PLUGIN_OUTPUT_DIR}"
        PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/symbols"
        PDB_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/symbols"
        PDB_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/symbols"
    )

    add_custom_command(TARGET BehindTheScene POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/package/Data/SKSE/Plugins"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/package/Data/Interface"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:BehindTheScene>"
            "${CMAKE_BINARY_DIR}/package/Data/SKSE/Plugins/$<TARGET_FILE_NAME:BehindTheScene>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/Data/Interface/BehindTheSceneMenu.swf"
            "${CMAKE_BINARY_DIR}/package/Data/Interface/BehindTheSceneMenu.swf"
        VERBATIM
    )

    if(CINEMA_DEV_RUNTIME_DIR)
        add_custom_command(TARGET BehindTheScene POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CINEMA_PLUGIN_OUTPUT_DIR}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CINEMA_INTERFACE_OUTPUT_DIR}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:BehindTheScene>"
                "${CMAKE_BINARY_DIR}/$<TARGET_FILE_NAME:BehindTheScene>"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/Data/Interface/BehindTheSceneMenu.swf"
                "${CINEMA_INTERFACE_OUTPUT_DIR}/BehindTheSceneMenu.swf"
            COMMENT "Deploying BehindTheScene runtime assets to MO2 development mod"
            VERBATIM
        )
    endif()
endif()
