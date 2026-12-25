add_library(CinemaCore STATIC
    src/Core/F0Core.cpp
    include/Cinema/Core/F0Core.h
    include/Cinema/Core/Identity.h
    include/Cinema/Core/FixedMpmcQueue.h
    include/Cinema/Core/CameraPose.h
    src/Core/ProviderInbox.cpp
    src/Core/ProviderInbox.h
    src/Core/CommandInbox.cpp
    src/Core/CommandInbox.h
    src/Core/EventLedger.cpp
    src/Core/EventLedger.h
    src/Events/EventSignal.h
    src/Events/EventSignalInbox.cpp
    src/Events/EventSignalInbox.h
    src/Events/EventAdapterRegistry.cpp
    src/Events/EventAdapterRegistry.h
    src/Scene/SceneDescriptor.h
    src/Scene/ContextStack.cpp
    src/Scene/ContextStack.h
    src/Scene/SceneContextRegistry.cpp
    src/Scene/SceneContextRegistry.h
    src/Runtime/MainThreadEventPump.cpp
    src/Runtime/MainThreadEventPump.h
    src/Runtime/RuntimeCoordinator.cpp
    src/Runtime/RuntimeCoordinator.h
    src/Runtime/TerminalCoordinator.cpp
    src/Runtime/TerminalCoordinator.h
    src/Diagnostics/InvariantSnapshot.cpp
    src/Diagnostics/InvariantSnapshot.h
    src/Host/HostCoordinator.cpp
    src/Host/HostCoordinator.h
    src/Host/HostObservationLedger.cpp
    src/Host/HostObservationLedger.h
    src/Camera/CameraContracts.cpp
    src/Camera/CameraContracts.h
    src/Camera/OrbitControlBasis.h
    src/Camera/AutoMotionCollisionLimiterPolicy.h
    src/Camera/SurfaceFlowPolicy.h
    src/Camera/SurfaceCorridorPolicy.h
    src/Camera/CameraAuthorityPolicy.h
    src/Camera/RefocusVisibilityPolicy.h
    src/Camera/RefocusEnvironmentPlanner.h
    src/Camera/RefocusClearancePolicy.h
    src/Camera/RefocusRecoveryTransactionPolicy.h
    src/Camera/AutoMotionRadialPolicy.h
    src/Camera/OrbitMode.cpp
    src/Camera/OrbitMode.h
    src/Camera/PitchCorrectionState.h
    src/Camera/PovCloseSurfacePolicy.h
    src/Camera/DroneMode.cpp
    src/Camera/DroneMode.h
    src/Camera/ModeController.cpp
    src/Camera/ModeController.h
    src/Control/ControlStateMachine.cpp
    src/Control/ControlStateMachine.h
    src/Control/ProviderHeadtrackingPolicy.h
    src/Control/AnimationPlayerPolicy.h
    src/Input/InputOwnershipPolicy.h
    src/Input/InputDispatchChainPolicy.h
    src/Settings/SettingIds.h
    src/Settings/SettingsModel.cpp
    src/Settings/SettingsModel.h
)
target_compile_features(CinemaCore PUBLIC cxx_std_23)
target_include_directories(CinemaCore PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(CinemaCore PUBLIC CinemaAPIHeaders)

# R010Y-C5-BF1 rebuild gate: C5 runtime evidence proved a mixed C4/C5 object
# binary was possible after cumulative overlays. Bump the CinemaCore command line
# so Camera/Mode/Input objects cannot reuse stale pre-C5 objects.
# Auto Motion changed exported CinemaCore method
# signatures/definitions. CHANGED FILES ONLY overlays can preserve archive mtimes
# older than an existing Ninja object library, leaving a stale CinemaCore.lib and
# producing LNK2001 for the new Auto Motion symbols. This compile definition
# intentionally changes the CinemaCore compile command line and forces every
# CinemaCore object to rebuild after CMake configure/regenerate.
target_compile_definitions(CinemaCore PRIVATE CINEMA_AUTO_MOTION_CORE_REV=0x0136)

if(MSVC)
    target_compile_options(CinemaCore PRIVATE /W4 /permissive- /Zc:preprocessor /EHsc /MP)
endif()

if(CINEMA_BUILD_SKSE_PLUGINS)
    find_package(Bullet CONFIG REQUIRED)
    find_path(CINEMA_BULLET_HEADER_ROOT
        NAMES BulletDynamics/Dynamics/btRigidBody.h
        HINTS
            ${BULLET_INCLUDE_DIRS}
            "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/include/bullet"
            "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/include"
    )
    if(NOT CINEMA_BULLET_HEADER_ROOT)
        message(FATAL_ERROR "Cinema R45P4O requires Bullet headers for the FSMP pose bridge.")
    endif()
    add_commonlibsse_plugin(
        CinemaEngine
        NAME "CinemaEngine"
        AUTHOR "Egil"
        VERSION ${PROJECT_VERSION}
        MINIMUM_SKSE_VERSION ${CINEMA_TARGET_SKSE}
        COMPATIBLE_RUNTIMES ${CINEMA_TARGET_RUNTIME}
        SOURCES
            src/Plugin.cpp
            src/PCH.h
            src/Diagnostics/Trace.cpp
            src/Diagnostics/Trace.h
            src/Skyrim/FramePumpHook.cpp
            src/Skyrim/FramePumpHook.h
            src/Skyrim/FreeCameraHooks.cpp
            src/Skyrim/FreeCameraHooks.h
            src/Skyrim/AnimCamMovementBridge.cpp
            src/Skyrim/AnimCamMovementBridge.h
            src/Skyrim/ThirdPersonRollHook.cpp
            src/Skyrim/ThirdPersonRollHook.h
            src/Skyrim/LightingPipelineProbe.cpp
            src/Skyrim/LightingPipelineProbe.h
            src/Skyrim/EditorGizmoRenderer.cpp
            src/Skyrim/EditorGizmoRenderer.h
            src/Skyrim/GeneratedGizmoCommon.h
            src/Skyrim/GeneratedTranslateGizmo.h
            src/Skyrim/GeneratedRotateGizmo.h
            src/Skyrim/GeneratedScaleGizmo.h
            src/Skyrim/GeneratedPoseBoneHelpers.h
            src/Host/GameplayCameraHost.cpp
            src/Host/GameplayCameraHost.h
            src/Host/PlayerFirstPersonHost.cpp
            src/Host/PlayerFirstPersonHost.h
            src/Skyrim/CameraCollisionPolicy.h
            src/Skyrim/PlayerCameraBackend.cpp
            src/Skyrim/PlayerCameraBackend.h
            src/Events/AdapterCommon.h
            src/Events/EventAdapterRuntime.cpp
            src/Events/EventAdapterRuntime.h
            src/Events/QuestAdapter.cpp
            src/Events/QuestAdapter.h
            src/Events/DialogueAdapter.cpp
            src/Events/DialogueAdapter.h
            src/Events/ActorWorldAdapter.cpp
            src/Events/ActorWorldAdapter.h
            src/Events/SceneAdapter.cpp
            src/Events/SceneAdapter.h
            src/Events/PackageAdapter.cpp
            src/Events/PackageAdapter.h
            src/Events/StoryAdapter.cpp
            src/Events/StoryAdapter.h
            src/Events/AnimationAdapter.cpp
            src/Events/AnimationAdapter.h
            src/Events/ProviderEventAdapter.cpp
            src/Events/ProviderEventAdapter.h
            src/Runtime/StandaloneCameraRuntime.cpp
            src/Runtime/StandaloneCameraRuntime.h
            src/Runtime/DomainInterfaces.h
            src/Host/CinemaTFCHost.cpp
            src/Host/CinemaTFCHost.h
            src/Input/InputRouter.cpp
            src/Input/InputRouter.h
            src/Input/InputDispatchFirewall.cpp
            src/Input/InputDispatchFirewall.h
            src/Input/HotkeyQuarantine.cpp
            src/Input/HotkeyQuarantine.h
            src/Control/ControlLeaseManager.cpp
            src/Control/ControlLeaseManager.h
            src/Control/ProviderHeadtrackingPolicy.h
            src/Control/ActorControlRuntime.cpp
            src/Control/ActorControlRuntime.h
            src/Control/ActorPoseRuntime.cpp
            src/Control/ActorPoseRuntime.h
            src/Control/PosePresetFile.cpp
            src/Control/PosePresetFile.h
            src/Control/FsmpBreastPoseBridge.cpp
            src/Control/FsmpBreastPoseBridge.h
            src/Control/PoseBreastSkinPolicy.h
            src/Skyrim/PoseBreastSkinBridge.cpp
            src/Skyrim/PoseBreastSkinBridge.h
            src/Control/FaceEditorRuntime.cpp
            src/Control/FaceEditorRuntime.h
            src/Control/AnimationPlayerRuntime.cpp
            src/Control/AnimationPlayerRuntime.h
            src/Control/BodyMorphRuntime.cpp
            src/Control/BodyMorphRuntime.h
            src/Control/BodyMorphPolicy.h
            src/Control/BodyTriCatalog.h
            src/External/BodyMorphInterface.cpp
            src/External/BodyMorphInterface.h
            src/External/SOMBodyCinemaMorphInterface.h
            src/Control/EquipmentRuntime.cpp
            src/Control/EquipmentRuntime.h
            src/Control/EquipmentPolicy.h
            src/Control/DialoguePlayerRuntime.cpp
            src/Control/DialoguePlayerRuntime.h
            src/Control/DialoguePlayerPolicy.h
            src/Control/SilentDialoguePolicy.h
            src/Control/PlayerVoicePolicy.h
            src/Skyrim/PlayerVoiceBridge.cpp
            src/Skyrim/PlayerVoiceBridge.h
            src/Skyrim/SilentSpeechBridge.cpp
            src/Skyrim/SilentSpeechBridge.h
            src/Skyrim/ActorSpeechBridge.cpp
            src/Skyrim/ActorSpeechBridge.h
            src/Control/WorldTimeLeaseManager.cpp
            src/Control/WorldTimeLeaseManager.h
            src/Control/WorldAudioRuntime.cpp
            src/Control/WorldAudioRuntime.h
            src/Control/WorldLightingRuntime.cpp
            src/Control/WorldLightingRuntime.h
            src/Control/ActorBehaviorRuntime.cpp
            src/Control/ActorBehaviorRuntime.h
            src/Control/ActorBehaviorPolicy.h
            src/Control/ActorMovementPolicy.h
            src/Control/ActorInteractionPolicy.h
            src/Control/ActorInteractionGeometry.h
            src/Skyrim/ActorInteractionNavigation.cpp
            src/Skyrim/ActorInteractionNavigation.h
            src/Skyrim/ActorInteractionBridge.cpp
            src/Skyrim/ActorInteractionBridge.h
            src/Skyrim/ActorTravelBridge.cpp
            src/Skyrim/ActorTravelBridge.h
            src/Control/ScenePassiveRuntime.cpp
            src/Control/ScenePassiveRuntime.h
            src/Control/CombatAIGatePolicy.h
            src/Skyrim/CombatAIGate.cpp
            src/Skyrim/CombatAIGate.h
            src/Control/WorldMarkerRuntime.cpp
            src/Control/WorldMarkerRuntime.h
            src/Control/MarkerPlacementPolicy.h
            src/Skyrim/ViewportPlacement.cpp
            src/Skyrim/ViewportPlacement.h
            src/Control/GeneralWorldEditorRuntime.cpp
            src/Control/GeneralWorldEditorRuntime.h
            src/Control/GeneralWorldEditorPolicy.h
            src/Control/ActorPlacementRuntime.cpp
            src/Control/ActorPlacementRuntime.h
            src/Control/ActorPlacementPolicy.h
            src/Focus/FocusResolver.cpp
            src/Focus/FocusResolver.h
            src/Focus/FocusSanity.h
            src/Settings/SettingsStore.cpp
            src/Settings/SettingsStore.h
            src/Compat/FreeFlyCamAdapter.cpp
            src/Compat/FreeFlyCamAdapter.h
            src/Compat/ImprovedCameraCompat.cpp
            src/Compat/ImprovedCameraCompat.h
            src/Compat/SmoothCamCompat.cpp
            src/Compat/SmoothCamCompat.h
            src/Compat/TDMCompat.cpp
            src/Compat/TDMCompat.h
            src/Public/PublicApiService.cpp
            src/Public/PublicApiService.h
            src/UI/CinemaMenu.cpp
            src/UI/CinemaMenu.h
            "${CINEMA_BUILD_IDENTITY_HEADER}"
    )

    target_precompile_headers(CinemaEngine PRIVATE src/PCH.h)
    target_include_directories(CinemaEngine PRIVATE
        "${CINEMA_GENERATED_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CINEMA_BULLET_HEADER_ROOT}"
    )
    target_link_libraries(CinemaEngine PRIVATE CinemaCore d3d11 dxgi d3dcompiler)
    target_compile_options(CinemaEngine PRIVATE /W4 /permissive- /Zc:preprocessor /EHsc /MP)
    target_compile_definitions(CinemaEngine PRIVATE _CRT_SECURE_NO_WARNINGS CINEMA_API_EXPORTS=1)
    # R010I-A build gate: changing this compile definition invalidates all CinemaEngine
    # object command lines, preventing stale pre-firewall InputRouter/Runtime objects
    # from being reused after a CHANGED FILES ONLY overlay.
    # R20 reasserts BSInputDeviceManager sink-index-0 ownership for the full
    # active session and audits every active ORIGINAL-chain keyboard forward.
    # R45P5ZF makes active Cinema UI side docks hard pointer-ownership zones:
    # a UI press never also enters Pose/Lighting world picking behind the panel.
    target_compile_definitions(CinemaEngine PRIVATE CINEMA_INPUT_AUTHORITY_REV=0x012F)
    # R010J provider-lifecycle gate remains preserved.
    target_compile_definitions(CinemaEngine PRIVATE CINEMA_PROVIDER_LIFECYCLE_REV=0x010B)
    # R010Y-C12: Auto Re-Focus extends the Orbit/Core framing state and dynamic
    # CinemaEngine UI/runtime command surface. Force both object families to
    # rebuild so no C11-BF1 object can survive under the C12 layout contract.
    target_compile_definitions(CinemaEngine PRIVATE CINEMA_STABILIZATION_REV=0x0164)
    # BF27B3 clean Face Editor rebuild gate. Target-local only: invalidates
    # CinemaEngine objects after overlay/reconfigure without forcing CommonLib,
    # OCinema, BTS, or CinemaCore into a global rebuild.
    target_compile_definitions(CinemaEngine PRIVATE CINEMA_FACE_EDITOR_REV=0x0006)
    # R44 pairs Cinema's positional AIProcess headtrack writer (SE ID 38850)
    # with Skyrim's matching positional clear (SE ID 38852). R42/R43 graph-event/
    # AnimHandler release paths are rejected because they target the wrong channel.
    target_compile_definitions(CinemaEngine PRIVATE CINEMA_ACTOR_CONTROL_REV=0x001B)
    # BF27C1 Animation Player rebuild gate. Plugin-local because the runtime
    # animation lease/hkb pause hook must not invalidate OCinema or CommonLib.
    target_compile_definitions(CinemaEngine PRIVATE CINEMA_ANIMATION_PLAYER_REV=0x000A)
    # HF14A19R43C WORLD Audio audio-thread guard: preserve R43B catalog fixes,
    # reject unsafe SNDR raw-file fallback, and prime spatial handles at Player.
    target_compile_definitions(CinemaEngine PRIVATE CINEMA_WORLD_AUDIO_REV=0x0004)
    # HF14A19R46 light storage/upload contract probe: observation-only on the
    # user's normal renderer setup. Maps BSRenderPass scene-light storage/high-water
    # evidence and retires the R45 process-local iMagicLightMaxCount mutation.
    # No shader/D3D/light-object/setting mutation.
    target_compile_definitions(CinemaEngine PRIVATE CINEMA_LIGHTING_PROBE_REV=0x0004)
    # R48N7 restores DebugMod-style scene markers. R14 preserves committed transforms;
    # R15 resolves every LIGH to its matching stock CK marker mesh with generic fallback.
    # R16 follows DebugMod's engine task-queue authority for marker scene attach/detach.
    # R17 adds diagnostic-only host plugin/cull/fade telemetry for modded light roots.
    # R18 restores exact DebugMod named-shape shader setup and completes vanilla marker assets.
    # R19 adds native Light Placer runtime-light discovery/editing without global debug markers.
    # R45L11 fixes the shared Existing/Add-New color+motion slider transport and
    # makes world-axis ray-plane geometry authoritative for controllable rotation.
    # R45L12 gives Existing/Add-New the same palette/swatch/HEX/RGB editor as Camera Light.
    target_compile_definitions(CinemaEngine PRIVATE CINEMA_WORLD_LIGHTING_REV=0x0040)
    # R45W1 General World Editor: session-scoped TESObjectREFR picking/transform,
    # transactional undo/redo, exact baseline restore and collision refresh.
    target_compile_definitions(CinemaEngine PRIVATE CINEMA_GENERAL_WORLD_EDITOR_REV=0x000C CINEMA_WORLD_MARKER_REV=0x0003 CINEMA_ACTOR_BEHAVIOR_REV=0x0008 CINEMA_ACTOR_INTERACTION_REV=0x0007
        CINEMA_ACTOR_PLACEMENT_REV=0x0007 CINEMA_DIALOGUE_PLAYER_REV=0x0003 CINEMA_DIALOGUE_BROWSER_REV=0x0004 CINEMA_DIALOGUE_CACHE_REV=0x0006 CINEMA_DIALOGUE_PLAYBACK_REV=0x0007 CINEMA_SILENT_DIALOGUE_REV=0x0001 CINEMA_PLAYER_VOICE_COMPAT_REV=0x0003 CINEMA_EQUIPMENT_REV=0x0003 CINEMA_BODY_MORPH_REV=0x0001)
    # R45P1 Muse Actor Pose Editor: post-animation additive bone T/R/S runtime.
    # R45P2 projected helpers were rejected after video evidence: presentation was HUD-like.
    # R45P3 moves presentation into the D3D world-space editor pass. R45P3A compiles the exact
    # SOMBodyPoseStudio Bone Helper.nif surfaces in canonical bone-local space; Scaleform is hit-only.
    # R45P5S adds standard DCC Local/World coordinate frames for technical Move/Rotate.
    # R45P5T resolves World conversion from the exact native/CME authoring authority
    # and removes the obsolete +/-50 technical translation wall.
    # R45P5U synchronizes technical Local render/pick/drag to authored rotation and
    # converts NiCamera bottom-up projected Y to MenuCursor top-down Y in drag solvers.
    # R45P5V adds whole-authoring-layer transactional Undo/Redo with one gesture per history step.
    # R45P5W adds selected-side L/R pose mirroring through actor sagittal delta reflection.
    # R45P5X converts Mirror into a live bilateral edit mode and adds CROSS
    # anti-phase forward/back authoring for walk/run poses.
    # R45P5Y makes both modes gesture-relative: existing L/R asymmetry is the
    # immutable baseline and only the driver's new movement is paired.
    # R45P5Z adds generic ANIMATED OBJECT authority: preserve attachment-child
    # controller/runtime locals with world-only hierarchy propagation when enabled.
    # R45P5ZB keeps runtime hook heartbeats above Cinema while blocking synthetic
    # entry into native PlayerCharacter::Update under Cinema-owned TFC.
    # R45P5ZC applies Animated Object world-only authority and temporal reseeding
    # to NEW POSE reference-skeleton presentation even with zero authored deltas.
    # R45P5ZD removes legacy time=0 attachment propagation from OFF mode: OFF
    # freezes the last runtime-authored locals while retaining world-only carry.
    # R45P5ZE adds persistent selected bone/effector authoring locks.
    # R45P5ZG promotes Pin to a true world-space constraint: Hand/Foot effectors
    # solve through UpperArm/ForeArm or Thigh/Calf while generic bones receive
    # exact world-target compensation after the semantic/hierarchy pass.
    # R45P5ZH removes full-pipeline numeric Jacobian probes from persistent Pin.
    # R45P5ZI restores iterative convergence with cheap no-attachment evaluation
    # and a PIN-ON posture prior so limbs stay natural without solver drift.
    # R45P5ZJ makes captured Hand/Foot world targets hard authority over Root.
    # R45P5ZK promotes Hand/Foot DirectMove to explicit IK and adds an undoable Pole Vector.
    target_compile_definitions(CinemaEngine PRIVATE CINEMA_ACTOR_POSE_REV=0x005e)

    set_target_properties(CinemaEngine PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CINEMA_PLUGIN_OUTPUT_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CINEMA_PLUGIN_OUTPUT_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CINEMA_PLUGIN_OUTPUT_DIR}"
        PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/symbols"
        PDB_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/symbols"
        PDB_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/symbols"
    )

    # R48N1 vanilla editor presentation assets. These are exact stock CK meshes
    # supplied with the development baseline; Cinema does not author or recolor them.
    set(CINEMA_VANILLA_EDITOR_MESHES
        marker_light.nif
        marker_lightshadow.nif
        marker_spotlight.nif
        marker_spotlightnoshadow.nif
        marker_halfomni.nif
        translategizmo.nif
        rotategizmo.nif
        scalegizmo.nif
        primitivegizmo.nif
        pose_bone_helper.nif
    )

    add_custom_command(TARGET CinemaEngine POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/package/Data/SKSE/Plugins"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/package/Data/Interface"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:CinemaEngine>"
            "${CMAKE_BINARY_DIR}/package/Data/SKSE/Plugins/$<TARGET_FILE_NAME:CinemaEngine>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/Data/SKSE/Plugins/CinemaEngine.ini"
            "${CMAKE_BINARY_DIR}/package/Data/SKSE/Plugins/CinemaEngine.ini"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/Data/Interface/CinemaMenu.swf"
            "${CMAKE_BINARY_DIR}/package/Data/Interface/CinemaMenu.swf"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
            "${CMAKE_BINARY_DIR}/package/Data/Cinema_ThirdPartyNotices.txt"
        VERBATIM
    )
    add_custom_command(TARGET CinemaEngine POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/package/Data/meshes"
        VERBATIM
    )
    foreach(_mesh IN LISTS CINEMA_VANILLA_EDITOR_MESHES)
        add_custom_command(TARGET CinemaEngine POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/Data/meshes/${_mesh}"
                "${CMAKE_BINARY_DIR}/package/Data/meshes/${_mesh}"
            VERBATIM
        )
    endforeach()

    if(CINEMA_DEV_RUNTIME_DIR)
        # Keep the historical build/release DLL mirror because BUILD_M1.cmd and
        # binary-identity tooling still consume it, even though the linked runtime
        # artifact now lands directly in MO2 like SENSE.
        add_custom_command(TARGET CinemaEngine POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CINEMA_PLUGIN_OUTPUT_DIR}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CINEMA_INTERFACE_OUTPUT_DIR}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:CinemaEngine>"
                "${CMAKE_BINARY_DIR}/$<TARGET_FILE_NAME:CinemaEngine>"
            # Do not overwrite the live developer CinemaEngine.ini. Runtime
            # SettingsStore owns that file after first use/rebind; replacing it
            # on every build silently destroys user settings. The default INI is
            # still staged into build/package/Data for clean installs.
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/Data/Interface/CinemaMenu.swf"
                "${CINEMA_INTERFACE_OUTPUT_DIR}/CinemaMenu.swf"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CINEMA_DEV_RUNTIME_DIR}/meshes"
            COMMENT "Deploying CinemaEngine runtime assets to MO2 development mod"
            VERBATIM
        )
        foreach(_mesh IN LISTS CINEMA_VANILLA_EDITOR_MESHES)
            add_custom_command(TARGET CinemaEngine POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${CMAKE_CURRENT_SOURCE_DIR}/Data/meshes/${_mesh}"
                    "${CINEMA_DEV_RUNTIME_DIR}/meshes/${_mesh}"
                VERBATIM
            )
        endforeach()
    endif()
endif()
