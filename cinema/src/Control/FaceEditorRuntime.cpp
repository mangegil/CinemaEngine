#include "Control/FaceEditorRuntime.h"

#include "Focus/FocusResolver.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Cinema::Control
{
    namespace
    {
        constexpr float kOwnershipTolerance = 0.035F;
        constexpr std::uint32_t kExpressionCount = 17U;
        constexpr std::uint32_t kPhonemeCount = 16U;
        constexpr std::uint32_t kModifierCount = 17U;
        constexpr std::uint32_t kSlotsPerPage = 32U;  // visible slot window; offset scrolls beneath it

        constexpr std::array<const char*, kExpressionCount> kExpressionLabels{
            "Dialogue Anger", "Dialogue Fear", "Dialogue Happy", "Dialogue Sad",
            "Dialogue Surprise", "Dialogue Puzzled", "Dialogue Disgusted",
            "Mood Neutral", "Mood Anger", "Mood Fear", "Mood Happy", "Mood Sad",
            "Mood Surprise", "Mood Puzzled", "Mood Disgusted",
            "Combat Anger", "Combat Shout"
        };

        constexpr std::array<const char*, kPhonemeCount> kPhonemeLabels{
            "Aah", "BigAah", "BMP", "ChJSh", "DST", "Eee", "Eh", "FV",
            "I", "K", "N", "Oh", "OohQ", "R", "Th", "W"
        };

        constexpr std::array<const char*, kModifierCount> kModifierLabels{
            "BlinkLeft", "BlinkRight", "BrowDownLeft", "BrowDownRight",
            "BrowInLeft", "BrowInRight", "BrowUpLeft", "BrowUpRight",
            "LookDown", "LookLeft", "LookRight", "LookUp",
            "SquintLeft", "SquintRight", "HeadPitch", "HeadRoll", "HeadYaw"
        };

        // EYE ONLY owns modifier channels 8..11. Face Editor never exposes them.
        constexpr std::array<std::uint32_t, 13> kExposedModifierIndices{
            0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 12U, 13U, 14U, 15U, 16U
        };

        [[nodiscard]] bool Near(float lhs, float rhs, float epsilon = kOwnershipTolerance) noexcept
        {
            return std::isfinite(lhs) && std::isfinite(rhs) && std::fabs(lhs - rhs) <= epsilon;
        }

        [[nodiscard]] float ClampFace(float value) noexcept
        {
            if (!std::isfinite(value)) return 0.0F;
            return std::clamp(value, 0.0F, 1.0F);
        }

        [[nodiscard]] std::size_t TabIndex(ActorFaceEditorTab tab) noexcept
        {
            switch (tab) {
            case ActorFaceEditorTab::Expression: return 0U;
            case ActorFaceEditorTab::Phoneme: return 1U;
            case ActorFaceEditorTab::CustomMorph: return 2U;
            default: return 0U;
            }
        }

        // Final FaceGen animation application. We deliberately do NOT call the
        // animation Update function here: dialogue/.lip source state and its timer
        // must keep advancing exactly once through Skyrim/MfgFix.
        using FaceGenApplyMorphs_t = void(__fastcall*)(RE::BSFaceGenNiNode*, bool);
        REL::Relocation<FaceGenApplyMorphs_t> g_faceGenApplyMorphs{ RELOCATION_ID(26407, 26988) };

        // Extended/custom TRI morphs use the same live FaceGen surface RaceMenu
        // uses: add the selected FRTRI003 delta into the geometry's FOD base-morph
        // vertex buffer, then ask Skyrim to upload that geometry with
        // UpdateModelFace.  Do not route arbitrary _custom.tri names through
        // BSFaceGenModel::ApplyMorph: that engine path returned 0 for every Irshin
        // target even with the correct ApplyMorph RVA.
        //
        // SKSE64 v2.0.20 / Skyrim SE 1.5.97 GameData.cpp maps UpdateModelFace to
        // RVA 0x003DBDA0.  HF11A used the later-runtime 0x0043D080 address and the
        // first slider mutation CTD'd; keep this raw RVA locked to the existing
        // 1.5.97 runtime gate.
        using UpdateModelFace_t = std::uint32_t(__fastcall*)(RE::NiAVObject*);
        REL::Relocation<UpdateModelFace_t> g_updateModelFace{ REL::Offset(0x003DBDA0) };

        // CommonLibSSE-NG 3.7.0 does not expose BSFaceGenBaseMorphExtraData as a
        // concrete class, but SKSE64 v2.0.20 fixes its ABI fields at these offsets:
        // vertexData@0x18, modelVertexCount@0x20, vertexCount@0x24.
        struct FaceBaseMorphDataView final
        {
            RE::NiPoint3* vertexData{};
            std::uint32_t modelVertexCount{};
            std::uint32_t vertexCount{};
        };

        [[nodiscard]] FaceBaseMorphDataView ReadFaceBaseMorphData(RE::NiExtraData* extra) noexcept
        {
            FaceBaseMorphDataView out{};
            if (!extra) return out;
            const auto* raw = reinterpret_cast<const std::byte*>(extra);
            std::memcpy(&out.vertexData, raw + 0x18, sizeof(out.vertexData));
            std::memcpy(&out.modelVertexCount, raw + 0x20, sizeof(out.modelVertexCount));
            std::memcpy(&out.vertexCount, raw + 0x24, sizeof(out.vertexCount));
            return out;
        }

        struct TriVertexDelta final
        {
            std::int16_t x{};
            std::int16_t y{};
            std::int16_t z{};
        };
        static_assert(sizeof(TriVertexDelta) == 6);

        struct TriMorphMeta final
        {
            std::string name{};
            std::string key{};
            float multiplier{};
            std::uint32_t dataOffset{};
            std::shared_ptr<std::vector<TriVertexDelta>> deltas{};
        };

        struct TriCatalog final
        {
            std::uint32_t vertexCount{};
            std::vector<TriMorphMeta> morphs{};
            std::unordered_map<std::string, std::size_t> byKey{};
            bool valid{};
        };

        std::unordered_map<std::string, TriCatalog> g_triCatalogCache{};

        [[nodiscard]] std::string NormalizeMorphKey(std::string_view name)
        {
            std::string out;
            out.reserve(name.size());
            for (const unsigned char ch : name) {
                if (std::isalnum(ch)) out.push_back(static_cast<char>(std::tolower(ch)));
            }
            return out;
        }

        [[nodiscard]] std::string NormalizeTriPath(std::string_view modelPath)
        {
            std::string path(modelPath);
            std::replace(path.begin(), path.end(), '/', '\\');
            while (!path.empty() && path.front() == '\\') path.erase(path.begin());

            std::string lower = path;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            constexpr std::string_view prefix = "meshes\\";
            if (lower.rfind(prefix, 0) == 0) path.erase(0, prefix.size());
            return path;
        }

        [[nodiscard]] std::string ReplaceExtension(std::string_view rawPath, std::string_view suffix)
        {
            std::string path = NormalizeTriPath(rawPath);
            if (path.empty()) return {};
            const auto slash = path.find_last_of("\\/");
            const auto dot = path.find_last_of('.');
            if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) path.resize(dot);
            path.append(suffix);
            return path;
        }

        [[nodiscard]] std::string NormalTriSibling(std::string_view modelPath)
        {
            return ReplaceExtension(modelPath, ".tri");
        }

        [[nodiscard]] std::string CustomTriSibling(std::string_view modelPath)
        {
            auto path = NormalizeTriPath(modelPath);
            if (path.empty()) return {};
            auto lower = path;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (lower.size() >= 11U && lower.ends_with("_custom.tri")) return path;
            return ReplaceExtension(path, "_custom.tri");
        }

        [[nodiscard]] bool SkipBytes(RE::NiBinaryStream& file, std::uint64_t bytes)
        {
            while (bytes > 0) {
                const auto chunk = static_cast<std::int32_t>(std::min<std::uint64_t>(
                    bytes, static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())));
                file.seek(chunk);
                if (!file.good()) return false;
                bytes -= static_cast<std::uint64_t>(chunk);
            }
            return true;
        }

        [[nodiscard]] TriCatalog LoadTriCatalog(std::string_view rawPath)
        {
            TriCatalog out{};
            const auto triPath = NormalizeTriPath(rawPath);
            if (triPath.empty()) return out;

            RE::BSResourceNiBinaryStream file(std::string("Meshes\\") + triPath);
            if (!file.good()) return out;

            char header[8]{};
            if (!file.read(header, 8) || std::memcmp(header, "FRTRI003", 8) != 0) return out;

            std::uint32_t vertexCount = 0;
            if (!file.read(&vertexCount, 1) || vertexCount == 0 || vertexCount > 2'000'000U) return out;

            std::uint32_t polytris = 0, polyquads = 0, unk2 = 0, unk3 = 0;
            std::uint32_t uvverts = 0, flags = 0, numMorphs = 0, numMods = 0, modVerts = 0;
            std::uint32_t unk7 = 0, unk8 = 0, unk9 = 0, unk10 = 0;
            std::uint32_t* fields[]{ &polytris, &polyquads, &unk2, &unk3, &uvverts, &flags, &numMorphs,
                &numMods, &modVerts, &unk7, &unk8, &unk9, &unk10 };
            for (auto* field : fields) if (!file.read(field, 1)) return out;
            if (numMorphs > 8192U || polytris > 8'000'000U || uvverts > 2'000'000U) return out;

            const auto refVertexBytes = static_cast<std::uint64_t>(vertexCount) * 3ULL * sizeof(float);
            const auto triangleBytes = static_cast<std::uint64_t>(polytris) * 3ULL * sizeof(std::uint32_t);
            const auto uvBytes = static_cast<std::uint64_t>(uvverts) * 2ULL * sizeof(float);
            if (!SkipBytes(file, refVertexBytes) || !SkipBytes(file, triangleBytes) ||
                (uvverts > 0 && !SkipBytes(file, uvBytes)) || !SkipBytes(file, triangleBytes)) return out;

            out.vertexCount = vertexCount;
            out.morphs.reserve(numMorphs);
            const auto morphDeltaBytes = static_cast<std::uint64_t>(vertexCount) * 6ULL;
            for (std::uint32_t i = 0; i < numMorphs; ++i) {
                std::uint32_t length = 0;
                if (!file.read(&length, 1) || length == 0 || length > 1024U) return TriCatalog{};
                std::string name(length, '\0');
                if (!file.read(name.data(), length)) return TriCatalog{};
                while (!name.empty() && name.back() == '\0') name.pop_back();
                float multiplier = 0.0F;
                if (!file.read(&multiplier, 1) || !std::isfinite(multiplier)) return TriCatalog{};
                const auto dataOffset = file.tell();
                if (!SkipBytes(file, morphDeltaBytes)) return TriCatalog{};

                const auto key = NormalizeMorphKey(name);
                if (key.empty() || out.byKey.contains(key)) continue;
                const auto index = out.morphs.size();
                out.morphs.push_back({ std::move(name), key, multiplier, dataOffset, {} });
                out.byKey.emplace(out.morphs.back().key, index);
            }
            out.valid = true;
            return out;
        }

        [[nodiscard]] TriCatalog& GetTriCatalog(std::string_view rawPath)
        {
            const auto key = NormalizeTriPath(rawPath);
            auto [it, inserted] = g_triCatalogCache.try_emplace(key);
            if (inserted) it->second = LoadTriCatalog(key);
            return it->second;
        }

        [[nodiscard]] const TriMorphMeta* GetTriMorph(std::string_view rawPath, std::string_view morphKey)
        {
            auto& catalog = GetTriCatalog(rawPath);
            if (!catalog.valid) return nullptr;
            const auto it = catalog.byKey.find(std::string(morphKey));
            if (it == catalog.byKey.end()) return nullptr;
            auto& morph = catalog.morphs[it->second];
            if (!morph.deltas) {
                RE::BSResourceNiBinaryStream file(std::string("Meshes\\") + NormalizeTriPath(rawPath));
                if (!file.good() || morph.dataOffset > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max())) return nullptr;
                file.seek(static_cast<std::int32_t>(morph.dataOffset));
                if (!file.good()) return nullptr;
                auto data = std::make_shared<std::vector<TriVertexDelta>>(catalog.vertexCount);
                if (!file.read(data->data(), catalog.vertexCount)) return nullptr;
                morph.deltas = std::move(data);
            }
            return &morph;
        }

        [[nodiscard]] bool TriMorphHasEffect(std::string_view rawPath, std::string_view morphKey)
        {
            const auto* morph=GetTriMorph(rawPath,morphKey);
            if (!morph || !morph->deltas || std::fabs(morph->multiplier)<1.0e-12F) return false;
            return std::any_of(morph->deltas->begin(),morph->deltas->end(),[](const TriVertexDelta& d){
                return d.x!=0 || d.y!=0 || d.z!=0;
            });
        }

        [[nodiscard]] const std::unordered_set<std::string>& CanonicalVanillaMorphKeys()
        {
            static const auto keys = [] {
                constexpr std::array<std::string_view, 55> names{
                    "BlinkLeft", "BlinkRight", "SquintLeft", "SquintRight",
                    "BrowInLeft", "BrowInRight", "BrowUpLeft", "BrowUpRight", "BrowDownLeft", "BrowDownRight",
                    "LookUp", "LookDown", "LookLeft", "LookRight",
                    "DialogueAnger", "DialogueDisgusted", "DialogueFear", "DialogueHappy", "DialoguePuzzled", "DialogueSad", "DialogueSurprise",
                    "MoodNeutral", "MoodAnger", "MoodDisgusted", "MoodFear", "MoodHappy", "MoodPuzzled", "MoodSad", "MoodSurprise",
                    "CombatAnger", "CombatShout",
                    "Ah", "Aah", "BigAah", "BMP", "ChJSh", "DST", "Eee", "Eh", "FV", "I", "IY", "K", "L", "N",
                    "Oh", "OohQ", "R", "SH", "Th", "W", "ThroathFix", "HeadPitch", "HeadRoll", "HeadYaw"
                };
                std::unordered_set<std::string> out;
                for (const auto name : names) out.insert(NormalizeMorphKey(name));
                return out;
            }();
            return keys;
        }

        void AddUniquePath(std::vector<std::string>& paths, std::string path)
        {
            path = NormalizeTriPath(path);
            if (path.empty()) return;
            const auto key = [&] {
                auto k = path;
                std::transform(k.begin(), k.end(), k.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                return k;
            }();
            for (const auto& existing : paths) {
                auto e = existing;
                std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (e == key) return;
            }
            paths.push_back(std::move(path));
        }

        void CollectHeadPartRecursive(RE::BGSHeadPart* part, std::vector<RE::BGSHeadPart*>& out, std::unordered_set<std::uint32_t>& seen)
        {
            if (!part || !seen.insert(part->GetFormID()).second) return;
            out.push_back(part);
            for (auto* extra : part->extraParts) CollectHeadPartRecursive(extra, out, seen);
        }

        [[nodiscard]] std::vector<RE::BGSHeadPart*> CollectActiveHeadParts(RE::TESNPC* npc)
        {
            std::vector<RE::BGSHeadPart*> out;
            std::unordered_set<std::uint32_t> seen;
            if (!npc || !npc->headParts || npc->numHeadParts <= 0) return out;
            for (std::int32_t i = 0; i < static_cast<std::int32_t>(npc->numHeadParts); ++i) {
                CollectHeadPartRecursive(npc->headParts[i], out, seen);
            }
            return out;
        }

        [[nodiscard]] RE::BSTriShape* ResolveHeadPartGeometry(RE::BSFaceGenNiNode* faceNode, RE::BGSHeadPart* part)
        {
            if (!faceNode || !part || part->formEditorID.empty()) return nullptr;
            auto* object = faceNode->GetObjectByName(part->formEditorID);
            return object ? object->AsTriShape() : nullptr;
        }

        [[nodiscard]] std::uint32_t RuntimeVertexCount(RE::BSFaceGenNiNode* faceNode, RE::BGSHeadPart* part)
        {
            auto* shape = ResolveHeadPartGeometry(faceNode, part);
            return shape ? shape->GetTrishapeRuntimeData().vertexCount : 0U;
        }
    }

    FaceEditorRuntime& FaceEditorRuntime::GetSingleton() noexcept
    {
        static FaceEditorRuntime runtime;
        return runtime;
    }

    std::string FaceEditorRuntime::ActorLabel(RE::Actor* actor)
    {
        if (!actor) return "None";
        if (const auto* name = actor->GetDisplayFullName(); name && *name) return name;
        char buffer[32]{};
        std::snprintf(buffer, sizeof(buffer), "Actor %08X", actor->GetFormID());
        return buffer;
    }

    const char* FaceEditorRuntime::TabLabel(ActorFaceEditorTab tab) noexcept
    {
        switch (tab) {
        case ActorFaceEditorTab::Expression: return "EXPRESSION";
        case ActorFaceEditorTab::Phoneme: return "PHONEME";
        case ActorFaceEditorTab::CustomMorph: return "CUSTOM MORPH";
        default: return "EXPRESSION";
        }
    }

    const char* FaceEditorRuntime::ChannelLabel(ChannelId channel) const noexcept
    {
        if (!channel.valid) return "None";
        switch (channel.kind) {
        case ChannelKind::Expression:
            return channel.index < kExpressionLabels.size() ? kExpressionLabels[channel.index] : "None";
        case ChannelKind::Phoneme:
            return channel.index < kPhonemeLabels.size() ? kPhonemeLabels[channel.index] : "None";
        case ChannelKind::Modifier:
            return channel.index < kModifierLabels.size() ? kModifierLabels[channel.index] : "None";
        case ChannelKind::CustomTri:
            return channel.index < customTriMorphs_.size() ? customTriMorphs_[channel.index].name.c_str() : "None";
        default:
            return "None";
        }
    }

    std::uint32_t FaceEditorRuntime::TotalChannels(ActorFaceEditorTab tab) const noexcept
    {
        switch (tab) {
        case ActorFaceEditorTab::Expression: return kExpressionCount;
        case ActorFaceEditorTab::Phoneme: return kPhonemeCount + static_cast<std::uint32_t>(kExposedModifierIndices.size());
        case ActorFaceEditorTab::CustomMorph: return static_cast<std::uint32_t>(customTriMorphs_.size());
        default: return 0U;
        }
    }

    RE::Actor* FaceEditorRuntime::ResolveControlledActor() const noexcept
    {
        auto& focus = Cinema::Focus::FocusResolver::GetSingleton();
        if (auto* actor = focus.ControlledActor()) return actor;

        // HF5C-HF2: OCinema enters with camera focus = SceneGroup so the pair
        // remains framed. SceneGroup deliberately has no generic control actor,
        // but Face Editor is still allowed to bind one explicit participant.
        // This fallback does not mutate FocusResolver and therefore does not
        // collapse the provider camera from group-center to Player/NPC.
        if (focus.TargetKind() == Cinema::Focus::FocusTargetKind::SceneGroup) {
            return focus.PreferredSceneActor();
        }
        return nullptr;
    }

    RE::Actor* FaceEditorRuntime::ResolveBoundActor() const noexcept
    {
        if (!actorHandle_) return nullptr;
        auto actorPtr = actorHandle_.get();
        return actorPtr ? actorPtr.get() : nullptr;
    }

    void FaceEditorRuntime::Touch() noexcept
    {
        ++revision_;
    }

    void FaceEditorRuntime::Bump(std::string status)
    {
        status_ = std::move(status);
        Touch();
    }

    std::uint32_t FaceEditorRuntime::CurrentPage() const noexcept
    {
        const auto total = TotalChannels(tab_);
        const auto maxOffset = total > kSlotsPerPage ? total - kSlotsPerPage : 0U;
        return std::min(pageByTab_[TabIndex(tab_)], maxOffset);
    }

    std::uint32_t FaceEditorRuntime::CurrentPageCount() const noexcept
    {
        // Compatibility field: callers only need to know whether the list can
        // scroll. The old page count is replaced by the number of legal offsets.
        const auto total = TotalChannels(tab_);
        const auto maxOffset = total > kSlotsPerPage ? total - kSlotsPerPage : 0U;
        return maxOffset + 1U;
    }

    std::int32_t& FaceEditorRuntime::CurrentSelection() noexcept
    {
        return selectionByTab_[TabIndex(tab_)];
    }

    std::int32_t FaceEditorRuntime::CurrentSelection() const noexcept
    {
        return selectionByTab_[TabIndex(tab_)];
    }

    FaceEditorRuntime::ChannelId FaceEditorRuntime::ChannelForGlobal(std::int32_t global) const noexcept
    {
        if (global < 0) return {};
        const auto index = static_cast<std::uint32_t>(global);
        if (tab_ == ActorFaceEditorTab::Expression) {
            if (index >= kExpressionCount) return {};
            return { ChannelKind::Expression, index, true };
        }
        if (tab_ == ActorFaceEditorTab::CustomMorph) {
            if (index >= customTriMorphs_.size()) return {};
            return { ChannelKind::CustomTri, index, true };
        }

        if (index < kPhonemeCount) return { ChannelKind::Phoneme, index, true };
        const auto modifierSlot = index - kPhonemeCount;
        if (modifierSlot >= kExposedModifierIndices.size()) return {};
        return { ChannelKind::Modifier, kExposedModifierIndices[modifierSlot], true };
    }

    FaceEditorRuntime::ChannelId FaceEditorRuntime::ChannelForSlot(std::size_t slot) const noexcept
    {
        if (slot >= kSlotsPerPage) return {};
        const auto global = CurrentPage() + static_cast<std::uint32_t>(slot);
        if (global >= TotalChannels(tab_)) return {};
        return ChannelForGlobal(static_cast<std::int32_t>(global));
    }

    bool FaceEditorRuntime::ChannelAvailable(RE::BSFaceGenAnimationData* face, ChannelId channel) const noexcept
    {
        if (!channel.valid) return false;
        if (channel.kind == ChannelKind::CustomTri) {
            return customTriCatalogReady_ && channel.index < customTriMorphs_.size() && !customTriMorphs_[channel.index].targets.empty();
        }
        if (!face) return false;
        switch (channel.kind) {
        case ChannelKind::Expression:
            return face->expressionKeyFrame.values && face->expressionKeyFrame.count > channel.index;
        case ChannelKind::Phoneme:
            return face->phenomeKeyFrame.values && face->phenomeKeyFrame.count > channel.index;
        case ChannelKind::Modifier:
            return face->modifierKeyFrame.values && face->modifierKeyFrame.count > channel.index;
        default:
            return false;
        }
    }

    float FaceEditorRuntime::ReadChannelValue(RE::BSFaceGenAnimationData* face, ChannelId channel) const noexcept
    {
        if (!ChannelAvailable(face, channel)) return 0.0F;
        switch (channel.kind) {
        case ChannelKind::Expression: return ClampFace(face->expressionKeyFrame.values[channel.index]);
        case ChannelKind::Phoneme: return ClampFace(face->phenomeKeyFrame.values[channel.index]);
        case ChannelKind::Modifier: return ClampFace(face->modifierKeyFrame.values[channel.index]);
        case ChannelKind::CustomTri: return ClampFace(customTriMorphs_[channel.index].written);
        default: return 0.0F;
        }
    }

    bool FaceEditorRuntime::AnyOwnedExpression() const noexcept
    {
        return std::any_of(expressionOwned_.begin(), expressionOwned_.end(), [](bool owned) { return owned; });
    }

    bool FaceEditorRuntime::AnyOwnedCustomTri() const noexcept
    {
        return std::any_of(customTriMorphs_.begin(), customTriMorphs_.end(), [](const CustomTriMorph& morph) { return morph.owned; });
    }

    bool FaceEditorRuntime::AnyOwned() const noexcept
    {
        return AnyOwnedExpression() ||
            std::any_of(phonemeOwned_.begin(), phonemeOwned_.end(), [](bool owned) { return owned; }) ||
            std::any_of(modifierOwned_.begin(), modifierOwned_.end(), [](bool owned) { return owned; }) ||
            AnyOwnedCustomTri();
    }

    void FaceEditorRuntime::SetEditorOpen(bool open) noexcept
    {
        if (editorOpen_ == open) return;
        const bool before = editorOpen_;
        editorOpen_ = open;
        if (open) {
            // "Face Editor ON" owns the visible mouth immediately. The Skyrim
            // voice/.lip source is not stopped; only its final rendered phoneme
            // contribution is gated. Tick() keeps this authority current.
            if (auto* actor = ResolveControlledActor()) {
                RefreshCustomTri(actor);
                (void)ApplyVoiceLipSyncGate(actor);
            }
        } else {
            ReleaseVoiceLipSyncGate("EDITOR_OFF");
        }
        Bump(open ? "FACE EDITOR OPEN" : "FACE EDITOR CLOSED");
        spdlog::info(
            "M1_FACE_EDITOR uiIntent=EDITOR_OPEN_CHANGE before={} after={} tab={} selection={} page={} actorBound={:08X} catalogActor={:08X} catalogReady={} revision={}",
            before ? 1 : 0, editorOpen_ ? 1 : 0, TabLabel(tab_), CurrentSelection(), CurrentPage(),
            actorFormId_, customTriActorFormId_, customTriCatalogReady_ ? 1 : 0, revision_);
    }

    void FaceEditorRuntime::SetTab(ActorFaceEditorTab tab) noexcept
    {
        if (tab_ == tab) return;
        const auto beforeTab = tab_;
        const auto beforeSelection = CurrentSelection();
        tab_ = tab;
        const auto afterSelection = CurrentSelection();
        Bump(std::string("FACE TAB ") + TabLabel(tab));
        spdlog::info(
            "M1_FACE_EDITOR uiIntent=TAB_CHANGE from={} to={} selectionBefore={} selectionAfter={} page={} revision={}",
            TabLabel(beforeTab), TabLabel(tab_), beforeSelection, afterSelection, CurrentPage(), revision_);
    }

    void FaceEditorRuntime::PagePrevious(std::uint32_t channels) noexcept
    {
        auto& offset = pageByTab_[TabIndex(tab_)];
        channels = std::clamp<std::uint32_t>(channels, 1U, 12U);
        const auto current = CurrentPage();
        if (current == 0U) {
            offset = 0U;
            Bump(std::string(TabLabel(tab_)) + " LIST START");
            return;
        }
        offset = current > channels ? current - channels : 0U;
        Bump(std::string(TabLabel(tab_)) + " SCROLL UP");
    }

    void FaceEditorRuntime::PageNext(std::uint32_t channels) noexcept
    {
        auto& offset = pageByTab_[TabIndex(tab_)];
        const auto total = TotalChannels(tab_);
        const auto maxOffset = total > kSlotsPerPage ? total - kSlotsPerPage : 0U;
        channels = std::clamp<std::uint32_t>(channels, 1U, 12U);
        const auto current = CurrentPage();
        if (current >= maxOffset) {
            offset = maxOffset;
            Bump(std::string(TabLabel(tab_)) + " LIST END");
            return;
        }
        offset = std::min<std::uint32_t>(maxOffset, current + channels);
        Bump(std::string(TabLabel(tab_)) + " SCROLL DOWN");
    }

    bool FaceEditorRuntime::BindActor(RE::Actor* actor) noexcept
    {
        if (!actor || !actor->Get3D()) {
            Bump("ACTOR UNAVAILABLE");
            return false;
        }
        auto* face = actor->GetFaceGenAnimationData();
        if (!face) {
            Bump("FACEGEN UNAVAILABLE");
            return false;
        }

        const auto incomingActorId = actor->GetFormID();
        if (actorFormId_ == incomingActorId && actorHandle_) {
            RefreshCustomTri(actor);
            return true;
        }

        const auto selectionBefore = CurrentSelection();
        const auto pageBefore = CurrentPage();
        const auto boundBefore = actorFormId_;
        const auto catalogActorBefore = customTriActorFormId_;
        const bool catalogReadyBefore = customTriCatalogReady_;
        if (actorHandle_) ReleaseBound(false);

        // Custom TRI discovery can legitimately happen before the actor handle is
        // formally bound (for example while the Face Editor UI is populating).
        // Re-forcing discovery on that first bind clears the Custom tab selection,
        // so the first slider grab makes the yellow button turn off. Reuse the
        // already-valid same-actor catalog instead; only a genuinely new actor
        // should take the force-discovery/reset path.
        const bool reusePreboundCustomCatalog =
            customTriCatalogReady_ && customTriActorFormId_ == incomingActorId;
        const bool forceDiscovery = !reusePreboundCustomCatalog;

        spdlog::info(
            "M1_FACE_EDITOR bind=BEGIN incoming={:08X} boundBefore={:08X} catalogActorBefore={:08X} catalogReadyBefore={} tab={} selectionBefore={} pageBefore={} forceDiscovery={}",
            incomingActorId, boundBefore, catalogActorBefore, catalogReadyBefore ? 1 : 0,
            TabLabel(tab_), selectionBefore, pageBefore, forceDiscovery ? 1 : 0);

        actorHandle_ = actor->GetHandle();
        actorFormId_ = incomingActorId;
        actorLabel_ = ActorLabel(actor);
        RefreshCustomTri(actor, forceDiscovery);
        Touch();
        spdlog::info(
            "M1_FACE_EDITOR bind=END actor={:08X} name='{}' customCatalog={} selectionBefore={} selectionAfter={} pageBefore={} pageAfter={} catalogReady={} revision={}",
            actorFormId_, actorLabel_,
            reusePreboundCustomCatalog ? "REUSED" : "DISCOVERED",
            selectionBefore, CurrentSelection(), pageBefore, CurrentPage(),
            customTriCatalogReady_ ? 1 : 0, revision_);
        return true;
    }

    void FaceEditorRuntime::RefreshCustomTri(RE::Actor* actor, bool force) noexcept
    {
        if (!actor) return;
        auto* npc = actor->GetActorBase();
        auto* faceNode = actor->GetFaceNodeSkinned();
        if (!npc || !faceNode) return;

        const auto actorId = actor->GetFormID();
        const auto nodeAddress = reinterpret_cast<std::uintptr_t>(faceNode);
        const auto catalogActorBefore = customTriActorFormId_;
        const auto customSelectionBefore =
            selectionByTab_[TabIndex(ActorFaceEditorTab::CustomMorph)];
        const auto customPageBefore =
            pageByTab_[TabIndex(ActorFaceEditorTab::CustomMorph)];

        // HF11D: the TRI catalog belongs to the actor/head-part set, NOT to one
        // transient BSFaceGenNiNode instance. Skyrim can replace the face node while
        // Cinema is open. Re-entering discovery on that edge was the HF11C CTD: the
        // second catalog walk began while the new node was still being assembled.
        // Keep the already-proven catalog for the same actor. A replacement node is
        // observed twice before becoming the live application target; owned values
        // are then restored once without re-running TRI discovery.
        if (!force && customTriCatalogReady_ && customTriActorFormId_ == actorId) {
            if (nodeAddress == customTriFaceNode_) {
                customTriPendingFaceNode_ = 0;
                return;
            }
            if (customTriPendingFaceNode_ != nodeAddress) {
                customTriPendingFaceNode_ = nodeAddress;
                spdlog::debug(
                    "M1_FACE_EDITOR tri=FACE_NODE_WAIT actor={:08X} node={:p} reason=REBUILD_STABILITY_GATE",
                    actorId, static_cast<void*>(faceNode));
                return;
            }

            customTriFaceNode_ = nodeAddress;
            customTriPendingFaceNode_ = 0;
            std::uint32_t reapplied = 0U;
            if (AnyOwnedCustomTri()) {
                for (std::uint32_t i = 0; i < customTriMorphs_.size(); ++i) {
                    const auto& morph = customTriMorphs_[i];
                    if (!morph.owned || std::fabs(morph.written) < 0.00001F) continue;
                    if (ApplyCustomTriDelta(actor, i, morph.written)) ++reapplied;
                }
            }
            spdlog::info(
                "M1_FACE_EDITOR tri=FACE_NODE_STABLE actor={:08X} node={:p} reapplied={} catalogReused=1",
                actorId, static_cast<void*>(faceNode), reapplied);
            return;
        }

        // Preserve Cinema-owned slider values only for an explicit same-actor force
        // refresh. Ordinary face-node rebuilds never come through this discovery path.
        std::unordered_map<std::string, std::pair<float, bool>> preserved;
        if (customTriActorFormId_ == actorId) {
            for (const auto& morph : customTriMorphs_) {
                if (morph.owned) preserved.emplace(NormalizeMorphKey(morph.name), std::make_pair(morph.written, true));
            }
        }

        customTriMorphs_.clear();
        customTriActorFormId_ = actorId;
        customTriFaceNode_ = nodeAddress;
        customTriSourceCount_ = 0;
        customTriCatalogReady_ = false;
        pageByTab_[TabIndex(ActorFaceEditorTab::CustomMorph)] = 0U;
        selectionByTab_[TabIndex(ActorFaceEditorTab::CustomMorph)] = -1;

        const bool actorChanged =
            catalogActorBefore != 0 && catalogActorBefore != actorId;
        if (customSelectionBefore >= 0 && !actorChanged) {
            spdlog::warn(
                "M1_FACE_EDITOR uiState=SELECTION_RESET_UNEXPECTED tab=CUSTOM_MORPH actor={:08X} catalogActorBefore={:08X} selectionBefore={} selectionAfter=-1 pageBefore={} pageAfter=0 force={} reason={}",
                actorId, catalogActorBefore, customSelectionBefore, customPageBefore,
                force ? 1 : 0,
                catalogActorBefore == 0 ? "INITIAL_DISCOVERY_AFTER_USER_SELECTION" : "FORCED_SAME_ACTOR_DISCOVERY");
        } else {
            spdlog::info(
                "M1_FACE_EDITOR uiState=CATALOG_RESET tab=CUSTOM_MORPH actor={:08X} catalogActorBefore={:08X} selectionBefore={} selectionAfter=-1 pageBefore={} pageAfter=0 force={} reason={}",
                actorId, catalogActorBefore, customSelectionBefore, customPageBefore,
                force ? 1 : 0,
                actorChanged ? "ACTOR_CHANGED" : "CATALOG_INITIALIZE");
        }

        const auto parts = CollectActiveHeadParts(npc);
        const auto& canonicalVanilla = CanonicalVanillaMorphKeys();
        std::unordered_map<std::string, std::size_t> morphIndex;

        for (auto* part : parts) {
            if (!part || part->formEditorID.empty()) continue;
            const auto runtimeVertices = RuntimeVertexCount(faceNode, part);
            if (runtimeVertices == 0U) continue;

            std::vector<std::string> baseCandidates;
            const char* defaultTri = part->morphs[RE::BGSHeadPart::MorphIndices::kDefaultMorph].model.c_str();
            const char* nifModel = part->model.c_str();
            AddUniquePath(baseCandidates, defaultTri ? defaultTri : "");
            AddUniquePath(baseCandidates, NormalTriSibling(nifModel ? nifModel : ""));

            // The normal TRI is used only to prove the expected HeadPart pairing.
            // Classification itself is name-based: if the selected _custom.tri morph
            // is not one of Skyrim's canonical vanilla face morphs, it belongs in
            // CUSTOM MORPH even when a race author also copied it into a base TRI.
            std::string matchedBase;
            for (const auto& path : baseCandidates) {
                auto& baseCatalog = GetTriCatalog(path);
                if (!baseCatalog.valid || baseCatalog.vertexCount != runtimeVertices) continue;
                matchedBase = path;
                break;
            }

            std::vector<std::string> customCandidates;
            AddUniquePath(customCandidates, CustomTriSibling(nifModel ? nifModel : ""));
            AddUniquePath(customCandidates, CustomTriSibling(defaultTri ? defaultTri : ""));
            for (const auto index : { RE::BGSHeadPart::MorphIndices::kRaceMorph, RE::BGSHeadPart::MorphIndices::kDefaultMorph, RE::BGSHeadPart::MorphIndices::kChargenMorph }) {
                const char* path = part->morphs[index].model.c_str();
                if (!path) continue;
                auto normalized = NormalizeTriPath(path);
                auto lower = normalized;
                std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (lower.ends_with("_custom.tri")) AddUniquePath(customCandidates, normalized);
            }

            std::string matchedCustom;
            TriCatalog* customCatalog = nullptr;
            for (const auto& path : customCandidates) {
                auto& candidate = GetTriCatalog(path);
                if (!candidate.valid || candidate.vertexCount != runtimeVertices) continue;
                matchedCustom = path;
                customCatalog = std::addressof(candidate);
                break;
            }
            if (!customCatalog) continue;

            std::uint32_t addedForPart = 0;
            for (const auto& triMorph : customCatalog->morphs) {
                if (canonicalVanilla.contains(triMorph.key)) continue;
                if (!TriMorphHasEffect(matchedCustom, triMorph.key)) {
                    spdlog::info("M1_FACE_EDITOR tri=CUSTOM_SKIP part='{}' morph='{}' reason=ZERO_EFFECT",
                        part->formEditorID.c_str(), triMorph.name);
                    continue;
                }

                auto [it, inserted] = morphIndex.try_emplace(triMorph.key, customTriMorphs_.size());
                if (inserted) {
                    customTriMorphs_.push_back({ triMorph.name, {}, 0.0F, false });
                }
                auto& dst = customTriMorphs_[it->second];
                const bool duplicateTarget = std::any_of(dst.targets.begin(), dst.targets.end(), [&](const CustomTriTarget& target) {
                    return target.partName == part->formEditorID.c_str() && target.triPath == matchedCustom;
                });
                if (!duplicateTarget) {
                    dst.targets.push_back({ part->GetFormID(), std::string(part->formEditorID.c_str()), matchedCustom, runtimeVertices });
                    ++addedForPart;
                }
            }

            if (addedForPart > 0U) {
                ++customTriSourceCount_;
                spdlog::info(
                    "M1_FACE_EDITOR tri=CUSTOM_SOURCE actor={:08X} headPart={:08X} part='{}' vertices={} base='{}' custom='{}' customLinks={}",
                    static_cast<std::uint32_t>(actorId), static_cast<std::uint32_t>(part->GetFormID()), part->formEditorID.c_str(),
                    static_cast<std::uint32_t>(runtimeVertices), matchedBase, matchedCustom, static_cast<std::uint32_t>(addedForPart));
            }
        }

        std::sort(customTriMorphs_.begin(), customTriMorphs_.end(), [](const CustomTriMorph& lhs, const CustomTriMorph& rhs) {
            return lhs.name < rhs.name;
        });

        for (auto& morph : customTriMorphs_) {
            const auto it = preserved.find(NormalizeMorphKey(morph.name));
            if (it != preserved.end() && it->second.second) {
                morph.written = ClampFace(it->second.first);
                morph.owned = true;
            }
        }

        customTriCatalogReady_ = true;
        const auto pages = std::max(1U, (static_cast<std::uint32_t>(customTriMorphs_.size()) + kSlotsPerPage - 1U) / kSlotsPerPage);
        spdlog::info(
            "M1_FACE_EDITOR tri=DISCOVERED actor={:08X} activeHeadParts={} compatibleSources={} customMorphs={} pages={} policy=LIVE_VERTEX_MATCH+VANILLA_NAME_FILTER",
            actorId, parts.size(), customTriSourceCount_, customTriMorphs_.size(), pages);

        // Initial/explicit catalog discovery never reapplies geometry. A node rebuild
        // is handled by ReassertOwned only after the replacement node survives two
        // consecutive ticks, so discovery cannot race head construction.
        customTriPendingFaceNode_ = 0;
        Touch();
    }

    bool FaceEditorRuntime::AcquireProviderFaceSuppression(RE::Actor* actor, RE::BSFaceGenAnimationData* face) noexcept
    {
        if (providerFaceSuppressionLease_) return true;
        if (!actor || !face) return false;
        if (!Cinema::Focus::FocusResolver::GetSingleton().IsSceneActor(actor)) return false;

        {
            RE::BSSpinLockGuard guard(face->lock);
            providerFaceSuppressionLease_ = true;
            providerSuppressionExprOverrideBaseline_ = face->exprOverride;
            providerSuppressionForeignSeen_ = false;

            providerExpressionAvailable_.fill(false);
            providerExpressionHandoff_.fill(0.0F);
            if (face->expressionKeyFrame.values) {
                const auto count = std::min<std::uint32_t>(kExpressionCount, face->expressionKeyFrame.count);
                for (std::uint32_t i = 0; i < count; ++i) {
                    providerExpressionAvailable_[i] = true;
                    providerExpressionHandoff_[i] = ClampFace(face->expressionKeyFrame.values[i]);
                }
            }

            providerPhonemeAvailable_.fill(false);
            providerPhonemeHandoff_.fill(0.0F);
            if (face->phenomeKeyFrame.values) {
                const auto count = std::min<std::uint32_t>(kPhonemeCount, face->phenomeKeyFrame.count);
                for (std::uint32_t i = 0; i < count; ++i) {
                    providerPhonemeAvailable_[i] = true;
                    providerPhonemeHandoff_[i] = ClampFace(face->phenomeKeyFrame.values[i]);
                }
            }

            // Acquisition establishes a neutral provider face immediately. Cinema
            // then overlays only the Face Editor channels the user explicitly owns.
            (void)EnforceProviderFaceSuppressionLocked(face, false);
        }

        spdlog::info(
            "M1_FACE_EDITOR providerFaceLease=ACQUIRED actor={:08X} suppress=EXPRESSION+PHONEME restore=LATEST_PROVIDER_ON_RESET",
            actor->GetFormID());
        Touch();
        return true;
    }

    bool FaceEditorRuntime::EnforceProviderFaceSuppressionLocked(RE::BSFaceGenAnimationData* face, bool captureForeign) noexcept
    {
        if (!providerFaceSuppressionLease_ || !face) return false;

        bool observedForeign = false;
        face->exprOverride = true;

        if (face->expressionKeyFrame.values) {
            const auto count = std::min<std::uint32_t>(kExpressionCount, face->expressionKeyFrame.count);
            for (std::uint32_t i = 0; i < count; ++i) {
                const float desired = expressionOwned_[i] ? expressionWritten_[i] : 0.0F;
                const float current = ClampFace(face->expressionKeyFrame.values[i]);
                if (captureForeign && !Near(current, desired)) {
                    providerExpressionHandoff_[i] = current;
                    providerExpressionAvailable_[i] = true;
                    observedForeign = true;
                }
                face->expressionKeyFrame.SetValue(i, desired);
            }
        }

        if (face->phenomeKeyFrame.values) {
            const auto count = std::min<std::uint32_t>(kPhonemeCount, face->phenomeKeyFrame.count);
            for (std::uint32_t i = 0; i < count; ++i) {
                const float desired = phonemeOwned_[i] ? phonemeWritten_[i] : 0.0F;
                const float current = ClampFace(face->phenomeKeyFrame.values[i]);
                if (captureForeign && !Near(current, desired)) {
                    providerPhonemeHandoff_[i] = current;
                    providerPhonemeAvailable_[i] = true;
                    observedForeign = true;
                }
                face->phenomeKeyFrame.SetValue(i, desired);
            }
        }

        return observedForeign;
    }

    void FaceEditorRuntime::RestoreProviderFaceSuppressionLocked(RE::BSFaceGenAnimationData* face) noexcept
    {
        if (!providerFaceSuppressionLease_ || !face) return;

        if (face->expressionKeyFrame.values) {
            const auto count = std::min<std::uint32_t>(kExpressionCount, face->expressionKeyFrame.count);
            for (std::uint32_t i = 0; i < count; ++i) {
                if (providerExpressionAvailable_[i]) {
                    face->expressionKeyFrame.SetValue(i, providerExpressionHandoff_[i]);
                }
            }
        }
        if (face->phenomeKeyFrame.values) {
            const auto count = std::min<std::uint32_t>(kPhonemeCount, face->phenomeKeyFrame.count);
            for (std::uint32_t i = 0; i < count; ++i) {
                if (providerPhonemeAvailable_[i]) {
                    face->phenomeKeyFrame.SetValue(i, providerPhonemeHandoff_[i]);
                }
            }
        }
        face->exprOverride = providerSuppressionExprOverrideBaseline_;
    }

    bool FaceEditorRuntime::ApplyVoiceLipSyncGate(RE::Actor* actor) noexcept
    {
        if (!editorOpen_ || !actor || !actor->Get3D()) return false;
        auto* face = actor->GetFaceGenAnimationData();
        auto* faceNode = actor->GetFaceNodeSkinned();
        if (!face || !faceNode || !face->unk140.values) return false;

        const auto actorFormId = actor->GetFormID();
        if (!voiceLipSyncGateActive_ || voiceLipSyncActorFormId_ != actorFormId) {
            if (voiceLipSyncGateActive_) {
                ReleaseVoiceLipSyncGate("MUSE_CHANGED");
            }
            voiceLipSyncGateActive_ = true;
            voiceLipSyncActorHandle_ = actor->GetHandle();
            voiceLipSyncActorFormId_ = actorFormId;
            spdlog::info(
                "M1_FACE_EDITOR voiceLipSync=CONTROLLED actor={:08X} automatic=SUPPRESSED sourceClock=RUNNING finalAuthority=FACE_EDITOR while=EDITOR_ON",
                actorFormId);
            Touch();
        }

        // MfgFix reverse-engineering maps CommonLib unk120 to Skyrim's dialogue
        // phoneme source and unk140 to the final rendered phoneme values. Leave
        // unk120/dialogueData untouched so voice timing keeps advancing. Replace
        // only unk140 after the normal game update: owned manual phonemes win;
        // every other automatic mouth channel is neutral while Face Editor is ON.
        {
            RE::BSSpinLockGuard guard(face->lock);
            const auto count = face->unk140.count;
            for (std::uint32_t i = 0; i < count; ++i) {
                float desired = 0.0F;
                if (i < kPhonemeCount) {
                    if (actorFormId_ == actorFormId && phonemeOwned_[i]) {
                        // Explicit Face Editor phoneme always wins.
                        desired = phonemeWritten_[i];
                    } else if (!providerFaceSuppressionLease_ && face->phenomeKeyFrame.values && face->phenomeKeyFrame.count > i) {
                        // Preserve the manual/user phoneme layer when no OStim
                        // suppression lease is active. This lets RESET hand
                        // provider/manual phonemes back while still excluding
                        // Skyrim's automatic dialogue/.lip source (unk120).
                        desired = face->phenomeKeyFrame.values[i];
                    }
                }
                face->unk140.SetValue(i, ClampFace(desired));
            }
        }

        // Push only the already-composed final FaceGen values to the skinned face.
        // No animation Update call here, therefore no second lip-sync clock tick.
        g_faceGenApplyMorphs(faceNode, true);
        return true;
    }

    void FaceEditorRuntime::ReleaseVoiceLipSyncGate(const char* reason) noexcept
    {
        if (!voiceLipSyncGateActive_) return;
        const auto formId = voiceLipSyncActorFormId_;
        voiceLipSyncGateActive_ = false;
        voiceLipSyncActorHandle_.reset();
        voiceLipSyncActorFormId_ = 0;
        spdlog::info(
            "M1_FACE_EDITOR voiceLipSync=RELEASED actor={:08X} resume=AUTO_CURRENT_TIMELINE sourceClock=CONTINUOUS reason={}",
            formId, reason ? reason : "UNKNOWN");
        Touch();
    }

    bool FaceEditorRuntime::ApplyCustomTriDelta(RE::Actor* actor, std::uint32_t index, float delta) noexcept
    {
        if (!actor || index >= customTriMorphs_.size() || !customTriCatalogReady_) return false;
        if (!std::isfinite(delta) || std::fabs(delta) < 0.00001F) return true;

        auto* faceNode = actor->GetFaceNodeSkinned();
        if (!faceNode) return false;
        const auto nodeAddress = reinterpret_cast<std::uintptr_t>(faceNode);
        if (nodeAddress != customTriFaceNode_ || customTriPendingFaceNode_ != 0U) {
            spdlog::info(
                "M1_FACE_EDITOR tri=FOD_APPLY_DEFER actor={:08X} node={:p} stable={:p} pending=0x{:X} reason=FACE_NODE_NOT_STABLE",
                actor->GetFormID(), static_cast<void*>(faceNode), reinterpret_cast<void*>(customTriFaceNode_),
                customTriPendingFaceNode_);
            return false;
        }

        auto& morph = customTriMorphs_[index];
        const auto morphKey = NormalizeMorphKey(morph.name);
        const RE::BSFixedString fodKey("FOD");
        std::uint32_t appliedTargets = 0U;

        spdlog::info(
            "M1_FACE_EDITOR tri=FOD_APPLY_REQUEST actor={:08X} morph='{}' delta={:.4f} targets={} node={:p}",
            actor->GetFormID(), morph.name, delta, morph.targets.size(), static_cast<void*>(faceNode));

        for (const auto& target : morph.targets) {
            const RE::BSFixedString partName(target.partName);
            auto* object = faceNode->GetObjectByName(partName);
            auto* shape = object ? object->AsTriShape() : nullptr;
            if (!shape) {
                spdlog::debug(
                    "M1_FACE_EDITOR tri=FOD_APPLY_SKIP actor={:08X} part='{}' morph='{}' reason=NO_LIVE_SHAPE",
                    actor->GetFormID(), target.partName, morph.name);
                continue;
            }

            const auto runtimeVertices = static_cast<std::uint32_t>(shape->GetTrishapeRuntimeData().vertexCount);
            if (runtimeVertices != target.vertexCount) {
                spdlog::debug(
                    "M1_FACE_EDITOR tri=FOD_APPLY_SKIP actor={:08X} part='{}' morph='{}' reason=LIVE_VERTEX_MISMATCH live={} tri={}",
                    actor->GetFormID(), target.partName, morph.name, runtimeVertices, target.vertexCount);
                continue;
            }

            auto* extraRaw = shape->GetExtraData(fodKey);
            const auto baseMorph = ReadFaceBaseMorphData(extraRaw);
            if (!baseMorph.vertexData || baseMorph.vertexCount != target.vertexCount ||
                (baseMorph.modelVertexCount != 0U && baseMorph.modelVertexCount != target.vertexCount)) {
                spdlog::debug(
                    "M1_FACE_EDITOR tri=FOD_APPLY_SKIP actor={:08X} part='{}' morph='{}' reason=FOD_VERTEX_MISMATCH ptr={:p} model={} fod={} tri={}",
                    actor->GetFormID(), target.partName, morph.name, static_cast<void*>(baseMorph.vertexData),
                    baseMorph.modelVertexCount, baseMorph.vertexCount, target.vertexCount);
                continue;
            }

            const auto* triMorph = GetTriMorph(target.triPath, morphKey);
            if (!triMorph || !triMorph->deltas || triMorph->deltas->size() != target.vertexCount) {
                spdlog::debug(
                    "M1_FACE_EDITOR tri=FOD_APPLY_SKIP actor={:08X} part='{}' morph='{}' reason=TRI_DELTA_UNAVAILABLE",
                    actor->GetFormID(), target.partName, morph.name);
                continue;
            }

            if (std::fabs(triMorph->multiplier) < 1.0e-12F ||
                !std::any_of(triMorph->deltas->begin(), triMorph->deltas->end(), [](const TriVertexDelta& d) {
                    return d.x != 0 || d.y != 0 || d.z != 0;
                })) {
                spdlog::info("M1_FACE_EDITOR tri=FOD_APPLY_SKIP actor={:08X} part='{}' morph='{}' reason=ZERO_EFFECT",
                    actor->GetFormID(), target.partName, morph.name);
                continue;
            }

            const double scale = static_cast<double>(triMorph->multiplier) * static_cast<double>(delta);
            double maxAbsApplied = 0.0;
            for (std::uint32_t v = 0; v < target.vertexCount; ++v) {
                const auto& src = (*triMorph->deltas)[v];
                const double dx = static_cast<double>(src.x) * scale;
                const double dy = static_cast<double>(src.y) * scale;
                const double dz = static_cast<double>(src.z) * scale;
                auto& dst = baseMorph.vertexData[v];
                dst.x += static_cast<float>(dx);
                dst.y += static_cast<float>(dy);
                dst.z += static_cast<float>(dz);
                maxAbsApplied = std::max(maxAbsApplied, std::max({ std::fabs(dx), std::fabs(dy), std::fabs(dz) }));
            }

            spdlog::debug(
                "M1_FACE_EDITOR tri=FOD_APPLY_BEGIN actor={:08X} part='{}' morph='{}' delta={:.4f} multiplier={:.9f} vertices={} maxAbs={:.6f} custom='{}'",
                actor->GetFormID(), target.partName, morph.name, delta, triMorph->multiplier,
                target.vertexCount, maxAbsApplied, target.triPath);

            // RaceMenu's extended TRI path updates FOD first and then calls
            // UpdateModelFace on this geometry.  The RVA here is the v2.0.20 /
            // Skyrim 1.5.97 value (0x003DBDA0), not the later-runtime address
            // that caused HF11A to CTD.
            const auto refreshResult = g_updateModelFace(shape);
            ++appliedTargets;

            spdlog::debug(
                "M1_FACE_EDITOR tri=FOD_APPLY_END actor={:08X} part='{}' morph='{}' refresh={} maxAbs={:.6f}",
                actor->GetFormID(), target.partName, morph.name, refreshResult, maxAbsApplied);
        }

        if (appliedTargets == 0U) return false;
        customTriFaceNode_ = reinterpret_cast<std::uintptr_t>(faceNode);
        customTriPendingFaceNode_ = 0;
        spdlog::info(
            "M1_FACE_EDITOR tri=FOD_APPLY_SUCCESS actor={:08X} morph='{}' appliedTargets={} delta={:.4f}",
            actor->GetFormID(), morph.name, appliedTargets, delta);
        return true;
    }

    void FaceEditorRuntime::RestoreCustomTri(RE::Actor* actor) noexcept
    {
        if (!AnyOwnedCustomTri()) return;
        std::uint32_t restored = 0U;
        if (actor && actor->GetFaceNodeSkinned()) {
            for (std::uint32_t i = 0; i < customTriMorphs_.size(); ++i) {
                auto& morph = customTriMorphs_[i];
                if (!morph.owned) continue;
                if (std::fabs(morph.written) > 0.00001F && ApplyCustomTriDelta(actor, i, -morph.written)) ++restored;
                morph.written = 0.0F;
                morph.owned = false;
            }
        } else {
            for (auto& morph : customTriMorphs_) {
                morph.written = 0.0F;
                morph.owned = false;
            }
        }
        if (actor) {
            spdlog::info(
                "M1_FACE_EDITOR tri=RESTORED actor={:08X} customChannels={} policy=INVERSE_DELTA",
                actor->GetFormID(), restored);
        }
    }

    bool FaceEditorRuntime::ApplySelected(RE::Actor* actor, float value) noexcept
    {
        const auto selected = ChannelForGlobal(CurrentSelection());
        if (!selected.valid) {
            Bump("SELECT FACE CHANNEL");
            return false;
        }
        if (!BindActor(actor)) return false;

        auto* face = actor->GetFaceGenAnimationData();
        if (!ChannelAvailable(face, selected)) {
            Bump("FACEGEN CHANNEL UNAVAILABLE");
            return false;
        }

        const float desired = ClampFace(value);

        // Custom TRI is a geometry/FOD additive layer and does not require the
        // provider Expression/Phoneme suppression lease. Acquiring that lease
        // on the first Custom slider write caused an unrelated FaceGen authority
        // transition exactly when the user grabbed the knob.
        if (selected.kind == ChannelKind::CustomTri) {
            const auto i = selected.index;
            if (i >= customTriMorphs_.size()) {
                Bump("CUSTOM TRI CHANNEL UNAVAILABLE");
                return false;
            }
            auto& morph = customTriMorphs_[i];

            // RaceMenu-style Custom TRI writes must survive the regular FaceGen
            // expression pass. Previously this stability lease was obtained only
            // after touching a vanilla Expression slider, which is why the manual
            // workaround "Vanilla first -> Custom" worked. Acquire the same
            // exprOverride condition on first direct Custom use without changing
            // any vanilla expression value.
            if (!providerFaceSuppressionLease_ && !expressionOverrideLease_) {
                RE::BSSpinLockGuard guard(face->lock);
                expressionOverrideLease_ = true;
                expressionOverrideBaseline_ = face->exprOverride;
                expressionOverrideForeignObserved_ = false;
                face->exprOverride = true;
                spdlog::info(
                    "M1_FACE_EDITOR customFaceGenLease=ACQUIRED actor={:08X} exprOverrideBaseline={} desired=1 vanillaValueMutation=0",
                    actor->GetFormID(), expressionOverrideBaseline_ ? 1 : 0);
            }

            const float previous = morph.owned ? ClampFace(morph.written) : 0.0F;
            const float delta = desired - previous;
            if (!ApplyCustomTriDelta(actor, i, delta)) {
                Bump("CUSTOM TRI APPLY FAILED");
                return false;
            }
            morph.owned = true;
            morph.written = desired;
            spdlog::info(
                "M1_FACE_EDITOR apply actor={:08X} tab={} channel='{}' kind=CUSTOM_TRI index={} value={} delta={:.4f} targets={} mix=ADD",
                actor->GetFormID(), TabLabel(tab_), ChannelLabel(selected), selected.index,
                static_cast<int>(std::lround(desired * 100.0F)), delta, morph.targets.size());
            Bump(std::string("SET TRI ") + ChannelLabel(selected));
            spdlog::debug(
                "M1_FACE_EDITOR customAuthority=FOD_FINAL actor={:08X} channel='{}' providerLease={} sliderValue={} independent=1",
                actor->GetFormID(), ChannelLabel(selected), providerFaceSuppressionLease_ ? 1 : 0,
                static_cast<int>(std::lround(desired * 100.0F)));
            return true;
        }

        const bool providerLeaseWasActive = providerFaceSuppressionLease_;
        (void)AcquireProviderFaceSuppression(actor, face);

        bool reacquiredForeign = false;
        {
            RE::BSSpinLockGuard guard(face->lock);
            if (providerFaceSuppressionLease_ && providerLeaseWasActive) {
                (void)EnforceProviderFaceSuppressionLocked(face, true);
            }
            if (selected.kind == ChannelKind::Expression) {
                const auto i = selected.index;
                if (!expressionOverrideLease_) {
                    expressionOverrideLease_ = true;
                    expressionOverrideBaseline_ = face->exprOverride;
                    expressionOverrideForeignObserved_ = false;
                }
                const float current = ClampFace(face->expressionKeyFrame.values[i]);
                if (!expressionOwned_[i]) {
                    expressionOwned_[i] = true;
                    expressionOriginal_[i] = current;
                    expressionHandoff_[i] = current;
                    expressionForeignObserved_[i] = false;
                } else if (!Near(current, expressionWritten_[i])) {
                    expressionHandoff_[i] = current;
                    expressionForeignObserved_[i] = true;
                    reacquiredForeign = true;
                }
                face->exprOverride = true;
                face->expressionKeyFrame.SetValue(i, desired);
                expressionWritten_[i] = desired;
            } else if (selected.kind == ChannelKind::Phoneme) {
                const auto i = selected.index;
                const float current = ClampFace(face->phenomeKeyFrame.values[i]);
                if (!phonemeOwned_[i]) {
                    phonemeOwned_[i] = true;
                    phonemeOriginal_[i] = current;
                    phonemeHandoff_[i] = current;
                    phonemeForeignObserved_[i] = false;
                } else if (!Near(current, phonemeWritten_[i])) {
                    phonemeHandoff_[i] = current;
                    phonemeForeignObserved_[i] = true;
                    reacquiredForeign = true;
                }
                face->phenomeKeyFrame.SetValue(i, desired);
                phonemeWritten_[i] = desired;
            } else {
                const auto i = selected.index;
                const float current = ClampFace(face->modifierKeyFrame.values[i]);
                if (!modifierOwned_[i]) {
                    modifierOwned_[i] = true;
                    modifierOriginal_[i] = current;
                    modifierHandoff_[i] = current;
                    modifierForeignObserved_[i] = false;
                } else if (!Near(current, modifierWritten_[i])) {
                    modifierHandoff_[i] = current;
                    modifierForeignObserved_[i] = true;
                    reacquiredForeign = true;
                }
                face->modifierKeyFrame.SetValue(i, desired);
                modifierWritten_[i] = desired;
            }
            if (providerFaceSuppressionLease_) {
                (void)EnforceProviderFaceSuppressionLocked(face, false);
            }
        }

        spdlog::info(
            "M1_FACE_EDITOR apply actor={:08X} tab={} channel={} kind={} index={} value={} mix=ADD{}",
            actor->GetFormID(), TabLabel(tab_), ChannelLabel(selected),
            selected.kind == ChannelKind::Expression ? "EXPRESSION" : (selected.kind == ChannelKind::Phoneme ? "PHONEME" : "MODIFIER"),
            selected.index, static_cast<int>(std::lround(desired * 100.0F)), reacquiredForeign ? " reacquire=FOREIGN_BASELINE" : "");
        Bump(std::string("SET ") + ChannelLabel(selected));
        return true;
    }

    bool FaceEditorRuntime::SelectSlot(std::size_t slot) noexcept
    {
        const auto channel = ChannelForSlot(slot);
        if (!channel.valid) {
            Bump("FACE SLOT INVALID");
            return false;
        }
        const auto selectionBefore = CurrentSelection();
        const auto selectionAfter =
            static_cast<std::int32_t>(CurrentPage() + static_cast<std::uint32_t>(slot));
        CurrentSelection() = selectionAfter;
        Bump(std::string("SELECT ") + ChannelLabel(channel));
        spdlog::info(
            "M1_FACE_EDITOR uiIntent=SELECT tab={} page={} slot={} selectionBefore={} selectionAfter={} channel='{}' kind={} revision={}",
            TabLabel(tab_), CurrentPage(), slot, selectionBefore, selectionAfter, ChannelLabel(channel),
            channel.kind == ChannelKind::Expression ? "EXPRESSION" :
                (channel.kind == ChannelKind::Phoneme ? "PHONEME" :
                    (channel.kind == ChannelKind::Modifier ? "MODIFIER" : "CUSTOM_TRI")),
            revision_);

        // In an OCinema/provider scene, selecting ANY Face Editor channel
        // establishes the provider suppression lease before the user grabs the
        // slider.  Runtime A/B proof showed that touching a Vanilla channel first
        // made Custom TRI reliable because Vanilla selection acquired this lease;
        // exprOverride alone did not reproduce that behavior.
        bool providerLeaseReady = providerFaceSuppressionLease_;
        if (auto* actor = ResolveControlledActor(); actor && Cinema::Focus::FocusResolver::GetSingleton().IsSceneActor(actor)) {
            if (BindActor(actor)) {
                providerLeaseReady = AcquireProviderFaceSuppression(actor, actor->GetFaceGenAnimationData());
            }
        }
        if (channel.kind == ChannelKind::CustomTri) {
            spdlog::info(
                "M1_FACE_EDITOR customSelect channel='{}' providerLease={} authority=FOD_ADDITIVE preDrag=1",
                ChannelLabel(channel), providerLeaseReady ? "ACQUIRED" : "NOT_PROVIDER");
        }
        return true;
    }

    bool FaceEditorRuntime::SetValuePercent(std::int32_t percent) noexcept
    {
        if (CurrentSelection() < 0) {
            spdlog::warn(
                "M1_FACE_EDITOR value=REJECTED reason=NO_SELECTION tab={} requestedPercent={} actorBound={:08X} catalogActor={:08X} catalogReady={} revision={}",
                TabLabel(tab_), percent, actorFormId_, customTriActorFormId_,
                customTriCatalogReady_ ? 1 : 0, revision_);
            Bump("SELECT FACE CHANNEL");
            return false;
        }
        auto* actor = ResolveControlledActor();
        if (!actor) {
            spdlog::warn(
                "M1_FACE_EDITOR value=REJECTED reason=NO_CONTROLLED_ACTOR tab={} selection={} requestedPercent={} actorBound={:08X} revision={}",
                TabLabel(tab_), CurrentSelection(), percent, actorFormId_, revision_);
            Bump("SELECT SINGLE MUSE ACTOR");
            return false;
        }
        const auto clamped = std::clamp(percent, 0, 100);
        return ApplySelected(actor, static_cast<float>(clamped) / 100.0F);
    }

    void FaceEditorRuntime::ReassertOwned(RE::Actor* actor) noexcept
    {
        if (!actor || (!AnyOwned() && !providerFaceSuppressionLease_)) return;

        // RefreshCustomTri is actor-cached. On a face-node replacement it runs only
        // the two-tick stability gate and optional one-shot reapply; it never re-enters
        // catalog discovery for the same actor.
        RefreshCustomTri(actor);

        auto* face = actor->GetFaceGenAnimationData();
        if (!face) return;

        bool observedForeign = false;
        {
            RE::BSSpinLockGuard guard(face->lock);
            if (providerFaceSuppressionLease_) {
                observedForeign = EnforceProviderFaceSuppressionLocked(face, true);
            } else if (AnyOwnedExpression() || AnyOwnedCustomTri()) {
                // Custom TRI needs the same stable FaceGen expression surface as
                // a manually-owned vanilla Expression channel. Keep exprOverride
                // asserted without touching any vanilla expression value.
                if (!face->exprOverride) {
                    expressionOverrideForeignObserved_ = true;
                    observedForeign = true;
                }
                face->exprOverride = true;
            }

            if (!providerFaceSuppressionLease_) {
                for (std::uint32_t i = 0; i < kExpressionCount; ++i) {
                    if (!expressionOwned_[i] || !face->expressionKeyFrame.values || face->expressionKeyFrame.count <= i) continue;
                    const float current = ClampFace(face->expressionKeyFrame.values[i]);
                    if (!Near(current, expressionWritten_[i])) {
                        expressionHandoff_[i] = current;
                        if (!expressionForeignObserved_[i]) observedForeign = true;
                        expressionForeignObserved_[i] = true;
                    }
                    face->expressionKeyFrame.SetValue(i, expressionWritten_[i]);
                }
                for (std::uint32_t i = 0; i < kPhonemeCount; ++i) {
                    if (!phonemeOwned_[i] || !face->phenomeKeyFrame.values || face->phenomeKeyFrame.count <= i) continue;
                    const float current = ClampFace(face->phenomeKeyFrame.values[i]);
                    if (!Near(current, phonemeWritten_[i])) {
                        phonemeHandoff_[i] = current;
                        if (!phonemeForeignObserved_[i]) observedForeign = true;
                        phonemeForeignObserved_[i] = true;
                    }
                    face->phenomeKeyFrame.SetValue(i, phonemeWritten_[i]);
                }
            }
            for (std::uint32_t i = 0; i < kModifierCount; ++i) {
                if (!modifierOwned_[i] || !face->modifierKeyFrame.values || face->modifierKeyFrame.count <= i) continue;
                const float current = ClampFace(face->modifierKeyFrame.values[i]);
                if (!Near(current, modifierWritten_[i])) {
                    modifierHandoff_[i] = current;
                    if (!modifierForeignObserved_[i]) observedForeign = true;
                    modifierForeignObserved_[i] = true;
                }
                face->modifierKeyFrame.SetValue(i, modifierWritten_[i]);
            }
        }

        if (observedForeign) {
            if (providerFaceSuppressionLease_) {
                if (!providerSuppressionForeignSeen_) {
                    providerSuppressionForeignSeen_ = true;
                    spdlog::info(
                        "M1_FACE_EDITOR providerFaceLease=REASSERT actor={:08X} blockedWriter=PROVIDER_EXPRESSION_PHONEME policy=CINEMA_HOLD_UNTIL_RESET",
                        actor->GetFormID());
                }
            } else {
                spdlog::info(
                    "M1_FACE_EDITOR foreignWriter=OBSERVED actor={:08X} policy=TOUCHED_CHANNELS_HOLD handoff=LATEST_FOREIGN",
                    actor->GetFormID());
            }
        }
    }

    void FaceEditorRuntime::ClearOwnership() noexcept
    {
        expressionOwned_.fill(false);
        expressionOriginal_.fill(0.0F);
        expressionWritten_.fill(0.0F);
        expressionHandoff_.fill(0.0F);
        expressionForeignObserved_.fill(false);
        phonemeOwned_.fill(false);
        phonemeOriginal_.fill(0.0F);
        phonemeWritten_.fill(0.0F);
        phonemeHandoff_.fill(0.0F);
        phonemeForeignObserved_.fill(false);
        modifierOwned_.fill(false);
        modifierOriginal_.fill(0.0F);
        modifierWritten_.fill(0.0F);
        modifierHandoff_.fill(0.0F);
        modifierForeignObserved_.fill(false);
        customTriMorphs_.clear();
        customTriActorFormId_ = 0;
        customTriFaceNode_ = 0;
        customTriPendingFaceNode_ = 0;
        customTriSourceCount_ = 0;
        customTriCatalogReady_ = false;
        expressionOverrideLease_ = false;
        expressionOverrideBaseline_ = false;
        expressionOverrideForeignObserved_ = false;
        providerFaceSuppressionLease_ = false;
        providerSuppressionExprOverrideBaseline_ = false;
        providerSuppressionForeignSeen_ = false;
        providerExpressionAvailable_.fill(false);
        providerExpressionHandoff_.fill(0.0F);
        providerPhonemeAvailable_.fill(false);
        providerPhonemeHandoff_.fill(0.0F);
        actorHandle_.reset();
        actorFormId_ = 0;
        actorLabel_ = "None";
        Touch();
    }

    void FaceEditorRuntime::ReleaseBound(bool providerTerminalHandoff) noexcept
    {
        auto* actor = ResolveBoundActor();
        if (AnyOwnedCustomTri()) RestoreCustomTri(actor);
        if (providerTerminalHandoff) {
            if (actor && (AnyOwned() || providerFaceSuppressionLease_)) {
                spdlog::info(
                    "M1_FACE_EDITOR actor=HANDOFF form={:08X} restore=SKIP reason=PROVIDER_TERMINAL",
                    actor->GetFormID());
            }
            ClearOwnership();
            return;
        }

        std::uint64_t restoredExpressionMask = 0;
        std::uint64_t restoredPhonemeMask = 0;
        std::uint64_t restoredModifierMask = 0;
        std::uint64_t foreignExpressionMask = 0;
        std::uint64_t foreignPhonemeMask = 0;
        std::uint64_t foreignModifierMask = 0;

        if (actor) {
            if (auto* face = actor->GetFaceGenAnimationData()) {
                RE::BSSpinLockGuard guard(face->lock);
                const bool providerSuppressed = providerFaceSuppressionLease_;
                if (providerSuppressed) {
                    RestoreProviderFaceSuppressionLocked(face);
                    spdlog::info(
                        "M1_FACE_EDITOR providerFaceLease=RELEASED actor={:08X} restore=LATEST_PROVIDER reason=RESET_OR_MUSE_RELEASE",
                        actor->GetFormID());
                }
                for (std::uint32_t i = 0; i < kExpressionCount; ++i) {
                    if (providerSuppressed) break;
                    if (!expressionOwned_[i] || !face->expressionKeyFrame.values || face->expressionKeyFrame.count <= i) continue;
                    const float current = ClampFace(face->expressionKeyFrame.values[i]);
                    if (!Near(current, expressionWritten_[i])) {
                        expressionHandoff_[i] = current;
                        expressionForeignObserved_[i] = true;
                    }
                    const float restore = expressionForeignObserved_[i] ? expressionHandoff_[i] : expressionOriginal_[i];
                    face->expressionKeyFrame.SetValue(i, restore);
                    restoredExpressionMask |= (1ULL << i);
                    if (expressionForeignObserved_[i]) foreignExpressionMask |= (1ULL << i);
                }
                for (std::uint32_t i = 0; i < kPhonemeCount; ++i) {
                    if (providerSuppressed) break;
                    if (!phonemeOwned_[i] || !face->phenomeKeyFrame.values || face->phenomeKeyFrame.count <= i) continue;
                    const float current = ClampFace(face->phenomeKeyFrame.values[i]);
                    if (!Near(current, phonemeWritten_[i])) {
                        phonemeHandoff_[i] = current;
                        phonemeForeignObserved_[i] = true;
                    }
                    const float restore = phonemeForeignObserved_[i] ? phonemeHandoff_[i] : phonemeOriginal_[i];
                    face->phenomeKeyFrame.SetValue(i, restore);
                    restoredPhonemeMask |= (1ULL << i);
                    if (phonemeForeignObserved_[i]) foreignPhonemeMask |= (1ULL << i);
                }
                for (std::uint32_t i = 0; i < kModifierCount; ++i) {
                    if (!modifierOwned_[i] || !face->modifierKeyFrame.values || face->modifierKeyFrame.count <= i) continue;
                    const float current = ClampFace(face->modifierKeyFrame.values[i]);
                    if (!Near(current, modifierWritten_[i])) {
                        modifierHandoff_[i] = current;
                        modifierForeignObserved_[i] = true;
                    }
                    const float restore = modifierForeignObserved_[i] ? modifierHandoff_[i] : modifierOriginal_[i];
                    face->modifierKeyFrame.SetValue(i, restore);
                    restoredModifierMask |= (1ULL << i);
                    if (modifierForeignObserved_[i]) foreignModifierMask |= (1ULL << i);
                }
                if (!providerSuppressed && expressionOverrideLease_) {
                    face->exprOverride = expressionOverrideForeignObserved_ ? false : expressionOverrideBaseline_;
                }
            }
        }

        if (actor && (restoredExpressionMask || restoredPhonemeMask || restoredModifierMask)) {
            spdlog::info(
                "M1_FACE_EDITOR actor=RELEASED form={:08X} restoredExpr=0x{:X} restoredPhoneme=0x{:X} restoredModifier=0x{:X} foreignExpr=0x{:X} foreignPhoneme=0x{:X} foreignModifier=0x{:X}",
                actor->GetFormID(), restoredExpressionMask, restoredPhonemeMask, restoredModifierMask,
                foreignExpressionMask, foreignPhonemeMask, foreignModifierMask);
        }
        ClearOwnership();
    }

    void FaceEditorRuntime::ResetAll() noexcept
    {
        ReleaseBound(false);
        Bump("FACE MIX RESET ALL");
    }

    void FaceEditorRuntime::Tick(float) noexcept
    {
        auto* controlled = ResolveControlledActor();

        // Keep the existing cooperative mix/provider lease completely separate
        // from the new visible lip-sync gate. A Muse change still releases the
        // old mix safely before any authority is applied to the new Muse.
        if (AnyOwned() || providerFaceSuppressionLease_) {
            auto* bound = ResolveBoundActor();
            if (!bound || !controlled || bound->GetFormID() != controlled->GetFormID()) {
                ReleaseBound(false);
                Bump("FACE MIX RELEASED: MUSE CHANGED");
            } else {
                ReassertOwned(bound);
            }
        }

        if (editorOpen_) {
            if (controlled) {
                RefreshCustomTri(controlled);
                (void)ApplyVoiceLipSyncGate(controlled);
            } else {
                ReleaseVoiceLipSyncGate("NO_SINGLE_MUSE");
            }
        } else {
            ReleaseVoiceLipSyncGate("EDITOR_OFF");
        }
    }

    void FaceEditorRuntime::Release(bool providerTerminalHandoff) noexcept
    {
        ReleaseVoiceLipSyncGate(providerTerminalHandoff ? "PROVIDER_TERMINAL" : "SESSION_RELEASE");
        ReleaseBound(providerTerminalHandoff);
        editorOpen_ = false;
        tab_ = ActorFaceEditorTab::Expression;
        pageByTab_.fill(0U);
        selectionByTab_ = { -1, -1, -1 };
        customTriMorphs_.clear();
        customTriActorFormId_ = 0;
        customTriFaceNode_ = 0;
        customTriPendingFaceNode_ = 0;
        customTriSourceCount_ = 0;
        customTriCatalogReady_ = false;
        status_ = "IDLE";
        Touch();
        spdlog::info(
            "M1_FACE_EDITOR state=RELEASED zeroAuthority=1 providerTerminalHandoff={}",
            providerTerminalHandoff ? 1 : 0);
    }

    std::int32_t FaceEditorRuntime::SelectedValuePercent() const noexcept
    {
        const auto selected = ChannelForGlobal(CurrentSelection());
        if (!selected.valid) return 0;
        switch (selected.kind) {
        case ChannelKind::Expression:
            if (expressionOwned_[selected.index]) return static_cast<std::int32_t>(std::lround(ClampFace(expressionWritten_[selected.index]) * 100.0F));
            break;
        case ChannelKind::Phoneme:
            if (phonemeOwned_[selected.index]) return static_cast<std::int32_t>(std::lround(ClampFace(phonemeWritten_[selected.index]) * 100.0F));
            break;
        case ChannelKind::Modifier:
            if (modifierOwned_[selected.index]) return static_cast<std::int32_t>(std::lround(ClampFace(modifierWritten_[selected.index]) * 100.0F));
            break;
        case ChannelKind::CustomTri:
            if (selected.index < customTriMorphs_.size() && customTriMorphs_[selected.index].owned)
                return static_cast<std::int32_t>(std::lround(ClampFace(customTriMorphs_[selected.index].written) * 100.0F));
            return 0;
        default:
            break;
        }

        auto* actor = ResolveControlledActor();
        if (!actor) return 0;
        auto* face = actor->GetFaceGenAnimationData();
        if (!face || !ChannelAvailable(face, selected)) return 0;
        RE::BSSpinLockGuard guard(face->lock);
        return static_cast<std::int32_t>(std::lround(ReadChannelValue(face, selected) * 100.0F));
    }

    FaceEditorSnapshot FaceEditorRuntime::Snapshot() const
    {
        FaceEditorSnapshot out{};
        out.editorOpen = editorOpen_;
        out.active = AnyOwned() || providerFaceSuppressionLease_ || voiceLipSyncGateActive_;
        out.tab = tab_;
        out.page = CurrentPage();
        out.pageCount = CurrentPageCount();
        out.actorFormId = actorFormId_;

        const auto total = TotalChannels(tab_);
        const auto first = CurrentPage();
        out.slotCount = first < total ? std::min<std::uint32_t>(kSlotsPerPage, total - first) : 0U;
        for (std::size_t i = 0; i < out.slotLabels.size(); ++i) {
            const auto channel = ChannelForSlot(i);
            out.slotLabels[i] = channel.valid ? ChannelLabel(channel) : std::string{};
            if (!channel.valid) continue;
            switch (channel.kind) {
            case ChannelKind::Expression:
                out.slotOwned[i] = expressionOwned_[channel.index];
                if (out.slotOwned[i]) out.slotValuesPercent[i] = static_cast<std::int32_t>(std::lround(ClampFace(expressionWritten_[channel.index]) * 100.0F));
                break;
            case ChannelKind::Phoneme:
                out.slotOwned[i] = phonemeOwned_[channel.index];
                if (out.slotOwned[i]) out.slotValuesPercent[i] = static_cast<std::int32_t>(std::lround(ClampFace(phonemeWritten_[channel.index]) * 100.0F));
                break;
            case ChannelKind::Modifier:
                out.slotOwned[i] = modifierOwned_[channel.index];
                if (out.slotOwned[i]) out.slotValuesPercent[i] = static_cast<std::int32_t>(std::lround(ClampFace(modifierWritten_[channel.index]) * 100.0F));
                break;
            case ChannelKind::CustomTri:
                if (channel.index < customTriMorphs_.size()) {
                    out.slotOwned[i] = customTriMorphs_[channel.index].owned;
                    if (out.slotOwned[i]) out.slotValuesPercent[i] = static_cast<std::int32_t>(std::lround(ClampFace(customTriMorphs_[channel.index].written) * 100.0F));
                }
                break;
            default:
                break;
            }
        }

        const auto selection = CurrentSelection();
        if (selection >= 0 && static_cast<std::uint32_t>(selection) >= first && static_cast<std::uint32_t>(selection) < first + out.slotCount) {
            out.selectedSlot = selection - static_cast<std::int32_t>(first);
        }
        out.valuePercent = SelectedValuePercent();
        const auto selected = ChannelForGlobal(selection);
        out.channelLabel = selected.valid ? ChannelLabel(selected) : "None";
        if (actorFormId_ != 0) {
            out.actorLabel = actorLabel_;
        } else if (auto* actor = ResolveControlledActor()) {
            out.actorLabel = ActorLabel(actor);
        } else {
            out.actorLabel = Cinema::Focus::FocusResolver::GetSingleton().TargetLabel();
        }
        out.status = status_;
        out.revision = revision_;
        return out;
    }
}
