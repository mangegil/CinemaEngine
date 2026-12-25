#include "Skyrim/PoseBreastSkinBridge.h"
#include "Control/PoseBreastSkinPolicy.h"

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>

namespace Cinema::Skyrim::PoseBreastSkinBridge
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        using Cinema::Control::PoseBreastSkinPolicy::Palette;
        using Cinema::Control::PoseBreastSkinPolicy::TemporaryPalette;
        namespace Policy = Cinema::Control::PoseBreastSkinPolicy;
        constexpr std::array<const char*, 6> names{
            "L Breast01", "L Breast02", "L Breast03",
            "R Breast01", "R Breast02", "R Breast03" };

        struct Ancestor final
        {
            RE::NiPointer<RE::NiAVObject> node{};
            RE::NiTransform local{};
        };
        struct AnchorPath final
        {
            std::array<Ancestor, 16> nodes{};
            std::size_t count{};
        };
        struct Target final
        {
            RE::NiPointer<RE::NiAVObject> bone{};
            RE::NiTransform world{};
            RE::NiTransform authoredAnchor{};
            RE::NiTransform restLocal{};
            bool referenceValid{};
        };
        struct Snapshot final
        {
            RE::NiPointer<RE::NiAVObject> root{};
            std::array<Target, 6> targets{};
            std::array<AnchorPath, 2> anchors{};
            Clock::time_point stamp{};
            std::uint32_t actor{};
            std::uint64_t sequence{};
            std::uint64_t generation{};
            bool referencePose{};
        };
        struct NativeTarget final
        {
            RE::NiPointer<RE::NiAVObject> bone{}, anchor{};
            RE::NiTransform restLocal{};
            bool valid{};
        };
        struct NativeCapture final
        {
            RE::NiPointer<RE::NiAVObject> root{};
            std::array<NativeTarget, 6> targets{};
            std::array<AnchorPath, 2> anchors{};
            std::uint32_t actor{};
        };
        struct SkinHistory final
        {
            RE::NiPointer<RE::NiSkinInstance> skin{};
            RE::NiPointer<RE::NiAVObject> root{};
            std::array<Policy::PaletteHistory, 6> targets{};
            Clock::time_point stamp{};
            std::uint32_t actor{};
            Clock::time_point logStamp{};
            std::uint64_t loggedSequence{};
            unsigned sampleLogs{};
            bool logged{}, loggedApplied{};
        };
        std::mutex snapshotLock{}, renderLock{};
        Snapshot published{};
        NativeCapture native{};
        // Accessed only while holding renderLock; shared across shader types.
        std::array<SkinHistory, 32> histories{};
        std::size_t nextHistory{};
        std::uint64_t generation{};
        std::atomic_bool referenceAvailable{}, installed{};
        std::atomic_uint64_t matches{}, overrides{}, conflicts{};

        SkinHistory& History(const Snapshot& snapshot, RE::NiSkinInstance* skin) noexcept
        {
            for (auto& history : histories)
                if (history.skin.get() == skin && history.root.get() == snapshot.root.get() &&
                    history.actor == snapshot.actor) return history;
            auto& history = histories[nextHistory++ % histories.size()];
            history = {};
            history.skin.reset(skin);
            history.root = snapshot.root;
            history.actor = snapshot.actor;
            return history;
        }

        bool Executable(std::uintptr_t address) noexcept
        {
            MEMORY_BASIC_INFORMATION info{};
            if (!address || !::VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info))) return false;
            if (info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
            constexpr DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
            return (info.Protect & executable) != 0;
        }

        bool WithinRoot(RE::NiAVObject* object, const RE::NiAVObject* root) noexcept
        {
            for (unsigned depth = 0; object && depth < 64; ++depth, object = object->parent)
                if (object == root) return true;
            return false;
        }

        bool MatchesTarget(const Snapshot& snapshot, const RE::NiSkinInstance* skin) noexcept
        {
            auto* data = skin ? skin->skinData.get() : nullptr;
            if (!data || !data->boneData || !skin->bones) return false;
            for (std::uint32_t index = 0U; index < data->bones; ++index) {
                for (const auto& target : snapshot.targets) {
                    if (target.bone && skin->bones[index] == target.bone.get() &&
                        WithinRoot(target.bone.get(), snapshot.root.get())) return true;
                }
            }
            return false;
        }

        bool NativeAnchor(const Snapshot& snapshot, const RE::NiSkinInstance* skin,
            const float* current, std::size_t side, RE::NiTransform& out) noexcept
        {
            const auto& path = snapshot.anchors[side];
            const auto* data = skin->skinData.get();
            for (std::size_t depth = 0U; depth < path.count; ++depth) {
                for (std::uint32_t index = 0U; index < data->bones; ++index) {
                    RE::NiTransform anchor{};
                    if (skin->bones[index] != path.nodes[depth].node.get() ||
                        !Policy::DecodeNativePaletteWorld(current + static_cast<std::size_t>(index) * 12U,
                            data->boneData[index].skinToBone, anchor)) continue;
                    // Parent and breast come from the SAME native palette,
                    // including when CalcBoneMatrices reused its frame cache.
                    for (auto child = depth; child > 0U; --child)
                        anchor = anchor * path.nodes[child - 1U].local;
                    if (!Policy::FiniteFrame(anchor)) continue;
                    out = anchor;
                    return true;
                }
            }
            return false;
        }

        struct SkinLock final
        {
            explicit SkinLock(RE::NiSkinInstance* skin) : section(reinterpret_cast<CRITICAL_SECTION*>(&skin->lock))
            {
                // CalcBoneMatrices uses this same recursive native lock.
                ::EnterCriticalSection(section);
            }
            ~SkinLock() { ::LeaveCriticalSection(section); }
            SkinLock(const SkinLock&) = delete;
            SkinLock& operator=(const SkinLock&) = delete;
            CRITICAL_SECTION* section{};
        };

        struct Upload final
        {
            const Snapshot& snapshot;
            RE::NiSkinInstance* skin{};
            std::array<TemporaryPalette, 12> temporary{};
            std::size_t currentBones{}, previousBones{}, restoreConflicts{};
            std::size_t simulationBones{}, poseOnlyBones{};
            std::size_t nativePalettes{}, authoredPalettes{}, invalidPalettes{}, nativeAnchors{};
            unsigned calculations{};
            float nativeError{}, physicsTranslation{}, physicsRotation{};

            void AfterNativeCalculation() noexcept
            {
                ++calculations;
                auto* data = skin->skinData.get();
                if (!referenceAvailable.load(std::memory_order_acquire) || !data ||
                    !data->boneData || !skin->bones || !skin->boneMatrices ||
                    skin->numRegisters != 3U || skin->numMatrices < data->bones ||
                    static_cast<std::uint64_t>(skin->allocatedSize) <
                        static_cast<std::uint64_t>(skin->numMatrices) * 12U * sizeof(float)) return;

                auto* current = static_cast<float*>(skin->boneMatrices);
                auto* previous = static_cast<float*>(skin->prevBoneMatrices);
                std::array<RE::NiTransform, 6> composed{};
                std::array<RE::NiTransform, 6> physics{};
                std::array<bool, 6> sampled{};
                std::array<bool, 6> valid{};
                // P5ZU read authoring output as physics. Even the native world
                // pointer can alias that output while the calculated palette
                // still contains dynamics. Decode BEFORE any replacement.
                for (std::uint32_t index = 0U; index < data->bones; ++index) {
                    for (std::size_t i = 0U; i < snapshot.targets.size(); ++i) {
                        const auto& target = snapshot.targets[i];
                        if (!target.bone || skin->bones[index] != target.bone.get()) continue;
                        if (!Policy::DecodeNativePaletteWorld(current + static_cast<std::size_t>(index) * 12U,
                                data->boneData[index].skinToBone, physics[i])) ++invalidPalettes;
                        else { sampled[i] = true; ++nativePalettes; }
                        break;
                    }
                }
                // Compose in parent order from native skin output. Missing
                // dynamic ancestors explicitly fall back to pose-only output.
                for (std::size_t side = 0U; side < 2U; ++side) {
                    const auto first = side * 3U;
                    auto authoredParent = snapshot.targets[first].authoredAnchor;
                    auto composedParent = authoredParent;
                    RE::NiTransform physicsParent{};
                    bool chainValid = NativeAnchor(snapshot, skin, current, side, physicsParent);
                    if (chainValid) ++nativeAnchors;
                    for (std::size_t offset = 0U; offset < 3U; ++offset) {
                        const auto i = first + offset;
                        const auto& target = snapshot.targets[i];
                        composed[i] = target.world;
                        if (chainValid && target.referenceValid && sampled[i] &&
                            Policy::IsAuthoredPhysicsInput(authoredParent, target.world,
                                target.restLocal, physicsParent, physics[i])) ++authoredPalettes;
                        valid[i] = chainValid && target.bone && target.referenceValid && sampled[i] &&
                            Policy::ComposePhysicsWorld(composedParent, authoredParent,
                                target.world, target.restLocal, physicsParent,
                                physics[i], composed[i]);
                        chainValid = valid[i];
                        if (valid[i]) {
                            const auto delta = target.restLocal.Invert() *
                                (physicsParent.Invert() * physics[i]);
                            physicsTranslation = std::max(physicsTranslation, delta.translate.Length());
                            for (unsigned r = 0; r < 3; ++r)
                                for (unsigned c = 0; c < 3; ++c)
                                    physicsRotation = std::max(physicsRotation,
                                        std::abs(delta.rotate.entry[r][c] - (r == c ? 1.0F : 0.0F)));
                        }
                        authoredParent = target.world;
                        physicsParent = physics[i];
                        composedParent = composed[i];
                    }
                }
                auto& history = History(snapshot, skin);
                const bool continuous = history.stamp != Clock::time_point{} &&
                    snapshot.stamp - history.stamp <= std::chrono::milliseconds(250);
                for (std::uint32_t index = 0U; index < data->bones; ++index) {
                    for (std::size_t targetIndex = 0U; targetIndex < snapshot.targets.size(); ++targetIndex) {
                        const auto& target = snapshot.targets[targetIndex];
                        if (!target.bone || skin->bones[index] != target.bone.get()) continue;
                        Palette expected{};
                        if (!Cinema::Control::PoseBreastSkinPolicy::BuildWorldPalette(
                                composed[targetIndex], data->boneData[index].skinToBone, expected)) break;
                        const auto& expectedPrevious = history.targets[targetIndex].Observe(
                            expected, snapshot.generation, continuous);
                        auto* matrix = current + static_cast<std::size_t>(index) * 12U;
                        for (std::size_t item = 0U; item < expected.size(); ++item)
                            if (std::isfinite(matrix[item]))
                                nativeError = std::max(nativeError, std::abs(matrix[item] - expected[item]));
                        if (temporary[targetIndex].Apply(snapshot.referencePose, matrix, expected)) {
                            ++currentBones;
                            if (valid[targetIndex]) ++simulationBones;
                            else ++poseOnlyBones;
                        }
                        if (previous && previous != current && temporary[targetIndex + 6U].Apply(
                                snapshot.referencePose, previous + static_cast<std::size_t>(index) * 12U,
                                expectedPrevious)) ++previousBones;
                        break;
                    }
                }
                history.stamp = snapshot.stamp;
            }

            void Restore() noexcept
            {
                for (auto& entry : temporary) if (!entry.Restore()) ++restoreConflicts;
            }
        };
        thread_local Upload* activeUpload{};

        struct UploadScope final
        {
            explicit UploadScope(Upload& upload) : before(activeUpload) { activeUpload = &upload; }
            ~UploadScope() { activeUpload = before; }
            Upload* before{};
        };

        struct CalculateHook final
        {
            static void Thunk(RE::NiSkinInstance* skin, const RE::NiTransform* geometryWorld)
            {
                // SE 1.5.97: SetBoneMatrix (ID 101335) + 0x7B calls native
                // CalcBoneMatrices (ID 75655), then copies current/previous
                // palettes into VS b10/b9. Publish AFTER calculation, and keep
                // the temporary entries alive until the outer upload returns.
                Original(skin, geometryWorld);
                if (activeUpload && activeUpload->skin == skin)
                    activeUpload->AfterNativeCalculation();
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };

        template <unsigned Shader>
        struct BoneUploadHook final
        {
            static void Thunk(RE::NiBoneMatrixSetterI* self, RE::NiSkinInstance* rawSkin,
                RE::NiSkinPartition::Partition* partition, const RE::NiTransform* geometryWorld)
            {
                // Current Pose publishes no reference snapshot. Its native
                // calculation/upload and existing FSMP authoring stay intact.
                if (!referenceAvailable.load(std::memory_order_acquire)) {
                    Original(self, rawSkin, partition, geometryWorld);
                    return;
                }
                Snapshot snapshot{};
                {
                    std::lock_guard lock(snapshotLock);
                    snapshot = published;
                }
                if (!snapshot.referencePose || !snapshot.root || !rawSkin || !partition ||
                    !partition->numBones || !geometryWorld ||
                    Clock::now() - snapshot.stamp > std::chrono::milliseconds(250)) {
                    Original(self, rawSkin, partition, geometryWorld);
                    return;
                }
                std::unique_lock renderGuard(renderLock, std::try_to_lock);
                if (!renderGuard.owns_lock()) { Original(self, rawSkin, partition, geometryWorld); return; }
                RE::NiPointer<RE::NiSkinInstance> skin{ rawSkin };
                SkinLock skinGuard(skin.get());
                // Exact captured bone pointers establish actor ownership, even
                // for another mesh using that actor's skeleton. Never rebind them.
                if (!MatchesTarget(snapshot, skin.get())) {
                    Original(self, rawSkin, partition, geometryWorld);
                    return;
                }
                Upload upload{ snapshot, skin.get() };
                {
                    UploadScope scope(upload);
                    Original(self, rawSkin, partition, geometryWorld);
                }
                // Native SetBoneMatrix has now copied BOTH palettes. Restoring
                // at SetupGeometry (P5ZS) happened before this consumer.
                upload.Restore();
                if (upload.currentBones) {
                    ++matches;
                    overrides.fetch_add(upload.currentBones, std::memory_order_relaxed);
                    conflicts.fetch_add(upload.restoreConflicts, std::memory_order_relaxed);
                }

                const bool applied = upload.currentBones != 0U;
                auto& history = History(snapshot, skin.get());
                const bool auditChanged = snapshot.sequence &&
                    (history.loggedSequence != snapshot.sequence || history.loggedApplied != applied);
                const bool sampleDue = history.sampleLogs < 8U &&
                    snapshot.stamp - history.logStamp >= std::chrono::seconds(2);
                if (!history.logged || auditChanged || sampleDue) {
                    history.logged = true;
                    history.loggedSequence = snapshot.sequence;
                    history.loggedApplied = applied;
                    history.logStamp = snapshot.stamp;
                    if (!auditChanged) ++history.sampleLogs;
                    spdlog::info(
                        "M1_ACTOR_POSE breastSkin={} actor={:08X} seq={} skin=0x{:X} shader={} base=NEW_POSE currentBones={} previousBones={} nativeCalc={} nativePaletteError={:.6f} restoreConflicts={} matches={} overrides={} physicsLayer=NATIVE_SIMULATION simulationBones={} poseOnlyBones={} physicsTranslation={:.6f} physicsRotation={:.6f} sample=NATIVE_CALCULATED_PALETTE nativePalettes={} authoredPalettes={} invalidPalettes={} nativeAnchors={} nativeFrameID={} generation={} previous=COMPOSED_HISTORY boundary=AFTER_NATIVE_CALC_BEFORE_VS_COPY restore=AFTER_UPLOAD_RETURN gpuReadback=0 physicsMutation=0 persistentRebind=0",
                        applied ? "NATIVE_BONE_UPLOAD" : "NATIVE_CACHE_OR_CHAIN_BYPASS",
                        snapshot.actor, snapshot.sequence, reinterpret_cast<std::uintptr_t>(skin.get()), Shader,
                        upload.currentBones, upload.previousBones, upload.calculations, upload.nativeError,
                        upload.restoreConflicts, matches.load(), overrides.load(), upload.simulationBones,
                        upload.poseOnlyBones, upload.physicsTranslation, upload.physicsRotation,
                        upload.nativePalettes, upload.authoredPalettes, upload.invalidPalettes,
                        upload.nativeAnchors, skin->frameID, snapshot.generation);
                }
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };
    }

    bool Install() noexcept
    {
        if (installed.load(std::memory_order_acquire)) return true;
        if (REL::Module::get().version() != REL::Version(1, 5, 97, 0)) return false;
        REL::Relocation<std::uintptr_t> nativeUpload{ REL::ID(101335) };
        REL::Relocation<std::uintptr_t> nativeCalculate{ REL::ID(75655) };
        const auto callsite = nativeUpload.address() + 0x7B;
        constexpr std::array<std::uint8_t, 6> arguments{ 0x49, 0x8B, 0xD1, 0x48, 0x8B, 0xCD };
        constexpr std::array<std::uint8_t, 8> paletteLoads{ 0x48, 0x8B, 0x7D, 0x48, 0x4C, 0x8B, 0x65, 0x50 };
        if (*reinterpret_cast<const std::uint8_t*>(callsite) != 0xE8 ||
            std::memcmp(reinterpret_cast<const void*>(callsite - 6U), arguments.data(), arguments.size()) != 0 ||
            std::memcmp(reinterpret_cast<const void*>(callsite + 5U), paletteLoads.data(), paletteLoads.size()) != 0) {
            spdlog::critical("M1_ACTOR_POSE breastSkin=INSTALL_REJECTED reason=NATIVE_UPLOAD_CALLSITE_MISMATCH");
            return false;
        }
        std::int32_t displacement{};
        std::memcpy(&displacement, reinterpret_cast<const void*>(callsite + 1U), sizeof(displacement));
        const auto priorCalculate = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(callsite + 5U) + displacement);
        REL::Relocation<std::uintptr_t> lighting{ RE::VTABLE_BSLightingShader[1] };
        REL::Relocation<std::uintptr_t> effect{ RE::VTABLE_BSEffectShader[1] };
        REL::Relocation<std::uintptr_t> utility{ RE::VTABLE_BSUtilityShader[1] };
        const std::array<std::uintptr_t, 3> tables{ lighting.address(), effect.address(), utility.address() };
        if (!Executable(priorCalculate)) return false;
        for (const auto table : tables)
            if (!table || !Executable(reinterpret_cast<const std::uintptr_t*>(table)[1])) return false;

        SKSE::AllocTrampoline(14);
        CalculateHook::Original = SKSE::GetTrampoline().write_call<5>(callsite, CalculateHook::Thunk);
        BoneUploadHook<0>::Original = lighting.write_vfunc(1, BoneUploadHook<0>::Thunk);
        BoneUploadHook<1>::Original = effect.write_vfunc(1, BoneUploadHook<1>::Thunk);
        BoneUploadHook<2>::Original = utility.write_vfunc(1, BoneUploadHook<2>::Thunk);
        installed.store(true, std::memory_order_release);
        spdlog::info("M1_ACTOR_POSE breastSkin=INSTALLED boundary=NATIVE_SET_BONE_MATRIX_AFTER_CALC callsite=0x{:X} priorCalc=0x{:X} calcChained={} priorLighting=0x{:X} priorEffect=0x{:X} priorUtility=0x{:X} referenceOnly=1 paletteScope=EXACT_BONE_IDENTITY restore=AFTER_UPLOAD_RETURN",
            callsite, priorCalculate, priorCalculate != nativeCalculate.address(),
            BoneUploadHook<0>::Original.address(), BoneUploadHook<1>::Original.address(), BoneUploadHook<2>::Original.address());
        return true;
    }

    void CaptureReferenceBase(RE::Actor* actor, const std::array<NativeBase, 6>& bases) noexcept
    {
        if (!actor || !actor->Get3D()) return;
        std::lock_guard lock(snapshotLock);
        auto* root = actor->Get3D();
        const auto actorID = actor->GetFormID();
        if (native.root.get() != root || native.actor != actorID) {
            native = {};
            native.root.reset(root);
            native.actor = actorID;
        }
        for (std::size_t side = 0U; side < 2U; ++side) {
            const auto first = side * 3U;
            auto& path = native.anchors[side];
            if (!path.count || path.nodes[0].node.get() != bases[first].anchor) {
                path = {};
                auto* node = bases[first].anchor;
                while (node && path.count < path.nodes.size() && WithinRoot(node, root)) {
                    auto& entry = path.nodes[path.count++];
                    entry.node.reset(node);
                    entry.local = node->local;
                    node = node->parent;
                }
            }
            for (std::size_t offset = 0U; offset < 3U; ++offset) {
                const auto i = first + offset;
                const auto& base = bases[i];
                auto& target = native.targets[i];
                // Keep only the fixed reference rest, never live world output.
                // The consumer independently samples the calculated palette.
                if (target.valid && target.bone.get() == base.bone &&
                    target.anchor.get() == base.anchor) continue;
                target = {};
                if (!base.bone || !base.anchor || !WithinRoot(base.bone, root) ||
                    !WithinRoot(base.anchor, root)) continue;
                const auto restParent = offset ? bases[i - 1U].world : base.anchor->world;
                if (!Policy::FiniteFrame(restParent) || !Policy::FiniteFrame(base.world) ||
                    !Policy::FiniteFrame(base.anchor->world)) continue;
                const auto restLocal = restParent.Invert() * base.world;
                if (!Policy::FiniteFrame(restLocal)) continue;
                target.bone.reset(base.bone);
                target.anchor.reset(base.anchor);
                target.restLocal = restLocal;
                target.valid = true;
            }
        }
    }

    void PublishReference(RE::Actor* actor, std::uint64_t auditSequence) noexcept
    {
        std::lock_guard lock(snapshotLock);
        Snapshot snapshot{};
        if (actor && actor->Get3D()) {
            snapshot.root.reset(actor->Get3D());
            snapshot.actor = actor->GetFormID();
            snapshot.sequence = auditSequence;
            snapshot.generation = ++generation;
            snapshot.stamp = Clock::now();
            snapshot.referencePose = true;
            snapshot.anchors = native.anchors;
            for (std::size_t index = 0U; index < names.size(); ++index) {
                auto* bone = snapshot.root->GetObjectByName(RE::BSFixedString(names[index]));
                if (!bone) continue;
                snapshot.targets[index].bone.reset(bone);
                snapshot.targets[index].world = bone->world;
                const auto& raw = native.targets[index];
                if (native.root.get() != snapshot.root.get() || native.actor != snapshot.actor ||
                    !raw.valid || raw.bone.get() != bone || !raw.anchor ||
                    !WithinRoot(raw.anchor.get(), snapshot.root.get())) continue;
                auto& target = snapshot.targets[index];
                target.authoredAnchor = raw.anchor->world;
                target.restLocal = raw.restLocal;
                target.referenceValid = true;
            }
        }
        published = std::move(snapshot);
        referenceAvailable.store(published.referencePose, std::memory_order_release);
    }

    void Clear() noexcept
    {
        referenceAvailable.store(false, std::memory_order_release);
        std::lock_guard renderGuard(renderLock);
        std::lock_guard lock(snapshotLock);
        published = {};
        native = {};
        histories = {};
        nextHistory = 0U;
        generation = 0U;
    }
}
