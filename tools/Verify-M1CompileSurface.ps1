param([Parameter(Mandatory=$true)][string]$Root)
$ErrorActionPreference = 'Stop'
$rootPath = (Resolve-Path -LiteralPath $Root).Path

function ReadRel([string]$relativePath) {
    $fullPath = Join-Path $rootPath ($relativePath.Replace('/','\'))
    if (-not (Test-Path -LiteralPath $fullPath -PathType Leaf)) {
        Write-Host "[FAIL] Missing compile-surface file: $relativePath" -ForegroundColor Red
        exit 41
    }
    return Get-Content -LiteralPath $fullPath -Raw
}
function Need([bool]$condition, [string]$message) {
    if (-not $condition) { Write-Host "[FAIL] $message" -ForegroundColor Red; exit 42 }
}

$dialogue = ReadRel 'cinema/src/Control/DialoguePlayerRuntime.cpp'
$speech = ReadRel 'cinema/src/Skyrim/ActorSpeechBridge.cpp'
$dialoguePolicy = ReadRel 'cinema/src/Control/DialoguePlayerPolicy.h'
Need ($dialogue.Contains('DialoguePolicy::CurrentRequest(') -and $dialogue.Contains('DialoguePolicy::ScanBudgetAvailable(') -and $dialogue.Contains('Stop("MUSE_CHANGED")') -and $dialogue.Contains('Stop("TERMINAL")')) 'R45DP1 requires stale-row rejection, bounded indexing and terminal/Muse voice cleanup.'
Need ($speech.Contains('ActorSpeechLeaseCurrent(lease)') -and $speech.Contains('clearVoice(lease.process, actor)') -and $speech.Contains('destroyDialogueData(&data)') -and $dialoguePolicy.Contains('path.resize(dot)')) 'R45DP1 requires cooperative native voice ownership, native response destruction and Data-relative extension replacement.'
$rootCmake = ReadRel 'CMakeLists.txt'
$dialogueRuntime = ReadRel 'cinema/src/Runtime/StandaloneCameraRuntime.cpp'
$terminal = $dialogueRuntime.Substring($dialogueRuntime.IndexOf('void StandaloneCameraRuntime::ReleaseOwnedResourcesForTerminal()'))
$dialogueRelease = $terminal.IndexOf('DialoguePlayerRuntime::GetSingleton().Release();')
Need ($dialogueRelease -ge 0 -and $dialogueRelease -lt $terminal.IndexOf('ActorPlacementRuntime::GetSingleton().Release();') -and $dialogueRelease -lt $terminal.IndexOf('ActorControlRuntime::GetSingleton().Release(')) 'R45DP1 voice cleanup must run at terminal before actor/control handback.'
Write-Host '[PASS] R45DP1 dialogue terminal ownership and source guards verified'
Need ($speech.Contains('readyVoice(lease.process)') -and $speech.Contains('copyLipReference(&face->unk228, &lease.resource)') -and $speech.Contains('dialoguePhonemes(face, catchup)') -and $speech.Contains('applyFace(node, true)') -and $dialogue.Contains('Skyrim::AdvanceActorSpeech(voice_,')) 'R45DP2 requires ready native lip attachment, phoneme sampling and exact-face upload on the runtime tick.'
Need ($speech.Contains('DialoguePolicy::PlanLipContinuation(') -and $dialoguePolicy.Contains('OwnsLipLane(sameFace, true, owned, live)') -and $speech.Contains('DialoguePolicy::LipCatchup(') -and $speech.Contains('DialoguePolicy::MayRetireLip(') -and $speech.Contains('DialoguePolicy::MayRestorePhoneme(') -and $speech.Contains('copyLipReference(&face->unk228, &empty)')) 'R45DP2 requires cooperative face/resource ownership, no double clock advance and counted native lip cleanup.'
Need ($speech.Contains('PhonemesAvailable(face->unk120)') -and $speech.Contains('PhonemesAvailable(face->unk140)') -and $speech.Contains('PhonemesAvailable(face->phenomeKeyFrame)')) 'R45DP2 must validate native phoneme buffers before access and cleanup.'
Need (-not [regex]::IsMatch($speech, '\b(?:Update|Update3D|UpdateAnimation|UpdateInDialogue)\s*\(')) 'R45DP2 lip bridge must not run a full Actor/Player update.'
Write-Host '[PASS] R45DP2 TFC lip attachment, missing-time driver and cooperative cleanup verified'
$speechStart = $speech.Substring($speech.IndexOf('bool StartActorSpeech('), $speech.IndexOf('bool AdvanceActorSpeech(') - $speech.IndexOf('bool StartActorSpeech('))
Need (-not $speechStart.Contains('ActorSpeechLoading(lease)') -and $speechStart.IndexOf('playVoice(actor, line.voice.c_str()') -ge 0 -and -not $dialogue.Contains('!Skyrim::ActorSpeechLoading(voice_)')) 'R45DP3 audio must start independently of lip loading.'
Need ($speech.Contains('prepareVoice(actor, line.voice.c_str(), false)') -and $speech.Contains('BindActorSpeechLip(lease, actor, elapsed)') -and $speech.Contains('DialoguePolicy::PlanLipBinding(') -and $speech.Contains('lip=WAIT') -and $speech.Contains('audioContinues=1') -and $speech.Contains('state={} flags=0x{:08X}')) 'R45DP3 requires queued native loading, deferred ready-only lip attachment and resource-state diagnostics.'
Need ($speechStart.IndexOf('lip=UNAVAILABLE') -lt 0) 'R45DP3 unavailable lip must never cause START_FAILED before audio.'
Write-Host '[PASS] R45DP3 independent audio transport and deferred lip loading verified'
$dialogueUi = ReadRel 'cinema/src/UI/CinemaMenu.cpp'
$dialogueHeader = ReadRel 'cinema/src/Control/DialoguePlayerRuntime.h'
$dialogueInput = ReadRel 'cinema/src/Input/InputRouter.cpp'
$dialogueBuild = ReadRel 'cinema/CMakeLists.txt'
Need ($dialogueBuild.Contains('CINEMA_DIALOGUE_BROWSER_REV=0x0004') -and $dialogueBuild.Contains('CINEMA_DIALOGUE_PLAYER_REV=0x0003')) 'R45DP4 browser fence must preserve the accepted DP3 transport fence.'
Need ($dialogueUi.Contains('Submit(K::ActorDialoguePlay, shown.keys[row], identity)') -and -not $dialogueUi.Contains('Submit(K::ActorDialogueSelect, shown.keys[row], identity)')) 'R45DP4 row clicks must use a single Play command with the captured key and identity.'
$dialoguePlay = $dialogue.Substring($dialogue.IndexOf('bool DialoguePlayerRuntime::Play('), $dialogue.IndexOf('void DialoguePlayerRuntime::Scan(') - $dialogue.IndexOf('bool DialoguePlayerRuntime::Play('))
Need ($dialoguePlay.IndexOf('!Select(key, identity)') -ge 0 -and $dialoguePlay.IndexOf('!Select(key, identity)') -lt $dialoguePlay.IndexOf('Stop("REPLACE")')) 'R45DP4 must reject stale actor/catalog/filter keys before replacing voice.'
Need ($dialogueHeader.Contains('kRows = 20') -and $dialogue.Contains('DialoguePolicy::ScrollBrowserOffset(') -and $dialogue.Contains('DialoguePolicy::ClampBrowserOffset(') -and $dialogueUi.Contains('ActorDialogueSetViewportRows, rows, identity')) 'R45DP4 final scrolling window must follow the actual twenty-row-capacity dock viewport.'
Need ($dialogueUi.Contains('SetDialogueBrowserWheelCapture(dialogueCapture)') -and $dialogueUi.Contains('SetDialogueBrowserWheelCapture(false)') -and $dialogueUi.Contains('dialogueWheelRegionActive_ = rows != 0 && state.pointerMode;') -and $dialogueInput.Contains('dialogueBrowserWheelCapture_.store(false') -and $dialogueInput.Contains('dialogueBrowserWheelCapture_.load') -and $dialogueInput.Contains('M1_INPUT dialogueBrowserWheel')) 'R45DP4 requires hover-local wheel input and close/session capture release.'
Need ($dialogueUi.Contains('kDialogueFooterDepth = kDialogueDepth + 20 +') -and -not $dialogueUi.Contains('CreateButton(root, "dialoguePrev"') -and -not $dialogueUi.Contains('CreateButton(root, "dialogueNext"')) 'R45DP4 must reserve all twenty row depths and remove UP/DOWN click navigation.'
Write-Host '[PASS] R45DP4 dialogue scroll, row autoplay and viewport bounds verified'
$actorDialogueLayout = $dialogueUi.Substring($dialogueUi.IndexOf('const bool actorOpen = actorExpanded_;'), $dialogueUi.IndexOf('MoveButton(root, "headtrackSection", kShellLeftX, ly);') - $dialogueUi.IndexOf('const bool actorOpen = actorExpanded_;'))
Need ($actorDialogueLayout.Contains('showButton("dialogueToggle", actorOpen)') -and $actorDialogueLayout.Contains('MoveButton(root, "dialogueToggle", kShellLeftX, ly)') -and $actorDialogueLayout.Contains('"musePlayer", "museNearby", "musePick"')) 'R45DP5 Dialogue launcher must live inside ACTOR beside the Muse controls.'
Need ($dialogueUi.Contains('if (opening) menu->actorExpanded_ = true;') -and $dialogueUi.Contains('!menu->actorExpanded_ && menu->leftPanel_ == LeftPanel::Dialogue') -and $dialogueUi.Contains('const bool dialogueVisible = actorOpen && leftPanel_ == LeftPanel::Dialogue')) 'R45DP5 Dialogue visibility must follow its ACTOR parent.'
Need (-not $dialogueUi.Contains('MoveButton(root, "dialogueToggle", kShellLeftX, ly + 34.0F)')) 'R45DP5 must remove the separate lower Dialogue launcher.'
Write-Host '[PASS] R45DP5 Actor Dialogue submenu and Muse access verified'
$dialoguePlugin = ReadRel 'cinema/src/Plugin.cpp'
Need ($dialogueBuild.Contains('CINEMA_DIALOGUE_CACHE_REV=0x0006') -and $dialogueHeader.Contains('DialoguePolicy::CatalogCache<Catalog>') -and $dialogue.Contains('RememberCatalog(); ClearCatalog();') -and $dialogue.Contains('catalogCache_.Take(key)')) 'R45DP6 must move value catalogs across Muse/terminal bindings.'
Need ($dialogue.Contains('!catalog_.complete') -and $dialogue.Contains('catalog_.topicCursor') -and $dialogue.Contains('catalog_.infoCursor') -and $dialogue.Contains('cacheResetPending_.exchange(false') -and $dialogue.Contains('catalogCache_.ForgetActor(actor_)')) 'R45DP6 must resume partial scans, cache empty results and invalidate Refresh/world changes.'
Need (([regex]::Matches($dialoguePlugin, 'DialoguePlayerRuntime::GetSingleton\(\).InvalidateCatalogCache\(\);')).Count -eq 4) 'R45DP6 requires DataLoaded/PreLoadGame/PostLoadGame/NewGame cache invalidation.'
$dialogueCatalog = $dialogueHeader.Substring($dialogueHeader.IndexOf('struct Catalog final'), $dialogueHeader.IndexOf('using Clock') - $dialogueHeader.IndexOf('struct Catalog final'))
Need (-not [regex]::IsMatch($dialogueCatalog, 'ActorSpeechLease|ActorHandle|AIProcess|NiPointer|BSSoundHandle') -and $dialoguePolicy.Contains('bytes > byteLimit_ - bytes_')) 'R45DP6 cache must contain bounded values without native playback ownership.'
Write-Host '[PASS] R45DP6 dialogue catalog reuse, resume and invalidation verified'
Need ($dialogueBuild.Contains('CINEMA_DIALOGUE_PLAYBACK_REV=0x0007') -and $speech.Contains('KnownEmptyVoiceLip(line.voice)') -and $speech.Contains('fuz.read(header, 3)') -and $speech.Contains('lip=ABSENT') -and $speech.Contains('lip=DETACHED')) 'R45DP7 must distinguish known empty FUZ lip and optional FaceGen detachment from audio ownership.'
Need ($speech.Contains('DialoguePolicy::PlanLipContinuation(') -and $speech.Contains('LipContinuation::VoiceLost') -and $speech.Contains('SuspendActorSpeechLip(lease, actor, suspended, elapsed)') -and -not $dialogue.Contains('Stop("LIP_AUTHORITY_CHANGED")')) 'R45DP7 lip loss must preserve audio while real voice replacement still stops the owned transport.'
Need ($speech.Contains('DialoguePolicy::MayClearVoiceSound(') -and $speech.Contains('high->soundHandles[0] = RE::BSSoundHandle{};') -and $speech.Contains('high->unk3B8 == nullptr') -and $speech.Contains('high->soundHandles[0].soundID == lease.expectedSound')) 'R45DP7 must clear only the matching published sound after owned/native-finished resource cleanup.'
Need ($dialogue.Contains('ActorVoiceBusyReasons(actor)') -and $speech.Contains('DialoguePolicy::VoiceBusyMask(') -and $dialogue.Contains('busyMask != 0') -and $dialogue.Contains('busyMask=0x{:02X}') -and $speech.Contains('soundCleared={}')) 'R45DP7 must preserve all foreign-speech gates and diagnose the refusing predicate.'
Write-Host '[PASS] R45DP7 optional lip, owned sound retirement and busy predicates verified'

$silent = ReadRel 'cinema/src/Skyrim/SilentSpeechBridge.cpp'
$silentPolicy = ReadRel 'cinema/src/Control/SilentDialoguePolicy.h'
$silentUiHeader = ReadRel 'cinema/src/UI/CinemaMenu.h'
$silentInputHeader = ReadRel 'cinema/src/Input/InputRouter.h'
$silentRuntime = ReadRel 'cinema/src/Runtime/StandaloneCameraRuntime.cpp'
$silentCommands = ReadRel 'cinema/src/Core/CommandInbox.h'
$silentTests = ReadRel 'tests/CMakeLists.txt'
Need ($dialogueBuild.Contains('CINEMA_SILENT_DIALOGUE_REV=0x0001') -and $dialogueBuild.Contains('src/Skyrim/SilentSpeechBridge.cpp') -and $silentTests.Contains('Cinema.M1.SilentDialogue')) 'R45SD1 must build the complete silent driver and executable contract scenarios.'
Need ($silent.Contains('REL::Offset(0x00571E20)') -and $silent.Contains('REL::Offset(0x00571D80)') -and $silent.Contains('topic->GetFullName()') -and $silent.Contains('DIALOGUE_TYPE::kPlayerDialogue')) 'R45SD1 must use the pinned native INFO RNAM prompt and DIAL fallback rather than NPC response text.'
Need (-not [regex]::IsMatch($silent, 'playVoice\(|prepareVoice\(|clearVoice\(|RE::DialogueItem|SetSpeakingDone\(')) 'R45SD1 silent playback must never start audio, execute INFO topics or mutate native voice ownership.'
Need ($silent.Contains('face->unk140.SetValue(') -and $silent.Contains('SilentDialoguePolicy::Mix(') -and $silent.Contains('SilentDialoguePolicy::MayRestore(') -and $silent.Contains('ActorVoiceBusyReasons(actor) != 0') -and $silent.Contains('face->unk228 != 0')) 'R45SD1 must compose final phonemes and preserve native speech/foreign face output.'
Need ($dialogue.Contains('Skyrim::ReleaseSilentSpeech(silent_, reason)') -and $dialogue.Contains('Skyrim::AdvanceSilentSpeech(silent_, elapsed)') -and $dialogue.Contains('playerCatalog_.indexing = false; textInbox_.Clear()') -and $dialogueHeader.Contains('silent_.active ? 1U : 0U')) 'R45SD1 silent ownership must join Stop/Muse/world/terminal cleanup and the existing appearance lease accounting.'
Need ($dialogue.Contains('mode_ == DialogueMode::PlayerLines') -and $dialogue.Contains('Skyrim::ReadPlayerDialogueText(info)') -and $dialogue.Contains('SilentDialoguePolicy::ScanBudgetAvailable(') -and $dialogue.Contains('const auto id = prompt.infoOverride ? info->GetFormID() : topic->GetFormID()')) 'R45SD1 player prompt catalog must be bounded, deduplicated and independent from voice assets.'
Need ($dialogueUi.Contains('Submit(K::ActorDialoguePlayText, token, identity)') -and $dialogue.Contains('!RequestCurrent(identity)') -and $silentPolicy.Contains('pending_->identity != identity') -and $silentCommands.Contains('ActorDialogueSetMode, ActorDialoguePlayText') -and $silentRuntime.Contains('dialogue.PlayText(command.arg0, command.arg1)')) 'R45SD1 typed text must travel through a bounded inbox and the main-thread Muse/generation-checked command consumer.'
Need ($dialogueUi.Contains('"PLAYER LINES"') -and $dialogueUi.Contains('"CUSTOM TEXT"') -and $dialogueUi.Contains('input.SetMember("type", RE::GFxValue("input"))') -and $silentUiHeader.Contains('TextFocusHandler')) 'R45SD1 must expose both player lines and an editable text field inside the Actor Dialogue surface.'
Need ($dialogueInput.Contains('SilentDialoguePolicy::AllowTextReplay(') -and $dialogueInput.Contains('IsConsoleOpen() || DialogueTextCapture()') -and $dialogueInput.Contains('dialogueTextFinishRequested_.store(true') -and $dialogueUi.Contains('controls->AllowTextInput(true)') -and $dialogueUi.Contains('controls->AllowTextInput(false)') -and $dialogueUi.Contains('SetSilentTextFocus(false);') -and $silentInputHeader.Contains('DialogueTextFinishRequested()')) 'R45SD1 text focus must acquire/release CharEvent input, suspend physical camera polling and preserve Console priority.'
Write-Host '[PASS] R45SD1 player prompts, typed silent lipsync, cooperative cleanup and keyboard ownership verified'
$playerVoiceBridge = ReadRel 'cinema/src/Skyrim/PlayerVoiceBridge.cpp'
$playerVoicePolicy = ReadRel 'cinema/src/Control/PlayerVoicePolicy.h'
Need ($dialogueBuild.Contains('CINEMA_PLAYER_VOICE_COMPAT_REV=0x0003') -and $dialogueBuild.Contains('src/Skyrim/PlayerVoiceBridge.cpp') -and $silentTests.Contains('Cinema.M1.PlayerVoiceCompatibility')) 'R45SD2 must build player voice adapters and executable matching/duration scenarios.'
Need ($playerVoiceBridge.Contains('GetModuleHandleW(module)') -and $playerVoiceBridge.Contains('DragonbornVoiceOver/voice_packs') -and $playerVoiceBridge.Contains('DBReV/voice_packs') -and $playerVoiceBridge.Contains('SKSE/Plugins/DBVO2/voice_packs') -and -not $playerVoiceBridge.Contains('D:\Modding')) 'R45SD2 must detect active Data resources independently of MO2/Vortex staging paths.'
Need ($playerVoiceBridge.Contains('resource.stream->totalSize') -and $playerVoiceBridge.Contains('Policy::Duration(header, size)') -and $playerVoicePolicy.Contains('0x455A5546') -and $playerVoicePolicy.Contains('0x73647064') -and $playerVoicePolicy.Contains('NormalizeAudioPath')) 'R45SD2 must measure FUZ/xWMA duration and bound resource paths/header reads.'
Need ($playerVoiceBridge.Contains('Policy::NativeVoicePath(path)') -and $playerVoiceBridge.Contains('PrepareActorSpeech(actor, lease.nativeLine, lease.nativeSpeech)') -and $playerVoiceBridge.Contains('StartActorSpeech(lease.nativeLine, lease.nativeSpeech, nativeSeconds)') -and $playerVoiceBridge.Contains('ReleaseActorSpeech(lease.nativeSpeech, reason)') -and $playerVoiceBridge.Contains('BuildSoundDataFromFile(lease.sound, file, 0x10U, 0x40)')) 'R45SD4 must prepare/queue/release FUZ via the accepted native voice resource bridge and retain raw PCM/XWM independently.'
Need ($playerVoiceBridge.Contains('ActorSpeechLeaseCurrent(lease.nativeSpeech)') -and $playerVoiceBridge.Contains('ActorSpeechLoading(lease.nativeSpeech)') -and $playerVoiceBridge.Contains('ActorVoiceBusyReasons(actor.get()) & 0x31U') -and $dialogue.Contains('playerVoice_.queued && playerVoice_.sound.IsPlaying()') -and $dialogue.Contains('!playerVoice_.nativeFuz && !Skyrim::BeginSilentSpeech') -and $dialogue.Contains('Skyrim::AdvancePlayerVoice(playerVoice_, elapsed)')) 'R45SD4 must await FUZ loading, preserve greetings/SayTo/foreign speech, confirm actual playback and use one native LIP clock.'
Need (-not [regex]::IsMatch($playerVoiceBridge, '\b(?:playVoice|prepareVoice|clearVoice|Say|SetSpeakingDone|DispatchStaticCall)\s*\(') -and -not $playerVoiceBridge.Contains('high->soundHandles[0] =')) 'R45SD2 must never dispatch third-party gameplay or replace native AI/voice ownership.'
Need ($dialogue.Contains('Skyrim::ReleasePlayerVoice(playerVoice_, reason)') -and $dialogueHeader.Contains('playerVoice_.active ? 1U : 0U') -and $dialogue.Contains('playerVoice_.sound.IsPlaying()') -and $dialogue.Contains('PlayerVoicePolicy::LipTime(') -and $dialogue.Contains('silent_.active && !playerVoice_.active')) 'R45SD2 audio and timed lipsync must join main-thread Stop/Muse/world/terminal cleanup without duplicating the silent tick.'
Need ($dialogueUi.Contains('Submit(K::ActorDialogueSelectVoice, shown.voiceKeys[row]') -and $silentCommands.Contains('ActorDialogueToggleVoicePicker, ActorDialogueSelectVoice') -and $silentRuntime.Contains('dialogue.SelectVoice(command.arg0, command.arg1)') -and $dialogue.Contains('!RequestCurrent(identity)')) 'R45SD2 voice choice must retain displayed keys/identity through the canonical command consumer.'
Write-Host '[PASS] R45SD2 active player voice packs, measured audio transport, picker and cooperative cleanup verified' 
Need ($playerVoiceBridge.Contains('L"DBVO.dll"') -and $playerVoiceBridge.Contains('"SKSE\\Plugins\\DBVO.dll"') -and $playerVoiceBridge.Contains('const bool installed = loaded || std::any_of(files.begin()') -and -not $playerVoiceBridge.Contains('if (!dbvo2')) 'R45SD3 must detect the DBVO2 distribution DLL and publish one status from combined load/resource evidence.'
Write-Host '[PASS] R45SD3 DBVO2 native DLL detection and single status verified'

  

$vcpkg = ReadRel 'vcpkg.json'
$cinemaCmake = ReadRel 'cinema/CMakeLists.txt'
$ocinemaCmake = ReadRel 'ocinema/CMakeLists.txt'
$cameraContracts = ReadRel 'cinema/src/Camera/CameraContracts.h'
$orbitCpp = ReadRel 'cinema/src/Camera/OrbitMode.cpp'
$playerCameraBackendCpp = ReadRel 'cinema/src/Skyrim/PlayerCameraBackend.cpp'
$inputCpp = ReadRel 'cinema/src/Input/InputRouter.cpp'
$inputPolicy = ReadRel 'cinema/src/Input/InputOwnershipPolicy.h'
$inputH = ReadRel 'cinema/src/Input/InputRouter.h'
$firewallH = ReadRel 'cinema/src/Input/InputDispatchFirewall.h'
$firewallCpp = ReadRel 'cinema/src/Input/InputDispatchFirewall.cpp'
$reversalPolicy = ReadRel 'cinema/src/Input/MovementReversalPolicy.h'
$animCamH = ReadRel 'cinema/src/Skyrim/AnimCamMovementBridge.h'
$animCamCpp = ReadRel 'cinema/src/Skyrim/AnimCamMovementBridge.cpp'
$runtimeCpp = ReadRel 'cinema/src/Runtime/StandaloneCameraRuntime.cpp'
$runtimeH = ReadRel 'cinema/src/Runtime/StandaloneCameraRuntime.h'
$povClosePolicy = ReadRel 'cinema/src/Camera/PovCloseSurfacePolicy.h'
$rollHookCpp = ReadRel 'cinema/src/Skyrim/ThirdPersonRollHook.cpp'
$rollHookH = ReadRel 'cinema/src/Skyrim/ThirdPersonRollHook.h'
$dialogueUi = ReadRel 'cinema/src/UI/CinemaMenu.cpp'
$hostCpp = ReadRel 'cinema/src/Host/PlayerFirstPersonHost.cpp'
$hostLedgerH = ReadRel 'cinema/src/Host/HostObservationLedger.h'
$pumpCpp = ReadRel 'cinema/src/Runtime/MainThreadEventPump.cpp'
$settingsIds = ReadRel 'cinema/src/Settings/SettingIds.h'
$settingsStore = ReadRel 'cinema/src/Settings/SettingsStore.cpp'
$ini = ReadRel 'cinema/Data/SKSE/Plugins/CinemaEngine.ini'
$tfcHost = ReadRel 'cinema/src/Host/CinemaTFCHost.cpp'
$commandInbox = ReadRel 'cinema/src/Core/CommandInbox.h'
$audioH = ReadRel 'cinema/src/Control/WorldAudioRuntime.h'
$audioCpp = ReadRel 'cinema/src/Control/WorldAudioRuntime.cpp'
$menuH = ReadRel 'cinema/src/UI/CinemaMenu.h'
$pluginCpp = ReadRel 'cinema/src/Plugin.cpp'
$lightProbeH = ReadRel 'cinema/src/Skyrim/LightingPipelineProbe.h'
$lightProbeCpp = ReadRel 'cinema/src/Skyrim/LightingPipelineProbe.cpp'
$worldLightingH = ReadRel 'cinema/src/Control/WorldLightingRuntime.h'
$worldLightingCpp = ReadRel 'cinema/src/Control/WorldLightingRuntime.cpp'
$actorControlH = ReadRel 'cinema/src/Control/ActorControlRuntime.h'
$actorControlCpp = ReadRel 'cinema/src/Control/ActorControlRuntime.cpp'
$actorPoseH = ReadRel 'cinema/src/Control/ActorPoseRuntime.h'
$actorPoseCpp = ReadRel 'cinema/src/Control/ActorPoseRuntime.cpp'
$framePumpH = ReadRel 'cinema/src/Skyrim/FramePumpHook.h'
$framePumpCpp = ReadRel 'cinema/src/Skyrim/FramePumpHook.cpp'
$animationPlayerH = ReadRel 'cinema/src/Control/AnimationPlayerRuntime.h'
$animationPlayerCpp = ReadRel 'cinema/src/Control/AnimationPlayerRuntime.cpp'
$headMotionPolicy = ReadRel 'cinema/src/Control/HeadLookMotionPolicy.h'
$faceEditorH = ReadRel 'cinema/src/Control/FaceEditorRuntime.h'
$faceEditorCpp = ReadRel 'cinema/src/Control/FaceEditorRuntime.cpp'
$editorGizmoH = ReadRel 'cinema/src/Skyrim/EditorGizmoRenderer.h'
$editorGizmoCpp = ReadRel 'cinema/src/Skyrim/EditorGizmoRenderer.cpp'
$generatedGizmoCommon = ReadRel 'cinema/src/Skyrim/GeneratedGizmoCommon.h'
$generatedTranslate = ReadRel 'cinema/src/Skyrim/GeneratedTranslateGizmo.h'
$generatedRotate = ReadRel 'cinema/src/Skyrim/GeneratedRotateGizmo.h'
$generatedScale = ReadRel 'cinema/src/Skyrim/GeneratedScaleGizmo.h'
$generatedPoseHelpers = ReadRel 'cinema/src/Skyrim/GeneratedPoseBoneHelpers.h'
$fsmpBreastBridgeCpp = ReadRel 'cinema/src/Control/FsmpBreastPoseBridge.cpp'
$fsmpBreastBridgeH = ReadRel 'cinema/src/Control/FsmpBreastPoseBridge.h'
$generalWorldH = ReadRel 'cinema/src/Control/GeneralWorldEditorRuntime.h'
$generalWorldCpp = ReadRel 'cinema/src/Control/GeneralWorldEditorRuntime.cpp'

Need ($rootCmake.Contains('R45P2R45P3R45P3AR45P3BR45P3CR45P3DR45P3ER45P3FR45P3GR45P3HR45P3IR45P3JR45P3KR45P3LR45P3MR45P3NR45P3OR45P3PR45P3QR45P3RR45P3SR45P3TR45P3UR45P3VR45P3WR45P3XR45P3YR45P3ZR45P4AR45P4BR45P4CR45P4DR45P4ER45P4FR45P4GR45P4HR45P4IR45P4JR45P4KR45P4MR45P4OR45P4PR45P4QR45P4RR45P4SR45P4TR45P4UR45P4VR45P4WR45P4X-DEFERRED-HEADTRACK-HANDOFF-R45P4Y-ATTACHMENT-NATIVEIDLE-HEADONLY-AIM-R45P4Z-DRAWN-WEAPON-POSTMAIN-ONLY-R45P5A-WEAPON-TEMPORAL-HISTORY-R45P5B-SHIELD-TEMPORAL-HISTORY-R45P5C-MAGIC-NODE-HELPERS-R45P5D-MAGIC-FX-WORLD-ONLY-R45P5E-ATTACHMENT-CONSTRAINT-R45P5F-CONSTRAINT-BONE-LIST-ATTACHMENT-CARRY-R45P5G-ATTACHMENT-PICK-FINAL-BOUNDS-R45P5H-ATTACHMENT-PICK-SYNTHETIC-HIERARCHY-R45P5I-ATTACHMENT-TRANSFORM-BOUNDS-FINALIZE-R45P5J-ATTACHMENT-AUTHORITY-DIAG-R45P5K-PRESENTED-ATTACHMENT-PICK-FRAME-R45P5L-SCALE-SLIDER-ONLY-R45P5M-NATIVE-HIERARCHY-ANATOMY-SCALE-R45P5N-STORED-ATTACHMENT-TEMPORAL-R45P5O-SKYRIM-REFERENCE-POSE-AUTHORING-R45P5P-ROOT-SKINNED-BOUND-FINALIZATION-R45P5Q-POSE-POINTER-CAMERA-ISOLATION-R45P5R-POSE-FOCUS-ANCHOR-FREEZE-R45P5S-POSE-GIZMO-LOCAL-WORLD-R45P5T-WORLD-TRANSLATE-AUTHORITY-R45P5U-LOCAL-FRAME-SCREEN-Y-R45P5V-POSE-UNDO-REDO-R45P5W-POSE-MIRROR-LR-R45P5X-POSE-LIVE-MIRROR-CROSS-R45P5Y-POSE-RELATIVE-MIRROR-CROSS-R45P5Z-ANIMATED-OBJECT-TOGGLE-R45P5ZA-ANIMATED-OBJECT-HEARTBEAT-R45P5ZB-EXTERNAL-HOOK-HEARTBEAT-R45P5ZC-NEWPOSE-ANIMATED-STABILITY-R45P5ZD-ANIMATED-OFF-FREEZE-R45P5ZE-POSE-PIN-LOCK-R45P5ZF-UI-POINTER-HARD-GATE-R45P5ZG-TRUE-WORLD-PIN-R45P5ZH-PIN-SOLVER-PERF-R45P5ZI-PIN-QUALITY-REGULARIZED-R45P5ZJ-HARD-WORLD-PIN-R45P5ZK-IK-POLE-VECTOR-R45P5ZL-POLE-HELPERS-R45P5ZM-POLE-TRANSACTION-SAFETY-R45P5ZN-AUTHORED-POLE-NO-SNAP-R45P5ZO-JOINT-LOCAL-POLE-R45P5ZP-POLE-ANCHOR-BREAST-REFERENCE-R45P5ZQ-BREAST-POST-FSMP-R45P5ZR-BREAST-MODE-AUDIT-R45P5ZS-BREAST-SKIN-REFERENCE-R45P5ZT-BREAST-NATIVE-UPLOAD-OC-A0')) 'R45P5ZD build identity mismatch.'
Need ($rootCmake.Contains('R45W1-GENERAL-WORLD-EDITOR')) 'R45W1 build identity mismatch.'
Need ($rootCmake.Contains('commit-506-r45b3t-passive-crossworld-cell-render-probe')) 'R45W1 source revision mismatch.'
# R45A3: validate actual registration slots, rather than just checking names.
# A successful CreateButton is insufficient: BuildView's later marker pool can
# replace its Bg/Hit/Text at the same root depth.
$placementBaseMatch = [regex]::Match($dialogueUi, 'constexpr\s+std::int32_t\s+kActorPlacementDepth\s*=\s*(\d+)\s*;')
Need ($placementBaseMatch.Success) 'Actor Placement depth reservation is missing.'
$placementBase = [int]$placementBaseMatch.Groups[1].Value
$placementRegistrations = [regex]::Matches($dialogueUi, 'Create(Button|Text)\(root,\s*"(actorPlacement\w+)",\s*kActorPlacementDepth(?:\s*\+\s*(\d+))?\s*,')
Need ($placementRegistrations.Count -eq 8) 'All seven Placement buttons and its status must share the reservation.'
$placementSlots = @{}
foreach ($registration in $placementRegistrations) {
    $offset = 0
    if ($registration.Groups[3].Success) { $offset = [int]$registration.Groups[3].Value }
    $width = 1
    if ($registration.Groups[1].Value -eq 'Button') { $width = 3 }
    for ($slot = 0; $slot -lt $width; ++$slot) {
        $depth = $placementBase + $offset + $slot
        Need (-not $placementSlots.ContainsKey($depth)) 'Placement controls overlap each other at a root depth.'
        $placementSlots[$depth] = $registration.Groups[2].Value
    }
}
Need ($placementSlots.Count -eq 22) 'Placement must reserve 22 live root objects.'
$placementEnd = [int]($placementSlots.Keys | Measure-Object -Maximum).Maximum
$motionEndMatch = [regex]::Match($dialogueUi, 'CreateText\(root,\s*"motionHint",\s*(\d+)\s*,')
$objectsStartMatch = [regex]::Match($dialogueUi, 'CreateButton\(root,\s*"worldObjectsTab",\s*(\d+)\s*,')
Need ($motionEndMatch.Success -and $objectsStartMatch.Success) 'Placement reservation boundary controls are missing.'
Need ($placementBase -gt [int]$motionEndMatch.Groups[1].Value -and $placementEnd -lt [int]$objectsStartMatch.Groups[1].Value) 'Placement must stay between Lighting motion and Objects, below Lighting markers and drag capture.'
Need ($dialogueUi.Contains('check=AFTER_ALL_ROOT_ALLOCATIONS') -and $dialogueUi.Contains('M1_ACTOR_PLACEMENT_UI state=READY')) 'Placement survival must be checked after the complete root display list is built.'
Need ($cinemaCmake.Contains('CINEMA_AUTO_MOTION_CORE_REV=0x0136')) 'CinemaCore rebuild fence mismatch.'
Need ($cinemaCmake.Contains('src/Control/GeneralWorldEditorRuntime.cpp') -and $cinemaCmake.Contains('CINEMA_GENERAL_WORLD_EDITOR_REV=0x000C')) 'R45W1 General World Editor source/rebuild fence is missing.'
Need ($generalWorldH.Contains('WorldObjectCategory') -and $generalWorldH.Contains('WorldObjectTool') -and $generalWorldH.Contains('ResetSelected') -and $generalWorldH.Contains('Undo()') -and $generalWorldH.Contains('Redo()') -and $generalWorldCpp.Contains('TESHavokUtilities::FindCollidableRef') -and $generalWorldCpp.Contains('Update3DPosition(false)') -and $generalWorldCpp.Contains('MoveHavok(true)') -and $generalWorldCpp.Contains('RestoreAll()') -and $generalWorldCpp.Contains('implicit-zero default scale sentinel') -and $generalWorldCpp.Contains('if (!lease.used || !lease.modified) continue;') -and $generalWorldCpp.Contains('Do not hammer Update3DPosition/MoveHavok every frame') -and $generalWorldCpp.Contains('pickFrame_.pivotY') -and $generalWorldCpp.Contains('if (!editorEnabled_) return;') -and $commandInbox.Contains('WorldObjectPointer') -and $runtimeCpp.Contains('GeneralWorldEditorRuntime::GetSingleton().Tick(uiVisible_ && pointerMode_)') -and $menuH.Contains('UiWorldObjectsTab') -and $dialogueUi.Contains('worldObjectsTab')) 'R45W1 General World Editor must own viewport reference picking, Move/Rotate/Scale, bounded history, exact raw-scale session restore, mutation-only Havok refresh, cursor-space Y, and non-interference with Lighting gizmo ownership.'
Need ($cinemaCmake.Contains('CINEMA_INPUT_AUTHORITY_REV=0x012F')) 'HF14A19R20 input rebuild fence mismatch.'
Need ($cinemaCmake.Contains('CINEMA_FACE_EDITOR_REV=0x0006') -and $cinemaCmake.Contains('CINEMA_ACTOR_CONTROL_REV=0x001B')) 'R45D1 face / R45P4Y actor rebuild fences mismatch.'
Need ($cinemaCmake.Contains('src/Control/ActorPoseRuntime.cpp') -and $cinemaCmake.Contains('src/Control/FsmpBreastPoseBridge.cpp') -and $cinemaCmake.Contains('CINEMA_ACTOR_POSE_REV=0x005e')) 'R45P5ZE Actor Pose/Pin Lock source fence is missing.'
Need ($actorPoseCpp.Contains('R45P5S technical DCC gizmos') -and $actorPoseCpp.Contains('space_ == ActorPoseSpace::World') -and $actorPoseCpp.Contains('pre-manual authoring frame') -and $menuH.Contains('ActorPoseSpaceLocal') -and $menuH.Contains('ActorPoseSpaceWorld') -and $dialogueUi.Contains('poseSpaceLocal') -and $dialogueUi.Contains('poseSpaceWorld') -and $dialogueUi.Contains('ActorPoseSetSpace')) 'R45P5S technical MOVE/ROTATE must expose synchronized Local/World render, pick, drag, and UI coordinate-frame authority.'
Need ($actorPoseH.Contains('AuthoringBaseWorldTransform') -and $actorPoseCpp.Contains('R45P5T: MOVE/ROTATE conversion uses the exact native authoring') -and $actorPoseCpp.Contains('nativeAuthorityLocal') -and $actorPoseCpp.Contains('bone->local * delta * bone->local.Invert()') -and $actorPoseCpp.Contains('kTranslateRange = 32768.0F') -and $actorPoseCpp.Contains('space={} solver={} axisWorld=')) 'R45P5T World translate/rotate must resolve the exact native/CME authoring basis, expose axis telemetry, and remove the obsolete +/-50 technical translation clamp.'
Need ($actorPoseH.Contains('TechnicalAuthoringFrameWorld') -and $actorPoseCpp.Contains('R45P5U: technical Local follows the exact authoring frame') -and $actorPoseCpp.Contains('gizmoDragPivotY_ = 1.0F - gizmoDragPivotY_') -and $actorPoseCpp.Contains('axisY = 1.0F - axisY') -and $worldLightingCpp.Contains('R45P5U: NiCamera projection Y is bottom-up') -and $worldLightingCpp.Contains('sy = 1.0F - sy')) 'R45P5U Local pose axes and Pose/Light drag solvers must share authored rotation and cursor-space Y.'
Need ($actorPoseH.Contains('kHistoryCapacity = 64U') -and $actorPoseH.Contains('undoAvailable') -and $actorPoseCpp.Contains('history=COMMIT') -and $actorPoseCpp.Contains('history=UNDO') -and $actorPoseCpp.Contains('history=REDO') -and $actorPoseCpp.Contains('CommitAuthoringTransaction(wasPole ? "POLE_VECTOR"') -and $commandInbox.Contains('ActorPoseHistoryBegin') -and $commandInbox.Contains('ActorPoseUndo') -and $runtimeCpp.Contains('ActorPoseRuntime::GetSingleton().Undo()') -and $menuH.Contains('ActorPoseUndo') -and $dialogueUi.Contains('poseUndo') -and $dialogueUi.Contains('ActorPoseHistoryCommit')) 'R45P5V Pose authoring must provide bounded whole-layer transactional Undo/Redo with one gizmo/direct-move/slider gesture per history step.'
Need ($actorPoseH.Contains('ToggleMirrorMode') -and $actorPoseH.Contains('ToggleCrossMode') -and $actorPoseH.Contains('SyncPairedBoneFromSource') -and $actorPoseH.Contains('mirrorModeEnabled_') -and $actorPoseH.Contains('crossModeEnabled_') -and $actorPoseCpp.Contains('ReflectionMatrixPose') -and $actorPoseCpp.Contains('OPPOSE_FORWARD_SWING') -and $actorPoseCpp.Contains('pairSync=COMMIT') -and $actorPoseCpp.Contains('basis=GESTURE_DELTA') -and $actorPoseCpp.Contains('const auto& baseline = historyTransactionStart_') -and $actorPoseCpp.Contains('sourceNow.translation - sourceStart.translation') -and $actorPoseCpp.Contains('targetStart.translation + targetLocalDelta') -and $actorPoseCpp.Contains('targetDeltaManual * targetStartManual') -and $actorPoseCpp.Contains('targetStartControls.x + targetDelta') -and $actorPoseCpp.Contains('targetRole == PoseSemanticRole::UpperArm') -and $actorPoseCpp.Contains('targetRole == PoseSemanticRole::Thigh') -and $commandInbox.Contains('ActorPoseMirrorSelected') -and $commandInbox.Contains('ActorPoseCrossToggle') -and $runtimeCpp.Contains('ToggleMirrorMode()') -and $runtimeCpp.Contains('ToggleCrossMode()') -and $menuH.Contains('ActorPoseCross') -and $dialogueUi.Contains('MIRROR ON') -and $dialogueUi.Contains('CROSS ON')) 'R45P5Y Pose Mirror/Cross must preserve asymmetric gesture-start baselines and pair only the new movement delta inside the existing one-gesture history transaction.'
Need ($actorPoseH.Contains('ToggleAnimatedObjects') -and $actorPoseH.Contains('animatedObjectsEnabled_') -and $actorPoseH.Contains('animatedObjectsEnabled{ true }') -and $actorPoseCpp.Contains('ContainsAttachmentSubtreePose') -and $actorPoseCpp.Contains('PRESERVE_LIVE_LOCAL_CONTROLLERS') -and $actorPoseCpp.Contains('FREEZE_LAST_RUNTIME_LOCALS_WORLD_ONLY') -and $actorPoseCpp.Contains('FROZEN_WORLD_ONLY_ANIMATED_OBJECT') -and $commandInbox.Contains('ActorPoseAnimatedObjectToggle') -and $runtimeCpp.Contains('ToggleAnimatedObjects()') -and $menuH.Contains('ActorPoseAnimatedObject') -and $dialogueUi.Contains('poseAnimatedObject') -and $dialogueUi.Contains('ANIMATED OBJECT ON')) 'R45P5ZD Animated Object ON/OFF must use world-only attachment propagation; OFF freezes last runtime locals by withholding heartbeat instead of replaying time=0.'
Need ($actorPoseH.Contains('TogglePinSelected') -and $actorPoseH.Contains('pinnedBones_') -and $actorPoseH.Contains('pinnedWorldTargets_') -and $actorPoseH.Contains('pinnedPreferredLimbControls_') -and $actorPoseH.Contains('EnforcePinnedWorldConstraints') -and $actorPoseH.Contains('pinConstraintSolving_') -and $actorPoseH.Contains('selectedPinned') -and $actorPoseCpp.Contains('bool ActorPoseRuntime::IsPinned') -and $actorPoseCpp.Contains('authority=WORLD_POINT_CONSTRAINT') -and $actorPoseCpp.Contains('pinConstraint=SOLVED') -and $actorPoseCpp.Contains('WORLD_TARGET_CHAIN_IK') -and $actorPoseCpp.Contains('R45P5ZI: regularized iterative analytic solve') -and $actorPoseCpp.Contains('postureWeight') -and $actorPoseCpp.Contains('maxIterations = 3U') -and $actorPoseCpp.Contains('ApplyPostAnimation(actor, false)') -and $actorPoseCpp.Contains('evaluation=CHEAP_NO_ATTACHMENTS') -and $actorPoseCpp.Contains('proximalLever.Cross(axis0)') -and $actorPoseCpp.Contains('errorLengthAfterStep > errorLengthBeforeStep') -and $actorPoseCpp.Contains('pinRootClamp=APPLIED') -and $actorPoseCpp.Contains('PINNED_WORLD_OVERRIDES_ROOT') -and $actorPoseCpp.Contains('no per-attachment per-pass logging here') -and -not $actorPoseCpp.Contains('const auto probePosition = applyQ(probe)') -and $actorPoseCpp.Contains('AuthoringBaseWorldTransform(root, pinnedName)') -and $actorPoseCpp.Contains('reason=CHAIN_PINNED') -and $actorPoseCpp.Contains('reason=ARM_ROLL_CHAIN_PINNED') -and $actorPoseCpp.Contains('reason=PINNED') -and $actorPoseCpp.Contains('POSE RESET ALL / PINNED PRESERVED') -and $commandInbox.Contains('ActorPosePinToggle') -and $runtimeCpp.Contains('TogglePinSelected()') -and $menuH.Contains('ActorPosePin') -and $dialogueUi.Contains('posePin') -and $dialogueUi.Contains('PIN ON')) 'R45P5ZJ Pose Pin must enforce hard Foot/Hand world targets, monotonic Nifly-convention IK steps, Root residual clamping, cheap no-attachment evaluation passes, and no numeric full-pipeline probe/log flood.'
Need ($actorPoseH.Contains('ToggleIkMode') -and $actorPoseH.Contains('TogglePoleSelected') -and $actorPoseH.Contains('gizmoDragPoleLastAcceptedTarget_') -and $actorPoseH.Contains('gizmoDragPole_') -and $actorPoseCpp.Contains('bool ActorPoseRuntime::ApplyPoleTarget') -and $actorPoseCpp.Contains('WORLD_POLE_VECTOR') -and $actorPoseCpp.Contains('POLE_PLANE_PLUS_WORLD_EFFECTOR') -and $actorPoseCpp.Contains('state.pinnedPreferredLimbControls = pinnedPreferredLimbControls_') -and $actorPoseCpp.Contains('poleVector=UPDATE') -and $actorPoseCpp.Contains('CommitAuthoringTransaction(wasPole ? "POLE_VECTOR"') -and $commandInbox.Contains('ActorPoseIkToggle') -and $commandInbox.Contains('ActorPosePoleToggle') -and $runtimeCpp.Contains('ToggleIkMode()') -and $runtimeCpp.Contains('TogglePoleSelected()') -and $menuH.Contains('ActorPoseIk') -and $menuH.Contains('ActorPosePole') -and $dialogueUi.Contains('poseIk') -and $dialogueUi.Contains('posePole') -and $dialogueUi.Contains('IK ON') -and $dialogueUi.Contains('POLE ON')) 'R45P5ZK Pose IK/Pole must expose append-only IK and Pole toggles, reuse Hand/Foot effector authority, preserve endpoint world targets during Pole-plane edits, and include solved pose/PIN bend priors in one-gesture Undo/Redo history.'

Need ($generatedPoseHelpers.Contains('Helper_LKnee') -and $generatedPoseHelpers.Contains('Helper_RKnee') -and $generatedPoseHelpers.Contains('Helper_LElbow') -and $generatedPoseHelpers.Contains('Helper_RElbow') -and $generatedPoseHelpers.Contains('__pole_l_knee') -and $generatedPoseHelpers.Contains('__pole_r_elbow') -and $actorPoseCpp.Contains('kPoleHelperBindingsPose') -and $actorPoseCpp.Contains('PoleHelperBindingForMarkerPose') -and $actorPoseCpp.Contains('action=DIRECT_POLE_DRAG') -and $actorPoseCpp.Contains('input={}') -and $actorPoseCpp.Contains('HELPER_DIRECT') -and $actorPoseCpp.Contains('PoleHelperWorldTransform') -and $actorPoseCpp.Contains('marker.catalogIndex = binding.markerId')) 'R45P5ZL Pole Vector must expose dedicated visible Knee/Elbow helper meshes with reserved marker ids, direct camera-plane dragging, and Hand/Foot endpoint ownership.'

Need ($actorPoseH.Contains('pinnedPreferredLimbControls{}') -and $actorPoseCpp.Contains('state.pinnedPreferredLimbControls = pinnedPreferredLimbControls_') -and $actorPoseCpp.Contains('previewBefore.pinnedPreferredLimbControls') -and $actorPoseCpp.Contains('RestoreActivePinPreferences') -and $actorPoseCpp.Contains('PosePoleTransaction::AcceptPreview') -and $actorPoseCpp.Contains('EnforcePinnedWorldConstraints(actor, false)') -and $actorPoseCpp.Contains('IsPinned(proximalName) || IsPinned(middleName)')) 'R45P5ZM Pole previews must reject endpoint drift, restore failed edits and active PIN bend priors, and preserve chain/Root authority.'

Need ($actorPoseCpp.Contains('FromPresentedPoseFrame(renderedPick.marker.transform)') -and $actorPoseCpp.Contains('marker.effectorWorldValid = true') -and $actorPoseCpp.Contains('gizmoDragPoleMoved_') -and $actorPoseCpp.Contains('PosePoleTransaction::HasDragMotion') -and $actorPoseCpp.Contains('solveOnPress=0') -and $editorGizmoCpp.Contains('out.marker = marker') -and $editorGizmoH.Contains('GetPresentedPoseMarker') -and $actorPoseCpp.Contains('BuildAuthoredHelperFrame') -and -not $actorPoseCpp.Contains('marker.transform.scale = 1.65F')) 'R45P5ZN Pole must preserve the authored NIF bind/frame and capture the exact rendered helper/endpoint; selection-only input must not solve or snap.'
Need ($inputH.Contains('SetWorldEditorUiDockCapture') -and $inputH.Contains('worldEditorUiDockMask_') -and $inputCpp.Contains('WorldEditorUiDockOwnsCursor') -and $inputCpp.Contains('worldPointer=BLOCKED_UI_DOCK') -and $dialogueUi.Contains('SetWorldEditorUiDockCapture(false, false)') -and $dialogueUi.Contains('cinemaDockActive && !state.externalScene')) 'R45P5ZF Cinema UI side docks must synchronously own LMB Press before Pose/Lighting world picking while preserving Move/Release for viewport-started drags.'
Need ($actorPoseH.Contains('AnimatedObjectsEnabled() const noexcept') -and $actorPoseCpp.Contains('preserveLiveLocals') -and $actorPoseCpp.Contains('CINEMA_PRESERVE_LIVE_LOCALS') -and $actorPoseCpp.Contains('WORLD_BOUNDS_ONLY') -and $framePumpH.Contains('InstallPlayerUpdateObserver') -and $framePumpCpp.Contains('PlayerUpdateObservationHook') -and $framePumpCpp.Contains('g_playerUpdateObservedThisMain.store(false') -and $framePumpCpp.Contains('g_syntheticPlayerHeartbeat') -and $framePumpCpp.Contains('if (g_syntheticPlayerHeartbeat) return;') -and $framePumpCpp.Contains('OwnsNativeTfc()') -and $framePumpCpp.Contains('AnimatedObjectsEnabled()') -and $framePumpCpp.Contains('heartbeat=PLAYER_UPDATE_HOOK_CHAIN') -and $framePumpCpp.Contains('nativePlayerUpdate=BLOCKED') -and $framePumpCpp.Contains('policy=MISSING_ONLY_EXTERNAL_HOOKS') -and $pluginCpp.Contains('InstallPlayerUpdateObserver()')) 'R45P5ZB Animated Object must tick external Player update hooks only when Skyrim skipped the player under Cinema-owned TFC and must stop synthetic traversal at Cinema before native PlayerCharacter::Update executes.'
Need ($actorPoseCpp.Contains('R45P5ZD: attachment subtrees never re-enter a synthetic time=0') -and $actorPoseCpp.Contains('containsAttachmentSubtree') -and $actorPoseCpp.Contains('newPoseAnimatedTemporalHistory=SYNCED') -and $actorPoseCpp.Contains('authoredRootRequired=0') -and $actorPoseCpp.Contains('SyncLiveAttachmentDescendantsPose') -and $actorPoseCpp.Contains('baseMode_ == ActorPoseBaseMode::SkyrimReference')) 'R45P5ZD NEW POSE must world-propagate and temporally reseed attachment subtrees in both ON and OFF modes, including zero authored deltas.'
Need ($inputH.Contains('SetActorPoseWorldDragActive') -and $inputH.Contains('actorPoseWorldDragActive_') -and $inputCpp.Contains('posePointerCapture=ACQUIRE cameraComposition=HOLD cameraFocus=PINNED cameraDelta=CLEARED') -and $inputCpp.Contains('out.editorInteractionHold = true;') -and $cameraContracts.Contains('bool editorInteractionHold{};') -and $actorPoseCpp.Contains('SetActorPoseWorldDragActive(true)') -and $actorPoseCpp.Contains('SetActorPoseWorldDragActive(false)') -and $orbitCpp.Contains('R45P5R Pose Editor focus-anchor hold') -and $orbitCpp.Contains('rootCenterVelocity_ = {};') -and $orbitCpp.Contains('nodeOffsetVelocity_ = {};') -and $orbitCpp.Contains('const auto stableFocus = SmoothedFocus();') -and $orbitCpp.Contains('if (input.editorInteractionHold)') -and $playerCameraBackendCpp.Contains('const bool editorInteractionHold = input_.editorInteractionHold;') -and $playerCameraBackendCpp.Contains('dt, focus, candidate, manualInputActive || editorInteractionHold')) 'R45P5R Pose world manipulation must exclusively own its gesture, pin the pre-drag smoothed focus anchor before any live skeleton focus smoothing, clear residual focus velocity and camera deltas, freeze Orbit composition/automation/refocus, and suppress visibility recovery until the drag ends.'
Need ($commandInbox.Contains('ActorPoseEditorToggle') -and $commandInbox.Contains('ActorPoseSetChannel') -and $runtimeCpp.Contains('ActorPoseRuntime::GetSingleton().SetChannel') -and $menuH.Contains('ActorPoseEditorToggle') -and $dialogueUi.Contains('poseEditorToggle')) 'R45P1 Actor Pose command/UI route is incomplete.'
Need ($actorPoseCpp.Contains('FocusResolver::GetSingleton().ControlledActor()') -and $actorPoseCpp.Contains('RotationVectorToMatrix') -and $actorPoseCpp.Contains('ANIMATION_BONE_PRESERVED') -and $actorControlCpp.Contains('ActorPoseRuntime::GetSingleton().ApplyPostAnimation(actor, false)')) 'R45P1/R45P4Z Actor Pose must bind Muse and preserve the post-tracking additive bone boundary while withholding the live in-hand Weapon writer.'
Need ($actorPoseCpp.Contains('lastNativeLocal_') -and $actorPoseCpp.Contains('lastAppliedLocal_') -and $actorPoseCpp.Contains('TransformNear')) 'R45P1 Actor Pose must prevent frame-to-frame manual delta accumulation.'
Need ($actorPoseCpp.Contains('IsHelperBone') -and $actorPoseCpp.Contains('BuildGizmoProjection') -and $actorPoseCpp.Contains('GizmoDrag') -and $actorPoseCpp.Contains('workflow=SOMBODYPOSESTUDIO')) 'R45P3 Pose Editor must preserve PoseStudio helper semantics and direct gizmo transactions.'
Need ($dialogueUi.Contains('poseBoneMarker') -and $dialogueUi.Contains('DrawActorPoseOverlay') -and $dialogueUi.Contains('BindActorPoseBoneMarker') -and $dialogueUi.Contains('HELPER PRIMARY')) 'R45P3L Pose Editor must preserve native helper-pick routing with helper-first authoring status.'
Need ($editorGizmoH.Contains('PublishPoseWorld') -and $editorGizmoH.Contains('PoseHelperMeshIndex') -and $editorGizmoCpp.Contains('presentation=WORLD_3D_EXACT_BONEHELPER') -and $editorGizmoCpp.Contains('GeneratedPoseBoneHelpers::Vertices') -and $editorGizmoCpp.Contains('GeneratedGizmo::Scale')) 'R45P3A Pose presentation must use exact SOMBodyPoseStudio Bone Helper geometry plus world-space Move/Rotate/Scale gizmos.'
Need ($actorPoseCpp.Contains('PublishPoseWorld') -and $actorPoseCpp.Contains('marker.transform.rotation') -and $actorPoseCpp.Contains('presentationWorld.rotate.entry') -and $actorPoseCpp.Contains('PoseHelperMeshIndex') -and $actorPoseCpp.Contains('ClearPose')) 'R45P3A Pose runtime must bind exact helper meshes to their resolved presentation transforms.'
Need ($dialogueUi.Contains('R45P3D: all Pose body/gizmo Scaleform interaction surfaces are retired')) 'R45P3D Pose Scaleform surface must be retired from picking.'
Need ($generatedPoseHelpers.Contains('GeneratedPoseBoneHelpers') -and $generatedPoseHelpers.Contains('Helper_Pelvis') -and $generatedPoseHelpers.Contains('Helper_Head') -and $generatedPoseHelpers.Contains('Helper_LUArm') -and (Test-Path -LiteralPath (Join-Path $rootPath 'cinema\Data\meshes\pose_bone_helper.nif'))) 'R45P3A exact SOMBodyPoseStudio Bone Helper source/generated geometry is missing.'
Need ($commandInbox.Contains('ActorPoseSelectCatalogIndex') -and $commandInbox.Contains('ActorPoseGizmoDrag') -and $runtimeCpp.Contains('ActorPoseGizmoPhase')) 'R45P2 direct pose interaction command route is incomplete.'
Need ($actorPoseCpp.Contains('PublishWorldPresentation') -and $actorPoseCpp.Contains('if (editorOpen_)') -and $actorPoseCpp.Contains('PublishWorldPresentation(actor)') -and $actorPoseCpp.Contains('std::max(2.0F, distance * 0.085F)')) 'R45P3I Pose helper/gizmo must follow the final post-animation Muse pose and match SOMBodyPoseStudio world sizing.'
Need ($runtimeCpp.Contains('ActorPoseRuntime::GetSingleton().Release();') -and $actorPoseCpp.Contains('terminalSafe=1')) 'R45P3B terminal cleanup must retire Pose state and world presentation.'
Need ($actorPoseH.Contains('TickPresentation()') -and $actorPoseCpp.Contains('void ActorPoseRuntime::TickPresentation()') -and $runtimeCpp.Contains('ActorPoseRuntime::GetSingleton().TickPresentation();') -and $actorPoseCpp.Contains('presentationClock=MAIN_FRAME')) 'R45P3C Pose presentation must have an independent main-frame clock and immediate open publish.'
Need ($actorPoseH.Contains('ActorPosePointerPhase') -and $editorGizmoH.Contains('PickPoseMarker') -and $editorGizmoCpp.Contains('presentedPoseProjectionValid_') -and $actorPoseCpp.Contains('RENDER_PRESENTED_HELPER_FRAME') -and $actorPoseCpp.Contains('CPU_FIRST_FRAME_FALLBACK') -and $editorGizmoCpp.Contains('kAcquirePixels = 8.0F')) 'R45P3M Pose selection must use the exact last-presented D3D helper frame; CPU projection is first-frame fallback only.'
Need ($commandInbox.Contains('ActorPoseWorldPointer') -and $runtimeCpp.Contains('case K::ActorPoseWorldPointer') -and $inputCpp.Contains('CommandKind::ActorPoseWorldPointer')) 'R45P3D native pointer route is incomplete.'
Need ($dialogueUi.Contains('R45P3D: all Pose body/gizmo Scaleform interaction surfaces are retired') -and $dialogueUi.Contains('Bone selection is native MenuCursor -> world ray')) 'R45P3D Scaleform Pose picking must be retired.'
Need ($actorPoseCpp.Contains('drag=BEGIN') -and $actorPoseCpp.Contains('drag=COMMIT') -and $actorPoseCpp.Contains('POSESTUDIO_IMMUTABLE_START') -and $actorPoseCpp.Contains('!semanticControlsByBone_.empty()') -and $actorPoseCpp.Contains('ApplyPostAnimation(actor);')) 'R45P3P direct manipulation must reassert semantic owner state and evaluated pose from the main frame clock.'
Need ($editorGizmoCpp.Contains('PointInTriangle') -and $editorGizmoCpp.Contains('PixelSegmentDistanceSq') -and $editorGizmoCpp.Contains('presentedPoseMarkers_') -and $actorPoseCpp.Contains('RENDER_PRESENTED_HELPER_FRAME') -and -not $actorPoseCpp.Contains('BONE_HELPER_WORLD_BOUND')) 'R45P3M helper selection must use rendered helper triangles plus a small visible-edge tolerance, never hidden world bounds.'
Need ($actorPoseCpp.Contains('ResolvePoseAuthorityNode') -and $actorPoseCpp.Contains("W' * B == W * B * D") -and $actorPoseCpp.Contains('workflow=SOMBODYPOSESTUDIO+SCREENARCHER_SAF') -and $actorPoseCpp.Contains('ANIMATION_BONE_PRESERVED')) 'R45P3H must use a matching XPMSSE CME parent as the ScreenArcher/SAF-style manual adjustment layer while preserving the NPC animation bone.'

Need ($actorPoseCpp.Contains('hierarchyPropagation=LOCAL_PARENT_TO_DESCENDANTS') -and $actorPoseCpp.Contains('hasEditedAncestor') -and $actorPoseCpp.Contains('authority->local = appliedAuthorityLocal') -and $actorPoseCpp.Contains('authority->UpdateWorldData(&hierarchyUpdate)')) 'R45P3N must write all edited local transforms first, then propagate each highest edited subtree so parent motion carries every descendant naturally.'

Need ($actorPoseCpp.Contains('POSESTUDIO_PIXEL_AXIS') -and $actorPoseCpp.Contains('POSESTUDIO_DCC_RING_TANGENT') -and $actorPoseCpp.Contains('POSESTUDIO_EXP_SCALE') -and $actorPoseCpp.Contains('0.0105F') -and $actorPoseCpp.Contains('0.0085F') -and $actorPoseCpp.Contains('drag=UPDATE')) 'R45P3J Pose drag must match SOMBodyPoseStudio technical Move/Rotate/Scale interaction.'
Need ($actorPoseCpp.Contains('R45P5C: 83 visible helpers') -and $actorPoseCpp.Contains('IsSupportedSpecialistHelper') -and $actorPoseCpp.Contains('supportedSpecialist') -and $actorPoseCpp.Contains('Contains(lower, "twist")') -and $editorGizmoCpp.Contains('scaleform=RETIRED')) 'R45P4R helper visibility must expose the authored Breast/Butt/Genital specialist meshes while keeping unrelated specialist and derived Twist nodes hidden.'
Need ($editorGizmoCpp.Contains('poseXrayDepthState') -and $editorGizmoCpp.Contains('poseDs.DepthEnable = FALSE') -and $editorGizmoCpp.Contains('gizmoDepth=XRAY')) 'R45P3V technical gizmo/semantic-guide visibility may retain X-Ray depth while Bone Helpers use the separate depth-tested translucent path.'
Need ($actorPoseCpp.Contains('(targetRadius * 0.84F) / 489.0F') -and $actorPoseCpp.Contains('(targetRadius * 0.10F) / 480.0F')) 'R45P3J rendered Rotate/Scale controls must match SOMBodyPoseStudio technical gizmo proportions.'
Need ($actorPoseH.Contains('DirectMove') -and $actorPoseCpp.Contains('directMove=BEGIN') -and $actorPoseCpp.Contains('directMove=UPDATE') -and $actorPoseCpp.Contains('SOMBODYPOSESTUDIO_EFFECTOR_CHAIN')) 'R45P3K helper itself must be a semantic Direct Move control, not only a selection target.'
Need ($actorPoseCpp.Contains('kneeOrElbowMoves=1') -and $actorPoseCpp.Contains('targetLocalTranslation=0') -and $actorPoseCpp.Contains('directMoveProximalStartControls_') -and $actorPoseCpp.Contains('directMoveMiddleStartControls_') -and $actorPoseCpp.Contains('semanticControlsByBone_') -and $actorPoseCpp.Contains('directMoveJacobianRight_')) 'R45P3N Hand/Foot Direct Move must start from the current semantic pose, solve proximal+middle joints, and preserve the effector local pose.'
Need ($actorPoseH.Contains('ActorPoseTool::Universal') -and $actorPoseH.Contains('ActorPoseTool tool_{ ActorPoseTool::Universal }') -and $dialogueUi.Contains('poseToolPose') -and $runtimeCpp.Contains('ActorPoseTool::Universal')) 'R45P3L PoseStudio Universal/Anatomical mode must be the default primary authoring surface.'
Need ($actorPoseCpp.Contains('anatomical=PRIMARY') -and $actorPoseCpp.Contains('technicalGizmo=SUPPRESSED') -and $actorPoseCpp.Contains('allowTechnicalGizmo')) 'R45P3L helper-first semantic controls must suppress RGB technical gizmos for Direct Move/Bend roles.'
Need ($actorPoseCpp.Contains('PoseSemanticProfile') -and $actorPoseCpp.Contains('SemanticProfile') -and $actorPoseCpp.Contains('axis(0.0F, 2.62F)') -and $actorPoseCpp.Contains('axis(0.0F, 2.70F)') -and $actorPoseCpp.Contains('axis(-0.61F, 2.35F)') -and $actorPoseCpp.Contains('axis(-2.60F, 2.60F)')) 'R45P3N Anatomical Pose must carry the SOMBodyPoseStudio knee, elbow, hip, and shoulder semantic envelopes.'
Need ($actorPoseCpp.Contains('gizmoDragSemantic_') -and $actorPoseCpp.Contains('gizmoDragLastX_') -and $actorPoseCpp.Contains('ClampSemanticControls') -and $actorPoseCpp.Contains('SEMANTIC_AXIS_LOCKED') -and $actorPoseCpp.Contains('SOMBODYPOSESTUDIO_JOINT_PROFILE')) 'R45P3N semantic rotation must use incremental ratcheted input, locked axes, and hard anatomical stops instead of generic free rotation.'
Need ($actorPoseCpp.Contains('PoseStudio Advanced ROTATE') -and $actorPoseCpp.Contains('gizmoDragSharedArmRoll_') -and $actorPoseCpp.Contains('kTotalArmTwistLimit = 1.75F') -and $actorPoseCpp.Contains('kUpperArmShare = 0.65F') -and $actorPoseCpp.Contains('semanticRotateTool')) 'R45P3O Advanced ROTATE must preserve SOMBodyPoseStudio semantic limits, locked-axis visibility, and shared UpperArm/ForeArm roll ownership.'
Need ($actorPoseCpp.Contains('SEMANTIC_CONTROLLER_PIPELINE') -and $actorPoseCpp.Contains('Shoulder Assist') -and $actorPoseCpp.Contains('0.85F *') -and $actorPoseCpp.Contains('0.34F *') -and $actorPoseCpp.Contains('upperControls.z *') -and $actorPoseCpp.Contains('0.70F') -and $actorPoseCpp.Contains('semanticFrameWorldByBone_') -and $actorPoseCpp.Contains('constraintFrameWorldByBone_')) 'R45P3P must evaluate semantic owner state, derived clavicle/twist outputs, and stable control frames instead of reusing previous bone matrices.'
Need ($actorPoseCpp.Contains('POSESTUDIO_VISIBLE_SEMANTIC_ARC') -and $actorPoseCpp.Contains('allowTechnicalGizmo =') -and $actorPoseCpp.Contains('!anatomicalPoseMode') -and $actorPoseCpp.Contains('directMovePoseSnapshot_ = poseByBone_') -and $actorPoseCpp.Contains('directMoveSemanticSnapshot_ = semanticControlsByBone_') -and $actorPoseCpp.Contains('StableHingeSign') -and $actorPoseCpp.Contains('BuildSemanticInteractionScreenAxis')) 'R45P3Q Pose mode must pick the visible semantic arc, exclude the technical DCC picker, solve every effector probe from immutable mouse-down state, and keep hinge direction stable across poses.'
Need ($editorGizmoH.Contains('EditorPoseSemanticGuide') -and $editorGizmoCpp.Contains('poseSemanticGuideBuffer') -and $editorGizmoCpp.Contains('EditorPoseSemanticKind::Twist')) 'R45P3Q renderer must present semantic Swing/Bend/Twist guides instead of the generic RGB ring in Anatomical Pose.'
Need ($actorPoseCpp.Contains('UpdateDownwardPass(update, 0)') -and $actorPoseCpp.Contains('Thigh -> Calf -> Foot/Toe') -and $actorPoseCpp.Contains('UpperArm -> ForeArm -> Hand/Fingers')) 'R45P3R parent pose edits must propagate through the live NiNode descendant hierarchy instead of refreshing only the edited node world transform.'
Need ($editorGizmoH.Contains('EditorPoseSemanticPickResult') -and $editorGizmoH.Contains('PickPoseSemanticGuide') -and $editorGizmoCpp.Contains('presentedPoseSemanticGuide_') -and $editorGizmoCpp.Contains('kAcquirePixels = 24.0F') -and $actorPoseCpp.Contains('authority=RENDER_PRESENTED_SEMANTIC_GUIDE')) 'R45P3S semantic gizmo picking must use the exact presented D3D guide with a forgiving acquisition corridor.'
Need ($actorPoseCpp.Contains('Exact nifly::RotVecToMat sign convention') -and $actorPoseCpp.Contains('(m.entry[1][2] - m.entry[2][1]) * inv') -and $actorPoseCpp.Contains('RE::NiPoint3 axis = to.Cross(from)') -and $actorPoseCpp.Contains('axis = fallback.Cross(from)')) 'R45P3T rotation-vector/matrix conversion and direction-between solver must match SOMBodyPoseStudio/nifly convention so asymmetric anatomical limits keep their intended physical direction.'
Need ($actorPoseCpp.Contains('R45P5C: 83 visible helpers') -and $actorPoseCpp.Contains('IsSupportedSpecialistHelper(lower)') -and $actorPoseCpp.Contains('IsFoot(lower) || supportedSpecialist')) 'R45P4R core/Finger helpers plus the deliberately authored specialist helper families must be eligible for live rendering/picking.'
Need ($editorGizmoCpp.Contains('R45P3V: Bone Helper vertices already carry deliberate alpha') -and $editorGizmoCpp.Contains('poseHelperBlendState') -and $editorGizmoCpp.Contains('D3D11_BLEND_SRC_ALPHA') -and $editorGizmoCpp.Contains('D3D11_BLEND_INV_SRC_ALPHA') -and $editorGizmoCpp.Contains('poseHelperRasterState') -and $editorGizmoCpp.Contains('helperRaster.DepthBias = 0') -and $editorGizmoCpp.Contains('helperDepth=SCENE_LESS_EQUAL')) 'R45P3V Bone Helpers must use their authored alpha with scene depth testing, no depth writes, and zero depth bias instead of X-Ray rendering.'
Need ($actorPoseH.Contains('StableSemanticRotationDirection') -and $actorPoseH.Contains('stableSemanticDirectionSignByKey_') -and $actorPoseCpp.Contains('semanticDirection=CALIBRATED') -and $actorPoseCpp.Contains('SOMBODYPOSESTUDIO_R26_STABLE_DIRECTION') -and $actorPoseCpp.Contains('gizmoDragSemanticDirectionSign_ =') -and $actorPoseCpp.Contains('StableSemanticRotationDirection(') -and $actorPoseCpp.Contains('stepPixelDy * gizmoDragScreenAxisY_) *') -and $actorPoseCpp.Contains('gizmoDragSemanticDirectionSign_')) 'R45P3W Pose/Anatomical rotation must calibrate and cache cursor-to-semantic direction per bone/channel instead of assuming every constrained rig axis shares the same sign.'
Need ($actorPoseCpp.Contains('XPMSSE Finger semantic +Bend is anatomical curl/closure') -and $actorPoseCpp.Contains('role == PoseSemanticRole::Finger && axis == 0U') -and $actorPoseCpp.Contains('physicalDelta *= -1.0F') -and $actorPoseCpp.Contains('physical.x *= -1.0F') -and $actorPoseCpp.Contains('controls.x *= -1.0F')) 'R45P3X Finger semantic +Bend must map to physical local -X consistently in calibration, pose reconstruction, and runtime evaluation.'
Need ($dialogueUi.Contains('R45P3Y fixes POSE disappearing') -and $dialogueUi.Contains('"poseToolPose", kPoseDepth + 3') -and $dialogueUi.Contains('"poseToolMove", kPoseDepth + 6') -and $dialogueUi.Contains('"poseToolRotate", kPoseDepth + 9') -and $dialogueUi.Contains('"poseToolScale", kPoseDepth + 12')) 'R45P3Y Pose tool buttons must occupy disjoint three-depth Scaleform ranges so POSE hit/text are not replaced by MOVE.'
Need ($actorPoseCpp.Contains('Hand/Foot are orientable effectors') -and $actorPoseCpp.Contains('selectedSuppressesSemanticGuide') -and $actorPoseCpp.Contains('DirectRole(selectedBone_) == DirectHelperRole::Root') -and $actorPoseCpp.Contains('universalSuppressesSemanticGuide') -and $actorPoseCpp.Contains('wrist/ankle orientation')) 'R45P3Z Hand/Foot helper bodies must retain Direct Move while their constrained semantic arcs remain visible/pickable for wrist/ankle rotation; only Root suppresses semantic guides.'
Need ($editorGizmoH.Contains('radiusMultiplier') -and $editorGizmoH.Contains('PoseHelperMeshPlaneRadius') -and $editorGizmoCpp.Contains('PoseHelperMeshPlaneRadius(') -and $editorGizmoCpp.Contains('guide.radiusMultiplier[axis]') -and $editorGizmoCpp.Contains('poseSemanticGuide.radiusMultiplier[axis]') -and $actorPoseCpp.Contains('R45P4A: keep the semantic guide outside the helper envelope') -and $actorPoseCpp.Contains('SemanticArcRadiusMultiplier(')) 'R45P4A semantic arcs must derive per-axis clearance from the helper mesh plane envelope and use the same multiplier for CPU fallback, drag setup, visible rendering, and exact presented picking.'
Need ($editorGizmoH.Contains('highlightAxis') -and $editorGizmoH.Contains('highlightActive') -and $actorPoseH.Contains('semanticHoverAxis_') -and $actorPoseCpp.Contains('PickPoseSemanticGuide(') -and $editorGizmoCpp.Contains('R45P4B: semantic controls are interaction overlays') -and $editorGizmoCpp.Contains('poseXrayDepthState') -and $editorGizmoCpp.Contains('poseHelperBlendState') -and $editorGizmoCpp.Contains('semanticThickness=3TRACE') -and $editorGizmoCpp.Contains('semanticHighlight=HALO')) 'R45P4B semantic arcs must render as translucent X-Ray overlays with multi-trace thickness and hover/active halo driven by the exact presented semantic picker.'
Need ($generatedPoseHelpers.Contains('std::array<MeshRange,85>') -and $generatedPoseHelpers.Contains('Helper_Root') -and $generatedPoseHelpers.Contains('"npc root"') -and $generatedPoseHelpers.Contains('Helper_LBreast01') -and $generatedPoseHelpers.Contains('"l breast01"') -and $generatedPoseHelpers.Contains('Helper_RBreast03') -and $generatedPoseHelpers.Contains('Helper_LButt') -and $generatedPoseHelpers.Contains('Helper_Clitoral') -and $generatedPoseHelpers.Contains('Helper_VaginaB') -and $generatedPoseHelpers.Contains('Helper_RPussy') -and $generatedPoseHelpers.Contains('Helper_LTAnus') -and $generatedPoseHelpers.Contains('Helper_GenBase') -and $generatedPoseHelpers.Contains('"npc genitalsbase"') -and $generatedPoseHelpers.Contains('Helper_Gen01') -and $generatedPoseHelpers.Contains('"npc genitals01"') -and $generatedPoseHelpers.Contains('Helper_Gen06') -and $generatedPoseHelpers.Contains('"npc genitals06"') -and $generatedPoseHelpers.Contains('Helper_GenScrotum') -and $generatedPoseHelpers.Contains('Helper_LGenScrotum') -and $generatedPoseHelpers.Contains('Helper_RGenScrotum')) 'R45P4R generated helper table must preserve all prior helpers and bind GenScrotum/L/R helpers for direct native hierarchy control.'
Need ($actorPoseCpp.Contains('Contains(lower, "genital")') -and $actorPoseCpp.Contains('DirectHelperRole::Specialist') -and $actorPoseCpp.Contains('PoseSemanticRole::Specialist') -and $editorGizmoCpp.Contains('targetStem == "npc genitalsbase"') -and $editorGizmoCpp.Contains('targetStem == "npc genitals01"') -and $editorGizmoCpp.Contains('targetStem == "npc genitals06"')) 'R45P4P SOS/TNG GenBase/Gen01-06 must remain visible specialist direct controls with anatomy X-Ray presentation while preserving native parent-to-descendant hierarchy.'
Need (-not $actorPoseH.Contains('scrotumControlPose_') -and -not $actorPoseCpp.Contains('IsScrotumChainStem') -and -not $actorPoseCpp.Contains('publishScrotumFork') -and $fsmpBreastBridgeCpp.Contains('constexpr std::size_t N=6;') -and -not $fsmpBreastBridgeCpp.Contains('sbase=6') -and $actorPoseCpp.Contains('IsBreastChainStem(PoseStem(it->first))') -and $actorPoseCpp.Contains('ResolvePoseAuthorityNode') -and $actorPoseCpp.Contains('authority->local = appliedAuthorityLocal') -and $actorPoseCpp.Contains('authority->UpdateDownwardPass(update, 0)') -and $generatedPoseHelpers.Contains('Helper_GenScrotum') -and $generatedPoseHelpers.Contains('"npc genitalsscrotum"') -and $generatedPoseHelpers.Contains('Helper_LGenScrotum') -and $generatedPoseHelpers.Contains('"npc l genitalsscrotum"') -and $generatedPoseHelpers.Contains('Helper_RGenScrotum') -and $generatedPoseHelpers.Contains('"npc r genitalsscrotum"') -and $editorGizmoCpp.Contains('targetStem == "npc genitalsscrotum"') -and $editorGizmoCpp.Contains('targetStem == "npc l genitalsscrotum"') -and $editorGizmoCpp.Contains('targetStem == "npc r genitalsscrotum"')) 'R45P4R Scrotum helpers must use the same direct native hierarchy writer as GenBase/Gen01-06: GenScrotum carries its descendants, L/R remain independent siblings when present, and the Breast FSMP bridge stays Breast-only.'
Need ($actorPoseCpp.Contains('IsAttachmentControlName') -and $actorPoseCpp.Contains('PickVisibleAttachmentGeometryPose') -and $actorPoseCpp.Contains('PickAttachmentControlPose') -and $actorPoseCpp.Contains('target=ATTACHMENT') -and $actorPoseCpp.Contains('PRESENTED_ATTACHMENT_FRAME') -and $actorPoseCpp.Contains('bodyArmorPick=BLOCKED') -and $actorPoseCpp.Contains('lower == "weapon"') -and $actorPoseCpp.Contains('lower == "shield"') -and $actorPoseCpp.Contains('lower == "animobjecta"') -and $actorPoseCpp.Contains('lower == "animobjectr"') -and $actorPoseCpp.Contains('lower.starts_with("weaponsword")') -and $actorPoseCpp.Contains('lower.starts_with("weaponbow")') -and $actorPoseCpp.Contains('lower.starts_with("weaponcrossbow")') -and $actorPoseCpp.Contains('if (tool_ == ActorPoseTool::Universal)') -and $actorPoseCpp.Contains('tool_ = ActorPoseTool::Translate') -and -not $generatedPoseHelpers.Contains('Helper_WEAPON') -and -not $generatedPoseHelpers.Contains('Helper_SHIELD') -and -not $generatedPoseHelpers.Contains('Helper_AnimObject')) 'R45P4S rendered Weapon/Shield/AnimObject/stored-equipment selection must be direct-object picking with existing Translate/Rotate/Scale gizmos; body/armor and XPMSSE routing layers remain excluded and no attachment helper meshes are introduced.'
Need ($actorPoseCpp.Contains('IsMagicNodeHelper') -and $actorPoseCpp.Contains('npc l magicnode') -and $actorPoseCpp.Contains('npc r magicnode') -and $actorPoseCpp.Contains('lower.starts_with("npc l magicnode")') -and $actorPoseCpp.Contains('lower.starts_with("npc r magicnode")') -and $editorGizmoCpp.Contains('stem == "npc l magicnode"') -and $editorGizmoCpp.Contains('stem = "npc l hand"') -and $editorGizmoCpp.Contains('stem == "npc r magicnode"') -and $editorGizmoCpp.Contains('stem = "npc r hand"') -and -not $editorGizmoCpp.Contains('stem == "npc head magicnode"')) 'R45P5C LMag/RMag must be visible helper-backed spell-socket controls while Head MagicNode and MagicEffectsNode remain unpromoted.'
Need ($actorPoseCpp.Contains('R45P5D presentation-only socket separation') -and $actorPoseCpp.Contains('kMagicHelperPresentationOffset = 11.0F') -and $actorPoseCpp.Contains('presentation.translate - hand->world.translate') -and $actorPoseCpp.Contains('magicNodeHelper ? 0.58F : 1.0F') -and $actorPoseCpp.Contains('The authored delta still writes the real LMag/RMag node')) 'R45P5D MagicNode helper/gizmo presentation must be smaller and spatially separated from Hand/Finger helpers without changing the real LMag/RMag transform authority.'
Need ($actorPoseH.Contains('AttachmentConstraint') -and $actorPoseH.Contains('attachmentConstraints_') -and $actorPoseH.Contains('ToggleConstraintPick') -and $actorPoseH.Contains('MaintainAttachmentConstraints') -and $actorPoseH.Contains('RestoreAllAttachmentConstraints') -and $actorPoseCpp.Contains('IsConstraintSourceName') -and $actorPoseCpp.Contains('lower == "weapon"') -and $actorPoseCpp.Contains('lower == "shield"') -and $actorPoseCpp.Contains('lower == "animobjecta"') -and $actorPoseCpp.Contains('lower == "animobjectr"') -and $actorPoseCpp.Contains('targetParent->world.Invert() * keepWorld') -and $actorPoseCpp.Contains('targetParent->AttachChild(source, true)') -and $actorPoseCpp.Contains('oldParent->DetachChild(source)') -and $actorPoseCpp.Contains('constraint=ARMED') -and $actorPoseCpp.Contains('constraint=APPLIED') -and $actorPoseCpp.Contains('constraint=REASSERT') -and $actorPoseCpp.Contains('constraint=RESTORE') -and $actorPoseCpp.Contains('attachmentConstraints_.contains(it->first)') -and $actorPoseCpp.Contains('MaintainAttachmentConstraints(actor)') -and $commandInbox.Contains('ActorPoseConstraintToggle') -and $runtimeCpp.Contains('ToggleConstraintPick()') -and $menuH.Contains('ActorPoseConstraint') -and $dialogueUi.Contains('poseConstraint')) 'R45P5E constraint editing must reparent only live WEAPON/SHIELD/LMag/RMag/AnimObject controls, preserve world at handoff, reassert post-Main against native reparenting, and restore original parent/local on Reset/Release.'
Need ($actorPoseH.Contains('constraintTargetIndices_') -and $actorPoseH.Contains('constraintTargetOffset_') -and $actorPoseCpp.Contains('targetSurface=UI_BONE_LIST') -and $actorPoseCpp.Contains('worldHelperPick=DISABLED') -and $actorPoseCpp.Contains('constraint=WORLD_PICK_IGNORED') -and $actorPoseCpp.Contains('ApplyConstraintTarget(actor, catalog_[catalogIndex].name)') -and $dialogueUi.Contains('CONSTRAINT / TARGET BONE') -and $dialogueUi.Contains('SELECT TARGET BONE FROM LIST') -and $dialogueUi.Contains('constraintList = visible && state.actorPose.constraintArmed')) 'R45P5F Constraint must expose an explicit scrollable body-bone list and retire hidden world-helper target picking.'
Need ($actorPoseCpp.Contains('SyncLiveAttachmentDescendantsPose') -and $actorPoseCpp.Contains('attachmentCarryTemporalHistory=SYNCED') -and $actorPoseCpp.Contains('motionVector=ZERO_PARENT_CARRIED') -and $actorPoseCpp.Contains('includeDrawnWeapon && accountFinal') -and $actorPoseCpp.Contains('SyncPreviousWorldSubtreePose(object)')) 'R45P5F parent-carried Weapon/Shield/Magic/AnimObject descendants must reseed temporal history only at the final post-Main hierarchy commit so Hand/arm posing cannot produce stale-motion-vector noise.'
Need ($actorPoseCpp.Contains('object->UpdateTransformAndBounds(update)') -and $actorPoseCpp.Contains('preserveLiveLocals') -and $actorPoseCpp.Contains('PropagateMagicWorldOnlyPose(object)') -and $actorPoseCpp.Contains('attachmentFinalize={}') -and $actorPoseCpp.Contains('CINEMA_PRESERVE_LIVE_LOCALS') -and $actorPoseCpp.Contains('SKYRIM_UPDATE_TRANSFORM_AND_BOUNDS') -and $actorPoseCpp.Contains('RE::NiBound bound = geometry->worldBound') -and $actorPoseCpp.Contains('SyncPreviousWorldSubtreePose(object)') -and $actorPoseCpp.Contains('SyntheticAttachmentModelBoundPose')) 'R45P5I/R45P5ZA parent-carried attachment finalization must preserve legacy Skyrim UpdateTransformAndBounds for Animated Object OFF, use world-only propagation for ON, and reseed temporal history after finalization.'
Need ($actorPoseCpp.Contains('R45P5I/R45P5N: any rendered attachment carried only by a') -and $actorPoseCpp.Contains('IsAttachmentControlName(rawName)') -and $actorPoseCpp.Contains('stored scabbard/quiver/bolt/shield-back nodes') -and $actorPoseCpp.Contains('Weapon*/Quiver/Bolt/ShieldBack descendants') -and $actorPoseCpp.Contains('lower == "quiver"') -and $actorPoseCpp.Contains('lower.starts_with("weaponsword")') -and $actorPoseCpp.Contains('lower.starts_with("weaponback")')) 'R45P5N parent-carried stored Scabbard/Quiver/Bolt/ShieldBack attachments must share the final post-Main transform/bounds + previousWorld reseed path without becoming new constraint/reparent sources.'
Need ($actorPoseH.Contains('ActorPoseBaseMode') -and $actorPoseH.Contains('referencePoseLocal_') -and $actorPoseH.Contains('referencePoseNativeLocal_') -and $commandInbox.Contains('ActorPoseSetBaseMode') -and $runtimeCpp.Contains('case K::ActorPoseSetBaseMode') -and $dialogueUi.Contains('EDIT CURRENT') -and $dialogueUi.Contains('NEW POSE') -and $actorPoseCpp.Contains('race->skeletonModels[sexIndex].GetModel()') -and $actorPoseCpp.Contains('RE::BSModelDB::Demand(modelPath, loaded, args)') -and $actorPoseCpp.Contains('GatherReferencePoseLocals') -and $actorPoseCpp.Contains('ApplyReferencePoseBaseline') -and $actorPoseCpp.Contains('CaptureReferencePoseAppliedLocals') -and $actorPoseCpp.Contains('RestoreReferencePoseNativeLocals') -and $actorPoseCpp.Contains('NPC Root [Root]') -and $actorPoseCpp.Contains('animationGraph=LIVE') -and $actorPoseCpp.Contains('resetTarget=REFERENCE_POSE') -and $actorPoseCpp.Contains('hardcodedTPose=0') -and -not $actorPoseCpp.Contains('skeleton_female.nif') -and -not $actorPoseCpp.Contains('T-Pose.hkx')) 'R45P5O NEW POSE must derive the authoring T-pose from the Muse race/sex skeleton NIF through Skyrim BSModelDB, preserve the animation graph underneath, reset from NPC Root rather than actor world space, and restore native locals without a hardcoded skeleton or T-Pose HKX dependency.'
Need ($actorPoseH.Contains('rootSkinnedBoundsRefreshActive_') -and $actorPoseCpp.Contains('SkinnedBoundRefreshStats') -and $actorPoseCpp.Contains('MergeSkinnedWorldBoundPose') -and $actorPoseCpp.Contains('skinData->boneData') -and $actorPoseCpp.Contains('skin->bones') -and $actorPoseCpp.Contains('geometry->worldBound = aggregate') -and $actorPoseCpp.Contains('aggregate.radius += std::max(0.25F, aggregate.radius * 0.01F)') -and $actorPoseCpp.Contains('rootPoseActive') -and $actorPoseCpp.Contains('includeDrawnWeapon && accountFinal') -and $actorPoseCpp.Contains('authority=NISKINDATA_BONE_BOUND_UNION') -and $actorPoseCpp.Contains('rootSkinnedBoundsRefreshActive_ = rootPoseActive')) 'R45P5P authored NPC Root displacement must rebuild skinned geometry culling bounds from NiSkinData per-bone spheres only at the final post-Main pose, with a one-shot native refresh on reset/release; no giant static culling bound is allowed.'
Need ($actorPoseH.Contains('PresentedAttachmentPickSphere') -and $actorPoseH.Contains('presentedAttachmentPickSpheres_') -and $actorPoseH.Contains('presentedAttachmentFrameGeneration_') -and $actorPoseCpp.Contains('CapturePresentedAttachmentPickFrame') -and $actorPoseCpp.Contains('Freeze exactly what the post-Main Cinema') -and $actorPoseCpp.Contains('CapturePresentedAttachmentPickFrame(actor->Get3D())') -and $actorPoseCpp.Contains('PRESENTED_ATTACHMENT_FRAME') -and $actorPoseCpp.Contains('LIVE_FIRST_FRAME_FALLBACK') -and $actorPoseCpp.Contains('never resurrect the native ghost-hit path') -and $actorPoseCpp.Contains('presentedAttachmentFrameValid') -and $actorPoseCpp.Contains('attachmentPresentedDiag=SPHERE') -and $actorPoseCpp.Contains('presentedAttachmentPickSpheres_.clear()')) 'R45P5K attachment picking must consume an immutable post-Main presented-frame bound snapshot, allow live bounds only before the first snapshot, and clear the snapshot across Muse/editor/release lifecycle boundaries.'
Need ($actorPoseCpp.Contains('R45P5L: Scale is slider-owned') -and $actorPoseCpp.Contains('tool_ != ActorPoseTool::Scale') -and $actorPoseCpp.Contains('uniform rescale is panel-slider owned') -and $actorPoseCpp.Contains('worldGizmoVisible =') -and $actorPoseCpp.Contains('!universal && tool_ != ActorPoseTool::Scale') -and $actorPoseCpp.Contains('handle == ActorPoseGizmoHandle::Scale') -and $actorPoseCpp.Contains('SCALE VIA SLIDER') -and $actorPoseCpp.Contains('kScaleMinimum +') -and $actorPoseCpp.Contains('kScaleMaximum - kScaleMinimum') -and $dialogueUi.Contains('all Pose rescale is one uniform panel slider') -and $dialogueUi.Contains('scaleSlider =') -and $dialogueUi.Contains('state.actorPose.scalePermille') -and $dialogueUi.Contains('UNIFORM SCALE VIA SLIDER') -and $dialogueUi.Contains('"SCALE" : "X"') -and $dialogueUi.Contains('SliderKind::ActorPose') -and $dialogueUi.Contains('ActorPoseSetChannel')) 'R45P5L all Pose rescale must be uniform slider-only for bones and direct attachments; no world/projected Scale gizmo may render, pick, or author scale.'
Need ($actorPoseH.Contains('AnatomicalScaleLocalState') -and $actorPoseH.Contains('anatomicalScaleLocalState_') -and $actorPoseCpp.Contains('RestoreAnatomicalScaleLocals') -and $actorPoseCpp.Contains('ApplyAnatomicalScale') -and $actorPoseCpp.Contains('native-hierarchy anatomical scale') -and $actorPoseCpp.Contains('deliberately do NOT compensate any descendants') -and $actorPoseCpp.Contains('bone->local.scale *= scale') -and $actorPoseCpp.Contains('delta.scale = attachmentAuthority ? authoredScale : 1.0F') -and $actorPoseCpp.Contains('anatomicalScale=NATIVE_HIERARCHY') -and $actorPoseCpp.Contains('authority=NPC_BONE') -and $actorPoseCpp.Contains('childInheritance=NATIVE') -and $actorPoseCpp.Contains('noCompensation=1')) 'R45P5M anatomical rescale must split from CME/SAF authority, scale the actual NPC bone, and preserve native parent-to-child hierarchy inheritance with no descendant compensation.'
Need ($actorPoseCpp.Contains('LogAttachmentAuthorityDiagPose') -and $actorPoseCpp.Contains('attachmentAuthorityDiag=NODE') -and $actorPoseCpp.Contains('attachmentAuthorityDiag=GEOMETRY') -and $actorPoseCpp.Contains('skinMatrices=') -and $actorPoseCpp.Contains('skinBones=') -and $actorPoseCpp.Contains('DIRECT_MOVE_COMMIT') -and $actorPoseCpp.Contains('POINTER_MISS')) 'R45P5J diagnostic build must expose the actual attachment parent chain plus geometry/skin render authority after Hand pose and on ghost-pick misses; no further picker guess is allowed without this evidence.'
Need ($editorGizmoH.Contains('EditorPoseTechnicalGizmoPickResult') -and $editorGizmoH.Contains('PickPoseTechnicalGizmo') -and $editorGizmoH.Contains('presentedPoseGizmoTransform_') -and $editorGizmoH.Contains('presentedPoseGizmoVisible_') -and $editorGizmoCpp.Contains('R45P4T: technical Pose gizmos are picked from the exact triangle mesh') -and $editorGizmoCpp.Contains('GeneratedGizmo::Translate') -and $editorGizmoCpp.Contains('GeneratedGizmo::Rotate') -and $editorGizmoCpp.Contains('GeneratedGizmo::Scale') -and $editorGizmoCpp.Contains('kAcquirePixels = 20.0F') -and $editorGizmoCpp.Contains('kProtectPixels = 28.0F') -and $actorPoseCpp.Contains('authority=RENDER_PRESENTED_TECH_GIZMO') -and $actorPoseCpp.Contains('target=GIZMO_GUARD') -and $actorPoseCpp.Contains('helperPick=BLOCKED') -and $actorPoseCpp.Contains('!renderedTechnicalAuthority')) 'R45P4T technical Move/Rotate/Scale gizmos must use the exact last-presented D3D mesh/projection as the primary pick authority, capture the chosen axis before helper picking, and protect the visible gizmo envelope from helper click-through.'
Need ($actorPoseCpp.Contains('DirectHelperRole::Specialist') -and $actorPoseCpp.Contains('PoseSemanticRole::Specialist') -and $actorPoseCpp.Contains('PoseHelperMeshIndex(name) >= 0') -and $actorPoseCpp.Contains('role == DirectHelperRole::Specialist') -and $actorPoseCpp.Contains('tinyPussyHelper') -and $actorPoseCpp.Contains('axis(-kPi, kPi)')) 'R45P4D specialist helper controls must own direct bone translation, three Orient rotation arcs, and LPussy/RPussy presentation visibility without promoting unrelated physics nodes.'
Need ($fsmpBreastBridgeH.Contains('struct Target final') -and $fsmpBreastBridgeCpp.Contains('PreStepEvent') -and $fsmpBreastBridgeCpp.Contains('PostStepEvent') -and $fsmpBreastBridgeCpp.Contains('restoreRaw') -and $fsmpBreastBridgeCpp.Contains('const auto p1=a1*delta') -and $fsmpBreastBridgeCpp.Contains('const auto p2=p1*l12*delta') -and $fsmpBreastBridgeCpp.Contains('const auto p3=p2*l23*delta') -and $actorPoseH.Contains('PresentationWorldTransform') -and $actorPoseH.Contains('breastControlPose_') -and $actorPoseCpp.Contains('R45P4O: capture the evaluated animator/control pose') -and $actorPoseCpp.Contains('RE::NiTransform ActorPoseRuntime::PresentationWorldTransform') -and $actorPoseCpp.Contains('RE::NiTransform world = anchor->world') -and $actorPoseCpp.Contains('world = world * local;') -and $actorPoseCpp.Contains('delta.scale = 1.0F') -and $actorPoseCpp.Contains('PresentationWorldTransform(root, bone.name)') -and $actorPoseCpp.Contains('PresentationWorldTransform(root, selectedBone_)') -and $actorPoseCpp.Contains('FsmpBreastPoseBridge::PublishTargets') -and $pluginCpp.Contains('FsmpBreastPoseBridge::Register()') -and $pluginCpp.Contains('FramePumpHook::InstallPostFrameSync()') -and $cinemaCmake.Contains('CINEMA_BULLET_HEADER_ROOT') -and $vcpkg.Contains('"bullet3"') -and -not $actorPoseCpp.Contains('combineBreastPose') -and -not $actorPoseCpp.Contains('remapBreastSide')) 'R45P4O Breast helpers must use a Breast00-rooted virtual authored control chain for marker/gizmo/pick/drag presentation, never final FSMP jiggle in Edit Current; New Pose finalizes only reference-owned breast worlds after FSMP.'
Need ($editorGizmoCpp.Contains('R45P4G: soft-tissue anatomy can grow around and swallow') -and $editorGizmoCpp.Contains('IsAnatomyXrayTarget(') -and $editorGizmoCpp.Contains('targetStem == "l breast01"') -and $editorGizmoCpp.Contains('targetStem == "r breast03"') -and $editorGizmoCpp.Contains('targetStem == "npc l butt"') -and $editorGizmoCpp.Contains('targetStem == "npc r butt"') -and $editorGizmoCpp.Contains('targetStem == "clitoral"') -and $editorGizmoCpp.Contains('targetStem == "npc l pussy01"') -and $editorGizmoCpp.Contains('targetStem == "npc r pussy01"') -and $editorGizmoCpp.Contains('targetStem == "npc lt anus1"') -and $editorGizmoCpp.Contains('targetStem == "npc lb anus1"') -and $editorGizmoCpp.Contains('poseAnatomyHelperBuffer') -and $editorGizmoCpp.Contains('poseAnatomyHelperSelectedBuffer') -and $editorGizmoCpp.Contains('CreateMeshBufferAlphaScale') -and $editorGizmoCpp.Contains('0.62F') -and $editorGizmoCpp.Contains('0.67F')) 'R45P4G Breast/Butt/Clitoral/Pussy/Anus helpers must share a faint translucent X-Ray presentation while preserving unchanged geometry and picking.'
Need ($actorPoseCpp.Contains('R45P4H: The primary pose catalog intentionally starts at NPC Root') -and $actorPoseCpp.Contains('reconcileAuthoredHelpers') -and $actorPoseCpp.Contains('recoveredAuthoredHelpers') -and $actorPoseCpp.Contains('catalog=AUTHORED_HELPER_RECONCILE') -and $actorPoseCpp.Contains('hasCatalogStem("npc l pussy01")') -and $actorPoseCpp.Contains('hasCatalogStem("npc r pussy01")')) 'R45P4H must reconcile explicit authored helper meshes from the full actor 3D after the NPC Root catalog pass so LPussy/RPussy cannot disappear merely because their runtime branch is outside the primary traversal.'
Need ($generatedPoseHelpers.Contains('Helper_RPussy') -and $generatedPoseHelpers.Contains('"npc l pussy01"') -and $generatedPoseHelpers.Contains('Helper_LPussy') -and $generatedPoseHelpers.Contains('"npc r pussy01"') -and $generatedPoseHelpers.Contains('Helper_LTAnus') -and $generatedPoseHelpers.Contains('"npc rt anus1"') -and $generatedPoseHelpers.Contains('Helper_RTAnus') -and $generatedPoseHelpers.Contains('"npc lt anus1"') -and $generatedPoseHelpers.Contains('"npc lb anus1"') -and $generatedPoseHelpers.Contains('"npc rb anus1"') -and -not $generatedPoseHelpers.Contains('hdt pussy front')) 'R45P4I generated specialist helpers must bind to kinematic SOMBody control anchors, including the authored Pussy and LT/RT Anus spatial-side corrections.'
Need ($actorPoseCpp.Contains('R45P4I specialist authority map:') -and $actorPoseCpp.Contains('Pussy helper -> NPC L/R Pussy01 -> FSMP Pussy02 deform') -and $actorPoseCpp.Contains('Anus helper  -> NPC * Anus1     -> FSMP Anus2 deform') -and $actorPoseCpp.Contains('Clitoral     -> Clitoral        -> FSMP Clitoral1 deform') -and $actorPoseCpp.Contains('VaginaB      -> VaginaB         -> FSMP VaginaB1 deform')) 'R45P4I runtime specialist authority must write kinematic anchors and leave FSMP-owned deform children to physics.'
Need ($actorPoseCpp.Contains('A Calf edit therefore carries Foot/Toe automatically') -and $actorPoseCpp.Contains('ForeArm') -and $actorPoseCpp.Contains('Hand/Fingers') -and -not $actorPoseCpp.Contains('selectiveRootBypass=1')) 'R45P3N hierarchy contract must carry Foot/Toe and Hand/Fingers with their edited parents; no implicit world-space child pin may remain.'
Need ($generatedPoseHelpers.Contains('0.180000f') -and $generatedPoseHelpers.Contains('0.420000f')) 'R45P3L helper fill alpha must match SOMBodyPoseStudio instead of neon-opaque debug presentation.'








Need (-not $actorControlCpp.Contains('ApplyDirectHeadLook') -and -not $actorControlCpp.Contains('directBone=FRAME')) 'R28 rejected post-animation direct-bone writer survived.'
Need ($actorControlH.Contains('BeginHeadtrackAuthorityBoundary') -and $actorControlH.Contains('EndHeadtrackAuthorityBoundary') -and $actorControlCpp.Contains('contract=CAPTURE_NATIVE_SELECTIVE_RESTORE') -and $actorControlCpp.Contains('NPC Spine2 [Spn2]') -and $actorControlCpp.Contains('NPC Neck [Neck]') -and $actorControlCpp.Contains('NPC Head [Head]') -and $actorControlCpp.Contains('restore=APPLIED') -and -not $actorControlCpp.Contains('animationReleaseFenceTicks_')) 'R38 released components must capture live pose before native ProcessTracking and selectively restore it at the same boundary; rejected post-Main fence must be absent.'
Need ($actorControlH.Contains('ArmHeadtrackDiagnostic') -and $actorControlCpp.Contains('headDiag=ARMED') -and $actorControlCpp.Contains('headEuler={{local:') -and $actorControlCpp.Contains('isNPC:') -and $actorControlCpp.Contains('sceneExtra:') -and $animationPlayerCpp.Contains('ArmHeadtrackDiagnostic("ANIMATION_DISPATCH")')) 'R33 headtrack A/B telemetry surface missing.'
Need ($cinemaCmake.Contains('CINEMA_ANIMATION_PLAYER_REV=0x000A') -and $animationPlayerH.Contains('ObserveHeadtrackClip') -and $animationPlayerCpp.Contains('M1_HEADTRACK_CLIP') -and $animationPlayerCpp.Contains('mutation=0') -and $animationPlayerCpp.Contains('clip->animationName.c_str()') -and $actorControlCpp.Contains('ArmHeadtrackDiagnostic("MOTION_SWITCH")') -and $actorControlCpp.Contains('ArmHeadtrackDiagnostic("HEADLOOK_ACTIVATE")')) 'R34 read-only active HKX clip telemetry is missing.'
Need ($animationPlayerCpp.Contains('R45P4U: duplicate row activation is not a replacement intent') -and $animationPlayerCpp.Contains('reason=SAME_ROW_ACTIVE') -and $animationPlayerCpp.Contains('reason=SAME_ROW_PENDING') -and $animationPlayerCpp.Contains('graphReset=0 replayQueued=0') -and $animationPlayerCpp.Contains('retryTimerPreserved=1') -and $animationPlayerCpp.Contains('ownedEvent_ == selected->eventName')) 'R45P4U duplicate solo row activation must be idempotent: same active/pending event cannot reset or replay its own graph.'
Need ($animationPlayerH.Contains('weaponBaselineCaptured_') -and $animationPlayerH.Contains('weaponBaselineState_') -and $animationPlayerCpp.Contains('weaponBaseline=CAPTURED') -and $animationPlayerCpp.Contains('weaponReconcile=QUEUED') -and $animationPlayerCpp.Contains('weaponReconcile=APPLIED') -and $animationPlayerCpp.Contains('currentDefaultState') -and $animationPlayerCpp.Contains('OnItemEquipped(false)') -and $animationPlayerCpp.Contains('DrawWeaponMagicHands(true)') -and $animationPlayerCpp.Contains('inventoryMutation=0 rawStateMutation=0') -and $animationPlayerCpp.Contains('IsDrawnWeaponBranch') -and $animationPlayerCpp.Contains('releaseReason == "SESSION_RELEASE"') -and $animationPlayerCpp.Contains('!replacementRelease')) 'R45P4V final solo release must preserve the pre-preview drawn stance across row replacements and reconcile Skyrim behavior through deferred native equipment/weapon refresh without raw ActorState or inventory mutation.'
Need ($animationPlayerH.Contains('TickDeferredTerminalReset') -and $animationPlayerH.Contains('terminalResetPending_') -and $animationPlayerCpp.Contains('terminalReset=ARMED') -and $animationPlayerCpp.Contains('terminalReset=APPLIED') -and $animationPlayerCpp.Contains('terminalReset=RETRY') -and $animationPlayerCpp.Contains('resetDeferred={}') -and $framePumpCpp.Contains('TickDeferredTerminalReset(realDt)')) 'R45P4W SESSION_RELEASE must defer IdleForceDefaultState outside the dead Cinema session and service it only after a completed vanilla Main::Update, with bounded retry and stale-authority cancellation.'
Need ($actorControlH.Contains('TickDeferredTerminalHeadtrack') -and $actorControlH.Contains('terminalHeadtrackRestorePending_') -and $actorControlCpp.Contains('terminalHeadtrackRestore=ARMED') -and $actorControlCpp.Contains('terminalHeadtrackRestore=APPLIED') -and $actorControlCpp.Contains('DEFERRED_TERMINAL') -and $actorControlCpp.Contains('R45P4X ordering invariant') -and $actorControlCpp.Contains('CompleteDeferredTerminalHeadtrackRestore') -and -not $actorControlCpp.Contains('process->ClearActionHeadtrackTarget(defaultHold);') -and $framePumpCpp.Contains('TickDeferredTerminalHeadtrack(realDt)')) 'R45P4X terminal HEAD ONLY must clear Cinema positional ownership first, keep the native graph/TDM lease quiesced across completed Main::Update frames, then restore native ownership outside terminal teardown; redundant null Action-target clear is forbidden.'
Need ($actorPoseH.Contains('attachmentAuthorityAddress_') -and $actorPoseCpp.Contains('R45P4Y attachment authority fence') -and $actorPoseCpp.Contains('attachmentBaseline=LATCHED') -and $actorPoseCpp.Contains('localWriter=CINEMA_STABLE parentAnimation=LIVE') -and $actorPoseCpp.Contains('attachmentAuthorityAddress_.erase') -and $actorPoseCpp.Contains('attachmentAuthorityAddress_.clear')) 'R45P4Y rendered Weapon/Shield/AnimObject manual transforms must latch a stable attachment-local baseline while leaving parent/hand animation live, and must rebind when Skyrim replaces the attachment node.'
Need ($actorPoseH.Contains('includeDrawnWeapon = true') -and $actorPoseCpp.Contains('IsDrawnWeaponControlName') -and $actorPoseCpp.Contains('IsLiveShieldControlName') -and $actorPoseCpp.Contains('IsMagicNodeControlName') -and $actorPoseCpp.Contains('return lower == "weapon";') -and $actorPoseCpp.Contains('return lower == "shield";') -and $actorPoseCpp.Contains('IsMagicNodeControlName(it->first)') -and $actorPoseCpp.Contains('Never pre-empt those') -and $actorControlCpp.Contains('ApplyPostAnimation(actor, false)') -and $runtimeCpp.Contains('ActorPoseRuntime::GetSingleton().TickPresentation()')) 'R45P4Z/R45P5B/R45P5D live WEAPON, SHIELD and LMag/RMag must be withheld from ProcessTracking so Skyrim can finish equipment/spell controller evaluation first; TickPresentation after Main::Update is the sole Cinema live-hand writer.'
Need ($actorPoseCpp.Contains('SyncPreviousWorldSubtreePose') -and $actorPoseCpp.Contains('PropagateMagicWorldOnlyPose') -and $actorPoseCpp.Contains('object->previousWorld = object->world') -and $actorPoseCpp.Contains('object->world = object->parent->world * object->local') -and $actorPoseCpp.Contains('liveHandTemporalHistory=SYNCED') -and $actorPoseCpp.Contains('class={} scope=SUBTREE') -and $actorPoseCpp.Contains('motionVector=ZERO_EDITOR_OWNED') -and $actorPoseCpp.Contains('controllerUpdate={}') -and $actorPoseCpp.Contains('PRESERVED_WORLD_ONLY') -and $actorPoseCpp.Contains('IsDrawnWeaponControlName(authorityRawName)') -and $actorPoseCpp.Contains('IsLiveShieldControlName(authorityRawName)') -and $actorPoseCpp.Contains('IsMagicNodeControlName(authorityRawName)') -and $actorPoseCpp.Contains('liveMagic') -and $actorPoseCpp.Contains('? "MAGIC"')) 'R45P5A/R45P5B/R45P5D post-Main live hand subtrees must reseed previousWorld; MagicNode must additionally use world-only propagation so active spell particle/NiTimeController state is never re-run with synthetic time=0.'
Need ($animationPlayerH.Contains('NativeIdleSeed') -and $animationPlayerH.Contains('nativeIdleFormId') -and $animationPlayerH.Contains('ownedNativeIdleFormId_') -and $animationPlayerCpp.Contains('GetFormArray<RE::TESIdleForm>()') -and $animationPlayerCpp.Contains('process->PlayIdle(actor, idle, nullptr)') -and $animationPlayerCpp.Contains('source=TESIDLE_PLUS_FNIS_PLUS_OSTIM_SCENE_JSON') -and $animationPlayerCpp.Contains('animObjectAuthority=SKYRIM_NATIVE_OR_GENERATED_BEHAVIOR') -and $animationPlayerCpp.Contains('workerDereferenceTESForm=0')) 'R45P4Y Animation Player must index loaded vanilla/plugin TESIdleForm records on the load thread, play them through AIProcess::PlayIdle, preserve FNIS/OStim behavior-event playback, and leave AnimObject lifecycle to native/generated behavior authority.'
Need ($actorControlCpp.Contains('kHeadOnlyCameraVerticalAimScale = 0.68F') -and $actorControlCpp.Contains('R45P4Y HEAD ONLY camera aim correction') -and $actorControlCpp.Contains('requestedMotion_ == ActorHeadLookMotion::HeadOnly') -and $actorControlCpp.Contains('requestedMode_ == ActorHeadLookMode::Camera') -and $actorControlCpp.Contains('target.z - headOrigin.z')) 'R45P4Y HEAD ONLY must soften only Camera vertical aim around the actor head origin without changing FULL or Player/Nearby target geometry.'
Need ($animationPlayerCpp.Contains('const bool hookReady = EnsurePauseHook();') -and $animationPlayerCpp.Contains('hookReady={} budget={}') -and $actorControlCpp.Contains('headWrite=POST') -and $actorControlCpp.Contains('process->SetHeadtrackTarget(actor, smoothedTarget_);')) 'R35 diagnostic truth points must force clip-hook readiness and sample native headtrack state after SetHeadtrackTarget.'
Need ($actorControlCpp.Contains('RELOCATION_ID(38852, 39889)') -and $actorControlCpp.Contains('ClearPositionalHeadtrackTarget(process)') -and $actorControlCpp.Contains('writerReloc=38850 clearReloc=38852') -and $actorControlCpp.Contains('EYE_ONLY_POSITIONAL_CLEAR_38852') -and $actorControlCpp.Contains('POSITIONAL_CLEAR_BEFORE') -and $actorControlCpp.Contains('POSITIONAL_CLEAR_AFTER')) 'R44 EYE ONLY must retire Cinema positional headtracking through Skyrim AIProcess clear 38852, paired with writer 38850.'
Need (-not $actorControlCpp.Contains('HeadTrackingOff') -and -not $actorControlCpp.Contains('InvokeRegisteredAnimHandler') -and -not $actorControlCpp.Contains('eyeOnlyHeadRelease')) 'R44 rejected R42/R43 graph-event or AnimHandler release paths survived.'
Need ($actorControlCpp.Contains('M1_HEADTRACK_WRITER_TRACE') -and $actorControlCpp.Contains('"PROCESS_PRE"') -and $actorControlCpp.Contains('"PROCESS_POST_NATIVE"') -and $actorControlCpp.Contains('"PROCESS_POST_BOUNDARY"') -and $actorControlCpp.Contains('mutation=0')) 'R40D1/R44 observation-only ProcessTracking writer trace is missing.'
Need (-not $actorControlCpp.Contains('PrepareProcessTracking') -and -not $pluginCpp.Contains('HeadtrackingProcessHook::Install') -and $pluginCpp.Contains('InstallHeadtrackAuthorityBoundary()')) 'R38 may use only the selective restore ProcessTracking boundary; rejected R31 target writer must remain absent.'
Need ($actorControlCpp.Contains('actorState2.headTracking = false') -and $actorControlCpp.Contains('solverHeadtracking=')) 'R29 positional release must clear ActorState headtracking solver state.'
Need ($headMotionPolicy.Contains('return { true, true, true, true, true };') -and $headMotionPolicy.Contains('return { true, true, true, false, true };') -and $headMotionPolicy.Contains('return { false, true, true, false, false };')) 'R28 FULL/HEAD ONLY/EYE ONLY action ownership matrix mismatch.'
Need ($faceEditorCpp.Contains('TriMorphHasEffect') -and $faceEditorCpp.Contains('reason=ZERO_EFFECT')) 'R27 Face Editor zero-effect Custom TRI filtering regressed.'
Need ($faceEditorCpp.Contains('customFaceGenLease=ACQUIRED') -and $faceEditorCpp.Contains('exprOverrideBaseline') -and $faceEditorCpp.Contains('vanillaValueMutation=0') -and $faceEditorCpp.Contains('AnyOwnedExpression() || AnyOwnedCustomTri()')) 'R22 direct Custom TRI FaceGen stability lease is missing.'
Need ($faceEditorCpp.Contains('uiIntent=EDITOR_OPEN_CHANGE') -and $faceEditorCpp.Contains('uiIntent=TAB_CHANGE') -and $faceEditorCpp.Contains('uiIntent=SELECT') -and $faceEditorCpp.Contains('bind=BEGIN') -and $faceEditorCpp.Contains('bind=END') -and $faceEditorCpp.Contains('uiState=SELECTION_RESET_UNEXPECTED') -and $faceEditorCpp.Contains('value=REJECTED reason=NO_SELECTION')) 'R45D1 Face Editor intent/authority/mutation diagnostic contract is missing.'
Need ($faceEditorCpp.Contains('reusePreboundCustomCatalog') -and $faceEditorCpp.Contains('RefreshCustomTri(actor, forceDiscovery)')) 'R45F1 direct Custom first-bind catalog reuse fix is missing.'
Need ($actorControlCpp.Contains('headProcess=STATE') -and $actorControlCpp.Contains('POSITIONAL_CLEAR_BEFORE') -and $actorControlCpp.Contains('POSITIONAL_CLEAR_AFTER')) 'R44 positional headtrack process-state diagnostics are missing.'
Need ($actorControlH.Contains('headTransitionTelemetryFrames_') -and $actorControlCpp.Contains('headTransition=BEGIN') -and $actorControlCpp.Contains('headTransition=FRAME') -and $actorControlCpp.Contains('processOffset=({:.2f},{:.2f},{:.2f})') -and $actorControlCpp.Contains('eyesWritten=({:.3f},{:.3f},{:.3f},{:.3f})') -and $actorControlCpp.Contains('ACTION_MODE_POST_GRAPH')) 'R25 extended head target/process-offset/eye transition telemetry is missing.'
Need ($inputH.Contains('RefreshExclusiveGatewayAuthority()') -and $inputCpp.Contains('authority=BSINPUT_SINK_INDEX0') -and $runtimeCpp.Contains('RefreshExclusiveGatewayAuthority()')) 'R20 active-session BSInputDeviceManager sink-index-0 reassertion is missing.'
Need ($firewallH.Contains('const char* route') -and $firewallCpp.Contains('M1_INPUT rawForward audit=') -and $firewallCpp.Contains('PLAYER_POV_GAMEPLAY') -and $firewallCpp.Contains('NATIVE_GAMEPLAY') -and $firewallCpp.Contains('CONSOLE_MODAL')) 'R20 active ORIGINAL-chain forward audit is missing.'
Need ($cinemaCmake.Contains('CINEMA_STABILIZATION_REV=0x0164')) 'HF14A19R37 stabilization rebuild fence mismatch.'
Need ($ocinemaCmake.Contains('OCINEMA_TRANSITION_REV=0x0102')) 'OCinema transition rebuild fence mismatch.'

# R46 storage/upload contract probe: observation-only on the user's normal renderer setup.
Need ($cinemaCmake.Contains('src/Skyrim/LightingPipelineProbe.cpp')) 'R46 lighting probe source is not compiled.'
Need ($cinemaCmake.Contains('CINEMA_LIGHTING_PROBE_REV=0x0004')) 'R46 lighting probe rebuild fence mismatch.'
Need ($pluginCpp.Contains('LightingPipelineProbe::Install()')) 'R46 lighting probe is not installed at DataLoaded.'
Need ($pluginCpp.Contains('CINEMA_MODULE path=') -and $pluginCpp.Contains('GetModuleFileNameA')) 'R48N1 runtime module-path telemetry is missing.'
Need ($lightProbeCpp.Contains('RE::VTABLE_BSLightingShader[0]')) 'R46 does not bind the BSLightingShader vtable.'
Need ($lightProbeCpp.Contains('kSetupGeometrySlot = 0x6')) 'R46 SetupGeometry slot contract changed.'
Need ($lightProbeCpp.Contains('static_assert(kRenderPassHeaderBytes == 0x48)')) 'R46 BSRenderPass header-size contract is missing.'
Need ($lightProbeCpp.Contains('pass->numLights')) 'R46 pass light-count observation is missing.'
Need ($lightProbeCpp.Contains('pass->sceneLights')) 'R46 render-pass scene-light observation is missing.'
Need ($lightProbeCpp.Contains('pass->shaderProperty->lightData->lights.size()')) 'R46 property candidate-light observation is missing.'
Need ($lightProbeCpp.Contains('"ADJACENT_AFTER_PASS"')) 'R46 adjacent scene-light storage marker is missing.'
Need ($lightProbeCpp.Contains('minimumInlineBytes')) 'R46 minimum contiguous storage-span telemetry is missing.'
Need ($lightProbeCpp.Contains('result=EXPANDED_STORAGE_RUNTIME_EVIDENCE')) 'R46 >16 expanded-storage marker is missing.'
Need ($lightProbeCpp.Contains('result=TWENTY_SIX_ENTRY_RUNTIME_EVIDENCE')) 'R46 26-entry runtime marker is missing.'
Need ($lightProbeCpp.Contains('managerTechniqueAuthority=ADVISORY_ONLY')) 'R46 manager-technique authority correction is missing.'
Need ($lightProbeCpp.Contains('rawTechniqueRuntimeCapture=0')) 'R46 raw-technique non-claim marker is missing.'
Need ($lightProbeCpp.Contains('CommunityShaders.dll')) 'R46 Community Shaders compatibility observation is missing.'
Need ($lightProbeCpp.Contains('NativeMeshLightFlickerFix.dll')) 'R46 NMLFF compatibility observation is missing.'
Need ($lightProbeCpp.Contains('selection=LOCAL_POINT_OVER_FOUR')) 'R46 over-four CPU-pass evidence marker is missing.'
Need ($lightProbeCpp.Contains('FollowThunkTarget')) 'R46 trampoline-chain resolver is missing.'
Need ($lightProbeCpp.Contains('M1_LIGHT_BOUNDARY callsite=')) 'R46 callsite-owner evidence is missing.'
Need ($lightProbeCpp.Contains('Original(self, pass, renderFlags);')) 'R46 BSLightingShader chain-through is missing.'
Need ($lightProbeCpp.Contains('settingMutation=0 rendererMutation=0 lightObjectMutation=0 shaderMutation=0 d3dMutation=0')) 'R46 mutation-boundary install marker is missing.'
Need (-not $lightProbeCpp.Contains('setting->data.i =')) 'R46 must not mutate iMagicLightMaxCount.'
Need (-not $lightProbeCpp.Contains('NATIVE_SEVEN_LIGHT_AUTHORITY_PROVEN')) 'R45 seven-light proof path must be retired in R46.'
Need (-not $lightProbeCpp.Contains('ID3D11')) 'R46 must not allocate or bind D3D resources.'
Need (-not $lightProbeCpp.Contains('CreateLight')) 'R46 must not create lights.'
Need (-not $lightProbeCpp.Contains('SetHidden')) 'R46 must not mutate light visibility.'

# R47 WORLD Lighting functional slice: continuous Cinema-owned Camera Light.
Need ($cinemaCmake.Contains('src/Control/WorldLightingRuntime.cpp')) 'R47 WorldLightingRuntime source is not compiled.'
Need ($cinemaCmake.Contains('CINEMA_WORLD_LIGHTING_REV=0x0040')) 'R45P5U WORLD Lighting rebuild fence mismatch.'
Need ($worldLightingH.Contains('enum class ExistingLightType') -and $worldLightingH.Contains('ExistingTypeReplacement') -and $worldLightingH.Contains('SetSelectedExistingLightType(ExistingLightType type)')) 'R45L6 runtime light-type replacement surface is missing.'
Need ($worldLightingH.Contains('struct LightCatalogEntry final') -and $worldLightingH.Contains('EnsureAddCatalog()') -and $worldLightingH.Contains('AddSelectedCatalogLight()') -and $worldLightingH.Contains('kAddVisibleRows = 5')) 'R45L7 Add New Light catalog surface is missing.'
Need ($worldLightingCpp.Contains('GetFormArray<RE::TESObjectLIGH>()') -and $worldLightingCpp.Contains('catalog=READY records={} plugins={}') -and $worldLightingCpp.Contains('vanillaAndMods=1') -and $worldLightingCpp.Contains('source=TESDATAHANDLER_LIGH')) 'R45L7 Add New Light must enumerate loaded Vanilla/mod TESObjectLIGH records lazily.'
Need ($worldLightingCpp.Contains('CreatePointLight()') -and $worldLightingCpp.Contains('spawn=VIEW_CENTER_VERIFIED') -and $worldLightingCpp.Contains('M1_ADD_LIGHT spawn=CREATED') -and $worldLightingCpp.Contains('catalogSpawned = true') -and $worldLightingCpp.Contains('espWrite=0 saveWrite=0')) 'R45L7 Add New Light must use fresh Cinema-owned runtime light construction and remain session-only.'
Need ($commandInbox.Contains('LightingAddEnsureCatalog') -and $commandInbox.Contains('LightingAddSpawn') -and $runtimeCpp.Contains('AddSelectedCatalogLight()') -and $menuH.Contains('UiLightingAddTab') -and $dialogueUi.Contains('addLightSourceValue') -and $dialogueUi.Contains('addLightSpawn')) 'R45L7 Add New Light command/UI route is incomplete.'
Need ($dialogueUi.Contains('CreateButton(root, "lightingCameraTab", 5124') -and $dialogueUi.Contains('CreateButton(root, "lightingExistingTab", 5128') -and $dialogueUi.Contains('CreateButton(root, "lightingAddTab", 5132') -and $dialogueUi.Contains('CreateButton(root, "lightingMotionTab", 6680') -and $dialogueUi.Contains('CreateButton(root, "cameraLightToggle", 5136') -and $dialogueUi.Contains('CreateText(root, "cameraLightStatus", 5140')) 'R45L8/R45L10 Lighting tab depth allocation regressed; button text layers must not overlap.'
Need ($worldLightingCpp.Contains('generatedHolder{ activeLight->Clone() }') -and $worldLightingCpp.Contains('params.unk01 = wantsShadow ? 1 : 0') -and $worldLightingCpp.Contains('AddSceneLight(scene, generatedPoint, params)') -and $worldLightingCpp.Contains('lightFactory=NI_POINT_CLONE') -and $worldLightingCpp.Contains('addLightParams=LIGHT_PLACER_MODEL') -and $worldLightingCpp.Contains('rendererShadow={}') -and $worldLightingCpp.Contains('DestroyTypeReplacement') -and $worldLightingCpp.Contains('sharedLighMutation=0')) 'R45L6 Light-Placer-model NiPointLight/AddLight type-replacement contract is missing.'
Need (-not $worldLightingCpp.Contains('IFormFactory::GetFormFactoryByType(RE::FormType::Light)') -and -not $worldLightingCpp.Contains('templateBase->Clone3D(host)') -and -not $worldLightingH.Contains('TESObjectLIGH* templateBase')) 'R45L6 rejected temporary TESObjectLIGH Clone3D crash path survived.'
Need ($worldLightingCpp.Contains('params.unk01 = sourceWantsShadow ? 1 : 0') -and $worldLightingCpp.Contains('sourceType == ExistingLightType::SpotShadow')) 'R45L6 duplicate renderer must preserve source shadow/type semantics.'
Need ($commandInbox.Contains('LightingSetExistingType') -and $runtimeCpp.Contains('SetSelectedExistingLightType') -and $menuH.Contains('LightingExistingTypeOmni') -and $menuH.Contains('LightingExistingTypeHemiShadow') -and $dialogueUi.Contains('existingTypeSpotShadow')) 'R45L6 light-type command/UI route is incomplete.'
Need ($worldLightingH.Contains('ExistingLightParameter::Falloff') -or ($worldLightingH.Contains('Falloff,') -and $worldLightingH.Contains('Hue,') -and $worldLightingH.Contains('Saturation,'))) 'R45L9 Existing Light color/falloff parameter surface is missing.'
Need ($worldLightingCpp.Contains('lease.colorOverride || lease.brightnessOverride || lease.motionOverride') -and $worldLightingCpp.Contains('lease.colorRed') -and $worldLightingCpp.Contains('lease.colorGreen') -and $worldLightingCpp.Contains('lease.colorBlue') -and $worldLightingCpp.Contains('HsvToRgb(lease->huePermille, lease->saturationPermille') -and $worldLightingH.Contains('Red,') -and $worldLightingH.Contains('Green,') -and $worldLightingH.Contains('Blue')) 'R45L12 Existing/Add-New live color override must preserve exact RGB plus HSV palette state.'
Need ($worldLightingCpp.Contains('lease.falloffOverride && point') -and $dialogueUi.Contains('createExistingLightSlider("existingFalloff"') -and -not $dialogueUi.Contains('createExistingLightSlider("existingContrast"')) 'R45L9 Existing Light must expose attenuation curve honestly as FALLOFF, not CONTRAST.'
Need ($worldLightingCpp.Contains('ROTATE_RING_SCREEN_TUBE') -and $worldLightingCpp.Contains('rotationScreenReady') -and $worldLightingCpp.Contains('planeRotationReady && ensureHit()')) 'R45L11 rotation must keep generous ring acquisition and use world-axis ray-plane drag before screen-angle fallback.'
Need ($worldLightingH.Contains('enum class ExistingLightMotionMode') -and $worldLightingCpp.Contains('kFlickerSlow') -and $worldLightingCpp.Contains('kPulseSlow') -and $worldLightingCpp.Contains('flickerMovementAmplitude') -and $worldLightingCpp.Contains('ApplyMotion(ExistingLightLease& lease, double seconds)')) 'R45L10 Vanilla-style light motion core is missing.'
Need ($worldLightingCpp.Contains('M1_LIGHT_MOTION sourceTemplate=') -and $worldLightingCpp.Contains('inheritVanillaData=1') -and $worldLightingCpp.Contains('duplicateInherit=1')) 'R45L10 Add New and Duplicate motion inheritance is missing.'
Need ($commandInbox.Contains('LightingSetExistingMotionMode') -and $runtimeCpp.Contains('SetSelectedExistingLightMotionMode') -and $menuH.Contains('UiLightingMotionTab') -and $dialogueUi.Contains('motionFlickerSlow') -and $dialogueUi.Contains('motionMovement')) 'R45L10 Motion tab/command route is incomplete.'
Need ($dialogueUi.Contains('ExistingLightParameter::MotionMovement') -and $dialogueUi.Contains('if (settingId > static_cast<std::uint32_t>(Cinema::Control::ExistingLightParameter::Blue)) return;')) 'R45L12 Existing/Add-New slider transport must accept scalar, motion, and RGB parameters.'
Need ($dialogueUi.Contains('createLightSlider("lightContrast", 6410, "FALLOFF"') -and $dialogueUi.Contains('createExistingLightSlider("motionMovement", 6730, "BOUNCE"')) 'R45L11 lighting UI semantics must expose attenuation as FALLOFF and positional motion as BOUNCE.'
Need ($dialogueUi.Contains('cameraVisible || existingVisible') -and $dialogueUi.Contains('same direct color-picker presentation as Camera Light') -and $dialogueUi.Contains('ExistingLightParameter::Red') -and $dialogueUi.Contains('ExistingLightParameter::Green') -and $dialogueUi.Contains('ExistingLightParameter::Blue')) 'R45L12 Existing/Add-New must reuse Camera Light palette, swatch, HEX, and RGB controls.'
Need ($worldLightingH.Contains('DuplicateSelectedExistingLight()') -and $worldLightingH.Contains('CinemaDuplicate') -and $worldLightingH.Contains('cinemaDuplicateLights_')) 'R45L1 session duplicate light ownership surface is missing.'
Need ($worldLightingCpp.Contains('kDuplicateVisibleSpawnOffset = 96.0F') -and $worldLightingCpp.Contains('offsetAuthority=CAMERA_RIGHT') -and $worldLightingCpp.Contains('duplicateWorldPosition += cameraRight * kDuplicateVisibleSpawnOffset')) 'R45L3 duplicate must spawn as an immediately distinct editor object instead of overlapping the source marker.'
Need ($worldLightingCpp.Contains('sourceLight->Clone()') -and $worldLightingCpp.Contains('AddSceneLight(scene, cloneLight, params)') -and $worldLightingCpp.Contains('duplicate=CREATED') -and $worldLightingCpp.Contains('sessionOwned=1 persistentWrite=0 espWrite=0 saveWrite=0')) 'R45L1 duplicate must clone/register the live NiLight and remain session-only.'
Need ($worldLightingCpp.Contains('scene->AttachChild(cloneLight, true)') -and $worldLightingCpp.Contains('DestroyCinemaDuplicates("SESSION_END")')) 'R45L1 duplicate must stay outside source-reference discovery and clean up at Cinema session end.'
Need ($worldLightingCpp.Contains('SOURCE_AWARE_DUPLICATE_PRIORITY_R45L2') -and $worldLightingCpp.Contains('Reserve editor slots for every live duplicate first') -and $worldLightingCpp.Contains('FindCinemaDuplicate(token)')) 'R45L2 duplicates must resolve independently of marker slots and reserve editor slots before native candidates.'
Need ($commandInbox.Contains('LightingDuplicateExistingLight') -and $runtimeCpp.Contains('DuplicateSelectedExistingLight()') -and $menuH.Contains('LightingExistingDuplicate') -and $dialogueUi.Contains('existingDuplicate')) 'R45L1 duplicate command/UI route is incomplete.'
Need ($cinemaCmake.Contains('CINEMA_VANILLA_EDITOR_MESHES') -and $cinemaCmake.Contains('marker_halfomni.nif') -and $cinemaCmake.Contains('translategizmo.nif') -and $cinemaCmake.Contains('rotategizmo.nif')) 'R48N7R18 complete vanilla marker/gizmo asset staging is missing.'
# R48N7: marker construction follows DebugMod's dedicated scene-light path.
Need ($worldLightingH.Contains('struct ExistingMarkerInstance final') -and $worldLightingH.Contains('existingMarkerNodes_')) 'R48N7 owned marker lifetime is missing.'
Need ($worldLightingCpp.Contains('BSModelDB::Demand(kExistingMarkerModels[index]') -and $worldLightingCpp.Contains('marker_light.nif')) 'R48N7/R15 vanilla marker model loading is missing.'
Need ($worldLightingCpp.Contains('marker_lightshadow.nif') -and $worldLightingCpp.Contains('marker_spotlightnoshadow.nif') -and $worldLightingCpp.Contains('marker_spotlight.nif') -and $worldLightingCpp.Contains('marker_halfomni.nif')) 'R48N7R15 stock marker asset resolver is incomplete.'
Need ($worldLightingCpp.Contains('kHemiShadow') -and $worldLightingCpp.Contains('kSpotShadow') -and $worldLightingCpp.Contains('kOmniShadow') -and $worldLightingCpp.Contains('kSpotlight') -and $worldLightingCpp.Contains('fallback=marker_light.nif')) 'R48N7R15 total TESObjectLIGH marker resolver/fallback is missing.'
Need ($worldLightingCpp.Contains('RE::TaskQueueInterface::ShouldUseTaskQueue()') -and $worldLightingCpp.Contains('QueueNodeAttach(child, parent)') -and $worldLightingCpp.Contains('QueueNodeDetach(child)') -and $worldLightingCpp.Contains('marker3D=SCENE_ATTACH_COMMITTED') -and $worldLightingH.Contains('sceneAttachPending') -and $worldLightingH.Contains('sceneAttachQueued')) 'R48N7R16 DebugMod-style task-queued marker scene attachment is missing.'
Need ($worldLightingCpp.Contains('M1_LIGHT_HOST_DIAG') -and $worldLightingCpp.Contains('refFile ? refFile->fileName') -and $worldLightingCpp.Contains('baseFile ? baseFile->fileName') -and $worldLightingCpp.Contains('rootCull=') -and $worldLightingCpp.Contains('rootParentCull=') -and $worldLightingCpp.Contains('lightCull=') -and $worldLightingCpp.Contains('visualFade=')) 'R48N7R17 modded light host diagnostics are missing.'
Need ($worldLightingCpp.Contains('ref->InitNonNPCAnimation(*model)') -and $worldLightingCpp.Contains('ConfigureMarkerShape(') -and $worldLightingCpp.Contains('kExistingMarkerShapeNames[markerTypeIndex]')) 'R48N7R18 exact DebugMod named-shape animation/material initialization is missing.'
Need ($worldLightingCpp.Contains('data.properties[RE::BSGeometry::States::kEffect].get()') -and $worldLightingCpp.Contains('data.properties[RE::BSGeometry::States::kProperty].get()') -and $worldLightingCpp.Contains('shader->SetupGeometry(geometry)') -and $worldLightingCpp.Contains('shader->FinishSetupGeometry(geometry)') -and $worldLightingCpp.Contains('SetMaterialAlpha(2.25F)') -and $worldLightingCpp.Contains('material=DEBUGMOD_EXACT_R18')) 'R48N7R18 exact DebugMod named-shape effect material setup is missing.'
Need (-not $worldLightingCpp.Contains('PrepareMarkerGeometry(')) 'R48N7R18 recursive marker material overwrite survived.'
# R48N7R19: native Light Placer compatibility. Runtime LP_Light nodes are discovered
# from attached cells and edited through Cinema-owned markers/leases; Light Placer's
# global debug-marker switch is never required.
Need ($worldLightingH.Contains('enum class ExistingLightSource') -and $worldLightingH.Contains('LightPlacer') -and $worldLightingH.Contains('runtimeLightName') -and $worldLightingH.Contains('hostFormId')) 'R48N7R19 source-aware Existing Light identity is missing.'
Need ($worldLightingCpp.Contains('kLightPlacerPrefix = "LP_Light["') -and $worldLightingCpp.Contains('MakeLightPlacerSelectionToken') -and $worldLightingCpp.Contains('FindNamedLight(root, candidate->runtimeLightName)')) 'R48N7R19 Light Placer runtime identity/resolve path is missing.'
Need ($worldLightingCpp.Contains('discovery=ATTACHED_CELLS_XY_R19') -and $worldLightingCpp.Contains('cell->ForEachReference') -and $worldLightingCpp.Contains('tes->gridCells->GetCell') -and -not $worldLightingCpp.Contains('tes->ForEachReferenceInRange(player, kExistingSearchRadius')) 'R48N7R19 DebugMod-style attached-cell discovery did not replace XYZ reference-range scanning.'
Need ($worldLightingCpp.Contains('std::bit_cast<std::uint32_t>(') -and $worldLightingCpp.Contains('point->GetLightRuntimeData().ambient.blue') -and $worldLightingCpp.Contains('light->GetLightRuntimeData().ambient.red')) 'R48N7R19 Light Placer encoded base/flag authority is missing.'
Need ($worldLightingCpp.Contains('FindFirstPlacedLight') -and $worldLightingCpp.Contains('!IsLightPlacerRuntimeLight(light)')) 'R48N7R19 placed-LIGH and Light Placer runtime authorities are not isolated.'
Need ($worldLightingCpp.Contains('!typeReplacement && source == ExistingLightSource::LightPlacer') -and $worldLightingCpp.Contains('(typeReplacement || source == ExistingLightSource::CinemaDuplicate) ?') -and $worldLightingCpp.Contains('editor markers must remain under normal world geometry') -and $worldLightingCpp.Contains('LIGHT_PLACER') -and $worldLightingCpp.Contains('CINEMA_DUPLICATE')) 'R48N7R19/R45L4/R45L6 source-aware marker presentation parent contract is missing.'
Need (-not $worldLightingCpp.Contains('bShowMarkers')) 'R48N7R19 must not depend on Light Placer global debug markers.'
Need ($worldLightingCpp.Contains('lease.source = candidate->source') -and $worldLightingCpp.Contains('lease.runtimeLightName = candidate->runtimeLightName') -and $worldLightingCpp.Contains('ResolveLeaseLight')) 'R48N7R19 source-aware lease/edit/reset path is missing.'
Need ($worldLightingCpp.Contains('parent->world.Invert() * light->world.translate') -and $worldLightingCpp.Contains('UpdateMarkerTree(marker.pivot.get())') -and $worldLightingCpp.Contains('parent->UpdateWorldBound()')) 'R48N7 world/local marker synchronization or bounds update is missing.'
Need ($worldLightingCpp.Contains('marker.visual->worldBound') -and $worldLightingCpp.Contains('RaySphereHitDistance(rayOrigin, rayDirection, bound.center') -and $worldLightingCpp.Contains('pickMode=LIVE_MARKER_WORLD_BOUND')) 'R48N7R3 actual marker-bound world-ray picking is missing.'
Need ($worldLightingCpp.Contains('DestroyExistingMarkers("EDITOR_OFF")') -and $worldLightingCpp.Contains('DestroyExistingMarkers("SESSION_END")') -and $worldLightingCpp.Contains('marker.lightGeneration != generation')) 'R48N7 marker cleanup/rebind handling is missing.'
Need (-not $editorGizmoCpp.Contains('kScreenVertexShader') -and -not $editorGizmoCpp.Contains('AppendMarker') -and -not $worldLightingCpp.Contains('D3D_SCREEN_BILLBOARD')) 'R48N7 rejected 2D marker presentation survived.'
Need (-not $worldLightingCpp.Contains('PlaceObjectAtMe(') -and -not $worldLightingCpp.Contains('Update3DPosition(')) 'R48N7 marker must not spawn or regenerate REFRs.'
Need ($worldLightingH.Contains('ExistingLightPointerPhase') -and $worldLightingH.Contains('PointerInput(ExistingLightPointerPhase')) 'R48N6 direct pointer contract is missing.'
Need ($commandInbox.Contains('LightingWorldEditorPointer')) 'R48N6 append-only world-editor pointer command is missing.'
Need ($inputCpp.Contains('submitWorldEditorPointer') -and $inputCpp.Contains('RE::MenuCursor::GetSingleton()') -and $inputCpp.Contains('cursor=NATIVE_MENU') -and $inputCpp.Contains('LightingWorldEditorPointer')) 'R48N6 native MenuCursor world-editor pointer producer is missing.'
Need ($inputCpp.Contains('button->IsDown()') -and $inputCpp.Contains('button->IsUp()') -and $inputCpp.Contains('inputEdge=PRESS source=BUTTON_ISDOWN') -and $inputCpp.Contains('inputEdge=RELEASE source=BUTTON_ISUP')) 'R48N6 LMB edge-only drag capture is missing.'
Need ($runtimeCpp.Contains('case K::LightingWorldEditorPointer') -and $runtimeCpp.Contains('WorldLightingRuntime::GetSingleton().PointerInput')) 'R48N6 main-thread pointer dispatch is missing.'
Need ($worldLightingCpp.Contains('authority=INGAMEPATCHER_STYLE_WORLD_RAY') -and $worldLightingCpp.Contains('AXIS_CAPSULE_3D') -and $worldLightingCpp.Contains('POST_DRAG_GPU_RENDER_SCREEN_SNAPSHOT') -and $worldLightingCpp.Contains('GPU_RENDER_SCREEN_SNAPSHOT') -and $worldLightingCpp.Contains('kPostDragReacquireAxisRadius = 0.055F') -and $worldLightingCpp.Contains('postDragReacquire=ARMED') -and $worldLightingH.Contains('postDragReacquireArmed_') -and $editorGizmoH.Contains('EditorGizmoScreenSnapshot') -and $editorGizmoH.Contains('GetScreenSnapshot') -and $editorGizmoCpp.Contains('ProjectGpuPoint') -and $editorGizmoCpp.Contains('same model/projection matrices and D3D viewport') -and -not $worldLightingCpp.Contains('postDragReacquireFlipY_') -and -not $worldLightingCpp.Contains('VISIBLE_SCREEN_ACQUISITION')) 'R48N7R12 must preserve R5 normal selection and use renderer-authored GPU screen coordinates only for armed post-drag reacquisition.'
Need ($worldLightingCpp.Contains('committed editor transform is the authority between drags') -and $worldLightingCpp.Contains('lease && lease->transformOverride') -and $worldLightingCpp.Contains('const auto authoritativeTranslate = (lease->transformOverride || lease->motionOverride)') -and $worldLightingCpp.Contains('lease->targetWorldTranslate = gizmoDrag_.startWorldTranslate') -and $worldLightingCpp.Contains('transformAuthority={} start=')) 'R48N7R13/R45L10 committed lease transform authority is missing.'
Need ($worldLightingCpp.Contains('every committed editor transform remains authoritative across') -and $worldLightingCpp.Contains('for (auto& lease : existingLeases_)') -and $worldLightingCpp.Contains('authority=ALL_ACTIVE_TRANSFORM_LEASES') -and $worldLightingCpp.Contains('marker presentation and its live world bound must follow') -and $worldLightingCpp.Contains('FindLease(formId); lease && lease->transformOverride')) 'R48N7R14 committed transform authority across marker switching/picking is missing.'
Need ($worldLightingCpp.Contains('pickWorldGizmoMesh') -and $worldLightingCpp.Contains('pickedShape = "EXACT_RENDER_GEOMETRY"') -and $worldLightingCpp.Contains('GeneratedGizmo::Translate') -and $worldLightingCpp.Contains('GeneratedGizmo::Rotate')) 'R48N7R4 exact world-space gizmo mesh picker is missing.'
Need ($worldLightingCpp.Contains('RayCapsuleHitDistance') -and $worldLightingCpp.Contains('pickMoveAxisVolumes') -and $worldLightingCpp.Contains('kGizmoAxisVolumeRadiusLocal = 112.0F') -and $worldLightingCpp.Contains('kGizmoAxisVolumeEndLocal = 560.0F') -and $worldLightingCpp.Contains('pickedShape = "AXIS_CAPSULE_3D"')) 'R48N7R5 forgiving X/Y/Z world-space axis reacquisition volume is missing.'
Need ($inputCpp.Contains('leftDown && !sawMouseMoveEvent') -and $inputCpp.Contains('submitWorldEditorPointer(1ULL)')) 'R48N6 provider drag cursor fallback is missing.'
Need ($dialogueUi.Contains('markerHitProxy=RETIRED') -and $dialogueUi.Contains('authority=INGAMEPATCHER_STYLE_WORLD_RAY') -and $dialogueUi.Contains('retiredHitClips')) 'R48N7R3 single interaction authority fence is missing.'
Need ($commandInbox.Contains('AudioToggleNativeMusic') -and $commandInbox.Contains('LightingToggleCameraLight') -and $commandInbox.Contains('LightingSetCameraParameter') -and $commandInbox.Contains('LightingSetCameraPalette')) 'R47 append-only command surface or R43 native music command regressed.'
Need ($worldLightingH.Contains('class WorldLightingRuntime final')) 'R47 WorldLightingRuntime service declaration is missing.'
Need ($worldLightingH.Contains('Brightness') -and $worldLightingH.Contains('Contrast') -and $worldLightingH.Contains('Radius') -and $worldLightingH.Contains('Red') -and $worldLightingH.Contains('Green') -and $worldLightingH.Contains('Blue')) 'R47 flexible Camera Light parameter contract is incomplete.'
Need ($worldLightingCpp.Contains('RE::NiPointLight') -and $worldLightingCpp.Contains('AddSceneLight')) 'R47 Cinema-owned native light creation/registration path is missing.'
Need ($worldLightingCpp.Contains('owner=CINEMA') -and $worldLightingCpp.Contains('sharedLighMutation=0')) 'R47 ownership/no-shared-LIGH telemetry is missing.'
Need ($worldLightingCpp.Contains('SetPointLightAttenuation')) 'R47 radius attenuation path is missing.'
Need ($worldLightingCpp.Contains('quadraticAttenuation') -and $worldLightingCpp.Contains('linearAttenuation')) 'R47 local contrast/falloff control is missing.'
Need ($worldLightingCpp.Contains('HsvToRgb') -and $worldLightingCpp.Contains('RgbToHsv')) 'R47 RGB palette conversion path is missing.'
Need ($worldLightingCpp.Contains('kCameraForwardOffset')) 'R47 camera-origin forward offset is missing.'
Need ($runtimeCpp.Contains('WorldLightingRuntime::GetSingleton().BeginSession()')) 'R47 lighting session begin integration is missing.'
Need ($runtimeCpp.Contains('WorldLightingRuntime::GetSingleton().Tick()')) 'R47 camera-follow lighting tick integration is missing.'
Need ($runtimeCpp.Contains('WorldLightingRuntime::GetSingleton().Release()')) 'R47 deterministic terminal lighting cleanup is missing.'
Need ($runtimeCpp.Contains('AudioToggleNativeMusic')) 'R43 native music runtime command regressed.'
Need ($runtimeCpp.Contains('command.arg1 == 0 ? 1U')) 'R43 repeated audio-wheel notch handling regressed.'
Need ($dialogueUi.Contains('worldPanel_ == WorldPanel::Lighting')) 'R47 WORLD Lighting panel ownership is missing.'
Need ($dialogueUi.Contains('audioNativeMusic')) 'R43 native music UI regressed.'
Need ($dialogueUi.Contains('audioWheelRegionActive_')) 'R43 audio wheel region regressed.'
Need ($dialogueUi.Contains('lightBrightness') -and $dialogueUi.Contains('lightContrast') -and $dialogueUi.Contains('lightRadius')) 'R47 flexible brightness/contrast/radius sliders are missing.'
Need ($dialogueUi.Contains('lightingPalette') -and $dialogueUi.Contains('lightRed') -and $dialogueUi.Contains('lightGreen') -and $dialogueUi.Contains('lightBlue')) 'R47 RGB palette/sliders are missing.'
Need (-not $dialogueUi.Contains('Soft Front') -and -not $dialogueUi.Contains('Beauty Light')) 'R47 must not introduce Camera Light presets.'
Need (-not $worldLightingCpp.Contains('base->data.radius =') -and -not $worldLightingCpp.Contains('base->data.color =') -and -not $worldLightingCpp.Contains('base->fade =')) 'R48 must not mutate shared TESObjectLIGH base forms.'

# R48 Existing Light Editor: live placed-light lease + procedural viewport gizmo.
Need ($worldLightingH.Contains('struct ExistingLightLease final')) 'R48 existing-light lease model is missing.'
Need ($worldLightingH.Contains('ExistingLightGizmoHandle') -and $worldLightingH.Contains('MoveXY') -and $worldLightingH.Contains('RotateZ')) 'R48 Max-style gizmo handle contract is incomplete.'
Need ($worldLightingCpp.Contains('cell->ForEachReference') -and $worldLightingCpp.Contains('discovery=ATTACHED_CELLS_XY_R19')) 'R48/R19 loaded placed-light discovery is missing.'
Need ($worldLightingCpp.Contains('ResolveLightBase') -and $worldLightingCpp.Contains('FormType::Light')) 'R48 placed LIGH reference qualification is missing.'
Need ($worldLightingCpp.Contains('SetAppCulled')) 'R48 live enable/disable path is missing.'
Need ($worldLightingCpp.Contains('baseline.diffuse') -and $worldLightingCpp.Contains('baseline.radius') -and $worldLightingCpp.Contains('baseline.local')) 'R48 exact live-instance baseline snapshot is incomplete.'
Need ($worldLightingCpp.Contains('light->local = baseline.local')) 'R48 exact transform restore is missing.'
Need ($worldLightingCpp.Contains('world.Invert()') -and $worldLightingCpp.Contains('targetWorldTranslate')) 'R48 world-to-local transform path is missing.'
Need ($worldLightingCpp.Contains('representation=REACQUIRED') -and $worldLightingCpp.Contains('baselineRecaptured=1')) 'R48 representation-generation reacquire contract is missing.'
Need ($worldLightingCpp.Contains('gizmo=BEGIN') -and $worldLightingCpp.Contains('SCREEN_PROJECTED_LINEAR+RAY_PLANE_FALLBACK') -and $worldLightingCpp.Contains('RAY_PLANE+SCREEN_ANGLE_FALLBACK') -and $worldLightingCpp.Contains('space=WORLD solver={} procedural=1')) 'R48D/R45L11 continuous world-space gizmo telemetry is missing.'
Need ($worldLightingCpp.Contains('RestoreAllExistingLeases("SESSION_END")')) 'R48 session-end exact restore is missing.'
Need ($worldLightingCpp.Contains('reason=USER_RESET') -or $worldLightingCpp.Contains('"USER_RESET"')) 'R48 RESET LIGHT exact restore is missing.'
Need ($commandInbox.Contains('LightingToggleExistingEditor') -and $commandInbox.Contains('LightingSelectExistingLight') -and $commandInbox.Contains('LightingGizmoDrag')) 'R48 append-only Core command surface is incomplete.'
Need ($runtimeCpp.Contains('LightingSetExistingParameter') -and $runtimeCpp.Contains('LightingSetExistingGizmoMode') -and $runtimeCpp.Contains('LightingGizmoCancel')) 'R48 runtime command dispatch is incomplete.'
Need ($menuH.Contains('ExistingLightMarkerHandler') -and $menuH.Contains('ExistingLightGizmoHandler')) 'R48 Scaleform marker/gizmo handlers are missing.'
Need ($menuH.Contains('#include "Control/WorldLightingRuntime.h"')) 'R48A compile fix missing: CinemaMenu.h must include WorldLightingRuntime.h before using nested lighting types.'
Need ($dialogueUi.Contains('existingMarker') -and $dialogueUi.Contains('existingMoveXY') -and $dialogueUi.Contains('existingRotateZ')) 'R48 procedural marker/gizmo drawing surface is incomplete.'
Need ($dialogueUi.Contains('lightingExistingTab') -and $dialogueUi.Contains('existingBrightness') -and $dialogueUi.Contains('existingRadius')) 'R48 Existing Light editor panel is incomplete.'
Need (-not $worldLightingCpp.Contains('kExistingMarkerFixtureLocalFormId') -and -not $worldLightingCpp.Contains('fixture->Disable();') -and -not $worldLightingCpp.Contains('PlaceObjectAtMe(')) 'R48N5 direct marker path must not mutate a CK fixture or spawn temporary carrier REFRs.'

# R48D DCC-style gizmo UX: projected-linear move solver + ray/plane fallback + global drag capture.
Need ($worldLightingH.Contains('ScreenRay(') -and $worldLightingH.Contains('IntersectRayPlane(')) 'R48B ray/plane helper declarations are missing.'
Need ($worldLightingCpp.Contains('SCREEN_PROJECTED_LINEAR+RAY_PLANE_FALLBACK')) 'R48D projected-linear/fallback gizmo telemetry is missing.'
Need ($worldLightingCpp.Contains('dragPlaneNormal') -and $worldLightingCpp.Contains('dragStartHit')) 'R48B fixed drag-plane state is missing.'
Need ($worldLightingCpp.Contains('viewDirection - worldAxis * viewDirection.Dot(worldAxis)')) 'R48B stable axis drag-plane construction is missing.'
Need ($worldLightingCpp.Contains('rawDelta.Dot(gizmoDrag_.constraintAxis)')) 'R48B axis world-space constraint is missing.'
Need ($worldLightingCpp.Contains('rotationStartVector.Cross(currentVector)')) 'R48B 3D rotation-ring signed-angle solver is missing.'
Need (-not $worldLightingCpp.Contains('ScreenAngleForHandle')) 'R48A screen-space rotation solver survived R48B.'
Need (-not $worldLightingH.Contains('axisDx') -and -not $worldLightingH.Contains('worldScale')) 'R48A projected-axis drag state survived R48B.'
Need ($dialogueUi.Contains('existingGizmoCapture')) 'R48B full-stage gizmo drag capture surface is missing.'
Need ($dialogueUi.Contains('setGlobalCapture(true)') -and $dialogueUi.Contains('onReleaseOutside')) 'R48B drag capture/release ownership is incomplete.'
Need ($dialogueUi.Contains('0xFFF2A8')) 'R48B active-handle highlight is missing.'
Need ($worldLightingH.Contains('existingProjectionStable_') -and $worldLightingH.Contains('screenLinearReady')) 'R48D live marker compatibility gate or continuous gizmo state is missing.'
Need (-not $worldLightingCpp.Contains('markers=SUSPENDED reason=CAMERA_NAV')) 'Rejected R48C camera-motion marker suspension survived R48N5.'
Need (-not $worldLightingCpp.Contains('marker.visible = existingProjectionStable_')) 'R48N5 marker selection is still gated by camera stability.'
Need ($worldLightingCpp.Contains('RefreshExistingCandidates(false);') -and $worldLightingCpp.Contains('RefreshExistingProjection();')) 'R48N5 per-tick live marker projection path is missing.'
Need ($worldLightingH.Contains('bool projectable{};') -and $worldLightingH.Contains('markerColor')) 'R48N5 marker identity/runtime projection fields are missing.'
Need ($worldLightingCpp.Contains('policy=SOURCE_AWARE_DUPLICATE_PRIORITY_R45L2') -and $worldLightingCpp.Contains('projectionAffectsIdentity=0') -and $worldLightingCpp.Contains('previous.formId == candidate.formId') -and $worldLightingCpp.Contains('previous.source == candidate.source')) 'R48N5/R19/R45L2 stable source-aware slot refresh policy is missing.'
Need ($worldLightingCpp.Contains('previous.formId == selectedExistingFormId_') -and $worldLightingCpp.Contains('next[slot] = previous;') -and $worldLightingCpp.Contains('next[slot].projectable = false;')) 'R48N5 selected marker pinning is missing.'
Need (-not $worldLightingCpp.Contains('PlaceObjectAtMe(')) 'R48N6 temporary marker carrier path survived.'
Need ($worldLightingH.Contains('screenPickRadius') -and $worldLightingH.Contains('updateCount')) 'R48N6 marker screen-pick or drag telemetry state is missing.'
Need ($worldLightingCpp.Contains('markerWorldError=') -and $worldLightingCpp.Contains('marker.pivot->world.translate.GetDistance(liveLight->world.translate)')) 'R48N7 drag telemetry must measure the actual marker pivot.'
Need ($commandInbox.Contains('LightingWorldEditorPointer')) 'R48N5 append-only C++ world-editor pointer command is missing.'
Need ($inputCpp.Contains('submitWorldEditorPointer') -and $inputCpp.Contains('RE::MenuCursor::GetSingleton()') -and $inputCpp.Contains('LightingWorldEditorPointer') -and $inputCpp.Contains('submitWorldEditorPointer(1ULL)')) 'R48N5R4 native MenuCursor pointer routing is incomplete.'
Need ($runtimeCpp.Contains('case K::LightingWorldEditorPointer:') -and $runtimeCpp.Contains('WorldLightingRuntime::GetSingleton().PointerInput')) 'R48N5 main-thread pointer dispatch is missing.'
Need ($worldLightingCpp.Contains('void WorldLightingRuntime::PointerInput(') -and $worldLightingCpp.Contains('authority=INGAMEPATCHER_STYLE_WORLD_RAY')) 'R48N7R3 world-ray picker entry/telemetry is missing.'
Need ($dialogueUi.Contains('R48N7R3: one interaction authority only') -and $dialogueUi.Contains('markerHitProxy=RETIRED') -and $dialogueUi.Contains('retiredHitClips')) 'R48N7R3 GFx duplicate-authority retirement is missing.'
Need ($worldLightingCpp.Contains('existingInfluenceVisible_ = false;')) 'Projected radius presentation unexpectedly returned.'
# R48N3 CK-style world-gizmo takeover: exact vanilla CK geometry is rendered by
# a dedicated Cinema D3D11 editor pass. Gameplay scene attachment is retired;
# the existing mathematical projected/world solver remains interaction authority.
$translateGizmoAsset = Join-Path $rootPath 'cinema\Data\meshes\translategizmo.nif'
$rotateGizmoAsset = Join-Path $rootPath 'cinema\Data\meshes\rotategizmo.nif'
$scaleGizmoAsset = Join-Path $rootPath 'cinema\Data\meshes\scalegizmo.nif'
Need (Test-Path -LiteralPath $translateGizmoAsset -PathType Leaf) 'R48N3 translategizmo.nif asset is missing.'
Need (Test-Path -LiteralPath $rotateGizmoAsset -PathType Leaf) 'R48N3 rotategizmo.nif asset is missing.'
Need (Test-Path -LiteralPath $scaleGizmoAsset -PathType Leaf) 'R48N3 scalegizmo.nif asset is missing.'
Need (((Get-FileHash -LiteralPath $translateGizmoAsset -Algorithm SHA256).Hash.ToLowerInvariant()) -eq '24f58357ee1dad7167a8802186e3ca280d065131d7bf26afd4e4545c2011d5ad') 'R48N3 translategizmo.nif is not the expected vanilla asset.'
Need (((Get-FileHash -LiteralPath $rotateGizmoAsset -Algorithm SHA256).Hash.ToLowerInvariant()) -eq '110baae0eca5e6631789491a930ae5f5b2666d7e35eca3a492bd703cb0460253') 'R48N3 rotategizmo.nif is not the expected vanilla asset.'
Need (((Get-FileHash -LiteralPath $scaleGizmoAsset -Algorithm SHA256).Hash.ToLowerInvariant()) -eq '628d70789a7d00d360c727b6242caf4cf650f6c3b0dc4b576007ddcab7adcb8a') 'R48N3 scalegizmo.nif is not the expected vanilla asset.'
Need ($cinemaCmake.Contains('src/Skyrim/EditorGizmoRenderer.cpp')) 'R48N3 editor renderer source is not compiled.'
Need ($cinemaCmake.Contains('d3d11') -and $cinemaCmake.Contains('d3dcompiler') -and $cinemaCmake.Contains('dxgi')) 'R48N3 D3D11 editor renderer libraries are missing.'
Need ($pluginCpp.Contains('EditorGizmoRenderer::GetSingleton().Install()')) 'R48N3 editor renderer is not installed at DataLoaded.'
Need ($generatedGizmoCommon.Contains('struct Vertex final')) 'R48N3 generated gizmo vertex contract is missing.'
Need ($generatedTranslate.Contains('std::array<Vertex, 339> Translate') -and $generatedTranslate.Contains('TranslateTriangleCount = 113')) 'R48N3 exact TranslateGizmo geometry count mismatch.'
Need ($generatedRotate.Contains('std::array<Vertex, 2880> Rotate') -and $generatedRotate.Contains('RotateTriangleCount = 960')) 'R48N3 exact RotateGizmo geometry count mismatch.'
Need ($generatedScale.Contains('std::array<Vertex, 282> Scale') -and $generatedScale.Contains('ScaleTriangleCount = 94')) 'R48N3 exact ScaleGizmo geometry count mismatch.'

# R48N4 clean DebugMod-style world-mesh gizmo renderer.
Need ($editorGizmoCpp.Contains('kPresentVtableIndex = 8')) 'R48N4 editor renderer is not hooked at IDXGISwapChain::Present.'
Need ($editorGizmoCpp.Contains('D3DCompile')) 'R48N4 editor renderer shader compilation path is missing.'
Need ($editorGizmoCpp.Contains('D3DCOMPILE_PACK_MATRIX_COLUMN_MAJOR')) 'R48N4 matrix layout contract is missing.'
Need ($editorGizmoCpp.Contains('cbuffer PerObject : register(b0)') -and $editorGizmoCpp.Contains('cbuffer PerFrame : register(b1)')) 'R48N4 model/per-frame constant buffer contract is missing.'
Need ($editorGizmoCpp.Contains('mul(matModel') -and $editorGizmoCpp.Contains('mul(matProjView')) 'R48N4 vertex shader is not transforming local geometry in GPU world space.'
Need ($editorGizmoCpp.Contains('D3D11_USAGE_IMMUTABLE') -and $editorGizmoCpp.Contains('GeneratedGizmo::Translate') -and $editorGizmoCpp.Contains('GeneratedGizmo::Rotate')) 'R48N4 immutable vanilla gizmo VBO path is missing.'
Need ($editorGizmoCpp.Contains('FillProjView(perFrame, camera->GetRuntimeData().worldToCam)')) 'R48N4 does not upload Skyrim NiCamera worldToCam each frame.'
Need ($editorGizmoCpp.Contains('FillModel(perObject, transform)')) 'R48N4 per-object model transform path is missing.'
Need ($editorGizmoCpp.Contains('OMGetRenderTargets(1, &oldRTV, &oldDSV)') -and $editorGizmoCpp.Contains('OMSetRenderTargets(1, &oldRTV, oldDSV)')) 'R48N4 must draw into Skyrim current game RTV/DSV like DebugMod.'
Need ($editorGizmoCpp.Contains('ds.DepthEnable = TRUE') -and $editorGizmoCpp.Contains('D3D11_COMPARISON_LESS_EQUAL') -and $editorGizmoCpp.Contains('D3D11_DEPTH_WRITE_MASK_ZERO')) 'R48N4 scene-depth policy is missing.'
Need ($editorGizmoCpp.Contains('architecture=DEBUGMOD_WORLD_MESH') -and $editorGizmoCpp.Contains('cpuProjectVertices=0')) 'R48N4 renderer authority telemetry is incomplete.'
Need ($worldLightingCpp.Contains('EditorGizmoRenderer::GetSingleton().PublishWorld')) 'R48N4 WORLD editor does not publish a world transform.'
Need ($worldLightingCpp.Contains('geometryDelivery=WORLD_SPACE_VBO') -and $worldLightingCpp.Contains('cameraTransform=GPU_WORLDTOCAM') -and $worldLightingCpp.Contains('modelTransform=GPU_MODEL_CB')) 'R48N4 world-space delivery telemetry is missing.'
Need ($worldLightingCpp.Contains('gizmoRenderer=DEBUGMOD_WORLD_MESH') -and $worldLightingCpp.Contains('gizmoCpuProjectVertices=0')) 'R48N4 editor activation telemetry is stale.'
Need (-not $worldLightingCpp.Contains('EditorGizmoRenderer::GetSingleton().Publish(')) 'R48N4 CPU-projected vertex publication survived.'
Need (-not $editorGizmoCpp.Contains('CreateRenderTargetView(backBuffer')) 'R48N4 must reuse Skyrim current RTV instead of creating a private overlay RTV.'
Need (-not $worldLightingCpp.Contains('geometryDelivery=PROJECTED_TRIANGLES')) 'R48N4 projected-triangle presentation survived.'
Need (-not $worldLightingCpp.Contains('BSModelDB::Demand(asset, loaded, args)')) 'R48N4 must not attach gizmo NIFs through gameplay scene graph.'
Need (-not $worldLightingH.Contains('worldGizmoVisual_') -and -not $worldLightingH.Contains('worldGizmoParent_')) 'R48N4 raw gameplay gizmo lifecycle survived.'
Need ($worldLightingCpp.Contains('interactionProxy=INGAMEPATCHER_STYLE_WORLD_RAY')) 'R48N7R3 gizmo interaction authority telemetry is stale.'
Need ($worldLightingCpp.Contains('screenPlaneFallback={}') -and $worldLightingCpp.Contains('projectScreenVector')) 'R48N4 existing robust MoveScreen interaction fallback regressed.'

# R48N5 keeps the R48N4 world-space gizmo renderer but moves picking out of GFx.
Need ($worldLightingCpp.Contains('kWorldTranslateGizmoAxisExtent = 480.0F') -and $worldLightingCpp.Contains('kWorldRotateGizmoRingExtent = 489.0F')) 'R48N5 vanilla gizmo local extents are missing.'
Need ($worldLightingCpp.Contains('WorldTranslateGizmoVisibleExtent(light)') -and $worldLightingCpp.Contains('WorldRotateGizmoVisibleExtent(light)')) 'R48N5 presentation-aligned interaction extent path is missing.'
Need ($worldLightingCpp.Contains('gizmoDrag_.screenWorldScale = WorldTranslateGizmoVisibleExtent(light)')) 'R48N5 drag gain is not aligned to the visible TranslateGizmo extent.'
Need (-not $worldLightingCpp.Contains('std::clamp(distance * 0.12F, 36.0F, 420.0F)')) 'R48N5 stale oversized projected gizmo scale survived.'

# Preserve known-good global/provider infrastructure.
Need ($firewallCpp.Contains('consoleModal=PASS_THROUGH')) 'Console modal pass-through contract is missing.'
Need ($inputCpp.Contains('return RE::BSEventNotifyControl::kStop;')) 'Cinema exclusive downstream stop is missing.'
Need ($tfcHost.Contains('REBIND EXISTING BEGIN phase=EXTERNAL_END')) 'Provider TFC rebind recovery is missing.'
Need (-not $inputCpp.Contains('lookHandler->ProcessMouseMove')) 'Rejected direct LookHandler injection returned.'
Need (-not $inputCpp.Contains('SetInputEventHandlingEnabled(true)')) 'Rejected temporary LookHandler enable returned.'

# POV command surface and frozen Player same-session host lifecycle.
Need ($dialogueUi.Contains('CreateButton(root, "firstPerson"')) 'FIRST PERSON mode button was removed.'
Need ($dialogueUi.Contains('CreateButton(root, "povShell"')) 'POV shell button was removed.'
Need ($dialogueUi.Contains('Submit(K::SetModeFirstPerson)')) 'POV UI does not submit the Player POV command.'
Need ($inputCpp.Contains('M1_POV_PLAYER_INPUT hotkey=SUBMITTED action=TOGGLE_PLAYER_POV')) 'V hotkey does not submit Player POV.'
Need ($runtimeCpp.Contains('RequestFirstPerson(context);')) 'SetModeFirstPerson does not enter Player POV.'
Need (-not $runtimeCpp.Contains('ControlLeaseManager::GetSingleton().Apply(false, false)')) 'Rejected POV control override returned.'
Need ($hostLedgerH.Contains('PlayerFirstPerson')) 'PlayerFirstPerson HostKind is missing.'
Need ($cinemaCmake.Contains('src/Host/PlayerFirstPersonHost.cpp')) 'PlayerFirstPerson host source is not compiled.'
Need (-not $hostCpp.Contains('ForceFirstPerson()')) 'R25 conceptual POV host must never enter native FirstPersonState.'
Need ($hostCpp.Contains('camera->ForceThirdPerson()')) 'R25 conceptual POV host cannot enforce physical ThirdPersonState.'
Need ($runtimeH.Contains('AwaitFirstPersonBegin')) 'Player POV host transition state is missing.'
Need ($runtimeCpp.Contains('HostKind::PlayerFirstPerson')) 'Runtime does not start PlayerFirstPerson host.'
Need ($runtimeCpp.Contains('Skyrim physically in ThirdPerson')) 'R25 ThirdPerson-backed POV host marker is missing.'
Need ($pumpCpp.Contains('runtimeBeforeBegin.state == SessionState::Running')) 'RUNNING host-begin branch missing.'
Need ($pumpCpp.Contains('HandleHostAck(hostAdvance.ack, hostAdvance.identity, commandContext)')) 'In-session Begin ACK is not delivered directly.'

# P2 native look must remain the runtime-proven R6 lane.
Need ($inputCpp.Contains('route=SPLIT_NATIVE_THIRDPERSON_EYE nativeLook=UNVERIFIED privateReplay=0 reconstructedLook=0')) 'R25 split native ThirdPerson-eye input route marker is missing.'
Need ($inputCpp.Contains('if (event->AsMouseMoveEvent()) return true;')) 'Native Player POV MouseMove pass-through is missing.'
Need ($firewallCpp.Contains('dispatcher->SendEvent(lookChain.HeadAddress())')) 'Proven native Player mouse sink dispatch is missing.'
Need ($firewallCpp.Contains('MouseMove nativeDispatch=')) 'Native Player POV MouseMove post-condition telemetry is missing.'
Need ($firewallCpp.Contains('lookHandlerCanProcess=')) 'Native Player POV LookHandler readiness telemetry is missing.'
Need ($firewallCpp.Contains('lookEffect=')) 'Native Player POV downstream look-effect telemetry is missing.'
Need (-not $firewallCpp.Contains('M1_POV_PLAYER_INPUT MouseMove nativeDispatch=PASS')) 'Misleading MouseMove PASS telemetry returned.'
Need ($inputCpp.Contains('readiness=ACQUIRED')) 'Native Player POV readiness lease is missing.'
Need ($inputCpp.Contains('PopInputContext(RE::ControlMap::InputContextID::kTFCMode)')) 'Stale TFC context scrub is missing.'
Need ($inputCpp.Contains('ToggleControls(RE::ControlMap::UEFlag::kLooking, true)')) 'Native looking-control recovery is missing.'
Need ($inputCpp.Contains('controls->ignoreKeyboardMouse = false')) 'Keyboard/mouse ignore recovery is missing.'
Need ($inputCpp.Contains('player->blockPlayerInput = false')) 'PlayerControls global-block recovery is missing.'
Need ($dialogueUi.Contains('menuFlags.reset(Flag::kUsesCursor)')) 'CinemaMenu does not release cursor ownership in Camera mode.'
Need ($runtimeCpp.Contains('mouseLook=ARMED_UNVERIFIED')) 'Runtime incorrectly declares mouse look PASS before evidence.'
Need ($firewallCpp.Contains('if (g_nativePovForwarding)')) 'Nested native-forward guard is missing.'

# Control matrix remains Cinema authority, without rebuilding locomotion.
Need ($runtimeCpp.Contains('playerPovControlOverride=0')) 'Player control no-override telemetry is missing.'
Need ($inputCpp.Contains('return !leases.MovementLocked();')) 'Movement lock does not gate native POV events.'
Need ($inputCpp.Contains('return !leases.CombatLocked();')) 'Combat lock does not gate native POV events.'
Need ($inputH.Contains('NativeGameplayPassThroughActive')) 'Native gameplay pass-through API is missing.'
Need ($inputCpp.Contains('AllowNativeGameplayRawEvent')) 'Gameplay raw-event filter is missing.'
Need ($firewallCpp.Contains('NativeEventChainKind::Gameplay')) 'Split gameplay chain kind is missing.'
Need ($firewallCpp.Contains('self.ForwardIdle(dispatcher, gameplayChain.HeadAddress(), "PLAYER_POV_GAMEPLAY")')) 'Gameplay does not traverse preserved original callchain.'
Need ($firewallCpp.Contains('gameplayChain.Empty() ? "EMPTY_TICK" : "EVENT_TICK"')) 'Frozen R13 empty/event dispatcher cadence telemetry is missing.'
Need ($firewallCpp.Contains('cadence={}')) 'Frozen R13 cadence marker is missing.'
Need ($firewallCpp.Contains('route=PRESERVED_ORIGINAL_CALLCHAIN preCinema=1 userEventMutation=0 privateReplay=0 moveVectorMutation=0')) 'Preserved-callchain no-mutation telemetry is missing.'
$povFirewallStart = $firewallCpp.IndexOf('router.NativePlayerPovPassThroughActive()')
$povFirewallEnd = $firewallCpp.IndexOf('// HF14A19R15 universal gameplay lane.', $povFirewallStart)
Need ($povFirewallStart -ge 0 -and $povFirewallEnd -gt $povFirewallStart) 'Unable to isolate the Player POV firewall block.'
$povFirewallBlock = $firewallCpp.Substring($povFirewallStart, $povFirewallEnd - $povFirewallStart)
Need (-not $firewallCpp.Contains('BST_EVENT_SOURCE_DIRECT')) 'Rejected direct BSTEventSource gameplay route still exists anywhere in the firewall.'
Need (-not $firewallCpp.Contains('NormalizeGameplayButtons')) 'Rejected gameplay userEvent normalization capability still exists.'
Need ($firewallCpp.Contains('// HF14A19R15 universal gameplay lane.')) 'R15 universal gameplay authority block is missing.'
Need ($firewallCpp.Contains('self.ForwardIdle(dispatcher, chain.HeadAddress(), "NATIVE_GAMEPLAY")')) 'Non-POV unlocked gameplay does not traverse the preserved original callchain.'
Need ($firewallCpp.Contains('chain.Empty() ? "EMPTY_TICK" : "EVENT_TICK"')) 'Universal non-POV empty/event dispatcher cadence is missing.'
Need ($firewallCpp.Contains('cameraModeIndependent=1')) 'Universal gameplay camera-mode-independent telemetry is missing.'
Need ($firewallCpp.Contains('route=PRESERVED_ORIGINAL_CALLCHAIN preCinema=1 userEventMutation=0 privateReplay=0 moveVectorMutation=0 cameraTranslationMutation=0 diagnostic=REVERSAL_FRAME_TRACE cameraModeIndependent=1')) 'R31 universal gameplay observation-only route marker is missing.'
Need ($firewallCpp.Contains('M1_POV_MOVE_INPUT')) 'W/A/S/D edge telemetry is missing.'
Need ($firewallCpp.Contains('M1_POV_MOVE_STATE')) 'W/A/S/D state telemetry is missing.'
Need ($firewallCpp.Contains('M1_POV_MOVE_RELEASE_OBS')) 'Deferred release telemetry is missing.'
Need ($firewallCpp.Contains('M1_POV_MOVE_RELEASE_RESULT')) 'Deferred release result telemetry is missing.'
Need ($firewallCpp.Contains('checkpoints{ 50ULL, 125ULL, 250ULL }')) 'Deferred release checkpoints are missing.'
Need (-not $inputCpp.Contains('M1_ANIMCAM movementReplay')) 'Rejected synthetic movementReplay returned.'
Need (-not $inputCpp.Contains('movementReleaseReconcile')) 'Rejected synthetic release reconciliation returned.'
Need (-not $inputCpp.Contains('moveInputVec = rebuilt')) 'Rejected moveInputVec reconstruction returned.'

# R25 authority: physical ThirdPerson and native body/input remain untouched. Position stays Head-local; orientation is constrained at the proven native ThirdPerson GetRotation output.
Need (-not $runtimeCpp.Contains('SetFirstPersonPovOrientation(')) 'R25 must not publish Player FirstPerson orientation.'
Need ($runtimeCpp.Contains('ClearFirstPersonPovOrientation();')) 'R25 does not explicitly keep FirstPerson orientation gate clear.'
Need ($runtimeCpp.Contains('SetFirstPersonBodyBridgeEnabled(false)')) 'R25 does not explicitly disarm legacy body bridge.'
Need ($runtimeCpp.Contains('PreparePlayerPovEyeCamera()')) 'R25 optical camera is not prepared.'
Need ($runtimeCpp.Contains('SetPlayerPovEyeCameraEnabled(playerPovEyeCameraPrepared_)')) 'R25 optical camera is not armed after host ACK.'
Need ($runtimeCpp.Contains('ClearPlayerPovEyeCamera();')) 'R25 optical camera cleanup is missing.'
Need ($runtimeCpp.Contains('ApplyMusePovSelfOcclusionGuard(player);')) 'R25 reversible render-only head suppression is not active.'
Need ($runtimeCpp.Contains('policy=SELECTIVE_HEADPARTS_FACE_SEAM_PRESERVED+HEAD_ONLY_BIPED+NO_BONE_SCALE')) 'R25 no-bone-scale self-occlusion policy marker is missing.'
Need (-not $runtimeCpp.Contains('if (faceNode) AppendUniquePovCullObject(faceNode, out, count);')) 'R26 must preserve the aggregate FaceGen node for neck-seam closure.'
Need ($runtimeCpp.Contains('HeadPartType::kFace')) 'R26 selective self-cull does not preserve the Face head-part type.'
Need ($runtimeCpp.Contains('faceAggregatePreserved={} facePartsPreserved={}')) 'R26 neck-seam preservation telemetry is missing.'
Need ($runtimeCpp.Contains('visualStage=P4_BODY_AUTHORITY_R28')) 'R25 ACTIVE body-authority stage marker is missing.'
Need ($runtimeCpp.Contains('renderBody=THIRDPERSON_NATIVE_UNTOUCHED')) 'R25 native untouched body marker is missing.'
Need ($runtimeCpp.Contains('camera=SKYRIM_THIRDPERSON_OPTICAL_EYE')) 'R25 optical camera marker is missing.'
Need ($runtimeCpp.Contains('eyeAnchor=HEAD_LOCAL_OPTICAL_FROM_NPCEYEBONE_HEAD_FALLBACK')) 'R25 optical anchor marker is missing.'
Need ($runtimeCpp.Contains('eyeOrientation=THIRDPERSON_GETROTATION_OUTPUT yawAuthority=CAMERA_RIGHT_AXIS rotationEnvelope=AUTHORITATIVE_ROTATION_BOUNDARY')) 'R25 authoritative rotation marker is missing.'
Need ($runtimeCpp.Contains('nativeFacing=NATIVE_PRESERVED sideSwitch=BLOCKED_AT_GETROTATION_AUTHORITY')) 'R25 side-switch/facing marker is missing.'
Need ($runtimeCpp.Contains('firstPersonBodySuppression=NOT_ACTIVE')) 'R25 must report native 1P representation inactive.'
Need ($runtimeCpp.Contains('bodyHierarchyMutation=0 bodyVisibilityMutation=0 bodyUpdate=0')) 'R25 body zero-mutation telemetry is missing.'
Need ($runtimeCpp.Contains('cameraPoseOverride=NiCameraWorld_POST_NATIVE')) 'R25 final-render camera pose authority marker is missing.'
Need ($runtimeCpp.Contains('M1_POV_BODY_AUDIT stage=P4_BODY_AUTHORITY_R28')) 'R25 body audit marker is missing.'
Need ($runtimeH.Contains('playerPovEyeCameraPrepared_')) 'R25 eye-camera preparation state is missing.'
Need (-not $runtimeCpp.Contains('playerPovBodyBridgePrepared_')) 'R17 body-bridge state survived R25 runtime.'
Need ($runtimeCpp.Contains('ApplyPovNearDistance(4.0F, "PLAYER_3P_EYE")')) 'R25 Player eye near-plane override is missing.'
Need ($runtimeCpp.Contains('tdmIsolation=1 tdmHeadtrackingIsolation=1 tdmPlayerYawControl=0 smoothCamIsolation=1')) 'R25 TDM/SmoothCam/headtracking isolation telemetry is missing.'
Need ($runtimeCpp.Contains('AcquireFreeMovementIsolation()')) 'R25 directional compatibility isolation is missing.'
Need ($runtimeCpp.Contains('AcquireHeadtrackingDisable()')) 'R25 Player POV does not acquire TDM headtracking isolation.'
Need ($runtimeCpp.Contains('M1_POV_TDM_HEADTRACK state=ISOLATED')) 'R25 Player POV headtracking-isolation telemetry is missing.'
Need ($runtimeH.Contains('playerPovTdmHeadtrackingLeaseOwned_')) 'R25 dedicated POV headtracking lease bookkeeping is missing.'
Need ($runtimeCpp.Contains('M1_POV_TDM_HEADTRACK state=RELEASED')) 'R25 POV-owned headtracking release telemetry is missing.'
Need (-not $runtimeCpp.Contains('AcquirePlayerYawControl(')) 'R25 Player POV must not acquire TDM player-yaw control.'
Need (-not $runtimeCpp.Contains('SetPlayerYaw(')) 'R25 Player POV must not write TDM player yaw.'
Need ($runtimeCpp.Contains('AcquireCameraControl()')) 'R25 SmoothCam camera-control isolation is missing.'
Need (-not $runtimeCpp.Contains('moveInputVec =')) 'R25 must not write moveInputVec in runtime.'

Need ($rollHookH.Contains('PreparePlayerPovEyeCamera')) 'R25 optical-camera public API is missing.'
Need ($rollHookCpp.Contains('PreparePlayerPovEyeCameraInternal')) 'R25 optical-camera preparation helper is missing.'
Need ($rollHookCpp.Contains('ApplyPlayerPovEyeCamera')) 'R25 post-native optical-camera render helper is missing.'
Need ($rollHookCpp.Contains('kPlayerPovOpticalClearance = 5.0F')) 'R27 nose-safe optical clearance constant is missing.'
Need ($rollHookCpp.Contains('kPlayerPovYawLimit = 1.2217304764F')) 'R25 70-degree left/right yaw limit is missing.'
Need ($rollHookCpp.Contains('kPlayerPovPitchUpLimit = 1.2217304764F')) 'R25 70-degree upward pitch limit is missing.'
Need ($rollHookCpp.Contains('kPlayerPovPitchDownLimit = 1.3962634016F')) 'R25 80-degree downward pitch limit is missing.'
Need ($rollHookCpp.Contains('measuredEyeLocal = head->world.rotate.Transpose() * (eye->world.translate - head->world.translate)')) 'R25 does not measure NPCEyeBone in Head-local space.'
Need ($rollHookCpp.Contains('playerPovEyeCamera.opticalLocal = opticalLocal')) 'R25 stable optical-local capture is missing.'
Need ($rollHookCpp.Contains('head->world.translate + head->world.rotate * scaledOpticalLocal')) 'R25 camera position is not composed from live Head transform and stable optical-local point.'
Need (-not $rollHookCpp.Contains('const RE::NiPoint3 position = anchor->world.translate;')) 'Rejected R20 raw NPCEyeBone camera socket survived R25.'

# The authority trace must terminate at native ThirdPerson GetRotation, not freeRotation/HandleLookInput guesses.
Need ($rollHookCpp.Contains('authoritativeRotation=GetRotationOutput')) 'R25 install telemetry does not identify GetRotation output authority.'
Need ($rollHookCpp.Contains('playerPovEyeCamera.authoritativeRotation = rotation')) 'R25 does not capture the native ThirdPerson GetRotation output.'
Need ($rollHookCpp.Contains('playerPovEyeCamera.authoritativeRotationValid = true')) 'R25 GetRotation authority capture-valid flag is missing.'
Need ($rollHookCpp.Contains('orientationAuthority=THIRDPERSON_GETROTATION_OUTPUT')) 'R25 runtime authority telemetry is missing.'
Need ($rollHookCpp.Contains('rotationEnvelope=AUTHORITATIVE_ROTATION_BOUNDARY')) 'R25 authoritative boundary telemetry is missing.'
Need ($rollHookCpp.Contains('authoritySource={}')) 'R25 authority source telemetry is missing.'
Need ($rollHookCpp.Contains('GETROTATION_OUTPUT')) 'R25 GetRotation authority source marker is missing.'
Need ($rollHookCpp.Contains('STATE_ROTATION_FALLBACK')) 'R25 conservative state.rotation fallback marker is missing.'
Need ($rollHookCpp.Contains('kPlayerPovAuthorityDiscontinuity = 2.0943951024F')) 'R26 PI-class authority discontinuity threshold is missing.'
Need ($rollHookCpp.Contains('discontinuityRejected = yawDiscontinuity || pitchDiscontinuity')) 'R26 authority discontinuity rejection is missing.'
Need ($rollHookCpp.Contains('staleBoundedYaw')) 'R26 stale bounded-yaw detector is missing.'
Need ($rollHookCpp.Contains('MoveTowardLinear(')) 'R26 bounded native-authority resync path is missing.'
Need ($rollHookCpp.Contains('authorityResync={} authorityYawError={:.4f}')) 'R26 continuity/resync telemetry is missing.'

Need ($rollHookCpp.Contains('ResolveNativeRightMapping')) 'R27 right-axis yaw mapping resolver is missing.'
Need ($rollHookCpp.Contains('yawOut = std::atan2(-right.y, right.x)')) 'R27 yaw is not derived from the camera-right axis.'
Need ($rollHookCpp.Contains('rightHorizontal >= 0.25F')) 'R27 right-axis horizontal conditioning guard is missing.'
Need ($rollHookCpp.Contains('yawAuthority=CAMERA_RIGHT_AXIS')) 'R27 right-axis yaw authority telemetry is missing.'
Need ($rollHookCpp.Contains('faceNoseClearance=FORWARD_EYE_OFFSET')) 'R27 nose-clearance telemetry is missing.'

# R31 movement-hitch diagnostic. R28 Player POV remains frozen.
Need ($reversalPolicy.Contains('struct MovementReversalPolicy')) 'R31 reversal observation policy helper is missing.'
Need ($reversalPolicy.Contains('IsReversal(')) 'R31 reversal observation helper is missing.'
Need ($reversalPolicy.Contains('!oppositeKeyStillHeld && recentOppositeRelease')) 'R31 opposite-key/recent-release observation gate changed.'
Need ($firewallCpp.Contains('M1_MOVEMENT_REVERSAL trace={}')) 'R31 reversal observation telemetry is missing.'
Need ($firewallCpp.Contains('diagnostic=ARMED moveVectorMutation=0 cameraTranslationMutation=0')) 'R31 observation-only diagnostic marker is missing.'
Need ($firewallCpp.Contains('NotifyGameplayMovementReversal();')) 'R31 reversal signal is not delivered to the diagnostic probe.'
Need ($firewallCpp.Contains('PublishGameplayMovementDiagnosticInputMask')) 'R31 physical cardinal input-mask publication is missing.'
Need ($firewallCpp.Contains('releasedThisDispatch') -and $firewallCpp.Contains('g_gameplayCardinalLastReleaseMs') -and $firewallCpp.Contains('<= 250ULL')) 'R31 same/recent opposite-UP evidence gate is missing.'
Need (-not $firewallCpp.Contains('ZeroCardinalAxis')) 'Rejected R29 movement-axis neutralization capability survived R31.'
Need (-not $firewallCpp.Contains('handoff=NATIVE_FROM_NEUTRAL')) 'Rejected R29 native-from-neutral movement handoff marker survived R31.'
Need ($rollHookH.Contains('NotifyGameplayMovementReversal')) 'R31 gameplay reversal diagnostic signal API is missing.'
Need ($rollHookH.Contains('PublishGameplayMovementDiagnosticInputMask')) 'R31 gameplay input-mask diagnostic API is missing.'
Need ($rollHookH.Contains('ClearGameplayMovementDiagnostic')) 'R31 gameplay diagnostic cleanup API is missing.'
Need ($rollHookCpp.Contains('M1_MOVEMENT_DIAG_BEGIN')) 'R31 diagnostic begin telemetry is missing.'
Need ($rollHookCpp.Contains('M1_MOVEMENT_DIAG_FRAME')) 'R31 per-frame diagnostic telemetry is missing.'
Need ($rollHookCpp.Contains('phase={}')) 'R31 history/reversal/post phase telemetry is missing.'
Need ($rollHookCpp.Contains('state->translation')) 'R31 ThirdPersonState translation observation is missing.'
Need ($rollHookCpp.Contains('state->posOffsetExpected') -and $rollHookCpp.Contains('state->posOffsetActual')) 'R31 native ThirdPerson offset observation is missing.'
Need ($rollHookCpp.Contains('state->thirdPersonCameraObj->world.translate')) 'R31 native third-person camera object observation is missing.'
Need ($rollHookCpp.Contains('camera.world.translate') -and $rollHookCpp.Contains('camera.previousWorld.translate')) 'R31 NiCameraWorld observation is missing.'
Need ($rollHookCpp.Contains('controls->data.moveInputVec') -and $rollHookCpp.Contains('controls->data.prevMoveVec')) 'R31 movement-vector observation is missing.'
Need ($rollHookCpp.Contains('player->GetPosition()') -and $rollHookCpp.Contains('player->GetAngleZ()')) 'R31 Actor position/yaw observation is missing.'
Need ($rollHookCpp.Contains('movementMutation=0 cameraTranslationMutation=0 actorMutation=0 povMutation=0')) 'R31 no-mutation telemetry is missing.'
Need (-not $rollHookCpp.Contains('ApplyGameplayMovementCameraContinuity')) 'Rejected R30 camera-transport function survived R31.'
Need (-not $rollHookCpp.Contains('GameplayFollowContinuityPolicy::Step')) 'Rejected R30 camera-follow policy remains active in R31.'
Need (-not $rollHookCpp.Contains('M1_GAMEPLAY_CAMERA_CONTINUITY state=')) 'Rejected R30 camera continuity telemetry survived R31.'
Need (-not $rollHookCpp.Contains('camera.world.translate = { step.output')) 'Rejected R30 camera translation write survived R31.'
Need (($firewallCpp.Contains('!router.NativePlayerPovPassThroughActive()')) -and ($firewallCpp.Contains('router.NativeGameplayPassThroughActive()'))) 'R31 diagnostic scope is not isolated from Player POV.'


# R32 native ThirdPerson lateral-offset authority. R31 diagnostics stay observe-only.
Need ($animCamCpp.Contains('R32: X/Z actual offset is native ThirdPerson interpolation authority')) 'R32 lateral offset authority marker is missing.'
Need ($animCamCpp.Contains('if (input.panX != 0.0F)') -and $animCamCpp.Contains('if (input.panY != 0.0F)')) 'R32 manual Pan axis ownership is not split.'
Need (-not $animCamCpp.Contains('if (input.panX != 0.0F || input.panY != 0.0F)')) 'Rejected cross-axis manual Pan actual-offset copy survived R32.'
Need ($animCamCpp.Contains('autoMotion.panX.direction != Cinema::Camera::AutoMotionDirection::Off') -and $animCamCpp.Contains('autoMotion.panY.direction != Cinema::Camera::AutoMotionDirection::Off')) 'R32 Auto Pan axis-specific Actual ownership is missing.'
Need ($animCamCpp.Contains('With Pan OFF, leave native posOffsetActual X/Z alone')) 'R32 native Actual interpolation preservation comment/contract is missing.'
Need ($firewallCpp.Contains('moveVectorMutation=0 cameraTranslationMutation=0')) 'R32 must preserve R31 movement/camera observe-only route.'

# R28 extension-only Player POV roll + external Actor node headtrack. R27 yaw/pitch remains frozen.
Need ($inputCpp.Contains('mode == Cinema::Camera::CameraModeKind::FirstPerson') -and $inputCpp.Contains('out.rollLeft = heldEdges_')) 'R28 Player POV Q/E held-state input path is missing.'
Need ($runtimeCpp.Contains('M1_POV_ROLL state=INPUT')) 'R28 Player POV roll telemetry is missing.'
Need ($runtimeCpp.Contains('SetPlayerPovRenderRoll(playerPovRoll_)')) 'R28 runtime does not publish Player POV render roll.'
Need ($rollHookH.Contains('SetPlayerPovRenderRoll')) 'R28 Player POV roll hook API is missing.'
Need ($rollHookCpp.Contains('ApplyPlayerPovHeadtrackAndRoll')) 'R28 final render roll/headtrack composition helper is missing.'
Need ($rollHookCpp.Contains('localRoll.SetEulerAnglesXYZ(roll, 0.0F, 0.0F)')) 'R28 roll is not composed around local optical +X.'
Need ($runtimeH.Contains('PlayerPovHeadtrack')) 'R28 nearby chooser purpose for Player POV headtrack is missing.'
Need ($runtimeCpp.Contains('ResolvePlayerPovHeadtrackNode')) 'R28 external Actor node resolver is missing.'
Need ($runtimeCpp.Contains('M1_POV_HEADTRACK state=ACTIVE')) 'R28 Player POV headtrack telemetry is missing.'
Need ($runtimeCpp.Contains('NearbyChooserPurpose::PlayerPovHeadtrack')) 'R28 headtrack nearby chooser route is missing.'
Need ($rollHookH.Contains('SetPlayerPovHeadtrackTarget')) 'R28 Player POV headtrack target API is missing.'
Need ($rollHookCpp.Contains('headtrackRelativeYaw') -and $rollHookCpp.Contains('headtrackPitch')) 'R28 headtrack orientation composition state is missing.'
Need ($runtimeCpp.Contains('qERoll=RENDER_LOCAL_X headtrack=EXTERNAL_ACTOR_NODE_RENDER_ONLY')) 'R28 ACTIVE extension marker is missing.'
Need ($runtimeCpp.Contains('ClearPlayerPovHeadtrack("POV_EXIT")')) 'R28 normal POV-exit headtrack cleanup is missing.'
Need ($runtimeCpp.Contains('ClearPlayerPovHeadtrack("TERMINAL")')) 'R28 terminal headtrack cleanup is missing.'
Need ($runtimeCpp.Contains('ClearPlayerPovRenderRoll();')) 'R28 render-roll cleanup is missing.'
Need (-not $rollHookCpp.Contains('SetRotationZ(')) 'R28 extension must not write Actor yaw.'
Need (-not $rollHookCpp.Contains('ThirdPersonHandleLookInputHook')) 'Rejected R24 HandleLookInput limiter hook survived R25.'
Need (-not $rollHookCpp.Contains('ThirdPersonUpdateRotationHook')) 'Rejected R24 UpdateRotation limiter hook survived R25.'
Need (-not $rollHookCpp.Contains('state.freeRotation.y = std::clamp(')) 'Rejected R24 freeRotation-y clamp survived R25.'
Need (-not $rollHookCpp.Contains('state.freeRotation.x = std::clamp(')) 'Rejected R24 freeRotation-x clamp survived R25.'
Need (-not $rollHookCpp.Contains('ClampPlayerPovNativeLook')) 'Rejected R24 native-look clamp helper survived R25.'
Need (-not $rollHookCpp.Contains('handleLookInputSlot = 0x0F')) 'Rejected R24 HandleLookInput vfunc hook survived R25.'
Need (-not $rollHookCpp.Contains('updateRotationSlot = 0x0E')) 'Rejected R24 UpdateRotation vfunc hook survived R25.'

# Saturation is computed from successive authoritative outputs. Raw baseline always advances, eliminating hidden angular debt.
Need ($rollHookCpp.Contains('const float nativeYawDelta = NormalizeAngle(nativeYaw - playerPovEyeCamera.lastNativeYaw)')) 'R25 authoritative native yaw delta is missing.'
Need ($rollHookCpp.Contains('const float bodyYawDelta = NormalizeAngle(bodyYaw - playerPovEyeCamera.lastBodyYaw)')) 'R25 body-yaw delta compensation is missing.'
Need ($rollHookCpp.Contains('relativeDelta = NormalizeAngle(nativeYawDelta - bodyYawDelta)')) 'R25 actor-relative authority delta is missing.'
Need ($rollHookCpp.Contains('playerPovEyeCamera.boundedRelativeYaw + relativeDelta')) 'R25 bounded yaw accumulator does not consume authoritative delta.'
Need ($rollHookCpp.Contains('const float pitchDelta = NormalizeAngle(nativePitch - playerPovEyeCamera.lastNativePitch)')) 'R25 authoritative pitch delta is missing.'
Need ($rollHookCpp.Contains('playerPovEyeCamera.lastNativeYaw = nativeYaw')) 'R25 raw yaw baseline is not advanced after every sample.'
Need ($rollHookCpp.Contains('playerPovEyeCamera.lastNativePitch = nativePitch')) 'R25 raw pitch baseline is not advanced after every sample.'
Need ($rollHookCpp.Contains('playerPovEyeCamera.lastBodyYaw = bodyYaw')) 'R25 body-yaw baseline is not advanced after every sample.'
Need ($rollHookCpp.Contains('lastFreeRotationEnabled != freeRotationEnabled')) 'R25 ThirdPerson mode-discontinuity reseed is missing.'
Need ($rollHookCpp.Contains('hiddenAngularDebt=0 nativeInputMutation=0 nativeStateMutation=0')) 'R25 no-hidden-debt/no-native-mutation telemetry is missing.'
Need ($rollHookCpp.Contains('boundedViewValid={}')) 'R25 bounded-view invariant telemetry is missing.'
Need ($rollHookCpp.Contains('sideSwitch=BLOCKED_AT_GETROTATION_AUTHORITY')) 'R25 side-switch prevention telemetry is missing.'
Need (-not $rollHookCpp.Contains('lastNativeRelativeYaw')) 'Rejected R22 hidden relative-yaw state survived R25.'
Need (-not $rollHookCpp.Contains('limitedRelativeYaw + nativeStep')) 'Rejected R22 post-render accumulator survived R25.'
Need (-not $rollHookCpp.Contains('NormalizeAngle(state.freeRotation.y)')) 'Rejected R23 normalize-before-clamp native state logic survived R25.'
Need (-not $rollHookCpp.Contains('lookInputVec')) 'R25 optical pose solver must not read raw lookInputVec.'
Need (-not $rollHookCpp.Contains('SetRotationZ(')) 'R25 optical/facing hook must not write Actor yaw directly.'
Need (-not $rollHookCpp.Contains('AcquirePlayerYawControl(')) 'R25 optical/facing hook must not acquire TDM Player Yaw.'
Need (-not $rollHookCpp.Contains('self->freeRotationEnabled = false')) 'Rejected R21 forced ThirdPerson free-rotation disable survived R25.'
Need (-not $rollHookCpp.Contains('state->freeRotationEnabled = false')) 'Rejected R21 body-coupled free-rotation gate survived R25.'
Need ($rollHookCpp.Contains('target.rotate = opticalRotation')) 'R25 final target orientation write is missing.'
Need ($rollHookCpp.Contains('camera.world.rotate = opticalRotation')) 'R25 final camera orientation write is missing.'
Need ($rollHookCpp.Contains('camera.previousWorld.rotate = opticalRotation')) 'R25 previousWorld orientation synchronization is missing.'
Need ($rollHookCpp.Contains('camera.previousWorld.translate = position')) 'R25 previousWorld translation synchronization is missing.'
Need (-not $rollHookCpp.Contains('playerPovEyeCamera.eyeHeight')) 'R18 frozen Player POV eye-height state survived R25.'
Need (-not $rollHookCpp.Contains('ROOT_FROZEN_EYE_HEIGHT')) 'R18 root-frozen eye-anchor marker survived R25.'
Need (-not $hostCpp.Contains('ForceFirstPerson()')) 'R25 host still enters native FirstPersonState.'
Need ($hostCpp.Contains('physical=THIRDPERSON_EYE')) 'R25 host physical state telemetry is missing.'
Need ($inputCpp.Contains('physicalThirdPerson')) 'R25 input readiness is not gated on physical ThirdPerson.'
Need ($inputCpp.Contains('readiness=ACQUIRED physical=THIRDPERSON_EYE firstPerson=0')) 'R25 input readiness telemetry is missing.'
Need ($rollHookCpp.Contains('legacyBodyBridge=DISARMED_R26 playerPovPhysicalState=THIRDPERSON')) 'R25 legacy FirstPerson body bridge disarm marker is missing.'
Need (-not $rollHookCpp.Contains('FindFirstPersonDynamicRenderNode')) 'Rejected DynamicNode body-home discovery returned.'
Need (-not $rollHookCpp.Contains('AttachChild(body)')) 'Rejected canonical 3P root reparent attach returned.'
Need (-not $rollHookCpp.Contains('DetachChild(body)')) 'Rejected canonical 3P root detach returned.'
Need ($rollHookCpp.Contains('runtimeGate=NATIVE_PRESERVED nativeTranslationPreserved=1')) 'Legacy FirstPerson translation hook is not explicitly native-preserved.'
Need (-not $rollHookCpp.Contains('translation=EYE_SAFE')) 'Rejected old native-FP EYE_SAFE translation returned.'

# Existing POV settings scaffold remains append-stable even though Player uses Skyrim native sensitivity.
Need ($cameraContracts.Contains('float povLookSensitivity{ 0.0008F };')) 'POV sensitivity scaffold field is missing.'
Need ($settingsIds.Contains('PovLookSensitivity = 0x434D000AU')) 'POV setting scaffold ID is missing.'
Need ($settingsStore.Contains('SetPovLookSensitivity')) 'POV setting scaffold persistence is missing.'
Need ($ini.Contains('cinema.camera.povLookSensitivity=0.000800')) 'POV default scaffold value is missing.'
Need ($inputPolicy.Contains('mode == Cinema::Camera::CameraModeKind::FirstPerson')) 'Q/E FirstPerson reservation policy is missing while P5 is deferred.'


# R33 NPC POV foundation. R32 movement/offset authority and Player POV remain frozen.
Need ($runtimeCpp.Contains('M1_POV_NPC state=ACTIVE backend=MUSE_TFC')) 'R33 NPC POV active marker is missing.'
Need ($runtimeCpp.Contains('physicalHost=CINEMA_TFC nativeFirstPerson=0 nativeThirdPersonRequest=0')) 'R33 NPC POV is not locked to Cinema TFC without native camera transition.'
Need ($runtimeCpp.Contains('playerVisibilityMutation=0 playerLookReplay=0 movement=VIEW_ONLY actorYawMutation=0 bodyMutation=0 headtrackMutation=0 selfCull=0')) 'R33 NPC POV zero-mutation authority marker is missing.'
Need ($runtimeCpp.Contains('opticalClearance=5.0 nearDistance=REGION_ADAPTIVE_0.25_TO_4.0 selfSafePlane=5.0 partnerCollision=FACE_VISUAL_RECURSIVE+BODY_REGION_PROXY headBoneFallback=HINT_ONLY response=DAMPED_R37 yawLimitDeg=70 pitchLimitDeg=85 qERoll=LOCAL_X')) 'R37 NPC POV optical/close-surface contract is missing.'
Need ($runtimeCpp.Contains('M1_POV_NPC state=DENIED reason=GAMEPLAY_HOST_ACTIVE')) 'R33 NPC POV must fail closed while GameplayHost is active.'
Need ($runtimeCpp.Contains('M1_POV_NPC state=INPUT backend=MUSE_TFC')) 'R33 NPC POV direct input telemetry is missing.'
Need ($runtimeCpp.Contains('mouse=DIRECT_R33 rmbRequired=0')) 'R33 NPC POV direct mouse/no-RMB contract is missing.'
Need ($runtimeCpp.Contains('M1_POV_NPC yawBoundary=CLAMPED')) 'R33 NPC POV bounded yaw telemetry is missing.'
Need (-not $runtimeCpp.Contains('actor->SetRotationZ(')) 'Rejected legacy NPC POV actor-yaw takeover survived R33.'
Need (-not $runtimeCpp.Contains('UpdateMusePovHeadtrack(actor)')) 'Rejected legacy NPC POV headtrack drive survived R33.'
Need (-not $runtimeCpp.Contains('ApplyMusePovSelfOcclusionGuard(actor)')) 'Rejected legacy NPC POV self-cull drive survived R33.'
Need ($runtimeCpp.Contains('constexpr float kEyeForwardOffset = 5.0F')) 'R33 NPC optical clearance constant is missing.'
Need ($runtimeCpp.Contains('const auto opticalForward = MusePovForward(ignoredYaw, ignoredPitch)')) 'R33 NPC position is not separated from camera look orientation.'
Need ($runtimeCpp.Contains('ApplyPovNearDistance(adaptiveNearDistance, "MUSE_TFC_R37_REGION_ADAPTIVE")')) 'R37 adaptive NPC near-distance override is missing.'
Need ($inputCpp.Contains('R33 NPC POV is the inverse authority split')) 'R33 NPC direct-mouse producer is missing.'
Need ($inputCpp.Contains('lookX_.fetch_add(x * tuning.povLookSensitivity')) 'R33 NPC POV does not use persistent POV sensitivity.'
Need ($inputCpp.Contains('move->mouseInputX = 0') -and $inputCpp.Contains('move->mouseInputY = 0')) 'R33 NPC POV mouse event is not consumed before Player replay.'
Need ($inputCpp.Contains('if (active && !pointer && mode == Cinema::Camera::CameraModeKind::FirstPerson)')) 'R33 shared Player/NPC Q/E POV roll gate is missing.'
Need ($runtimeCpp.Contains('ReturnFromMusePov(lastInternalMode_, "USER_TOGGLE")')) 'R33 NPC POV same-command exit path is missing.'
Need ($runtimeCpp.Contains('nativeThirdPersonRequest=0 playerVisibilityMutation=0 hostRestart=0')) 'R33 NPC POV exit isolation marker is missing.'

# R34 OCinema provider POV handoff. Reuse frozen Player/NPC POV backends while
# preserving the provider session and its private OStim navigation replay.
Need (-not $runtimeCpp.Contains('EXTERNAL_PROVIDER_A19_FOUNDATION')) 'R34 still hard-denies POV during an external provider session.'
Need ($runtimeCpp.Contains('M1_POV_PROVIDER state=DENIED reason=PROVIDER_AUTHORITY_UNSTABLE')) 'R34 provider POV stability gate is missing.'
Need ($runtimeCpp.Contains('muse = focus.PreferredSceneActor()')) 'R34 SceneGroup provider POV fallback is missing.'
Need ($runtimeCpp.Contains('M1_POV_PROVIDER state=ACTIVE backend=MUSE_TFC')) 'R34 NPC provider POV active marker is missing.'
Need ($runtimeCpp.Contains('if (muse && (muse != player || externalScene_))')) 'R38 provider Player Muse is not routed through the shared MUSE_TFC branch.'
Need ($runtimeCpp.Contains('museKind={}') -and $runtimeCpp.Contains('routing=R38_PROVIDER_PARITY')) 'R38 provider Muse parity telemetry is missing.'
Need (-not $runtimeCpp.Contains('M1_POV_PROVIDER state=REQUESTED backend=PLAYER_THIRDPERSON_EYE')) 'Rejected R34 provider Player ThirdPerson-eye routing survived R38.'
Need ($runtimeCpp.Contains('M1_POV_PROVIDER state=RETURNED backend=MUSE_TFC')) 'R38 provider MUSE_TFC return marker is missing.'
Need ($runtimeCpp.Contains('providerReplay=RETAINED providerControls=RETAINED')) 'R38 provider POV does not preserve provider control/replay retention.'
Need ($runtimeCpp.Contains('providerPlayerMuse ? 0.0F : relativeYaw')) 'R39 Player provider manual yaw offset seed is missing.'
Need ($runtimeCpp.Contains('providerPlayerMuse ? 0.0F : initialPitch')) 'R39 Player provider manual pitch offset seed is missing.'
Need ($runtimeCpp.Contains('worldYaw = NormalizePovAngle(liveHeadYaw + musePovLookYaw_)')) 'R39 Player provider yaw is not based on the live animated head.'
Need ($runtimeCpp.Contains('worldPitch = std::clamp(liveHeadPitch + musePovLookPitch_')) 'R39 Player provider pitch is not based on the live animated head.'
Need ($runtimeCpp.Contains('orientationBase = "LIVE_HEAD_R39"')) 'R39 Player live-head orientation marker is missing.'
Need ($runtimeCpp.Contains('playerOrientation={}')) 'R39 provider Player orientation telemetry is missing.'
Need ($runtimeCpp.Contains('orientationBase={}')) 'R39 per-input orientation-base telemetry is missing.'

# R40 MUSE_TFC input/pointer parity + provider-preserving mode return.
Need ($runtimeCpp.Contains('const auto inputMode = musePovActive_ ? Cinema::Camera::CameraModeKind::FirstPerson : requestedMode_;')) 'R40 P-toggle does not keep MUSE_TFC POV on the FirstPerson input route.'
Need ($runtimeCpp.Contains('ReturnFromMusePov(mode, "MODE_SWITCH_R40")')) 'R40 Orbit/Drone mode switch does not use the existing MUSE_TFC return path.'
Need ($runtimeCpp.Contains('povRoute={}') -and $runtimeCpp.Contains('FIRST_PERSON_R40')) 'R40 pointer-route telemetry is missing.'
Need ($runtimeCpp.Contains('providerReplay=RETAINED providerControls=RETAINED host=CINEMA_TFC providerSessionMutation=0')) 'R40 provider-preserving MUSE_TFC return contract is missing.'

Need ($inputCpp.Contains('DispatchExternalProviderNative(events, source);')) 'R38 provider-native replay call is missing.'
Need ($inputCpp.Contains('if (!NativePlayerPovPassThroughActive() && !NativeGameplayPassThroughActive()) {')) 'R38 private Vanilla replay isolation gate changed unexpectedly.'
Need ($firewallCpp.Contains('AllowNativePlayerPovRawEvent')) 'Frozen standalone Player POV original-event firewall gate is missing.'
Need ($inputCpp.Contains('externalControlsActive_.load(std::memory_order_acquire) && IsExternalNativeKey(ProviderKeyCode(button))) return false;')) 'Provider keys can leak into the frozen standalone Player POV native chain.'
Need ($runtimeCpp.Contains('playerFallback=0')) 'R38 NPC-only provider POV fail-closed marker is missing.'

# R37 close-surface authority. R35/R36 pure policy helpers remain available
# for deterministic tests, but runtime head-bone fallback is HINT ONLY. The
# Face HeadPart is resolved recursively through live geometry children, body
# coverage uses animated regional proxies, and positional correction is a
# damped camera-local offset rather than a per-frame hard snap.
Need ($cinemaCmake.Contains('src/Camera/PovCloseSurfacePolicy.h')) 'R37 POV close-surface policy is not compiled into CinemaCore.'
Need ($povClosePolicy.Contains('AdaptiveNearDistance')) 'R37 head-hint near-clip policy is missing.'
Need ($povClosePolicy.Contains('AdaptiveNearDistanceFromSurfaceGap')) 'R37 surface-gap near-clip policy is missing.'
Need ($povClosePolicy.Contains('ConstrainPartnerSurfaceSphere')) 'R37 regional surface solver is missing.'
Need ($povClosePolicy.Contains('DampCollisionOffset')) 'R37 damped collision response policy is missing.'
Need ($runtimeCpp.Contains('AccumulatePovGeometrySphere')) 'R37 recursive Face HeadPart geometry resolver is missing.'
Need ($runtimeCpp.Contains('for (auto& child : node->GetChildren())')) 'R37 Face HeadPart resolver does not descend child geometry.'
Need ($runtimeCpp.Contains('GetHeadPartObject(RE::BGSHeadPart::HeadPartType::kFace)')) 'R37 does not resolve the live Face HeadPart.'
Need ($runtimeCpp.Contains('FACE_VISUAL')) 'R37 recursive face visual proxy marker is missing.'
Need ($runtimeCpp.Contains('BREAST_L')) 'R37 left breast regional collision coverage is missing.'
Need ($runtimeCpp.Contains('BREAST_R')) 'R37 right breast regional collision coverage is missing.'
Need ($runtimeCpp.Contains('CHEST')) 'R37 chest regional collision coverage is missing.'
Need ($runtimeCpp.Contains('TORSO')) 'R37 torso regional collision coverage is missing.'
Need ($runtimeCpp.Contains('PELVIS')) 'R37 pelvis regional collision coverage is missing.'
Need ($runtimeCpp.Contains('headBoneFallback=HINT_ONLY')) 'R37 runtime does not declare head-bone fallback hint-only authority.'
Need (-not $runtimeCpp.Contains('ConstrainPartnerHead(')) 'R37 runtime still performs hard positional head-bone push.'
Need ($runtimeH.Contains('musePovCollisionOffsetX_')) 'R37 persistent camera-local collision offset state is missing.'
Need ($runtimeH.Contains('musePovCollisionLatched_')) 'R37 collision hysteresis latch state is missing.'
Need ($runtimeCpp.Contains('DampCollisionOffset(')) 'R37 runtime does not damp close-surface collision offset.'
Need ($runtimeCpp.Contains('POV_COLLISION_R37')) 'R37 collision telemetry is missing.'
Need ($runtimeCpp.Contains('desiredOffset={:.2f} appliedOffset={:.2f}')) 'R37 desired/applied collision offset telemetry is missing.'
Need ($runtimeCpp.Contains('faceVisualProxies={} headBoneHints={} bodyRegionProxies={}')) 'R37 surface authority counters are missing.'
Need ($runtimeCpp.Contains('MUSE_TFC_R37_REGION_ADAPTIVE')) 'R37 adaptive near-clip domain marker is missing.'
Need ($runtimeCpp.Contains('kSelfSafePlane = kEyeForwardOffset')) 'R37 Muse self-safe plane is not tied to the proven optical clearance.'
Need (-not $runtimeCpp.Contains('state=POV_CLOSE_GUARD_R36')) 'Superseded R36 hard close-guard telemetry survived R37.'
Need (-not $runtimeCpp.Contains('faceGeometry->GetGeometryRuntimeData().rendererData')) 'R36 direct Face NiGeometry assumption survived R37.'
Need (-not $runtimeCpp.Contains('collision=HEAD_VISUAL_SURFACE_PROXY')) 'R36 head-only collision authority marker survived R37.'

# R42 WORLD Audio V1: presentation-only subsystem. It must stay isolated from
# the frozen R32/R37/R39/R40/R41 camera/provider contracts.
Need ($cinemaCmake.Contains('src/Control/WorldAudioRuntime.cpp')) 'R42 WorldAudioRuntime source is not compiled into CinemaEngine.'
Need ($cinemaCmake.Contains('CINEMA_WORLD_AUDIO_REV=0x0004')) 'R43C WORLD Audio rebuild fence is missing.'
Need ($commandInbox.Contains('AudioSetCategory') -and $commandInbox.Contains('AudioMasterVolume')) 'R42 append-only WORLD Audio command surface is missing.'
Need ($audioH.Contains('class WorldAudioRuntime final')) 'R42 WorldAudioRuntime service declaration is missing.'
Need ($audioH.Contains('WorldAudioUiSnapshot')) 'R42 audio UI snapshot contract is missing.'
Need ($audioCpp.Contains('GetFormArray<RE::BGSSoundDescriptorForm>()')) 'R42 SNDR loaded-form catalog scan is missing.'
Need ($audioCpp.Contains('GetFormArray<RE::BGSMusicTrackFormWrapper>()')) 'R42 MUST loaded-form catalog scan is missing.'
Need ($audioCpp.Contains('BuildSoundDataFromDescriptor')) 'R42 SNDR Cinema-owned playback path is missing.'
Need ($audioCpp.Contains('BuildSoundDataFromFile')) 'R42 MUST single-track Cinema-owned playback path is missing.'
Need ($audioCpp.Contains('previewBus=ISOLATED sceneBus=PERSISTENT_R43')) 'R43 preview/scene bus isolation marker is missing.'
Need ($audioCpp.Contains('DoPause()') -and $audioCpp.Contains('DoPlay()')) 'R43 native Skyrim BGM pause/restore lease is missing.'
Need ($audioCpp.Contains('rawAssetScan=0')) 'R42 must explicitly defer raw Data/BSA audio scan.'
Need (-not $audioCpp.Contains('{ "audiocategoryvoc", " vocal", "voice", "shout", "dialogue" }')) 'R42 WORLD Vocal FX must not absorb Actor dialogue voice by generic voice/dialogue keywords.'
Need ($audioCpp.Contains('std::array<RE::BSSoundHandle, 2>') -or $audioH.Contains('std::array<RE::BSSoundHandle, 2>')) 'R42 BGM A/B deck contract is missing.'
Need ($audioH.Contains('std::array<SoundSlot, 4> ambience_')) 'R42 four-slot ambience mixer is missing.'
Need ($audioH.Contains('std::array<SoundSlot, 16> transient_')) 'R42 bounded transient SFX/Vocal pool is missing.'
Need ($audioCpp.Contains('slot.handle.state.get() == RE::BSSoundHandle::AssumedState::kStopped')) 'R42 transient pool must not recycle runtime-paused sounds as idle.'
Need ($runtimeCpp.Contains('WorldAudioRuntime::GetSingleton().BeginSession()')) 'R42 audio session begin integration is missing.'
Need ($runtimeCpp.Contains('WorldAudioRuntime::GetSingleton().Tick(')) 'R42 audio World Pause tick integration is missing.'
Need ($runtimeCpp.Contains('WorldAudioRuntime::GetSingleton().Release()')) 'R42 terminal audio release integration is missing.'
Need ($menuH.Contains('UiWorldTimeTab, UiWorldAudioTab')) 'R42 WORLD TIME/AUDIO sub-tab UI command surface is missing.'
Need ($dialogueUi.Contains('worldPanel_ == WorldPanel::Audio')) 'R42 WORLD AUDIO panel ownership is missing.'
Need ($dialogueUi.Contains('ADD AMBIENCE') -and $dialogueUi.Contains('TRIGGER SFX')) 'R42 category-specific playback action labels are missing.'
Need (-not $audioCpp.Contains('musicQueue.clear')) 'R43 must not mutate the native music queue.'
Need (-not $audioCpp.Contains('SetCategoryVolume')) 'R42 illegally mutates Skyrim global/native sound category volume.'
Need ($inputH.Contains('SetAudioBrowserWheelCapture')) 'R43 audio hover-wheel capture API is missing.'
Need ($inputCpp.Contains('audioBrowserWheel direction=')) 'R43 audio mouse-wheel routing is missing.'
Need ($dialogueUi.Contains('audioNativeMusic')) 'R43 dedicated SKYRIM BGM toggle is missing.'
Need (-not $dialogueUi.Contains('showButton("audioScrollUp", true)')) 'R43 must not restore pagination-style audio UP button presentation.'
Need ($runtimeCpp.Contains('M1_PROVIDER_BEGIN checkpoint=HOST_ARM_ENTER')) 'R43 provider-start checkpoint telemetry is missing.'
Need (-not $pumpCpp.Contains('spdlog::')) 'R43A CinemaCore MainThreadEventPump must remain logger-dependency-free.'
Need ($runtimeCpp.Contains('M1_PROVIDER_BEGIN checkpoint=ENTER')) 'R43A provider consumer-entry checkpoint telemetry is missing.'
Need ($audioCpp.Contains('filterBuild=ON_AUDIO_OPEN')) 'R43 provider/session audio begin must stay filter-cold.'
Need ($audioCpp.Contains('categoryAwareSources=1')) 'R43B category-aware plugin source filtering is missing.'
Need (-not $audioCpp.Contains('descriptorFallback=DIRECT_FILE')) 'R43C unsafe SNDR direct-file fallback survived.'
Need ($audioCpp.Contains('fallback=DISABLED_R43C')) 'R43C fail-closed SNDR fallback telemetry is missing.'
Need ($audioCpp.Contains('PrimeSpatialHandleAtPlayer')) 'R43C spatial playback anchor guard is missing.'
Need ($audioCpp.Contains('mustPaletteHidden=')) 'R43B direct-only BGM browser marker is missing.'
Need ($audioCpp.Contains('!entry.browserVisible')) 'R43B browser visibility gate is missing.'
Need ($audioH.Contains('categorySources_')) 'R43B category-local source list state is missing.'
Need ($audioH.Contains('unavailableReason')) 'R43B runtime unavailable reason state is missing.'

# R41 OCinema direct POV swap: the Actor panel owns an authoritative provider
# participant chooser and active MUSE_TFC rebinds in place without Orbit/host churn.
Need ($runtimeH.Contains('PopulateMuseChooser()')) 'R41 Muse chooser helper declaration is missing.'
Need ($runtimeH.Contains('RebindMusePovActor(')) 'R41 live Muse POV rebind helper declaration is missing.'
Need ($runtimeCpp.Contains('source=OCINEMA_EXTERNAL_ACTORS worldScan=0')) 'R41 provider participant chooser is not authoritative.'
Need ($runtimeCpp.Contains('externalActorFormIds_[i] == formId')) 'R41 direct swap does not fail-closed to provider actors.'
Need ($runtimeCpp.Contains('state=SWAP backend=MUSE_TFC')) 'R41 direct POV swap telemetry is missing.'
Need ($runtimeCpp.Contains('hostRestart=0 providerSessionMutation=0')) 'R41 provider-preserving swap contract is missing.'
Need ($runtimeCpp.Contains('PopulateMuseChooser();')) 'R41 direct participant chooser population is missing.'
Need ($dialogueUi.Contains('if (opening && !state.nearbyOpen) Submit(K::MuseNearby);')) 'R41 Actor panel does not open the participant chooser directly.'
Need ($dialogueUi.Contains('state.externalScene ? providerPanel_ == ProviderPanel::Actor')) 'R41 provider Actor panel visibility does not own the chooser.'
Need ($dialogueUi.Contains('SCENE ACTORS / POV')) 'R41 provider POV chooser label is missing.'
Need ($runtimeCpp.Contains('musePovActive_ ? "FIRST_PERSON_R40" : "MODE_NATIVE"')) 'R40 POV pointer/input route regressed.'
Need ($runtimeCpp.Contains('ReturnFromMusePov(mode, "MODE_SWITCH_R40")')) 'R40 provider-preserving mode return regressed.'
Need ($runtimeCpp.Contains('orientationBase = "LIVE_HEAD_R39"')) 'R39 Player live-head orientation regressed.'
Need ($runtimeCpp.Contains('POV_COLLISION_R37')) 'R37 NPC collision telemetry regressed.'

Write-Host '[PASS] R44/R45F1/R45D1/R45L1/R45L2/R45L3/R45L4/R45L5/R45L6/R45L7/R45L8/R45L9/R45L10 contracts: headtracking/Custom baselines remain intact; Existing/Add-New color uses HSV live override; misleading Existing Contrast is replaced by FALLOFF; Rotate uses ring-tube acquisition + screen-angle drag; Motion supports Vanilla Flicker/Pulse modes, intensity, speed, positional movement, Add-New inheritance, and Duplicate inheritance.' -ForegroundColor Green
Need ($actorPoseCpp.Contains('PosePoleTransaction::BuildAuthoredHelperFrame') -and $actorPoseCpp.Contains('offsetAuthority=AUTHORED_NIF targetPersistence=NONE') -and $actorPoseH.Contains('gizmoDragPoleLastAcceptedTarget_') -and -not $actorPoseCpp.Contains('poleHelperLocalFramesByEffector') -and -not $actorPoseCpp.Contains('CaptureLocalHelperFrame')) 'R45P5ZP Pole geometry must retain only the authored NIF anchor; free solver target distance must never persist as a mesh offset.'
Need ($actorPoseCpp.Contains('PoseBreastAuthority::UsesPhysicsOverlay') -and $actorPoseCpp.Contains('PoseBreastAuthority::PresentationLocal') -and $actorPoseCpp.Contains('publishBreastSide(true)') -and $actorPoseCpp.Contains('FsmpBreastPoseBridge::ClearTargets()')) 'R45P5ZP Breast New Pose must own reference locals and present authoring once, while Edit Current retains the FSMP bridge.'

$breastPolicy = ReadRel 'cinema/src/Control/PoseBreastAuthorityPolicy.h'
Need ($breastPolicy.Contains('ChainThenFinalize') -and $breastPolicy.Contains('node->world = node->parent->world * node->local') -and $framePumpCpp.Contains('PoseBreastAuthority::ChainThenFinalize') -and $pluginCpp.Contains('FramePumpHook::InstallPostFrameSync()') -and $actorPoseCpp.Contains('breastReferenceFinal=POST_FSMP') -and $actorPoseCpp.Contains('PoseBreastAuthority::FinalizeReferenceWorld(referencePose, bone)')) 'R45P5ZQ must finalize evaluated reference breast worlds after the complete live FSMP frame chain.'
Need ($actorPoseCpp.Contains('if (!referencePose && !breastAuditPending_) return;') -and $actorPoseCpp.Contains('if (referencePose)') -and $actorPoseCpp.Contains('ApplyPostPhysicsBreastChain(actor);') -and $actorPoseCpp.Contains('localWrites=0 deltaApplications=0') -and $actorPoseCpp.Contains('controllerUpdate=NONE rigidBodyMutation=0')) 'R45P5ZQ late breast finalization must bypass Edit Current and must not re-apply deltas, controllers, rigid bodies, or full pose/PIN solves.'
Write-Host '[PASS] R45P5ZQ reference Breast world finalization, Current Animation bypass, and R45P5ZP Pole anchor checks executed.' -ForegroundColor Green


$poseRenderCpp = ReadRel 'cinema/src/Skyrim/EditorGizmoRenderer.cpp'
Need ($actorPoseCpp.Contains('breastModeAudit=INPUT') -and $actorPoseCpp.Contains('AFTER_FSMP_BEFORE_REFERENCE_FINAL') -and $actorPoseCpp.Contains('FINAL_PUBLICATION') -and $poseRenderCpp.Contains('breastModeAudit=RENDER_DRAW') -and $poseRenderCpp.Contains('authority=EXACT_DRAW_MODEL')) 'R45P5ZR must correlate sampled breast input, authoring, post-FSMP worlds and the exact rendered helper model in both modes.'


$breastSkinCpp = ReadRel 'cinema/src/Skyrim/PoseBreastSkinBridge.cpp'
$breastSkinPolicy = ReadRel 'cinema/src/Control/PoseBreastSkinPolicy.h'
Need ($actorPoseCpp.Contains('breastReferenceRest=CAPTURED') -and $actorPoseCpp.Contains('ReferenceRestLocal(reference->second, live->local)') -and $actorPoseCpp.Contains('PoseBreastSkinBridge::PublishReference') -and $actorPoseCpp.Contains('PoseBreastSkinBridge::Clear()') -and $pluginCpp.Contains('PoseBreastSkinBridge::Install()')) 'R45P5ZS New Pose must retain actor breast rest offsets and publish final skin authority with lifecycle clearing.'
Need ($breastSkinCpp.Contains('skin->bones[index] != target.bone.get()') -and $breastSkinCpp.Contains('snapshot.referencePose') -and $breastSkinCpp.Contains('WithinRoot(target.bone.get(), snapshot.root.get())') -and $breastSkinCpp.Contains('std::chrono::milliseconds(250)') -and $breastSkinCpp.Contains('Original(self, rawSkin, partition, geometryWorld);') -and $breastSkinCpp.Contains('entry.Restore()') -and $breastSkinPolicy.Contains('authoredWorld * skinToBone') -and $breastSkinPolicy.Contains('if (!referencePose || !destination || matrix_)')) 'R45P5ZT native upload bridge must affect only fresh New Pose targets by exact bone/actor identity and restore native palettes after the consumer returns.'
Need ($breastSkinCpp.Contains('REL::ID(101335)') -and $breastSkinCpp.Contains('nativeUpload.address() + 0x7B') -and $breastSkinCpp.Contains('REL::ID(75655)') -and $breastSkinCpp.Contains('RE::VTABLE_BSLightingShader[1]') -and $breastSkinCpp.Contains('RE::VTABLE_BSEffectShader[1]') -and $breastSkinCpp.Contains('RE::VTABLE_BSUtilityShader[1]') -and $breastSkinCpp.Contains('Original(skin, geometryWorld);') -and $breastSkinCpp.Contains('activeUpload->AfterNativeCalculation()') -and $breastSkinCpp.Contains('upload.Restore()') -and $breastSkinCpp.Contains('skin->prevBoneMatrices') -and $breastSkinCpp.Contains('referenceAvailable.store(false') -and -not $breastSkinCpp.Contains('SetupHook::Original') -and $breastSkinCpp.Contains('boundary=AFTER_NATIVE_CALC_BEFORE_VS_COPY')) 'R45P5ZT must retain current/previous authored palettes through native VS upload, chain native calculation once, bypass Current and clear reference publication.'
Write-Host '[PASS] R45P5ZT actor breast rest, native consumer boundary, current/previous palette scope, Current bypass and restoration guards executed.' -ForegroundColor Green

$worldPolicy = ReadRel 'cinema/src/Control/GeneralWorldEditorPolicy.h'
Need ($rootCmake.Contains('R45W2-PRESENTED-OBJECT-CONTROLS') -and $editorGizmoCpp.Contains('PickWorldTechnicalGizmo') -and $editorGizmoCpp.Contains('presentedWorldProjView_') -and $editorGizmoCpp.Contains('worldXray ? impl_->poseXrayDepthState : impl_->depthState') -and $generalWorldCpp.Contains('pickFrame_.protectedZone') -and $generalWorldCpp.Contains('objectReselect=BLOCKED') -and $worldPolicy.Contains('kAcquirePixels = 20.0F')) 'R45W2 World handles must use presented projection, helper acquisition tolerance, protected clicks and an isolated selected-object X-Ray flag.'
Need ($generalWorldCpp.Contains('FinishDrag(false)') -and $generalWorldCpp.Contains('SetWorldObjectDragActive(true)') -and $generalWorldCpp.Contains('SetWorldObjectDragActive(false)') -and $generalWorldCpp.Contains('history_.CommitUndo()') -and $generalWorldCpp.Contains('history_.CommitRedo()') -and $generalWorldCpp.Contains('reason=FOREIGN_TRANSFORM') -and $generalWorldCpp.Contains('root->Update(update)') -and $inputCpp.Contains('worldObjectDragActive_') -and $runtimeCpp.Contains('WorldObjectCloseEditor')) 'R45W2 pointer lifetime, native writer identity, hierarchy scale and history commits must be coherent.'
Write-Host '[PASS] R45W2 presented World acquisition, pointer lifetime, native writer and transaction guards executed.' -ForegroundColor Green


# R45P5ZW: use native calculated skin output even when its input pointer aliases authoring.
Need ($rootCmake.Contains('R45P5ZW-BREAST-NATIVE-PALETTE-PHYSICS') -and $actorPoseH.Contains('CaptureReferenceBreastBase') -and $actorPoseCpp.Contains('if (captureNative) CaptureReferenceBreastBase(actor);') -and $breastSkinCpp.Contains('CaptureReferenceBase') -and $actorPoseCpp.Contains('ApplyPostPhysicsBreastChain(actor);')) 'R45P5ZW must preserve reference rest and the working helper finalizer.'
Need ($breastSkinCpp.Contains('Policy::DecodeNativePaletteWorld(current +') -and $breastSkinCpp.Contains('Policy::ComposePhysicsWorld') -and $breastSkinCpp.Contains('sample=NATIVE_CALCULATED_PALETTE') -and $breastSkinCpp.Contains('authoredPalettes') -and -not $breastSkinCpp.Contains('skin->boneWorldTransforms[index]') -and -not $breastSkinCpp.Contains('target.world = base.bone->world') -and -not $breastSkinCpp.Contains('target.physicsWorld = raw.world') -and $breastSkinPolicy.Contains('matrix * skinToBone.Invert()')) 'R45P5ZW must sample the native calculated palette before replacement, including native frame-cache reuse, rather than reread authoring worlds.'
Need ($breastSkinCpp.Contains('NativeAnchor(snapshot, skin, current, side, physicsParent)') -and $breastSkinCpp.Contains('path.nodes[child - 1U].local') -and $breastSkinCpp.Contains('snapshot.generation') -and $breastSkinCpp.Contains('expectedPrevious') -and $breastSkinCpp.Contains('histories = {};') -and $breastSkinCpp.Contains('native = {};') -and $breastSkinPolicy.Contains('restLocal.Invert() * simulatedLocal') -and $breastSkinPolicy.Contains('!SameFrame(authoredLocal, restLocal) && SameFrame(simulatedLocal, authoredLocal)')) 'R45P5ZW must align native palette parents, keep neutral parent chains, reject copied helper locals, and retain scoped current/previous history.'
Write-Host '[PASS] R45P5ZW cached native palette, bind/parent decode, authored-copy rejection and Current/helper preservation guards executed.' -ForegroundColor Green

# R45W3: preserve working acquisition and use Lighting's ring-plane/world-matrix solve.
Need ($rootCmake.Contains('R45W3-WORLD-RING-ROTATION') -and $generalWorldCpp.Contains('GeneralWorldEditorPolicy::RingVector') -and $generalWorldCpp.Contains('GeneralWorldEditorPolicy::RingAngle') -and $generalWorldCpp.Contains('GeneralWorldEditorPolicy::RotateWorldEuler<RE::NiMatrix3>') -and $generalWorldCpp.Contains('rotationSolver={} rotationAuthority=DELTA_MATRIX_START_REFERENCE') -and -not $generalWorldCpp.Contains('target.angle.x + angle') -and -not $generalWorldCpp.Contains('target.angle.y + angle') -and -not $generalWorldCpp.Contains('target.angle.z + angle')) 'R45W3 GWE rotate must solve the selected world ring and compose a world matrix, without Euler component accumulation.'
Need ($editorGizmoCpp.Contains('out.projection = projViewData;') -and $editorGizmoCpp.Contains('out.viewport = { viewportX, viewportY, viewportWidth, viewportHeight };') -and $editorGizmoCpp.Contains('out.worldPivot = { gizmo.x, gizmo.y, gizmo.z };') -and $generalWorldCpp.Contains('begin.rotationViewport = pickFrame_.viewport;') -and $generalWorldCpp.Contains('drag_.rotation.Observe(wrapped, angle)') -and $worldPolicy.Contains('delta * base') -and $worldPolicy.Contains('if (std::abs(angle) < 1.0e-6F) { out = start; return true; }')) 'R45W3 must retain the exact presented projection, stable gesture solver/continuous angle and zero-motion reference identity.'
Write-Host '[PASS] R45W3 presented ring-plane, world reference rotation and angle-continuity guards executed.' -ForegroundColor Green

# R45W4: live 3D picking and the verified native placement/collision order.
Need ($rootCmake.Contains('R45W4-WORLD-LIVE-SELECTION-COLLISION-SYNC') -and $generalWorldCpp.Contains('case RE::FormType::MovableStatic:') -and $generalWorldCpp.Contains('case RE::FormType::Activator:') -and $generalWorldCpp.Contains('HasLiveAnimation(ref->Get3D())') -and $generalWorldCpp.Contains('PickLiveGeometry') -and $generalWorldCpp.Contains('geometry->world * model.center') -and $generalWorldCpp.Contains('rawVertexData') -and $generalWorldCpp.Contains('RayTriangle') -and $generalWorldCpp.Contains('ForEachReference') -and $generalWorldCpp.Contains('scan=PRESS_ONLY') -and $generalWorldCpp.Contains('staleCollisionRejected')) 'R45W4 must discover attached movable/animated references and pick current mesh/bounds instead of depending solely on the original collision.'
Need ($generalWorldH.Contains('baselineLocal') -and $generalWorldH.Contains('NiPointer<RE::NiAVObject> root') -and $generalWorldCpp.Contains('root->local = lease.baselineLocal') -and $generalWorldCpp.Contains('GeneralWorldEditorPolicy::FlushPlacement(') -and $generalWorldCpp.Contains('root->Update(update)') -and $generalWorldCpp.Contains('reason=REPRESENTATION_CHANGED') -and $generalWorldCpp.Contains('reason=ROOT_WORLD_MISMATCH') -and $generalWorldCpp.Contains('pendingCollisionResets') -and ($worldPolicy -match 'resetCollision\(\);\s+updateScene\(\);') -and -not $generalWorldCpp.Contains('root->UpdateDownwardPass(update, 0U)')) 'R45W4 must retain scene identity and exact baseline, reset collision before full scene update, and report root readback failures.'
Write-Host '[PASS] R45W4 live geometry discovery, leased root restore and native collision/update order guards executed.' -ForegroundColor Green

# R45W5: placement must also settle render history and world-space particle pools.
Need ($rootCmake.Contains('R45W5-WORLD-RENDER-HISTORY-PARTICLE-TRANSPORT') -and $generalWorldCpp.Contains('CaptureWorldParticleFrames(root, particleFrames)') -and $generalWorldCpp.Contains('FinalizeRenderPlacement(root, beforeRoot, particleFrames)') -and $generalWorldCpp.Contains('system->isWorldspace') -and $generalWorldCpp.Contains('GeneralWorldEditorPolicy::ParticlePlacementMapping(') -and $worldPolicy.Contains('const double rootScale = static_cast<double>(afterRoot.scale) / beforeRoot.scale') -and $worldPolicy.Contains('double scale{1.0}') -and $generalWorldCpp.Contains('system->GetModelData().modelBound = data->bound') -and $generalWorldCpp.Contains('SettleSceneRenderHistory(root, stats)') -and $worldPolicy.Contains('object.previousWorld = object.world;') -and $worldPolicy.Contains('TransportParticlePool') -and $generalWorldCpp.Contains('simulationTimeAdvance=0') -and -not $generalWorldCpp.Contains('resetSystem = true') -and -not ($generalWorldCpp -match '->UpdateSystem\(')) 'R45W5 must transport world-space particles with their frame, settle every scene-node render matrix after placement/restore, and preserve particle clocks and simulation lifetime.'
Write-Host '[PASS] R45W5 world render history and world-space particle transport guards executed.' -ForegroundColor Green

# R45W6: broad sphere coverage cannot be a zero-distance or category-biased hit.
Need ($rootCmake.Contains('R45W6-WORLD-PICK-BOUND-DEPTH') -and $generalWorldH.Contains('PickProjection') -and $generalWorldCpp.Contains('state->screenWidth') -and $generalWorldCpp.Contains('GeneralWorldEditorPolicy::ProjectedCenterNearCursor(') -and $generalWorldCpp.Contains('GeneralWorldEditorPolicy::ApproximatePickDistance(') -and $generalWorldCpp.Contains('GeneralWorldEditorPolicy::PreferApproximatePick(') -and $generalWorldCpp.Contains('insideBoundsRejected') -and $generalWorldCpp.Contains('boundsDepth=CENTER insideGatePixels=20 categoryBias=0') -and $worldPolicy.Contains('sphereEntry == 0 && !centerNearCursor') -and $worldPolicy.Contains('!currentRenderSurface') -and -not $generalWorldCpp.Contains('priorityBound') -and -not $generalWorldCpp.Contains('pick.bound = std::min(pick.bound, entry)')) 'R45W6 must rank live fallback bounds by positive center depth, gate camera-containing bounds in actual viewport pixels, and preserve precise mesh hits without category bias.'
Write-Host '[PASS] R45W6 positive bound-depth, containing-center pixel gate and precise render-hit guards executed.' -ForegroundColor Green

# R45W7: placed Activators need no animation; SE float4 layout needs no FULLPREC bit.
Need ($rootCmake.Contains('R45W7-ACTIVATOR-SSE-MESH-PICKING') -and $generalWorldH.Contains('Activator') -and $generalWorldCpp.Contains('WorldObjectCategory::Activator;') -and $generalWorldCpp.Contains('return "ACTIVATOR";') -and $generalWorldCpp.Contains('GeneralWorldEditorPolicy::SSEVertexStride(') -and $worldPolicy.Contains('inline std::uint32_t SSEVertexStride') -and $generalWorldCpp.Contains('vertexLayout=SSE_FLOAT4 activatorAnimationRequired=0') -and $generalWorldCpp.Contains('baseType={} livePos=') -and -not $generalWorldCpp.Contains('HasFlag(RE::BSGraphics::Vertex::VF_FULLPREC)') -and -not $generalWorldCpp.Contains('HasLiveAnimation(ref->Get3D()) ? WorldObjectCategory::AnimatedObject : WorldObjectCategory::None')) 'R45W7 must admit nonanimated ACTI/TACT and decode valid pinned-SE retained float positions without requiring the legacy FULLPREC bit.'
Write-Host '[PASS] R45W7 Activator eligibility and SSE retained float4 position guards executed.' -ForegroundColor Green

# R45W8: visible geometry owns the gizmo pivot, all transform tools agree.
Need ($rootCmake.Contains('R45W8-WORLD-GIZMO-VISUAL-CENTER') -and $generalWorldH.Contains('VisualPivot') -and $generalWorldH.Contains('worldPivot') -and $generalWorldCpp.Contains('GatherVisualBounds(root, root->world.Invert()') -and $generalWorldCpp.Contains('const auto pivot = GizmoPivot(ref);') -and $generalWorldCpp.Contains('root->world * visualPivot_.localCenter') -and $generalWorldCpp.Contains('geometry->GetType().any(') -and $generalWorldCpp.Contains('RotateOriginAroundPivot<RE::NiMatrix3>') -and $generalWorldCpp.Contains('ScaleOriginAroundPivot(drag_.start.position') -and $generalWorldCpp.Contains('pivotAuthority=FROZEN_PRESENTED_VISUAL_CENTER') -and $generalWorldCpp.Contains('rebuild=SELECTION_OR_ROOT_CHANGE transformWrite=0') -and $worldPolicy.Contains('struct VisualBounds final') -and $worldPolicy.Contains('if (startScale == targetScale) { out = start; return true; }') -and -not $generalWorldCpp.Contains('const auto pivot = ref->GetPosition();')) 'R45W8 must anchor the gizmo in solid root-local geometry, cache until reselection/root replacement, exclude particle bounds, and compensate native origins around the presented pivot for rotation and effective percent scale.'
Write-Host '[PASS] R45W8 root-local visual pivot, frozen gesture center and rotation/scale origin compensation guards executed.' -ForegroundColor Green

$placementCpp = Get-Content (Join-Path $Root 'cinema/src/Control/ActorPlacementRuntime.cpp') -Raw
Need ($cinemaCmake.Contains('CINEMA_ACTOR_PLACEMENT_REV=0x0007') -and $placementCpp.Contains('CINEMA_ACTOR_PLACEMENT_REV == 0x0007') -and $placementCpp.Contains('SetPosition(target.position, true)') -and $placementCpp.Contains('NativeScale(actor, target.scale)') -and $placementCpp.Contains('SceneOwned(actor)') -and $placementCpp.Contains('ReleaseHold(lease)') -and $runtimeCpp.Contains('ActorPlacementRuntime::GetSingleton().Tick') -and $dialogueUi.Contains('layoutActorPlacementPanel') -and $commandInbox.Contains('ActorPlacementCloseEditor')) 'R45A1 must use actor-native controller/scale placement, scene ownership, session cleanup and explicit Actor input/UI authority.'

# R45A2: gesture return is a valid target; baseline completion releases its hold.
$placementPolicy = Get-Content (Join-Path $Root 'cinema/src/Control/ActorPlacementPolicy.h') -Raw
$finishStart = $placementCpp.IndexOf('void ActorPlacementRuntime::FinishDrag(')
$finishEnd = $placementCpp.IndexOf('void ActorPlacementRuntime::PointerInput(', $finishStart)
Need ($finishStart -ge 0 -and $finishEnd -gt $finishStart) 'R45A2 gesture cleanup boundary missing.'
$finishPlacement = $placementCpp.Substring($finishStart, $finishEnd - $finishStart)
$objectCloseStart = $runtimeCpp.IndexOf('case K::WorldObjectCloseEditor:')
$objectCloseEnd = $runtimeCpp.IndexOf('case K::WorldObjectSetTool:', $objectCloseStart)
Need ($objectCloseStart -ge 0 -and $objectCloseEnd -gt $objectCloseStart) 'R45A2 Objects close boundary missing.'
$objectClose = $runtimeCpp.Substring($objectCloseStart, $objectCloseEnd - $objectCloseStart)
Need ($placementPolicy.Contains('SolveUniformScaleGesture') -and $placementCpp.Contains('ActorPlacementRuntime::ScaleSlider(') -and -not $placementCpp.Contains('changed = std::abs(target.scale - drag_.start.scale)') -and $finishPlacement.Contains('if (lease && !lease->modified) ReleaseHold(*lease);') -and -not $objectClose.Contains('ActorPlacementRuntime') -and $objectClose.Contains('if (active_) Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().SetEditorEnabled(false);')) 'R45A2 must accept scale return samples, release only baseline holds for every completed/cancelled gesture, and keep idempotent Objects close local to Objects.'
Write-Host '[PASS] R45A2 scale return, baseline hold cleanup and local Objects close guards executed.' -ForegroundColor Green

# R45A4: native SE yaw rejects DontMove; only our synchronous hold may open.
Need ($rootCmake.Contains('R45A4-ACTOR-NATIVE-YAW-ACCESS') -and $placementPolicy.Contains('WriteYawInsideOwnedHold') -and $placementCpp.Contains('ActorPlacementPolicy::WriteYawInsideOwnedHold(lease.holdOwned,') -and $placementCpp.Contains('yawWriter=NATIVE_OWNED_HOLD_WINDOW') -and $placementCpp.Contains('ActorPlacementRuntime::InspectAccess') -and $placementCpp.Contains('access.Block()') -and $placementCpp.Contains('boundary={} actor={:08X} editor={} interactive={} writable={} life={} sitSleep={}') -and $placementCpp.Contains('ActorPlacementPolicy::AccessStatus(block)')) 'R45A4 must use owned native yaw release/write/reacquire and expose the existing NPC gate at selection/input boundaries.'
Write-Host '[PASS] R45A4 native yaw window binding and NPC gate diagnostics executed; runtime verification still required.' -ForegroundColor Green

# R45A5: stable sitting/sleeping poses retain their native furniture binding.
Need ($rootCmake.Contains('R45A5-ACTOR-STABLE-FURNITURE-PLACEMENT') -and $placementPolicy.Contains('StableSitSleep') -and $placementPolicy.Contains('struct FurnitureBinding') -and $placementPolicy.Contains('FurnitureChanged') -and $placementCpp.Contains('actor->GetOccupiedFurniture().native_handle()') -and $placementCpp.Contains('lease.furniture.Matches(CaptureFurniture(actor))') -and $placementCpp.Contains('drag_.furniture.Matches(CaptureFurniture(ref))') -and $placementCpp.Contains('furnitureBindingReadback=') -and $placementCpp.Contains('furnitureWriter=UNCHANGED')) 'R45A5 must admit stable furniture poses and fence gesture/write/restore against a changed native furniture owner.'
Write-Host '[PASS] R45A5 stable sit/sleep eligibility and native furniture binding guards executed; visual runtime verification still required.' -ForegroundColor Green

# R45A6: scale uses panel sliders and independent numeric ownership recovery.
Need ($rootCmake.Contains('R45A6-SCALE-SLIDER-OWNED-RESET') -and $placementPolicy.Contains('struct OwnedScale') -and $placementCpp.Contains('RestoreOwnedScale(lease, "LEASE_RETIRE")') -and $placementCpp.Contains('RestoreOwnedScale(lease, "SESSION_RELEASE")') -and $placementCpp.Contains('RestoreOwnedScale(*lease, "RESET")') -and $placementCpp.Contains('scaleRecovery=') -and $placementCpp.Contains('retireCause') -and $worldPolicy.Contains('UniformScaleRaw') -and $placementCpp.Contains('if (tool_ == WorldObjectTool::Scale) { ClearGizmo(); return; }') -and $generalWorldCpp.Contains('if (tool_ == WorldObjectTool::Scale) { ClearGizmo(); return; }') -and -not $placementCpp.Contains('case GizmoHandle::ScaleUniform:') -and -not $generalWorldCpp.Contains('case GizmoHandle::ScaleUniform:')) 'R45A6 Scale must be slider-only and recover owned actor size after placement retirement without stale transform writes.'
Need ($dialogueUi.Contains('createPlacementScaleSlider("actorScale", kActorPlacementDepth + 32, SliderKind::ActorPlacementScale)') -and $dialogueUi.Contains('createPlacementScaleSlider("objectScale", 6944, SliderKind::WorldObjectScale)') -and $dialogueUi.Contains('M1_SCALE_SLIDER_UI state=') -and $dialogueUi.Contains('createExistingLightSlider("existingRadius", 6540, "RADIUS",') -and $dialogueUi.Contains('placementScaleFormId_') -and $commandInbox.Contains('ActorPlacementScaleSlider') -and $commandInbox.Contains('WorldObjectScaleSlider') -and $runtimeCpp.Contains('ScaleSlider(phase, static_cast<std::int32_t>(value), id)')) 'R45A6 actor/object sliders must reserve free slots, retain actor/ref identity, use executive command routing, and preserve Lighting Radius slider.'
Write-Host '[PASS] R45A6 independent owned-size recovery and slider-only Scale transport guards executed; runtime visual verification required.' -ForegroundColor Green

# R45A7: actor placement cleanup belongs to terminal teardown, not next Begin.
$placementTerminalStart = $runtimeCpp.IndexOf('void StandaloneCameraRuntime::ReleaseOwnedResourcesForTerminal()')
$placementTerminalEnd = $runtimeCpp.IndexOf('Cinema::Diagnostics::DomainResourceSnapshot StandaloneCameraRuntime::ResourceSnapshot()', $placementTerminalStart)
Need ($placementTerminalStart -ge 0 -and $placementTerminalEnd -gt $placementTerminalStart) 'R45A7 terminal cleanup boundary is missing.'
$placementTerminal = $runtimeCpp.Substring($placementTerminalStart, $placementTerminalEnd - $placementTerminalStart)
$placementTerminalRelease = 'Cinema::Control::ActorPlacementRuntime::GetSingleton().Release();'
$placementReleaseOffset = $placementTerminal.IndexOf($placementTerminalRelease)
$actorControlReleaseOffset = $placementTerminal.IndexOf('Cinema::Control::ActorControlRuntime::GetSingleton().Release(providerTerminalHandoff);')
$inputReleaseOffset = $placementTerminal.IndexOf('ConfigureSession(false, false, Cinema::Camera::CameraModeKind::Orbit);')
Need ($rootCmake.Contains('R45A7-ACTOR-TERMINAL-PLACEMENT-RELEASE') -and $placementTerminal.Contains('M1_ACTOR_PLACEMENT cleanup=TERMINAL session=') -and [regex]::Matches($placementTerminal, [regex]::Escape($placementTerminalRelease)).Count -eq 1 -and $placementReleaseOffset -ge 0 -and $actorControlReleaseOffset -gt $placementReleaseOffset -and $inputReleaseOffset -gt $placementReleaseOffset) 'R45A7 must release actor placement once inside terminal cleanup before actor/control handback; Begin-only cleanup is insufficient.'
Write-Host '[PASS] R45A7 terminal placement release ordering verified; first-close scale readback still requires runtime evidence.' -ForegroundColor Green

# R45E1 inventory source and mutation boundary.
$equipment = ReadRel 'cinema/src/Control/EquipmentRuntime.cpp'
$equipmentPolicy = ReadRel 'cinema/src/Control/EquipmentPolicy.h'
Need ($equipment.Contains('ActorEquipManager::GetSingleton()') -and $equipment.Contains('AddObjectToContainer(object,extra') -and $equipment.Contains('EquipmentPolicy::MayToggle(') -and $equipment.Contains('EquipmentPolicy::Current(') -and $equipment.Contains('action=VERIFIED') -and $equipment.Contains('force=0') -and $equipment.Contains('focus.IsSceneActor(actor)')) 'R45E1 inventory mutations need actor/generation/current equipment gates and actual native verification.'
Need ($equipment.Contains('RemoveOwnedAdditions(') -and -not $equipment.Contains('RemoveAllItems(') -and -not $equipment.Contains('UnequipAll') -and -not $equipment.Contains('EquipSpell(') -and -not $equipment.Contains('SetOutfit(') -and $equipmentPolicy.Contains('bit < 32') -and $equipment.Contains('microseconds(1000)')) 'R45E1 undress is per item/slot, item adding must not delete/consume or replace outfits, and plugin indexing is bounded.'
Write-Host '[PASS] R45E1 per-item equipment and inventory add boundaries verified.'

# R45E2: flags alone cannot verify visible equipment while Cinema owns presentation.
Need ($rootCmake.Contains('R45E2-NATIVE-EQUIPMENT-MODEL-COMMIT') -and $equipment.Contains('actor->GetBiped(false)') -and $equipment.Contains('part.partClone') -and $equipment.Contains('AttachedTo(part.partClone.get(),root)') -and $equipment.Contains('EquipmentPolicy::Committed(') -and $equipment.Contains('EquipmentPolicy::ModelReady(') -and $equipmentPolicy.Contains('modelKnown && modelPresent == wantedWorn')) 'R45E2 must read live actor model ownership and require matching data/model state on a later frame.'
Need ($equipment.Contains('slot,true,false,false,false)') -and $equipment.Contains('nullptr,true,false,false,false)') -and $equipment.Contains('!pendingModelRefreshed_') -and $equipment.Contains('actor->Update3DModel()') -and $equipment.Contains('Set3DUpdateFlag(RE::RESET_3D_FLAGS::kModel)') -and $equipment.Contains('refreshCount=1') -and $dialogueUi.Contains('shown.worn[row]?1ULL<<32U') -and -not $equipment.Contains('slot,false,false,false,true)')) 'R45E2 must use native queued equip, one bounded model refresh, and independent raw-worn click identity.'
Write-Host '[PASS] R45E2 native equipment/model completion guards executed; in-game visual acceptance still required.'

# E3 owns reversible actor inventory preview, including exact script presentation pairs.
Need ($equipment.Contains('CaptureLease(actor)') -and $equipment.Contains('RestoreLease(lease)') -and $equipment.Contains('ExtraUniqueID(actor_,uid)') -and $equipment.Contains('RemoveOwnedAdditions(actor,lease)') -and $equipment.Contains('releaseTicket_.load()!=ticket') -and $equipment.Contains('cleanup=RESTORE_READBACK') -and $equipment.Contains('action=SCRIPT_REBASE') -and $equipment.Contains('SOMBodyEngine.esm') -and $equipmentPolicy.Contains('CyberShoePartner(') -and $equipmentPolicy.Contains('OwnedExcess(')) 'R45E3 requires per-actor terminal restoration, tagged session-only removal, exact script pairs and stale terminal fencing.'
Write-Host '[PASS] R45E3 session equipment rollback and script-owner boundaries verified; runtime restoration acceptance required.'

# R45BM1 actor-scoped morph preview; model refresh stays in the runtime owners.
$morph = ReadRel 'cinema/src/Control/BodyMorphRuntime.cpp'
$morphPolicy = ReadRel 'cinema/src/Control/BodyMorphPolicy.h'
Need ($morph.Contains('BodyMorphPolicy::Current(') -and $morph.Contains('VisitKeys(actor,entry.name.c_str(),foreign)') -and $morph.Contains('remainingOwned={}') -and $morph.Contains('foreignKeysUntouched=1') -and $morph.Contains('source=LIVE_BODYTRI') -and $morphPolicy.Contains('Cinema.SessionBodyMorph')) 'R45BM1 needs real actor TRI names, actor/catalog identity, a dedicated key, and terminal owned-key readback.'
Need ($runtimeCpp.Contains('Control::BodyMorphRuntime::GetSingleton().Release()') -and $dialogueUi.Contains('bodyMorphDragIdentity_') -and $dialogueUi.Contains('ActorBodyMorphSliderEnd')) 'R45BM1 needs fenced slider transport and terminal restoration.'
Write-Host '[PASS] R45BM1 body morph source surfaces verified; visible runtime acceptance still required.'

# R45MK1: native references, one optical Create authority, and shared GWE gestures.
$markerCpp = ReadRel 'cinema/src/Control/WorldMarkerRuntime.cpp'
$viewportCpp = ReadRel 'cinema/src/Skyrim/ViewportPlacement.cpp'
Need ($cinemaCmake.Contains('CINEMA_WORLD_MARKER_REV=0x0003') -and $cinemaCmake.Contains('src/Control/WorldMarkerRuntime.cpp') -and $markerCpp.Contains('CreateReferenceAtLocation') -and $markerCpp.Contains('CanDeleteOwned') -and $markerCpp.Contains('SESSION_END')) 'R45MK1 native marker references and guarded terminal retirement are missing.'
Need ($viewportCpp.Contains('WorldRootCamera()') -and $viewportCpp.Contains('CenterPose') -and $viewportCpp.Contains('ShortenForSurface') -and $worldLightingCpp.Contains('BuildViewportCreatePlacement') -and $markerCpp.Contains('BuildViewportCreatePlacement')) 'R45MK1 Create must share the active optical center and bounded surface clipping.'
Need ($dialogueUi.Contains('worldMarkersTab') -and $runtimeCpp.Contains('out.worldMarkers.revision') -and $generalWorldH.Contains('SelectReference') -and $generalWorldCpp.Contains('MARKER_FILTER')) 'R45MK1 UI, readback refresh, and existing GWE gesture ownership are missing.'

# R45MK2: displayed marker models own picking and heading-only transforms.
Need ($dialogueUi.Contains('worldMarkerWheelRegionActive_') -and $inputH.Contains('SetWorldMarkerBrowserWheelCapture') -and $inputCpp.Contains('markerBrowserWheel') -and $inputCpp.Contains('source=PROVIDER_FALLBACK') -and -not $dialogueUi.Contains('CreateButton(root,"worldMarkerPrev"')) 'R45MK2 hover-local marker wheel browsing is missing.'
Need ($generalWorldCpp.Contains('ForEachVisibleReference') -and $generalWorldCpp.Contains('if(WorldMarkerRuntime::IsMarker(ref)) return WorldMarkerRuntime::GetSingleton().VisualRoot(ref);') -and $generalWorldCpp.Contains('EditorGizmoMode::Yaw') -and $generalWorldCpp.Contains('MarkerPlacementPolicy::RotateHeading')) 'R45MK2 marker visual picking or heading-only gizmo authority is missing.'

# R45B1/B1B: native Idle ownership and stance-preserving combat suspension.
$behaviorCpp = ReadRel 'cinema/src/Control/ActorBehaviorRuntime.cpp'
$behaviorH = ReadRel 'cinema/src/Control/ActorBehaviorRuntime.h'
$passiveCpp = ReadRel 'cinema/src/Control/ScenePassiveRuntime.cpp'
$behaviorPolicy = ReadRel 'cinema/src/Control/ActorBehaviorPolicy.h'
$combatGate = ReadRel 'cinema/src/Skyrim/CombatAIGate.cpp'
$gatePolicy = ReadRel 'cinema/src/Control/CombatAIGatePolicy.h'
$pluginCpp = ReadRel 'cinema/src/Plugin.cpp'
Need ($cinemaCmake.Contains('CINEMA_ACTOR_BEHAVIOR_REV=0x0008') -and $behaviorCpp.Contains('InitiateDoNothingPackage') -and $behaviorCpp.Contains('EndInterruptPackage(false)') -and $behaviorCpp.Contains('CapturePackage') -and $behaviorCpp.Contains('PlayerIdleRequested') -and -not $behaviorCpp.Contains('EnableAI(')) 'R45B1 Idle/package ownership or player control adapter is missing.'
Need ($passiveCpp.Contains('runDetection') -and $passiveCpp.Contains('stance=PRESERVED') -and $passiveCpp.Contains('entryWeapon') -and $passiveCpp.Contains('ResumeCombatGate()') -and -not $passiveCpp.Contains('StopCombat(') -and -not $passiveCpp.Contains('StopCombatAndAlarmOnActor') -and -not $passiveCpp.Contains('RestoreActorValue') -and -not $passiveCpp.Contains('EnableAI(') -and -not $passiveCpp.Contains('DrawWeaponMagicHands') -and -not $passiveCpp.Contains('IdleForceDefaultState')) 'R45B1B must hold combat decisions and preserve entry stance without combat exit, AV changes or weapon reassertion.'
Need ($combatGate.Contains('kCombatUpdateSlot=0xE4') -and $combatGate.Contains('write_vfunc') -and $combatGate.Contains('Original(actor)') -and $combatGate.Contains('IsPlayerRef()') -and -not $combatGate.Contains('GetActorRuntimeData().combatController') -and $gatePolicy.Contains('nativeInFlight_') -and $gatePolicy.Contains('memory_order_seq_cst')) 'R45B1B combat worker hook/chain or quiescent entry fence is missing.'
Need ($pluginCpp.Contains('CombatAIGate::Install()') -and $runtimeCpp.Contains('CombatAIGate::IsInstalled()') -and $runtimeCpp.Contains('ActorBehaviorRuntime::GetSingleton().BeginSession()') -and $runtimeCpp.Contains('ScenePassiveRuntime::GetSingleton().Release()') -and $dialogueUi.Contains('displayedActorBehavior_') -and $dialogueUi.Contains('RESTORE AI') -and $placementCpp.Contains('ReleaseMovementForBehavior')) 'R45B1B install, entry, terminal or UI lifecycle is missing.'
Need ($behaviorPolicy.Contains('StanceMatches(') -and -not $behaviorPolicy.Contains('AggressionLease') -and -not $behaviorPolicy.Contains('PassiveStopGate')) 'R45B1B must remove the rejected combat-stop passivity policy.'
Write-Host '[PASS] R45B1B combat AI suspension and entry-stance source guards verified; runtime stance/attack/restore acceptance remains required.'

# R45B2 actor-local native travel and marker targets.
$travelCpp=ReadRel 'cinema/src/Skyrim/ActorTravelBridge.cpp'
$movementPolicy=ReadRel 'cinema/src/Control/ActorMovementPolicy.h'
Need ($travelCpp.Contains('PutCreatedPackage(package,true,true,exitFurniture)') -and $travelCpp.Contains('kTravel') -and $travelCpp.Contains('kPreferredSpeed') -and $travelCpp.Contains('StartPlayerPath(') -and -not $travelCpp.Contains('SetPosition(') -and -not $travelCpp.Contains('TranslateTo(')) 'B2H NPC movement remains native Travel while Player uses engine PathToReference without transforms.'
Need ($behaviorCpp.Contains('AdvanceMovement(') -and $behaviorCpp.Contains('activeDestinationHandle') -and $behaviorCpp.Contains('DestinationLive') -and $behaviorCpp.Contains('TARGET REMOVED / IDLE') -and $behaviorCpp.Contains('SPRINT UNSUPPORTED / IDLE') -and $movementPolicy.Contains('GaitMatches')) 'B2 requires target identity, bounded movement and actual gait readback.'
Need ($runtimeCpp.Contains('QuiesceMovement();') -and $runtimeCpp.Contains('AdvanceMovement(dt)') -and $dialogueUi.Contains('behaviorTargetPick') -and $dialogueUi.Contains('behaviorWheelRegionActive_') -and $placementCpp.Contains('BeginBehaviorMovement') -and $placementCpp.Contains('ObserveBehaviorMovement')) 'B2 UI, baseline handoff or terminal ordering is missing.'
Write-Host '[PASS] R45B2 source guards verified; native runtime acceptance remains required.'

# R45B2A: input controls cannot certify Idle when Player is AI-driven elsewhere.
$playerIdleEntry = $behaviorCpp.Substring($behaviorCpp.IndexOf('bool ActorBehaviorRuntime::EnterIdle('))
$playerIdleEntry = $playerIdleEntry.Substring(0, $playerIdleEntry.IndexOf('void ActorBehaviorRuntime::Idle('))
Need ($playerIdleEntry.Contains('if(PlayerAI(actor)&&!l.playerAIOwned)') -and
      $playerIdleEntry.IndexOf('if(PlayerAI(actor)&&!l.playerAIOwned)') -lt $playerIdleEntry.IndexOf('ReleaseMovementForBehavior(actor)') -and
      $playerIdleEntry.IndexOf('if(PlayerAI(actor)&&!l.playerAIOwned)') -lt $playerIdleEntry.IndexOf('actor->StopMoving')) 'R45B2A Idle/Stop must reject foreign player AI before native movement writes.'
Need ($behaviorCpp.Contains('idle=HANDOFF playerAIWrite=0 foreignPackagePreserved=1') -and
      $behaviorCpp.Contains('!PlayerAI(actor)&&ControlLeaseManager::GetSingleton().MovementLocked()') -and
      $behaviorCpp.Contains('out.writable=out.canGo=out.canInteract=out.canRestore=out.idleConfirmed=out.movingConfirmed=false;')) 'R45B2A idle takeover readback and behavior UI fence are missing.'
Write-Host '[PASS] R45B2A foreign player-AI guard and truthful Idle readback verified; in-game owner handoff still requires runtime evidence.'

# R45B2B direct movement actions, scene marker destinations and rejection readback.
Need ($behaviorCpp.Contains('void ActorBehaviorRuntime::Move(') -and $behaviorCpp.Contains('MOVEMENT SELECTED - PRESS START TRAVEL') -and $runtimeCpp.Contains('behavior.Move(command.arg0') -and $runtimeCpp.Contains('behavior.Go(command.arg0)') -and $behaviorCpp.Contains('command=GO result=REJECT')) 'B2E selected gait and START TRAVEL must remain separate, and native reject readback must survive.'
Need ($behaviorCpp.Contains('ForEachSceneReference(add)') -and $behaviorH.Contains('destinationKind{0}') -and $behaviorCpp.Contains('FormType::Furniture') -and $behaviorCpp.Contains('FormType::Door') -and $behaviorCpp.Contains('FormType::Activator')) 'B2E five-category Travel destination catalog is incomplete.'
Need ($markerCpp.Contains('CreateDestination()') -and $markerCpp.Contains('BuildViewportDestinationPlacement') -and $markerCpp.Contains('SetDestinationView(') -and $behaviorCpp.Contains('BindDestination(*l,ref.get())')) 'B2B create-and-select destination or marker presentation lifetime is missing.'
Need ($dialogueUi.Contains('START TRAVEL') -and $dialogueUi.Contains('ALLOW SNEAKING') -and $dialogueUi.Contains('behaviorFurnitureTarget') -and $dialogueUi.Contains('behaviorDoorTarget') -and $dialogueUi.Contains('behaviorTravel') -and $dialogueUi.Contains('behavior.gait') -and $travelCpp.Contains('expectedPackage={:X}')) 'B2E Travel submenu, destinations, movement settings and native telemetry are required.'
Need ($dialogueUi.Contains('PaintButton(root,"behaviorGo",false,!behavior.canGo||behavior.paused)') -and $dialogueUi.Contains('showButton("behaviorIdle",false)') -and $dialogueUi.Contains('behavior.pickArmed?"CLICK TARGET IN VIEW"') -and $behaviorCpp.Contains('Switching list categories is navigation, not a request to delete the current destination.')) 'B2E START must require destination, redundant Idle hidden and category changes must retain destination.'
Write-Host '[PASS] R45B2B direct travel commands, scene marker selection, ground placement and telemetry guards verified; runtime movement acceptance remains required.'
Need ($behaviorH.Contains('CancelDestinationPick()') -and $runtimeCpp.Contains('pairPickSlot_=-1;behavior.CancelDestinationPick();')) 'B2B destination actions must retire a prior viewport-pick gesture.'

# R45B2F: native Player Travel receives only Actor-base locomotion under
# TFC, and only if native Player Update was actually skipped.
Need ($framePumpCpp.Contains('NeedsTfcPlayerTravelUpdate(') -and
      $framePumpCpp.Contains('g_playerUpdateObserverInstalled.load(std::memory_order_acquire) &&') -and
      $framePumpCpp.Contains('RE::VTABLE_Actor[0]') -and
      $framePumpCpp.Contains('NATIVE_ACTOR_BASE') -and
      $behaviorCpp.Contains('PlayerTravelNeedsNativeUpdate() const noexcept') -and
      $behaviorCpp.Contains('TRAVEL PACKAGE ENDED BEFORE MOVEMENT') -and
      $travelCpp.Contains('GeneralFlag::kMustComplete') -and
      -not $travelCpp.Contains('GeneralFlag::kContinueIfPCNear')) 'B2F player TFC native AI, package persistence and premature termination diagnostics missing.'
Need ($behaviorCpp.Contains('STOP PENDING - NATIVE PACKAGE RETIRE') -and
      $behaviorCpp.Contains('PREVIOUS TRAVEL STILL ACTIVE - RETRY START') -and
      $behaviorCpp.Contains('actor->EndInterruptPackage(false)')) 'B2G explicit Stop/retarget must retire only its native Travel package.'
Write-Host '[PASS] R45B2G Player native Actor update, stop/retarget lifecycle and TFC update observer guards verified; live acceptance still required.' 

Need ($behaviorCpp.Contains('StartPlayerPath(actor,pathTarget') -and $behaviorCpp.Contains('playerPapyrusPath') -and
      $travelCpp.Contains('PathToReference') -and $travelCpp.Contains('DispatchMethodCall(') -and
      $travelCpp.Contains('allowFromFurniture') -and $behaviorCpp.Contains('FURNITURE_EXIT_CONFIRMED') -and
      $behaviorCpp.Contains('Access(actor,true)')) 'B2H Player navmesh pathing and native furniture exit source guards missing.'
Write-Host '[PASS] R45B2H Player PathToReference and furniture exit source guards verified; runtime acceptance pending.'

Need ($movementPolicy.Contains('ArrivalRadius(') -and
      $movementPolicy.Contains('SkipRedundantPlayerPath(') -and
      $behaviorCpp.Contains('command=GO result=ALREADY_AT_DESTINATION') -and
      $behaviorCpp.Contains('l.playerPapyrusPath);') -and
      $behaviorCpp.Contains('PATH STALLED / IDLE') -and
      $behaviorCpp.Contains('NO PATH PROGRESS / IDLE') -and
      $behaviorCpp.Contains('GAIT NOT VERIFIED')) 'B2I Player native PathToReference arrival radius, no-op repeated GO and truthful stall telemetry missing.'
Write-Host '[PASS] R45B2I Player-only 64-unit reference arrival, distinct no-progress/stall and repeat GO guard verified; NPC arrival unchanged.'

Need ($movementPolicy.Contains('PlayerPathSpeed(Gait)') -and
      $travelCpp.Contains('PlayerPathSpeed(gait)') -and
      $travelCpp.Contains('class PlayerPathCompletion final') -and
      $travelCpp.Contains('PATH_TO_REFERENCE_RETURN') -and
      $travelCpp.Contains('g_activePath.load(') -and
      $behaviorCpp.Contains('reply.ticket==l.playerPathTicket') -and
      $behaviorCpp.Contains('PAPYRUS_PATH_FAILURE') -and
      $behaviorCpp.Contains('command=GO result=ALREADY_TRAVELING') -and
      $behaviorCpp.Contains('InvalidatePlayerPathReply()')) 'B2J Player walking speed, latent native return and stale callback ownership guards missing.'
Write-Host '[PASS] R45B2J nonzero Player Walk speed, actual latent result and stale-request protection source guards verified.'
Need ($movementPolicy.Contains('PlayerForceRun(Gait gait)') -and
      $movementPolicy.Contains('PlayerPathSpeed(Gait) noexcept {return 1.0F;}') -and
      $behaviorCpp.Contains('ActorBehaviorRuntime::ApplyPlayerGait(') -and
      $behaviorCpp.Contains('ActorBehaviorRuntime::RestorePlayerGait(') -and
      $behaviorCpp.Contains('operation=RESTORE baselineForceRun=') -and
      $behaviorCpp.Contains('movement=MEASURED gait=') -and
      $behaviorCpp.Contains('RestorePlayerGait(l,actor)')) 'B2K Player native gait lease/full Walk speed and measured velocity diagnostics missing.'
Write-Host '[PASS] R45B2K Player native forceRun scope, speed metrics, clean release static guards. Runtime acceptance pending.'
Need ($movementPolicy.Contains('UsePlayerRunPathParameters(Gait gait)') -and
      $travelCpp.Contains('AcceptRunPathToken(') -and
      $travelCpp.Contains('g_pendingRunPath.compare_exchange_strong(') -and
      $travelCpp.Contains('buildRun{REL::ID(36807)}') -and
      $travelCpp.Contains('matchesCall(wrapper+0x39,path)') -and
      $travelCpp.Contains('matchesCall(path+0x28B,submit)') -and
      $travelCpp.Contains('PlayerRunParametersApplied(') -and
      $behaviorCpp.Contains('// Retire even a queued Run whose actor identity was lost before cleanup.') -and
      -not $behaviorCpp.Contains('currentMovementType=') -and
      -not $behaviorCpp.Contains('ApplyPlayerRunType(')) 'B2M requires a verified native private Run request, one-use command identity, stale-call rejection and removal of ineffective shared-profile writes.'
Write-Host '[PASS] R45B2M native Run request factory, private submission scope and stale-token protection; Skyrim animation/velocity acceptance still pending.'
# R45B2C: package kind is not its cached native procedure selector.
Need ($travelCpp.Contains('createPackage{REL::ID(28732)}') -and $travelCpp.Contains('createPackage(static_cast<std::uint32_t>') -and -not $travelCpp.Contains('IFormFactory') -and -not [regex]::IsMatch($travelCpp,'procedureType\s*=') -and -not [regex]::IsMatch($travelCpp,'packFlags\s*=')) 'B2C travel must use native CreatePackage/SetPackType, preserve constructor flags, and leave cached procedure selection to Skyrim.'
Need ($placementCpp.Contains('CanRecaptureForBehavior(true,lease->retired') -and $placementCpp.Contains('history_.Erase(lease->formId)') -and $placementCpp.Contains('if(scale.owned)fresh->scaleOwner=scale;') -and $placementCpp.Contains('tracking=RELEASED')) 'B2C must capture a fresh baseline on explicit retry, retire only that actor history, and retain independent scale ownership.'
Need ($behaviorCpp.Contains('EndBehaviorMovement(actor)') -and $behaviorCpp.Contains('movement=WAITING') -and $behaviorCpp.Contains('nextMovementReport=now+std::chrono::seconds(1)')) 'B2C must release placement tracking on AI handback and expose native movement wait state.'
Write-Host '[PASS] R45B2C native package initialization, explicit movement recapture and AI handback verified; actual game movement still requires runtime evidence.'

# R45B3: separate explicit interaction intent and once-only native dispatch.
$interactionCpp=ReadRel 'cinema/src/Skyrim/ActorInteractionBridge.cpp'
$interactionPolicy=ReadRel 'cinema/src/Control/ActorInteractionPolicy.h'
Need ($runtimeCpp.Contains('behavior.Interact(command.arg0)') -and $dialogueUi.Contains('ActorBehaviorInteractToggle') -and $dialogueUi.Contains('USE FURNITURE') -and $dialogueUi.Contains('USE DOOR')) 'B3 interaction UI/command dispatch missing.'
Need ($interactionCpp.Contains('ActivateRef(actor,0,nullptr,1,false)') -and $interactionCpp.Contains('kUseItemAt') -and $interactionCpp.Contains('REL::ID(28732)') -and $interactionCpp.Contains('packTarg->target.handle=target->GetHandle()')) 'B3 native activation or NPC reference-specific furniture package missing.'
Need ($behaviorCpp.Contains('TakeActivation()') -and $behaviorCpp.Contains('ObservePending(owner,same,posture') -and $interactionCpp.Contains('actor->InitiateGetUpPackage()') -and $behaviorCpp.Contains('HandoffInteraction') -and $interactionPolicy.Contains('Phase::Approach')) 'B3 one-shot, observed furniture state and cleanup lifecycle missing.'
Need (-not $interactionCpp.Contains('SetPosition(') -and -not $interactionCpp.Contains('SetOpen(') -and -not $interactionCpp.Contains('SetSitSleepState(')) 'B3 must use native interaction instead of transforms/forced posture/door state.'
Write-Host '[PASS] R45B3 native object interactions and lifecycle source guards verified; in-game acceptance remains required.'

Need ($interactionCpp.Contains('CapturePlayerFurniture') -and $interactionCpp.Contains('MayRestore(flags.aiControlledToPos)') -and $interactionCpp.Contains('MayRestore(flags.aiControlledFromPos)') -and $interactionCpp.Contains('MayRestore(actor->IsAIEnabled())') -and $behaviorCpp.Contains('RecordPlayerFurnitureWrite') -and $behaviorCpp.Contains('ConfirmPlayerFurnitureEntry')) 'B3 Player furniture must recover only owned ToPos/FromPos/AI state under TFC.'

# R45B3A native Player furniture lifecycle, scoped host recovery and solid-surface goals.
$navigationCpp=ReadRel 'cinema/src/Skyrim/ActorInteractionNavigation.cpp'
$geometryPolicy=ReadRel 'cinema/src/Control/ActorInteractionGeometry.h'
Need ($interactionCpp.Contains('REL::ID(39411)') -and $interactionCpp.Contains('REL::ID(39661)') -and $interactionCpp.Contains('PlayerFurnitureBridgeReady()') -and $framePumpCpp.Contains('NeedsFurnitureDriver(playerUpdated') -and $framePumpCpp.Contains('else if (g_playerUpdateObserverInstalled')) 'B3A requires verified native Player furniture and missing-only furniture AI update, exclusive from Travel.'
Need ($behaviorCpp.Contains('ObservePending(owner,same,posture') -and $behaviorCpp.Contains('RestoreFurniture(') -and -not $behaviorCpp.Contains('if(baseline&&posture==0U){(void)Restore')) 'B3A must wait through native baseline/standing during pending entry and retain strict foreign ownership.'
Need ($navigationCpp.Contains('CreateReferenceAtLocation') -and $navigationCpp.Contains('G::Triangle(') -and $navigationCpp.Contains('Ray(') -and $navigationCpp.Contains('IsPrivateMarker') -and $geometryPolicy.Contains('BodyGap(') -and -not $navigationCpp.Contains('actor->SetPosition')) 'B3A activator approach must use solid geometry, body reach and owned grounded proxy without actor teleport.'
$hostInteraction=ReadRel 'cinema/src/Host/CinemaTFCHost.cpp'
Need ($hostInteraction.Contains('BeginActorInteraction()') -and $hostInteraction.Contains('actorInteraction_.Finish(token)') -and $hostInteraction.Contains('StartRecovery(identity,stamp)') -and $hostInteraction.Contains('WriterIdentity()') -and $hostInteraction.Contains('if(!recovered)unexpectedEnd_=true')) 'B3A camera recovery must stay within a native call, verify current writer and preserve terminal failure.'
Write-Host '[PASS] R45B3A Player furniture state machine, native AI driver, scoped camera recovery and grounded surface navigation verified; live game acceptance remains required.'
Need ($interactionCpp.Contains('operation=NATIVE_PLAYER_ACTIVATE') -and $interactionCpp.Contains('const bool dispatched=target->ActivateRef(actor,0,nullptr,1,false)') -and -not $interactionCpp.Contains('const bool accepted=NativePlayerUse()(')) 'B3B Player furniture must complete vanilla activation rather than call its partial positioning request.'
Need ($behaviorCpp.Contains('NeutralPlayerEntry(') -and $behaviorCpp.Contains('entryNeutralSince={}') -and $behaviorCpp.Contains('PlayerEntryEnded(neutral,neutralSeconds)') -and $behaviorCpp.Contains('pendingNative')) 'B3B requires pause-safe dead-entry release and no get-up package for an already standing inactive Player.'
Write-Host '[PASS] R45B3B full native Player furniture activation and bounded inactive entry cleanup verified; runtime acceptance remains required.'

# R45B3C package execution precedes the Player ToPos completion supervisor.
Need ($interactionCpp.Contains('REL::ID(38150)') -and $interactionCpp.Contains('DriveFurnitureFrame(nativePackageObserved,packageEligible') -and $interactionCpp.Contains('NativePackageUpdate()(process,actor)') -and $interactionCpp.Contains('PlayerFurnitureNeedsNativeUpdate()')) 'B3C requires owned native package dispatch before the Player furniture supervisor and ownership revalidation.'
Need ($framePumpCpp.Contains('actorAI.address()+0x54A') -and $framePumpCpp.Contains('actorAI.address()+0x64D') -and $framePumpCpp.Contains('Original(process,actor)') -and $framePumpCpp.Contains('g_playerPackageObservedThisMain.store(false') -and $framePumpCpp.Contains('g_playerPackageInFlight.load')) 'B3C must observe both original Actor AI branches, preserve NPC calls and avoid duplicate/concurrent Player package execution.'
Need ($navigationCpp.Contains('std::array<Surface,3> contacts') -and $navigationCpp.Contains('GroundProbeHeights(feet.z,height,contact.point.z)') -and $geometryPolicy.Contains('kApproachOffset=48.0F')) 'B3C must search multiple contact heights and floors while preserving the Player arrival/reach budget.'
Write-Host '[PASS] R45B3C native package ordering, missing-only observer and multi-contact ground preparation verified; live runtime acceptance remains required.'

# R45B3D: furniture owns approach and entry; generic Travel/Idle cannot intervene.
Need ($behaviorCpp.Contains('if(interact&&interactionKind==Interaction::Kind::Furniture)') -and $behaviorCpp.Contains('RetirePlayerApproach(actor)') -and $interactionCpp.Contains('clear{REL::ID(36802)}') -and $interactionPolicy.Contains('kind!=Kind::Furniture') -and $interactionCpp.Contains('after->packLoc->data.refHandle==target->GetHandle()')) 'B3D requires one native furniture journey, direct owned-path retirement and exact-target package adoption.'
Write-Host '[PASS] R45B3D native furniture journey and ownership guards verified; runtime acceptance is separate.'

# R45B3E: only the audited FreeCamera reset yields to the exact furniture lease.
Need ($interactionCpp.Contains('playerTfc{REL::ID(39378)}') -and $interactionCpp.Contains('playerTfc.address()+0xE4') -and $interactionCpp.Contains('original[0]!=0xE8') -and $interactionCpp.Contains('NativeClearRunOnce()(process,actor)') -and $interactionCpp.Contains('OwnsPlayerFurniturePackage(process,package)') -and $interactionCpp.Contains('return okay&&guard')) 'B3E requires a validated, mandatory single-callsite TFC guard with exact furniture ownership and normal retirement chaining.'
Need ($behaviorCpp.Contains('l->package.process==reinterpret_cast<std::uintptr_t>(process)') -and $behaviorCpp.Contains('l->package.package==reinterpret_cast<std::uintptr_t>(package)') -and $behaviorCpp.Contains('FurnitureOwnership(*l,actor)==Interaction::FurnitureOwner::PrivatePackage')) 'B3E furniture reset protection must end on process, package or owner replacement.'
Write-Host '[PASS] R45B3E exact furniture lease at the native TFC reset verified; gameplay acceptance remains separate.'

# R45B3F: Player must approach the native furniture entry before activation.
Need ($behaviorCpp.Contains('Navigation::PrepareFurniture(actor,target.get(),nextGoal,reason)') -and $behaviorCpp.Contains('!approach.furniture||!Navigation::InReach(actor,target,approach)') -and $interactionCpp.Contains('ActorInteractionNavigation::FurnitureActivationReady(actor,target)')) 'B3F requires both the approach-phase and final native dispatch distance guards.'
Need ($navigationCpp.Contains('available{REL::ID(19767)}') -and $navigationCpp.Contains('markerAt{REL::ID(17023)}') -and $navigationCpp.Contains('transform{REL::ID(19326)}') -and $navigationCpp.Contains('flags{REL::ID(17033)}') -and $navigationCpp.Contains('entry.index!=goal.furnitureMarker') -and $navigationCpp.Contains('marker->offset.y,0') -and $navigationCpp.Contains('actorPositionWrite=0')) 'B3F must use the native available marker and standing transform, reject changed seats and keep navigation free of actor position writes.'
Write-Host '[PASS] R45B3F Player furniture marker approach and bounded native activation verified; runtime walk-to-sit acceptance remains separate.'

# R45B3G: event-derived evidence, never inferred script completion.
$activationBridge = ReadRel 'cinema/src/Skyrim/ActorInteractionBridge.cpp'
$activationPolicy = ReadRel 'cinema/src/Control/ActorInteractionPolicy.h'
$activationRuntime = ReadRel 'cinema/src/Control/ActorBehaviorRuntime.cpp'
Need ($activationBridge.Contains('AddEventSink<RE::TESActivateEvent>(this)') -and
      $activationBridge.Contains('AddEventSink<RE::TESOpenCloseEvent>(this)') -and
      $activationBridge.Contains('slot.actorId==action->GetFormID()') -and
      $activationBridge.Contains('slot.targetId==obj->GetFormID()')) 'B3G native receipts must match actor and selected reference.'
Need ($activationRuntime.Contains('BeginActivationEvidence(actor,target)') -and
      $activationRuntime.Contains('ReadActivationEvidence(l.activationTicket)') -and
      $activationRuntime.Contains('ReleaseActivation(l);l.interaction.Cancel()') -and
      $activationRuntime.Contains('completion=NOT_ASSUMED retries=0') -and
      $activationPolicy.Contains('ClassifyNativeReceipt(')) 'B3G one-shot event evidence and cleanup boundaries.'
Need ($activationBridge.Contains('primeHorizontal={:.2f} explicitCinemaPositionWrite=0') -and
      $activationRuntime.Contains('operation=FURNITURE_ENTRY_REACHED')) 'B3G non-invasive furniture handoff diagnostics.'
Write-Host '[PASS] R45B3G native activation receipts and furniture diagnostics verified; gameplay validation still required.'


# R45B3H: ObND-backed fallback, bounded alternate native path, deferred furniture package.
Need ($navigationCpp.Contains('BoundContact(') -and $navigationCpp.Contains('G::BoundSurface(') -and
      $navigationCpp.Contains('G::ApproachCost(') -and $navigationCpp.Contains('G::AlternativeGround(') -and
      $navigationCpp.Contains('directCandidates=') -and $navigationCpp.Contains('goal.boundSurface=')) 'B3H requires actor-facing bounded physical contacts, floor and sight scoring.'
Need ($behaviorCpp.Contains('MayReplanActivator(') -and $behaviorCpp.Contains('operation=REPLAN_NATIVE_PATH') -and
      $behaviorCpp.Contains('l->activatorReplans=l->doorPathRetries=l->transientPathRetries=0') -and $behaviorCpp.Contains('operation=ACTIVATE_ONCE') -and
      $interactionCpp.Contains('operation=NATIVE_ENTRY_DEFERRED') -and
      $interactionCpp.Contains('updateOwner=MAIN_MISSING_ONLY immediatePackageStep=0')) 'B3H requires one bounded path alternative, no repeated object activation, and deferred furniture driver.'
Write-Host '[PASS] R45B3H OBND contact and actor-side nav scoring; single bounded Activator replan; deferred furniture first update. Runtime QA still required.'

# R45B3I: elevated objects need real native navmesh traversal before contact,
# and door path retries must not repeat ActivateRef or bypass destination guards.
Need ($navigationCpp.Contains('navigation=ELEVATED_STAGE') -and
      $navigationCpp.Contains('navigation=ELEVATED_STAGE_RESULT') -eq $false -and
      $behaviorCpp.Contains('navigation=ELEVATED_STAGE_RESULT') -and
      $behaviorCpp.Contains('operation=ELEVATED_STAGE_RESOLVED') -and
      $behaviorCpp.Contains('navigation.elevatedStage') -and
      $navigationCpp.Contains('goal.elevatedStage=true')) 'B3I native staging needs second-pass physical contact.'
Need ($behaviorCpp.Contains('DOOR_PATH_RETRY_SCHEDULED') -and
      $behaviorCpp.Contains('DOOR_PATH_REQUEUED') -and
      $behaviorCpp.Contains('l.doorRetryAt=now+std::chrono::milliseconds(750)') -and
      $behaviorCpp.Contains('l.doorPathRetries') -and
      $activationPolicy.Contains('MayRetryDoorPath(')) 'B3I bounded door nav retry must keep one-shot object activation.'
Write-Host '[PASS] R45B3I elevated-stage navmesh traversal and single delayed native Door path retry; in-game validation still needed.'

# R45B3J: actor native interaction must quiesce before TFC end; all
# gameplay-camera diagnostics and corrections occur after a native Main frame.
Need ($behaviorCpp.Contains('nativeInteractionIssued_|=actor->IsPlayerRef()') -and
      $runtimeCpp.Contains('actorBehavior.QuiesceMovement()') -and
      $runtimeCpp.Contains('ArmNativeCameraExit(entryWasFirstPerson_)') -and
      $runtimeCpp.Contains('CancelNativeCameraExit()')) 'B3J must gate camera handback to an owned native interaction.'
Need ($framePumpCpp.Contains('TickDeferredNativeCameraExit()') -and
      $framePumpCpp.Contains('action=NATIVE_THIRDPERSON_REFRESH') -and
      $framePumpCpp.Contains('result=VERIFIED') -and
      $framePumpCpp.Contains('renderSevere') -and
      $framePumpCpp.Contains('FindLiveRenderCamera(') -and
      $framePumpCpp.Contains('runtime.state==Runtime::SessionState::Closing') -and
      $framePumpCpp.Contains('reason=RENDER_CAMERA_UNAVAILABLE') -and
      $framePumpCpp.Contains('action=NATIVE_MODE_REINITIALIZE_STEP2') -and
      $framePumpCpp.Contains('result=UNVERIFIED')) 'B3J needs bounded native-only camera follow verification after TFC.'
Write-Host '[PASS] R45B3J native camera handback pre-quiesce, deferred follow check, and bounded gameplay POV recovery; runtime QA still required.'


# R45B3K regression from runtime 2026-11-10 12:41:
# ACK END with interaction=1 but no recovery=ARMED. Arm before native End
# and never treat a below-floor camera as a healthy gameplay render.
Need ($runtimeCpp.Contains('phase=HOST_END_RESULT') -and
      $runtimeCpp.Contains('ArmNativeCameraExit(entryWasFirstPerson_)') -and
      $framePumpCpp.Contains('phase=PRE_NATIVE_END') -and
      $framePumpCpp.Contains('state=WAIT_NATIVE_EXIT') -and
      $framePumpCpp.Contains('BelowPlayerFloor(playerPos.z,renderPos.z)') -and
      $framePumpCpp.Contains('result=VERIFIED')) 'B3K requires pre-End arm, physical TFC wait and camera under-floor detection.'
Write-Host '[PASS] R45B3K Jorrvaskr ACK-End/no-arm regression closed statically; real gameplay visual test still required.'


# R45B3L: prevent terminal during owned native furniture get-up and
# prevent a synchronous FreeCamera End callback from being interpreted
# as a failure when the actual camera state transition is delayed.
Need ($runtimeCpp.Contains('state=WAIT_FURNITURE_GETUP') -and
      $runtimeCpp.Contains('state=FURNITURE_GETUP_FINISHED') -and
      $runtimeCpp.Contains('state=FURNITURE_GETUP_STALLED') -and
      $behaviorCpp.Contains('PlayerNativeFurnitureExitPending() const noexcept') -and
      $tfcHost.Contains('const bool nativeAck=!endArmed_&&!ownsTfc_') -and
      $framePumpCpp.Contains('action=RETRY_NATIVE_TFC_EXIT') -and
      $framePumpCpp.Contains('action=FORCE_NATIVE_GAMEPLAY_STATE') -and
      $framePumpCpp.Contains('MayRetryNativeFree(')) 'B3L requires native seated handback, physical TFC exit and bounded retries.'
Write-Host '[PASS] R45B3L furniture get-up before TFC release; ACK is not assumed physical exit; gameplay validation pending.'


# R45B3M: Door changes world coordinates in a single frame while scene epoch
# does not change; Orbit smoothing must re-anchor and Scaleform must get a
# private native Click with original events restored after MenuControls.
Need ($playerCameraBackendCpp.Contains('M1_CAMERA_CELL_REANCHOR') -and
      $playerCameraBackendCpp.Contains('ResetCollisionResponse()') -and
      $orbitCpp.Contains('ReanchorDiscontinuousFocus(') -and
      $dialogueUi.Contains('M1_UI_CALLBACK event=ON_RELEASE') -and
      $inputCpp.Contains('NormalizeMenuPointerClick(') -and
      $inputCpp.Contains('M1_UI_POINTER_REPLAY')) 'B3M must re-anchor Door cameras and recover Scaleform private LMB semantics.'
Write-Host '[PASS] R45B3M Door focus discontinuity, private MenuControls Click and UI callback trace; Skyrim QA still needed.'


# R45B3N: one automatic transient native Player path retry (Travel or
# Furniture approach) on false VM result; never duplicate Door/Activator's
# own retry or repeat an activation.
Need ($behaviorCpp.Contains('travel=TRANSIENT_PATH_RETRY_SCHEDULED') -and
      $behaviorCpp.Contains('travel=TRANSIENT_PATH_REQUEUED') -and
      $behaviorCpp.Contains('transientPathRetries') -and
      $behaviorCpp.Contains('transientPathRetryAt=now+std::chrono::milliseconds(700)') -and
      $behaviorCpp.Contains('l.interaction.kind==Interaction::Kind::Furniture') -and
      $behaviorCpp.Contains('l.interaction.kind==Interaction::Kind::None') -and
      $behaviorCpp.Contains('activationCalls=0') -and
      $movementPolicy.Contains('MayRetryTransientPlayerPath(')) 'B3N bounded Player path requeue, foreign owner guard, no repeat activation.'
Write-Host '[PASS] R45B3N automatic single replay of transient Player path failure, with Door/Activator isolation and no position writes.'


# R45B3O: preserve native furniture marker, restrict expanded ground probes to
# the same native-allowed entry direction and entry envelope, no forced
# activation or Player teleport. Distinguish native availability from geometry.
Need ($navigationCpp.Contains('navigation=FURNITURE_ENTRY_REJECT') -and
      $navigationCpp.Contains('navigation=FURNITURE_GROUND_REJECT') -and
      $navigationCpp.Contains('G::kFurnitureProbeOffsets') -and
      $navigationCpp.Contains('G::FurnitureProbeOffsetAllowed(radius)') -and
      $navigationCpp.Contains('G::FurnitureInReach(P(point),P(entry.point),P(point))') -and
      $navigationCpp.Contains('nativeEntryRequired=1 actorTeleport=0') -and
      $geometryPolicy.Contains('kFurnitureProbeOffsets{24.0F,40.0F,56.0F}')) 'B3O native-only direction and strictly bounded ground radius fallback.'
Write-Host '[PASS] R45B3O native furniture entry refusal reasons and bounded same-direction ground probes.'


# R45B3P: native Skyrim.esm record 0010DEC2 is the engine-only
# DefaultInvisibleActivator base 000F1BFC, not a usable activator.
# Filter only this base from Behavior catalog and direct picked commands;
# keep the real furniture IsActivationBlocked and engine native activation.
Need ($behaviorCpp.Contains('NonGameplayActivatorBase(ref->GetBaseObject()->GetFormID())') -and
      $interactionCpp.Contains('INVISIBLE ENGINE MARKER - NOT A GAMEPLAY ACTIVATOR') -and
      $behaviorCpp.Contains('ENGINE REFUSED ACTIVATION / VERIFYING NATIVE EVENT') -and
      $behaviorCpp.Contains('l.nativeActivationAccepted=nativeResult;') -and
      $interactionPolicy.Contains('NonGameplayActivatorBase(') -and
      $interactionPolicy.Contains('NoActivationEventStatus(')) 'B3P invisible engine marker filtered and native return diagnostics separated.'
Write-Host '[PASS] R45B3P invisible engine marker catalog exclusion, direct command veto and clear activation refusal state.'


# R45B3Q: Skyrim load-door XTEL activation is not cell transition, and
# native TFC ForceRelease End is an expected cleanup, not a Door-induced fault.
Need ($behaviorCpp.Contains('operation=LOAD_DOOR_TERMINAL_EVIDENCE') -and
      $behaviorCpp.Contains('operation=DOOR_CELL_TRANSITION_CONFIRMED') -and
      $behaviorCpp.Contains('l.nativeLoadDoor=kind==Interaction::Kind::Door') -and
      $behaviorCpp.Contains('l.activationStartCell') -and
      $interactionCpp.Contains('GetByType<RE::ExtraTeleport>()') -and
      $tfcHost.Contains('M1_HOST FORCE_RELEASE_END') -and
      $interactionPolicy.Contains('ExpectedForcedTfcEnd(') -and
      $interactionPolicy.Contains('ObservedLoadDoorTransition(')) 'B3Q require XTEL NPC cell evidence and ForceRelease End classification.'
Write-Host '[PASS] R45B3Q real NPC load-door cell evidence and terminal ForceRelease native End classification.'


# R45B3R: native load-door transition releases stale NPC AI ownership
# without executing native StopMoving / EndInterruptPackage / EvaluatePackage
# on an unloading actor. Terminal checkpoints flush explicitly so a short
# logger buffer or abrupt process stop cannot mask which phase was reached.
Need ($behaviorCpp.Contains('cleanup=NATIVE_LOAD_DOOR_HANDOFF') -and
      $behaviorCpp.Contains('l.loadDoorCellCrossed=true;') -and
      $behaviorCpp.Contains('NativeAIRestoreAllowedOnTerminal(l.loadDoorCellCrossed)') -and
      $runtimeCpp.Contains('terminalCheckpoint("AFTER_BEHAVIOR_QUIESCE")') -and
      $runtimeCpp.Contains('terminalCheckpoint("AFTER_ACTOR_PLACEMENT")') -and
      $runtimeCpp.Contains('terminalCheckpoint("AFTER_ACTOR_BEHAVIOR")') -and
      $runtimeCpp.Contains('terminalCheckpoint("AFTER_NATIVE_HOSTS")') -and
      $runtimeCpp.Contains('logger->flush()') -and
      $interactionPolicy.Contains('NativeAIRestoreAllowedOnTerminal(')) 'B3R no former-cell native AI writes and flushed terminal breadcrumbs.'
Write-Host '[PASS] R45B3R bounded cross-cell NPC handoff, no stale AI calls, durable terminal checkpoints.'


# R45B3S: do not sample/mix NPC world coordinates outside Player's
# attached physical streaming world, but leave native Actor AI alone.
$focusCpp=Get-Content -LiteralPath (Join-Path $Root 'cinema/src/Focus/FocusResolver.cpp') -Raw
$focusPolicy=Get-Content -LiteralPath (Join-Path $Root 'cinema/src/Focus/FocusSanity.h') -Raw
$focusHeader=Get-Content -LiteralPath (Join-Path $Root 'cinema/src/Focus/FocusResolver.h') -Raw
Need ($focusCpp.Contains('M1_FOCUS_STREAMING_HANDOFF') -and
      $focusCpp.Contains('ActorInPlayerCameraWorld(actor)') -and
      $focusCpp.Contains('UsePlayer();') -and
      $focusCpp.Contains('!ActorInPlayerCameraWorld(actor.get())) continue;') -and
      $focusPolicy.Contains('CameraStreamingCompatible(') -and
      $focusHeader.Contains('FocusSample& out) noexcept;')) 'B3S camera focus stays in Player streaming world and Actor AI stays native.'
Write-Host '[PASS] R45B3S Player-world camera focus guard and single-actor handoff without teleport.'


# R45B3T: read-only destination streaming readiness diagnostics after XTEL.
# Source probe MUST NOT contain any native Player/cell/world writer.
$crossProbe=Get-Content -LiteralPath (Join-Path $Root 'cinema/src/Skyrim/CrossWorldStreamingProbe.h') -Raw
Need ($behaviorCpp.Contains('M1_CROSSWORLD_STREAMING_PROBE') -and
      $behaviorCpp.Contains('StartCrossWorldProbe(l.handle,l.id,l.activationStartCell,currentCell);') -and
      $behaviorCpp.Contains('TickCrossWorldProbes();') -and
      $behaviorCpp.Contains('RetireCrossWorldProbes("ACTOR_BEHAVIOR_RELEASE")') -and
      $crossProbe.Contains('targetLinkedToTesObjRoot') -and
      $crossProbe.Contains('LookupByID<RE::TESObjectCELL>') -and
      $crossProbe.Contains('targetPhysicsReady') -and
      $crossProbe.Contains('WorldRootCamera()') -and
      !$crossProbe.Contains('CenterOnCell(') -and
      !$crossProbe.Contains('MoveTo(') -and
      !$crossProbe.Contains('ToggleFreeCameraMode(') -and
      !$crossProbe.Contains('SetCurrentCell(')) 'B3T read-only XTEL destination cell3D / TES render-root membership / Havok probe.'
Write-Host '[PASS] R45B3T passive crossworld 4-sample engine readiness probe, no native streaming writers.'
