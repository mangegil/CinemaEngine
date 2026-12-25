#pragma once

#include "RE/Skyrim.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Cinema::Control
{
    enum class ActorFaceEditorTab : std::uint8_t
    {
        Expression = 0,
        Phoneme,
        CustomMorph
    };

    struct FaceEditorSnapshot final
    {
        bool editorOpen{};
        bool active{};
        ActorFaceEditorTab tab{ ActorFaceEditorTab::Expression };
        std::uint32_t page{};
        std::uint32_t pageCount{ 1 };
        std::uint32_t actorFormId{};
        std::int32_t selectedSlot{ -1 };
        std::int32_t valuePercent{};
        std::uint32_t slotCount{};
        std::array<std::string, 32> slotLabels{};
        std::array<std::int32_t, 32> slotValuesPercent{};
        std::array<bool, 32> slotOwned{};
        std::string actorLabel{ "None" };
        std::string channelLabel{ "None" };
        std::string status{ "IDLE" };
        std::uint64_t revision{};
    };

    // Face Editor keeps Bethesda's fixed animation channels separate from arbitrary
    // named TRI morphs. EXPRESSION remains the 17 Dialogue/Mood/Combat channels.
    // PHONEME remains the 16 phonemes plus the exposed Blink/Brow/Squint/Head
    // modifiers. CUSTOM MORPH is actor-specific and is discovered from compatible
    // custom TRI files attached to the actor's active HeadParts. Classification is
    // name-based: canonical Skyrim face morph names stay on the vanilla surfaces;
    // every other compatible TRI morph belongs to CUSTOM MORPH.
    //
    // Custom TRI compatibility is validated against the live HeadPart geometry's
    // vertex count before the morph is exposed. Duplicate names across head, brow,
    // eyes, lashes, mouth, etc. produce one UI slider whose delta is applied only to
    // the compatible live geometries that actually contain that named morph.
    class FaceEditorRuntime final
    {
    public:
        static FaceEditorRuntime& GetSingleton() noexcept;

        void SetEditorOpen(bool open) noexcept;
        void ToggleEditor() noexcept { SetEditorOpen(!editorOpen_); }
        [[nodiscard]] bool EditorOpen() const noexcept { return editorOpen_; }
        void SetTab(ActorFaceEditorTab tab) noexcept;
        void PagePrevious(std::uint32_t channels = 2U) noexcept;
        void PageNext(std::uint32_t channels = 2U) noexcept;
        [[nodiscard]] bool SelectSlot(std::size_t slot) noexcept;
        [[nodiscard]] bool SetValuePercent(std::int32_t percent) noexcept;
        void ResetAll() noexcept;

        void Tick(float dt) noexcept;
        void Release(bool providerTerminalHandoff = false) noexcept;

        [[nodiscard]] FaceEditorSnapshot Snapshot() const;

    private:
        enum class ChannelKind : std::uint8_t
        {
            Expression = 0,
            Phoneme,
            Modifier,
            CustomTri
        };

        struct ChannelId final
        {
            ChannelKind kind{ ChannelKind::Expression };
            std::uint32_t index{};
            bool valid{};
        };

        struct CustomTriTarget final
        {
            std::uint32_t headPartFormId{};
            std::string partName{};
            std::string triPath{};
            std::uint32_t vertexCount{};
        };

        struct CustomTriMorph final
        {
            std::string name{};
            std::vector<CustomTriTarget> targets{};
            float written{};
            bool owned{};
        };

        [[nodiscard]] RE::Actor* ResolveControlledActor() const noexcept;
        [[nodiscard]] RE::Actor* ResolveBoundActor() const noexcept;
        [[nodiscard]] bool BindActor(RE::Actor* actor) noexcept;
        void RefreshCustomTri(RE::Actor* actor, bool force = false) noexcept;
        [[nodiscard]] bool ApplySelected(RE::Actor* actor, float value) noexcept;
        [[nodiscard]] bool ApplyCustomTriDelta(RE::Actor* actor, std::uint32_t index, float delta) noexcept;
        void RestoreCustomTri(RE::Actor* actor) noexcept;
        void ReassertOwned(RE::Actor* actor) noexcept;
        [[nodiscard]] bool AcquireProviderFaceSuppression(RE::Actor* actor, RE::BSFaceGenAnimationData* face) noexcept;
        [[nodiscard]] bool EnforceProviderFaceSuppressionLocked(RE::BSFaceGenAnimationData* face, bool captureForeign) noexcept;
        void RestoreProviderFaceSuppressionLocked(RE::BSFaceGenAnimationData* face) noexcept;
        [[nodiscard]] bool ApplyVoiceLipSyncGate(RE::Actor* actor) noexcept;
        void ReleaseVoiceLipSyncGate(const char* reason) noexcept;
        void ReleaseBound(bool providerTerminalHandoff) noexcept;
        void ClearOwnership() noexcept;
        void Touch() noexcept;
        void Bump(std::string status);

        [[nodiscard]] std::uint32_t CurrentPage() const noexcept;
        [[nodiscard]] std::uint32_t CurrentPageCount() const noexcept;
        [[nodiscard]] std::int32_t& CurrentSelection() noexcept;
        [[nodiscard]] std::int32_t CurrentSelection() const noexcept;
        [[nodiscard]] ChannelId ChannelForGlobal(std::int32_t global) const noexcept;
        [[nodiscard]] ChannelId ChannelForSlot(std::size_t slot) const noexcept;
        [[nodiscard]] bool ChannelAvailable(RE::BSFaceGenAnimationData* face, ChannelId channel) const noexcept;
        [[nodiscard]] float ReadChannelValue(RE::BSFaceGenAnimationData* face, ChannelId channel) const noexcept;
        [[nodiscard]] bool AnyOwned() const noexcept;
        [[nodiscard]] bool AnyOwnedExpression() const noexcept;
        [[nodiscard]] bool AnyOwnedCustomTri() const noexcept;
        [[nodiscard]] std::int32_t SelectedValuePercent() const noexcept;

        [[nodiscard]] static std::string ActorLabel(RE::Actor* actor);
        [[nodiscard]] static const char* TabLabel(ActorFaceEditorTab tab) noexcept;
        [[nodiscard]] const char* ChannelLabel(ChannelId channel) const noexcept;
        [[nodiscard]] std::uint32_t TotalChannels(ActorFaceEditorTab tab) const noexcept;

        bool editorOpen_{};
        ActorFaceEditorTab tab_{ ActorFaceEditorTab::Expression };
        // Legacy name retained in snapshots/commands for ABI stability; values are
        // now channel scroll offsets, not discrete page numbers.
        std::array<std::uint32_t, 3> pageByTab_{};
        std::array<std::int32_t, 3> selectionByTab_{ -1, -1, -1 };

        RE::ActorHandle actorHandle_{};
        std::uint32_t actorFormId_{};
        std::string actorLabel_{ "None" };

        std::array<bool, 17> expressionOwned_{};
        std::array<float, 17> expressionOriginal_{};
        std::array<float, 17> expressionWritten_{};
        std::array<float, 17> expressionHandoff_{};
        std::array<bool, 17> expressionForeignObserved_{};

        std::array<bool, 16> phonemeOwned_{};
        std::array<float, 16> phonemeOriginal_{};
        std::array<float, 16> phonemeWritten_{};
        std::array<float, 16> phonemeHandoff_{};
        std::array<bool, 16> phonemeForeignObserved_{};

        std::array<bool, 17> modifierOwned_{};
        std::array<float, 17> modifierOriginal_{};
        std::array<float, 17> modifierWritten_{};
        std::array<float, 17> modifierHandoff_{};
        std::array<bool, 17> modifierForeignObserved_{};

        std::vector<CustomTriMorph> customTriMorphs_{};
        std::uint32_t customTriActorFormId_{};
        std::uintptr_t customTriFaceNode_{};
        std::uintptr_t customTriPendingFaceNode_{};
        std::uint32_t customTriSourceCount_{};
        bool customTriCatalogReady_{};

        bool expressionOverrideLease_{};
        bool expressionOverrideBaseline_{};
        bool expressionOverrideForeignObserved_{};

        // Provider/OStim face lease. The public OStim Thread API does not expose
        // facial-expression flags, so Cinema suppresses the provider's Expression
        // + Phoneme writes cooperatively at the FaceGen boundary while Face Editor
        // owns the current Muse. Modifier channels remain cooperative/per-touched.
        bool providerFaceSuppressionLease_{};
        bool providerSuppressionExprOverrideBaseline_{};
        bool providerSuppressionForeignSeen_{};
        std::array<bool, 17> providerExpressionAvailable_{};
        std::array<float, 17> providerExpressionHandoff_{};
        std::array<bool, 16> providerPhonemeAvailable_{};
        std::array<float, 16> providerPhonemeHandoff_{};

        // Skyrim voice .lip data remains alive and advances in unk120 (dialogue
        // phoneme source). While Face Editor is ON, Cinema controls only unk140
        // (the final rendered phoneme layer): automatic lip-sync is visually
        // suppressed and explicit Face Editor phonemes become final authority.
        // Closing Face Editor releases this final-output gate without rewinding
        // or restoring stale dialogue frames, so vanilla lip-sync resumes at the
        // current voice timeline position.
        bool voiceLipSyncGateActive_{};
        RE::ActorHandle voiceLipSyncActorHandle_{};
        std::uint32_t voiceLipSyncActorFormId_{};

        std::string status_{ "IDLE" };
        std::uint64_t revision_{};
    };
}
