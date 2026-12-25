#include "Skyrim/EditorGizmoRenderer.h"
#include "Control/GeneralWorldEditorPolicy.h"

#include "Skyrim/GeneratedRotateGizmo.h"
#include "Skyrim/GeneratedScaleGizmo.h"
#include "Skyrim/GeneratedPoseBoneHelpers.h"
#include "Skyrim/GeneratedTranslateGizmo.h"
#include "RE/Skyrim.h"

#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <vector>

namespace Cinema::Skyrim
{
    namespace
    {
        constexpr std::size_t kPresentVtableIndex = 8;

        struct GpuVertex final
        {
            float x{}, y{}, z{};
            float r{}, g{}, b{}, a{ 1.0F };
        };

        struct MatrixBuffer final
        {
            alignas(16) float m[16]{};
        };

        constexpr const char* kVertexShader = R"(
struct VSIn { float3 pos : POSITION; float4 color : COLOR0; };
struct VSOut { float4 pos : SV_POSITION; float4 color : COLOR0; };
cbuffer PerObject : register(b0) { float4x4 matModel; };
cbuffer PerFrame : register(b1) { float4x4 matProjView; };
VSOut main(VSIn i)
{
    VSOut o;
    float4 world = mul(matModel, float4(i.pos, 1.0));
    o.pos = mul(matProjView, world);
    o.color = i.color;
    return o;
}
)";

        constexpr const char* kPixelShader = R"(
struct PSIn { float4 pos : SV_POSITION; float4 color : COLOR0; };
float4 main(PSIn i) : SV_TARGET { return i.color; }
)";

        template <class T>
        void SafeRelease(T*& value) noexcept
        {
            if (value) {
                value->Release();
                value = nullptr;
            }
        }

        [[nodiscard]] bool UpdateBuffer(
            ID3D11DeviceContext* context,
            ID3D11Buffer* buffer,
            const void* data,
            std::size_t bytes) noexcept
        {
            if (!context || !buffer || !data || bytes == 0) return false;
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
            std::memcpy(mapped.pData, data, bytes);
            context->Unmap(buffer, 0);
            return true;
        }

        void FillProjView(MatrixBuffer& out, const float source[4][4]) noexcept
        {
            for (std::size_t col = 0; col < 4; ++col) {
                for (std::size_t row = 0; row < 4; ++row) {
                    out.m[col * 4 + row] = source[row][col];
                }
            }
        }

        void FillModel(MatrixBuffer& out, const EditorGizmoTransform& t) noexcept
        {
            std::fill(std::begin(out.m), std::end(out.m), 0.0F);
            const float scale = std::isfinite(t.scale) ? t.scale : 1.0F;
            for (std::size_t row = 0; row < 3; ++row) {
                for (std::size_t col = 0; col < 3; ++col) {
                    const float r = t.rotation[row * 3 + col];
                    out.m[col * 4 + row] = (std::isfinite(r) ? r : (row == col ? 1.0F : 0.0F)) * scale;
                }
            }
            out.m[15] = 1.0F;
            out.m[12] = t.x;
            out.m[13] = t.y;
            out.m[14] = t.z;
        }

        [[nodiscard]] bool ProjectGpuPoint(
            const MatrixBuffer& model, const MatrixBuffer& projView,
            float localX, float localY, float localZ,
            const D3D11_VIEWPORT& viewport, float backBufferWidth, float backBufferHeight,
            float& outX, float& outY, float* outDepth = nullptr) noexcept
        {
            const float local[4]{ localX, localY, localZ, 1.0F };
            float world[4]{};
            float clip[4]{};
            for (std::size_t row = 0; row < 4; ++row) {
                for (std::size_t col = 0; col < 4; ++col)
                    world[row] += model.m[col * 4 + row] * local[col];
            }
            for (std::size_t row = 0; row < 4; ++row) {
                for (std::size_t col = 0; col < 4; ++col)
                    clip[row] += projView.m[col * 4 + row] * world[col];
            }
            if (!std::isfinite(clip[3]) || std::abs(clip[3]) < 1.0e-6F ||
                backBufferWidth <= 0.0F || backBufferHeight <= 0.0F) return false;
            const float ndcX = clip[0] / clip[3];
            const float ndcY = clip[1] / clip[3];
            const float ndcZ = clip[2] / clip[3];
            if (!std::isfinite(ndcX) || !std::isfinite(ndcY) || !std::isfinite(ndcZ)) return false;
            const float pixelX = viewport.TopLeftX + (ndcX + 1.0F) * 0.5F * viewport.Width;
            const float pixelY = viewport.TopLeftY + (1.0F - ndcY) * 0.5F * viewport.Height;
            outX = pixelX / backBufferWidth;
            outY = pixelY / backBufferHeight;
            if (outDepth) *outDepth = ndcZ;
            return std::isfinite(outX) && std::isfinite(outY);
        }

        [[nodiscard]] float PixelSegmentDistanceSq(
            float px, float py, float ax, float ay, float bx, float by) noexcept
        {
            const float abx = bx - ax;
            const float aby = by - ay;
            const float denom = abx * abx + aby * aby;
            const float t = denom > 1.0e-6F
                ? std::clamp(((px - ax) * abx + (py - ay) * aby) / denom, 0.0F, 1.0F)
                : 0.0F;
            const float dx = px - (ax + abx * t);
            const float dy = py - (ay + aby * t);
            return dx * dx + dy * dy;
        }

        [[nodiscard]] bool PointInTriangle(
            float px, float py,
            float ax, float ay, float bx, float by, float cx, float cy) noexcept
        {
            const auto sign = [](float px0, float py0, float ax0, float ay0, float bx0, float by0) noexcept {
                return (px0 - bx0) * (ay0 - by0) - (ax0 - bx0) * (py0 - by0);
            };
            const float d1 = sign(px, py, ax, ay, bx, by);
            const float d2 = sign(px, py, bx, by, cx, cy);
            const float d3 = sign(px, py, cx, cy, ax, ay);
            const bool hasNegative = d1 < 0.0F || d2 < 0.0F || d3 < 0.0F;
            const bool hasPositive = d1 > 0.0F || d2 > 0.0F || d3 > 0.0F;
            return !(hasNegative && hasPositive);
        }

        template <std::size_t N>
        [[nodiscard]] bool CreateMeshBuffer(
            ID3D11Device* device,
            const std::array<GeneratedGizmo::Vertex, N>& source,
            ID3D11Buffer** out) noexcept
        {
            if (!device || !out || source.empty()) return false;
            std::vector<GpuVertex> vertices;
            vertices.reserve(source.size());
            for (const auto& v : source) {
                vertices.push_back(GpuVertex{ v.x, v.y, v.z, v.r, v.g, v.b, v.a });
            }

            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = static_cast<UINT>(vertices.size() * sizeof(GpuVertex));
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA init{};
            init.pSysMem = vertices.data();
            return SUCCEEDED(device->CreateBuffer(&desc, &init, out));
        }

        [[nodiscard]] bool CreateYawMeshBuffer(ID3D11Device* device, ID3D11Buffer** out, UINT& count) noexcept
        {
            std::vector<GpuVertex> vertices;
            const auto& mesh = GeneratedGizmo::Rotate;
            for (std::size_t i = 0; i + 2 < mesh.size(); i += 3) {
                const auto& a = mesh[i]; const auto& b = mesh[i+1]; const auto& c = mesh[i+2];
                if (Cinema::Control::GeneralWorldEditorPolicy::ClassifyHandle(1,
                        (a.r+b.r+c.r)/3, (a.g+b.g+c.g)/3, (a.b+b.b+c.b)/3) != 9) continue;
                for (unsigned k = 0; k < 3; ++k) {
                    const auto& v = mesh[i+k];
                    vertices.push_back({v.x, v.y, v.z, v.r, v.g, v.b, v.a});
                }
            }
            count = static_cast<UINT>(vertices.size());
            if (!device || !out || !count) return false;
            D3D11_BUFFER_DESC desc{}; desc.ByteWidth = static_cast<UINT>(count * sizeof(GpuVertex));
            desc.Usage = D3D11_USAGE_IMMUTABLE; desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA data{}; data.pSysMem = vertices.data();
            return SUCCEEDED(device->CreateBuffer(&desc, &data, out));
        }

        template <std::size_t N>
        [[nodiscard]] bool CreateMeshBufferAlphaScale(
            ID3D11Device* device,
            const std::array<GeneratedGizmo::Vertex, N>& source,
            float alphaScale,
            ID3D11Buffer** out) noexcept
        {
            if (!device || !out || source.empty() ||
                !std::isfinite(alphaScale) || alphaScale <= 0.0F) {
                return false;
            }
            std::vector<GpuVertex> vertices;
            vertices.reserve(source.size());
            for (const auto& v : source) {
                vertices.push_back(
                    GpuVertex{
                        v.x, v.y, v.z,
                        v.r, v.g, v.b,
                        std::clamp(v.a * alphaScale, 0.0F, 1.0F) });
            }

            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth =
                static_cast<UINT>(vertices.size() * sizeof(GpuVertex));
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA init{};
            init.pSysMem = vertices.data();
            return SUCCEEDED(device->CreateBuffer(&desc, &init, out));
        }

        [[nodiscard]] bool IsAnatomyXrayTarget(
            std::string_view targetStem) noexcept
        {
            return
                targetStem == "l breast01" ||
                targetStem == "l breast02" ||
                targetStem == "l breast03" ||
                targetStem == "r breast01" ||
                targetStem == "r breast02" ||
                targetStem == "r breast03" ||
                targetStem == "npc l butt" ||
                targetStem == "npc r butt" ||
                targetStem == "clitoral" ||
                targetStem == "npc l pussy01" ||
                targetStem == "npc r pussy01" ||
                targetStem == "npc lt anus1" ||
                targetStem == "npc rt anus1" ||
                targetStem == "npc rb anus1" ||
                targetStem == "npc lb anus1" ||
                targetStem == "npc genitalsbase" ||
                targetStem == "npc genitals01" ||
                targetStem == "npc genitals02" ||
                targetStem == "npc genitals03" ||
                targetStem == "npc genitals04" ||
                targetStem == "npc genitals05" ||
                targetStem == "npc genitals06" ||
                targetStem == "npc genitalsscrotum" ||
                targetStem == "npc l genitalsscrotum" ||
                targetStem == "npc r genitalsscrotum";
        }
    }

    struct EditorGizmoRenderer::Impl final
    {
        using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
        PresentFn originalPresent{};
        ID3D11Device* device{};
        ID3D11DeviceContext* context{};
        ID3D11Buffer* translateBuffer{};
        ID3D11Buffer* rotateBuffer{};
        ID3D11Buffer* yawBuffer{};
        UINT yawVertexCount{};
        ID3D11Buffer* scaleBuffer{};
        ID3D11Buffer* poseHelperBuffer{};
        ID3D11Buffer* poseHelperSelectedBuffer{};
        ID3D11Buffer* poseAnatomyHelperBuffer{};
        ID3D11Buffer* poseAnatomyHelperSelectedBuffer{};
        ID3D11Buffer* poseSemanticGuideBuffer{};
        ID3D11Buffer* perObjectBuffer{};
        ID3D11Buffer* perFrameBuffer{};
        ID3D11VertexShader* vertexShader{};
        ID3D11PixelShader* pixelShader{};
        ID3D11InputLayout* inputLayout{};
        ID3D11DepthStencilState* depthState{};
        ID3D11DepthStencilState* poseXrayDepthState{};
        ID3D11BlendState* blendState{};
        ID3D11BlendState* poseHelperBlendState{};
        ID3D11RasterizerState* rasterState{};
        ID3D11RasterizerState* poseHelperRasterState{};
        std::uint32_t lastDrawnFormId{};
        EditorGizmoMode lastDrawnMode{ EditorGizmoMode::Move };
        std::uint32_t lastPoseActorFormId{};
        std::size_t lastPoseMarkerCount{};
        EditorGizmoMode lastPoseMode{ EditorGizmoMode::Rotate };
    };

    EditorGizmoRenderer& EditorGizmoRenderer::GetSingleton() noexcept
    {
        static EditorGizmoRenderer singleton;
        return singleton;
    }

    bool EditorGizmoRenderer::Install() noexcept
    {
        if (installed_) return true;
        if (!impl_) impl_ = new (std::nothrow) Impl();
        if (!impl_) return false;

        auto* window = RE::BSGraphics::Renderer::GetCurrentRenderWindow();
        auto* swap = window ? reinterpret_cast<IDXGISwapChain*>(window->swapChain) : nullptr;
        if (!swap) {
            spdlog::error("M1_EDITOR_GIZMO renderer=INSTALL_FAIL reason=NO_SWAPCHAIN");
            return false;
        }
        auto** vtable = *reinterpret_cast<void***>(swap);
        if (!vtable || !vtable[kPresentVtableIndex]) return false;
        impl_->originalPresent = reinterpret_cast<Impl::PresentFn>(vtable[kPresentVtableIndex]);

        DWORD oldProtect{};
        if (!::VirtualProtect(&vtable[kPresentVtableIndex], sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProtect)) {
            spdlog::error("M1_EDITOR_GIZMO renderer=INSTALL_FAIL reason=VPROTECT");
            return false;
        }
        vtable[kPresentVtableIndex] = reinterpret_cast<void*>(&EditorGizmoRenderer::PresentHook);
        DWORD ignored{};
        ::VirtualProtect(&vtable[kPresentVtableIndex], sizeof(void*), oldProtect, &ignored);
        ::FlushInstructionCache(::GetCurrentProcess(), &vtable[kPresentVtableIndex], sizeof(void*));

        installed_ = true;
        spdlog::info(
            "M1_EDITOR_GIZMO renderer=INSTALLED hook=IDXGISwapChain::Present slot={} architecture=DEBUGMOD_WORLD_MESH modelCB=b0 cameraCB=b1 cpuProjectVertices=0 gameplaySceneAttach=0",
            kPresentVtableIndex);
        return true;
    }

    int EditorGizmoRenderer::PoseHelperMeshIndex(std::string_view boneName) noexcept
    {
        std::string stem(boneName);
        std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (const auto tag = stem.find(" ["); tag != std::string::npos)
            stem.resize(tag);
        while (!stem.empty() && std::isspace(static_cast<unsigned char>(stem.back())))
            stem.pop_back();
        const auto first = stem.find_first_not_of(" \t");
        if (first != std::string::npos && first != 0)
            stem.erase(0, first);

        // R45P5C: MagicNode helpers are runtime attachment controls rather than
        // authored PoseStudio meshes. Reuse the matching hand helper geometry,
        // but publish it at the actual LMag/RMag world transform. This keeps the
        // visible pick surface welded to the spell authority node instead of
        // pretending that the hand bone itself owns the magic object.
        if (stem == "npc l magicnode")
            stem = "npc l hand";
        else if (stem == "npc r magicnode")
            stem = "npc r hand";

        for (std::size_t i = 0; i < GeneratedPoseBoneHelpers::Meshes.size(); ++i) {
            if (GeneratedPoseBoneHelpers::Meshes[i].targetStem == stem)
                return static_cast<int>(i);
        }
        return -1;
    }

    float EditorGizmoRenderer::PoseHelperMeshPlaneRadius(
        std::string_view boneName,
        std::size_t axis) noexcept
    {
        if (axis > 2U)
            return 0.0F;
        const int meshIndex = PoseHelperMeshIndex(boneName);
        if (meshIndex < 0)
            return 0.0F;
        const auto& mesh =
            GeneratedPoseBoneHelpers::Meshes[
                static_cast<std::size_t>(meshIndex)];
        float maxRadiusSq = 0.0F;
        const std::size_t end =
            std::min(
                mesh.first + mesh.count,
                GeneratedPoseBoneHelpers::Vertices.size());
        for (std::size_t i = mesh.first; i < end; ++i) {
            const auto& v = GeneratedPoseBoneHelpers::Vertices[i];
            const float c[3]{ v.x, v.y, v.z };
            const std::size_t u = (axis + 1U) % 3U;
            const std::size_t w = (axis + 2U) % 3U;
            const float radialSq =
                c[u] * c[u] + c[w] * c[w];
            if (std::isfinite(radialSq))
                maxRadiusSq =
                    std::max(maxRadiusSq, radialSq);
        }
        return maxRadiusSq > 0.0F
            ? std::sqrt(maxRadiusSq)
            : 0.0F;
    }

    void EditorGizmoRenderer::PublishWorld(
        const EditorGizmoTransform& transform,
        std::uint32_t formId,
        EditorGizmoMode mode, bool xray) noexcept
    {
        std::scoped_lock lock(mutex_);
        const bool changed = formId_ != formId || mode_ != mode ||
            std::abs(transform_.x - transform.x) > 1.0e-4F ||
            std::abs(transform_.y - transform.y) > 1.0e-4F ||
            std::abs(transform_.z - transform.z) > 1.0e-4F ||
            std::abs(transform_.scale - transform.scale) > 1.0e-6F;
        transform_ = transform;
        formId_ = formId;
        mode_ = mode;
        visible_ = formId != 0;
        worldXray_ = xray;
        if (changed) screenSnapshot_.valid = false;
    }

    void EditorGizmoRenderer::PublishPoseWorld(
        const std::array<EditorPoseMarkerTransform, kMaxPoseMarkers>& markers,
        std::size_t markerCount,
        const EditorGizmoTransform& gizmo,
        const EditorPoseSemanticGuide& semanticGuide,
        std::uint32_t actorFormId,
        EditorGizmoMode mode,
        bool gizmoVisible) noexcept
    {
        std::scoped_lock lock(mutex_);
        poseMarkers_ = markers;
        poseMarkerCount_ = std::min(markerCount, poseMarkers_.size());
        poseGizmoTransform_ = gizmo;
        poseSemanticGuide_ = semanticGuide;
        poseActorFormId_ = actorFormId;
        poseGizmoMode_ = mode;
        poseVisible_ = actorFormId != 0 && poseMarkerCount_ != 0;
        poseGizmoVisible_ = poseVisible_ && gizmoVisible;
    }

    bool EditorGizmoRenderer::GetScreenSnapshot(EditorGizmoScreenSnapshot& out) noexcept
    {
        std::scoped_lock lock(mutex_);
        out = screenSnapshot_;
        return out.valid;
    }

    bool EditorGizmoRenderer::PickPoseMarker(
        float screenX, float screenY,
        std::uint32_t actorFormId,
        EditorPosePickResult& out) noexcept
    {
        out = {};
        std::array<EditorPoseMarkerTransform, kMaxPoseMarkers> markers{};
        std::size_t markerCount{};
        std::array<float, 16> projViewData{};
        float viewportX{}, viewportY{}, viewportWidth{}, viewportHeight{};
        float backBufferWidth{}, backBufferHeight{};
        {
            std::scoped_lock lock(mutex_);
            if (!presentedPoseProjectionValid_ ||
                presentedPoseActorFormId_ == 0 ||
                presentedPoseActorFormId_ != actorFormId)
                return false;
            markers = presentedPoseMarkers_;
            markerCount = presentedPoseMarkerCount_;
            projViewData = presentedPoseProjView_;
            viewportX = presentedPoseViewportX_;
            viewportY = presentedPoseViewportY_;
            viewportWidth = presentedPoseViewportWidth_;
            viewportHeight = presentedPoseViewportHeight_;
            backBufferWidth = presentedPoseBackBufferWidth_;
            backBufferHeight = presentedPoseBackBufferHeight_;
        }

        MatrixBuffer projView{};
        std::copy(projViewData.begin(), projViewData.end(), std::begin(projView.m));
        D3D11_VIEWPORT viewport{};
        viewport.TopLeftX = viewportX;
        viewport.TopLeftY = viewportY;
        viewport.Width = viewportWidth;
        viewport.Height = viewportHeight;
        viewport.MinDepth = 0.0F;
        viewport.MaxDepth = 1.0F;

        out.projectionReady = true;
        const float mouseX = std::clamp(screenX, 0.0F, 1.0F) * backBufferWidth;
        const float mouseY = std::clamp(screenY, 0.0F, 1.0F) * backBufferHeight;
        constexpr float kAcquirePixels = 8.0F;
        constexpr float kAcquireSq = kAcquirePixels * kAcquirePixels;
        bool haveExact = false;
        float bestDistanceSq = std::numeric_limits<float>::max();
        float bestDepth = std::numeric_limits<float>::max();

        for (std::size_t markerIndex = 0; markerIndex < markerCount; ++markerIndex) {
            const auto& marker = markers[markerIndex];
            if (marker.catalogIndex == 0xFFFFu ||
                marker.meshIndex >= GeneratedPoseBoneHelpers::Meshes.size())
                continue;
            const auto& mesh = GeneratedPoseBoneHelpers::Meshes[marker.meshIndex];
            MatrixBuffer model{};
            FillModel(model, marker.transform);

            for (std::size_t tri = 0; tri + 2 < mesh.count; tri += 3) {
                const auto& va = GeneratedPoseBoneHelpers::Vertices[mesh.first + tri];
                const auto& vb = GeneratedPoseBoneHelpers::Vertices[mesh.first + tri + 1];
                const auto& vc = GeneratedPoseBoneHelpers::Vertices[mesh.first + tri + 2];
                float ax{}, ay{}, ad{}, bx{}, by{}, bd{}, cx{}, cy{}, cd{};
                if (!ProjectGpuPoint(model, projView, va.x, va.y, va.z,
                        viewport, backBufferWidth, backBufferHeight, ax, ay, &ad) ||
                    !ProjectGpuPoint(model, projView, vb.x, vb.y, vb.z,
                        viewport, backBufferWidth, backBufferHeight, bx, by, &bd) ||
                    !ProjectGpuPoint(model, projView, vc.x, vc.y, vc.z,
                        viewport, backBufferWidth, backBufferHeight, cx, cy, &cd))
                    continue;
                ax *= backBufferWidth; ay *= backBufferHeight;
                bx *= backBufferWidth; by *= backBufferHeight;
                cx *= backBufferWidth; cy *= backBufferHeight;

                const bool exact = PointInTriangle(
                    mouseX, mouseY, ax, ay, bx, by, cx, cy);
                float distanceSq = 0.0F;
                if (!exact) {
                    distanceSq = std::min({
                        PixelSegmentDistanceSq(mouseX, mouseY, ax, ay, bx, by),
                        PixelSegmentDistanceSq(mouseX, mouseY, bx, by, cx, cy),
                        PixelSegmentDistanceSq(mouseX, mouseY, cx, cy, ax, ay)
                    });
                    if (distanceSq > kAcquireSq || haveExact)
                        continue;
                }

                const float depth = (ad + bd + cd) / 3.0F;
                const bool better = exact
                    ? (!haveExact || depth < bestDepth)
                    : (!haveExact &&
                       (distanceSq < bestDistanceSq ||
                        (std::abs(distanceSq - bestDistanceSq) < 0.001F && depth < bestDepth)));
                if (!better)
                    continue;

                haveExact = haveExact || exact;
                bestDistanceSq = exact ? 0.0F : distanceSq;
                bestDepth = depth;
                out.catalogIndex = marker.catalogIndex;
                out.marker = marker;
                out.screenDistanceSq = bestDistanceSq;
                out.depth = depth;
                out.exactSurface = exact;
                out.valid = true;
            }
        }
        return out.valid;
    }

    bool EditorGizmoRenderer::GetPresentedPoseMarker(
        std::uint16_t markerId, std::uint32_t actorFormId,
        EditorPoseMarkerTransform& out) noexcept
    {
        out = {};
        std::scoped_lock lock(mutex_);
        if (!presentedPoseProjectionValid_ || !actorFormId ||
            presentedPoseActorFormId_ != actorFormId) return false;
        for (std::size_t i = 0; i < presentedPoseMarkerCount_; ++i) {
            if (presentedPoseMarkers_[i].catalogIndex == markerId) {
                out = presentedPoseMarkers_[i];
                return true;
            }
        }
        return false;
    }

    bool EditorGizmoRenderer::PickPoseSemanticGuide(
        float screenX, float screenY,
        std::uint32_t actorFormId,
        EditorPoseSemanticPickResult& out) noexcept
    {
        out = {};
        EditorPoseSemanticGuide guide{};
        std::array<float, 16> projViewData{};
        float viewportX{}, viewportY{}, viewportWidth{}, viewportHeight{};
        float backBufferWidth{}, backBufferHeight{};
        {
            std::scoped_lock lock(mutex_);
            if (!presentedPoseProjectionValid_ ||
                presentedPoseActorFormId_ == 0 ||
                presentedPoseActorFormId_ != actorFormId) {
                return false;
            }
            guide = presentedPoseSemanticGuide_;
            projViewData = presentedPoseProjView_;
            viewportX = presentedPoseViewportX_;
            viewportY = presentedPoseViewportY_;
            viewportWidth = presentedPoseViewportWidth_;
            viewportHeight = presentedPoseViewportHeight_;
            backBufferWidth = presentedPoseBackBufferWidth_;
            backBufferHeight = presentedPoseBackBufferHeight_;
        }

        out.projectionReady = true;
        if (!guide.visible ||
            backBufferWidth <= 0.0F ||
            backBufferHeight <= 0.0F ||
            viewportWidth <= 0.0F ||
            viewportHeight <= 0.0F) {
            return false;
        }

        MatrixBuffer projView{};
        std::copy(
            projViewData.begin(),
            projViewData.end(),
            std::begin(projView.m));
        MatrixBuffer model{};
        FillModel(model, guide.transform);

        D3D11_VIEWPORT viewport{};
        viewport.TopLeftX = viewportX;
        viewport.TopLeftY = viewportY;
        viewport.Width = viewportWidth;
        viewport.Height = viewportHeight;
        viewport.MinDepth = 0.0F;
        viewport.MaxDepth = 1.0F;

        const float mouseX =
            std::clamp(screenX, 0.0F, 1.0F) *
            backBufferWidth;
        const float mouseY =
            std::clamp(screenY, 0.0F, 1.0F) *
            backBufferHeight;

        // R45P3S: the visible semantic line is only one D3D pixel wide.
        // Use a generous acquisition corridor around that exact presented line;
        // once acquired, ActorPoseRuntime keeps the axis captured until mouse-up.
        constexpr float kAcquirePixels = 24.0F;
        constexpr float kAcquireSq =
            kAcquirePixels * kAcquirePixels;
        float bestDistanceSq =
            std::numeric_limits<float>::max();

        const auto localPoint =
            [](std::size_t axis,
               float angle,
               float radius) noexcept {
                std::array<float, 3> value{};
                const std::size_t uAxis =
                    (axis + 1U) % 3U;
                const std::size_t vAxis =
                    (axis + 2U) % 3U;
                value[uAxis] =
                    std::cos(angle) * radius;
                value[vAxis] =
                    std::sin(angle) * radius;
                return value;
            };

        for (std::size_t axis = 0;
             axis < 3;
             ++axis) {
            if (!guide.axisVisible[axis])
                continue;

            const float radius =
                (guide.kind[axis] ==
                        EditorPoseSemanticKind::Twist
                    ? 0.67F
                    : 0.84F) *
                std::max(1.0F, guide.radiusMultiplier[axis]);
            const float start =
                guide.arcStart[axis];
            const float end =
                guide.arcEnd[axis];
            const float span =
                std::max(0.001F, end - start);
            const int segments =
                std::max(
                    12,
                    static_cast<int>(
                        std::ceil(
                            38.0F * span /
                            3.14159265358979323846F)));

            float previousX{};
            float previousY{};
            bool havePrevious = false;
            float arcBest =
                std::numeric_limits<float>::max();

            for (int segment = 0;
                 segment <= segments;
                 ++segment) {
                const float t =
                    static_cast<float>(segment) /
                    static_cast<float>(segments);
                const float angle =
                    start + span * t;
                const auto p =
                    localPoint(axis, angle, radius);
                float sx{}, sy{};
                if (!ProjectGpuPoint(
                        model, projView,
                        p[0], p[1], p[2],
                        viewport,
                        backBufferWidth,
                        backBufferHeight,
                        sx, sy)) {
                    havePrevious = false;
                    continue;
                }
                sx *= backBufferWidth;
                sy *= backBufferHeight;

                if (havePrevious) {
                    arcBest = std::min(
                        arcBest,
                        PixelSegmentDistanceSq(
                            mouseX, mouseY,
                            previousX, previousY,
                            sx, sy));
                }
                previousX = sx;
                previousY = sy;
                havePrevious = true;
            }

            // The visible current-value cross is also a valid grab surface.
            const auto inner =
                localPoint(
                    axis,
                    guide.current[axis],
                    radius - 0.055F);
            const auto outer =
                localPoint(
                    axis,
                    guide.current[axis],
                    radius + 0.055F);
            float ix{}, iy{}, ox{}, oy{};
            if (ProjectGpuPoint(
                    model, projView,
                    inner[0], inner[1], inner[2],
                    viewport,
                    backBufferWidth,
                    backBufferHeight,
                    ix, iy) &&
                ProjectGpuPoint(
                    model, projView,
                    outer[0], outer[1], outer[2],
                    viewport,
                    backBufferWidth,
                    backBufferHeight,
                    ox, oy)) {
                ix *= backBufferWidth;
                iy *= backBufferHeight;
                ox *= backBufferWidth;
                oy *= backBufferHeight;
                arcBest = std::min(
                    arcBest,
                    PixelSegmentDistanceSq(
                        mouseX, mouseY,
                        ix, iy, ox, oy));
            }

            if (arcBest <= kAcquireSq &&
                arcBest < bestDistanceSq) {
                bestDistanceSq = arcBest;
                out.axis =
                    static_cast<std::uint8_t>(axis);
                out.screenDistanceSq = arcBest;
                out.valid = true;
            }
        }

        return out.valid;
    }

    bool EditorGizmoRenderer::PickPoseTechnicalGizmo(
        float screenX, float screenY,
        std::uint32_t actorFormId,
        EditorPoseTechnicalGizmoPickResult& out) noexcept
    {
        out = {};
        EditorGizmoTransform gizmo{};
        EditorGizmoMode mode{ EditorGizmoMode::Rotate };
        bool gizmoVisible = false;
        std::array<float, 16> projViewData{};
        float viewportX{}, viewportY{}, viewportWidth{}, viewportHeight{};
        float backBufferWidth{}, backBufferHeight{};
        {
            std::scoped_lock lock(mutex_);
            if (!presentedPoseProjectionValid_ ||
                presentedPoseActorFormId_ == 0 ||
                presentedPoseActorFormId_ != actorFormId) {
                return false;
            }
            gizmo = presentedPoseGizmoTransform_;
            mode = presentedPoseGizmoMode_;
            gizmoVisible = presentedPoseGizmoVisible_;
            projViewData = presentedPoseProjView_;
            viewportX = presentedPoseViewportX_;
            viewportY = presentedPoseViewportY_;
            viewportWidth = presentedPoseViewportWidth_;
            viewportHeight = presentedPoseViewportHeight_;
            backBufferWidth = presentedPoseBackBufferWidth_;
            backBufferHeight = presentedPoseBackBufferHeight_;
        }

        out.projectionReady = true;
        if (!gizmoVisible ||
            backBufferWidth <= 0.0F ||
            backBufferHeight <= 0.0F ||
            viewportWidth <= 0.0F ||
            viewportHeight <= 0.0F) {
            return false;
        }

        MatrixBuffer projView{};
        std::copy(
            projViewData.begin(),
            projViewData.end(),
            std::begin(projView.m));
        MatrixBuffer model{};
        FillModel(model, gizmo);

        D3D11_VIEWPORT viewport{};
        viewport.TopLeftX = viewportX;
        viewport.TopLeftY = viewportY;
        viewport.Width = viewportWidth;
        viewport.Height = viewportHeight;
        viewport.MinDepth = 0.0F;
        viewport.MaxDepth = 1.0F;

        const float mouseX =
            std::clamp(screenX, 0.0F, 1.0F) *
            backBufferWidth;
        const float mouseY =
            std::clamp(screenY, 0.0F, 1.0F) *
            backBufferHeight;

        // R45P4T: technical Pose gizmos are picked from the exact triangle mesh
        // and D3D projection that were presented. The visible gizmo therefore
        // owns input before any helper behind it can be considered.
        constexpr float kAcquirePixels = 20.0F;
        constexpr float kAcquireSq =
            kAcquirePixels * kAcquirePixels;
        constexpr float kProtectPixels = 28.0F;
        constexpr float kProtectSq =
            kProtectPixels * kProtectPixels;

        bool haveExact = false;
        float bestDistanceSq =
            std::numeric_limits<float>::max();
        float bestDepth =
            std::numeric_limits<float>::max();

        const auto evaluateMesh =
            [&](const auto& mesh) noexcept {
                for (std::size_t tri = 0;
                     tri + 2 < mesh.size();
                     tri += 3) {
                    const auto& va = mesh[tri];
                    const auto& vb = mesh[tri + 1];
                    const auto& vc = mesh[tri + 2];

                    const float alpha =
                        (va.a + vb.a + vc.a) / 3.0F;
                    if (!std::isfinite(alpha) ||
                        alpha <= 0.05F) {
                        continue;
                    }

                    const float red =
                        (va.r + vb.r + vc.r) / 3.0F;
                    const float green =
                        (va.g + vb.g + vc.g) / 3.0F;
                    const float blue =
                        (va.b + vb.b + vc.b) / 3.0F;
                    const float dominant =
                        std::max({ red, green, blue });
                    if (!std::isfinite(dominant) ||
                        dominant <= 0.10F) {
                        continue;
                    }

                    std::uint8_t axis = 0U;
                    if (green > red && green >= blue)
                        axis = 1U;
                    else if (blue > red && blue > green)
                        axis = 2U;

                    float ax{}, ay{}, ad{};
                    float bx{}, by{}, bd{};
                    float cx{}, cy{}, cd{};
                    if (!ProjectGpuPoint(
                            model, projView,
                            va.x, va.y, va.z,
                            viewport,
                            backBufferWidth,
                            backBufferHeight,
                            ax, ay, &ad) ||
                        !ProjectGpuPoint(
                            model, projView,
                            vb.x, vb.y, vb.z,
                            viewport,
                            backBufferWidth,
                            backBufferHeight,
                            bx, by, &bd) ||
                        !ProjectGpuPoint(
                            model, projView,
                            vc.x, vc.y, vc.z,
                            viewport,
                            backBufferWidth,
                            backBufferHeight,
                            cx, cy, &cd)) {
                        continue;
                    }

                    ax *= backBufferWidth;
                    ay *= backBufferHeight;
                    bx *= backBufferWidth;
                    by *= backBufferHeight;
                    cx *= backBufferWidth;
                    cy *= backBufferHeight;

                    const bool exact =
                        PointInTriangle(
                            mouseX, mouseY,
                            ax, ay, bx, by, cx, cy);
                    const float distanceSq =
                        exact
                            ? 0.0F
                            : std::min({
                                  PixelSegmentDistanceSq(
                                      mouseX, mouseY,
                                      ax, ay, bx, by),
                                  PixelSegmentDistanceSq(
                                      mouseX, mouseY,
                                      bx, by, cx, cy),
                                  PixelSegmentDistanceSq(
                                      mouseX, mouseY,
                                      cx, cy, ax, ay)
                              });

                    if (exact ||
                        distanceSq <= kProtectSq) {
                        out.protectedZone = true;
                    }
                    if (!exact &&
                        distanceSq > kAcquireSq) {
                        continue;
                    }

                    const float depth =
                        (ad + bd + cd) / 3.0F;
                    const bool better =
                        exact
                            ? (!haveExact ||
                               depth < bestDepth)
                            : (!haveExact &&
                               (distanceSq <
                                    bestDistanceSq ||
                                (std::abs(
                                     distanceSq -
                                     bestDistanceSq) <
                                     0.001F &&
                                 depth < bestDepth)));
                    if (!better)
                        continue;

                    haveExact =
                        haveExact || exact;
                    bestDistanceSq =
                        exact ? 0.0F : distanceSq;
                    bestDepth = depth;
                    out.axis = axis;
                    out.screenDistanceSq =
                        bestDistanceSq;
                    out.valid = true;
                }
            };

        switch (mode) {
        case EditorGizmoMode::Move:
            evaluateMesh(GeneratedGizmo::Translate);
            break;
        case EditorGizmoMode::Scale:
            evaluateMesh(GeneratedGizmo::Scale);
            break;
        case EditorGizmoMode::Rotate:
        default:
            evaluateMesh(GeneratedGizmo::Rotate);
            break;
        }

        return out.valid;
    }

    bool EditorGizmoRenderer::PickWorldTechnicalGizmo(
        float screenX, float screenY,
        std::uint32_t formId,
        EditorWorldGizmoPickResult& out) noexcept
    {
        out = {};
        EditorGizmoTransform gizmo{};
        EditorGizmoMode mode{ EditorGizmoMode::Rotate };
        bool gizmoVisible = false;
        std::array<float, 16> projViewData{};
        float viewportX{}, viewportY{}, viewportWidth{}, viewportHeight{};
        float backBufferWidth{}, backBufferHeight{};
        {
            std::scoped_lock lock(mutex_);
            if (!presentedWorldProjectionValid_ ||
                presentedWorldFormId_ == 0 ||
                presentedWorldFormId_ != formId) {
                return false;
            }
            gizmo = presentedWorldGizmoTransform_;
            mode = presentedWorldGizmoMode_;
            gizmoVisible = visible_ && formId_ == formId && mode_ == mode && worldXray_;
            projViewData = presentedWorldProjView_;
            viewportX = presentedWorldViewportX_;
            viewportY = presentedWorldViewportY_;
            viewportWidth = presentedWorldViewportWidth_;
            viewportHeight = presentedWorldViewportHeight_;
            backBufferWidth = presentedWorldBackBufferWidth_;
            backBufferHeight = presentedWorldBackBufferHeight_;
        }

        out.projectionReady = gizmoVisible;
        if (!gizmoVisible ||
            backBufferWidth <= 0.0F ||
            backBufferHeight <= 0.0F ||
            viewportWidth <= 0.0F ||
            viewportHeight <= 0.0F) {
            return false;
        }

        MatrixBuffer projView{};
        std::copy(
            projViewData.begin(),
            projViewData.end(),
            std::begin(projView.m));
        MatrixBuffer model{};
        FillModel(model, gizmo);

        D3D11_VIEWPORT viewport{};
        viewport.TopLeftX = viewportX;
        viewport.TopLeftY = viewportY;
        viewport.Width = viewportWidth;
        viewport.Height = viewportHeight;
        viewport.MinDepth = 0.0F;
        viewport.MaxDepth = 1.0F;

        const float mouseX =
            std::clamp(screenX, 0.0F, 1.0F) *
            backBufferWidth;
        const float mouseY =
            std::clamp(screenY, 0.0F, 1.0F) *
            backBufferHeight;

        // R45W2: technical World gizmos are picked from the exact triangle mesh
        // and D3D projection that were presented. The visible gizmo therefore
        // owns input before any helper behind it can be considered.
        constexpr float kAcquirePixels = Cinema::Control::GeneralWorldEditorPolicy::kAcquirePixels;
        constexpr float kAcquireSq =
            kAcquirePixels * kAcquirePixels;
        constexpr float kProtectPixels = Cinema::Control::GeneralWorldEditorPolicy::kProtectPixels;
        constexpr float kProtectSq =
            kProtectPixels * kProtectPixels;

        bool haveExact = false;
        float bestDistanceSq =
            std::numeric_limits<float>::max();
        float bestDepth =
            std::numeric_limits<float>::max();

        const auto evaluateMesh =
            [&](const auto& mesh) noexcept {
                for (std::size_t tri = 0;
                     tri + 2 < mesh.size();
                     tri += 3) {
                    const auto& va = mesh[tri];
                    const auto& vb = mesh[tri + 1];
                    const auto& vc = mesh[tri + 2];

                    const float alpha =
                        (va.a + vb.a + vc.a) / 3.0F;
                    if (!std::isfinite(alpha) ||
                        alpha <= 0.05F) {
                        continue;
                    }

                    const float red =
                        (va.r + vb.r + vc.r) / 3.0F;
                    const float green =
                        (va.g + vb.g + vc.g) / 3.0F;
                    const float blue =
                        (va.b + vb.b + vc.b) / 3.0F;
                    const float dominant =
                        std::max({ red, green, blue });
                    if (!std::isfinite(dominant) ||
                        dominant <= 0.10F) {
                        continue;
                    }

                    const auto handle = Cinema::Control::GeneralWorldEditorPolicy::ClassifyHandle(
                        mode == EditorGizmoMode::Yaw ? 1U : static_cast<std::uint8_t>(mode), red, green, blue);
                    if (!handle || (mode == EditorGizmoMode::Yaw && handle != 9U)) continue;

                    float ax{}, ay{}, ad{};
                    float bx{}, by{}, bd{};
                    float cx{}, cy{}, cd{};
                    if (!ProjectGpuPoint(
                            model, projView,
                            va.x, va.y, va.z,
                            viewport,
                            backBufferWidth,
                            backBufferHeight,
                            ax, ay, &ad) ||
                        !ProjectGpuPoint(
                            model, projView,
                            vb.x, vb.y, vb.z,
                            viewport,
                            backBufferWidth,
                            backBufferHeight,
                            bx, by, &bd) ||
                        !ProjectGpuPoint(
                            model, projView,
                            vc.x, vc.y, vc.z,
                            viewport,
                            backBufferWidth,
                            backBufferHeight,
                            cx, cy, &cd)) {
                        continue;
                    }

                    ax *= backBufferWidth;
                    ay *= backBufferHeight;
                    bx *= backBufferWidth;
                    by *= backBufferHeight;
                    cx *= backBufferWidth;
                    cy *= backBufferHeight;

                    const bool exact =
                        PointInTriangle(
                            mouseX, mouseY,
                            ax, ay, bx, by, cx, cy);
                    const float distanceSq =
                        exact
                            ? 0.0F
                            : std::min({
                                  PixelSegmentDistanceSq(
                                      mouseX, mouseY,
                                      ax, ay, bx, by),
                                  PixelSegmentDistanceSq(
                                      mouseX, mouseY,
                                      bx, by, cx, cy),
                                  PixelSegmentDistanceSq(
                                      mouseX, mouseY,
                                      cx, cy, ax, ay)
                              });

                    if (exact ||
                        distanceSq <= kProtectSq) {
                        out.protectedZone = true;
                    }
                    if (!exact &&
                        distanceSq > kAcquireSq) {
                        continue;
                    }

                    const float depth =
                        (ad + bd + cd) / 3.0F;
                    const bool better =
                        exact
                            ? (!haveExact ||
                               depth < bestDepth)
                            : (!haveExact &&
                               (distanceSq <
                                    bestDistanceSq ||
                                (std::abs(
                                     distanceSq -
                                     bestDistanceSq) <
                                     0.001F &&
                                 depth < bestDepth)));
                    if (!better)
                        continue;

                    haveExact =
                        haveExact || exact;
                    bestDistanceSq =
                        exact ? 0.0F : distanceSq;
                    bestDepth = depth;
                    out.handle = handle;
                    out.screenDistanceSq =
                        bestDistanceSq;
                    out.valid = true;
                }
            };

        switch (mode) {
        case EditorGizmoMode::Move:
            evaluateMesh(GeneratedGizmo::Translate);
            break;
        case EditorGizmoMode::Scale:
            evaluateMesh(GeneratedGizmo::Scale);
            break;
        case EditorGizmoMode::Rotate:
        default:
            evaluateMesh(GeneratedGizmo::Rotate);
            break;
        }

        out.pixelWidth = backBufferWidth;
        out.pixelHeight = backBufferHeight;
        out.worldExtent = 480.0F * gizmo.scale;
        out.projection = projViewData;
        out.viewport = { viewportX, viewportY, viewportWidth, viewportHeight };
        out.worldPivot = { gizmo.x, gizmo.y, gizmo.z };
        const bool pivotReady = ProjectGpuPoint(model, projView, 0, 0, 0, viewport,
            backBufferWidth, backBufferHeight, out.pivotX, out.pivotY);
        if (!pivotReady) { out.valid = false; return false; }
        constexpr float axes[3][3]{ { 480, 0, 0 }, { 0, 480, 0 }, { 0, 0, 480 } };
        for (std::size_t axis = 0; axis < 3; ++axis)
            out.axisVisible[axis] = ProjectGpuPoint(model, projView, axes[axis][0], axes[axis][1],
                axes[axis][2], viewport, backBufferWidth, backBufferHeight,
                out.axisX[axis], out.axisY[axis]);
        return out.valid;
    }

    void EditorGizmoRenderer::Clear() noexcept
    {
        std::scoped_lock lock(mutex_);
        visible_ = false;
        presentedWorldProjectionValid_ = false;
        presentedWorldFormId_ = 0;
        worldXray_ = false;
        formId_ = 0;
        screenSnapshot_.valid = false;
    }

    void EditorGizmoRenderer::ClearPose() noexcept
    {
        std::scoped_lock lock(mutex_);
        poseVisible_ = false;
        poseGizmoVisible_ = false;
        poseActorFormId_ = 0;
        poseMarkerCount_ = 0;
        presentedPoseActorFormId_ = 0;
        presentedPoseMarkerCount_ = 0;
        presentedPoseGizmoTransform_ = {};
        presentedPoseGizmoMode_ = EditorGizmoMode::Rotate;
        presentedPoseGizmoVisible_ = false;
        presentedPoseSemanticGuide_ = {};
        presentedPoseProjectionValid_ = false;
    }

    long __stdcall EditorGizmoRenderer::PresentHook(
        void* swapChain,
        unsigned int syncInterval,
        unsigned int flags) noexcept
    {
        auto& self = GetSingleton();
        (void)self.Render(swapChain);
        auto* impl = self.impl_;
        if (!impl || !impl->originalPresent) return 0;
        return impl->originalPresent(
            reinterpret_cast<IDXGISwapChain*>(swapChain), syncInterval, flags);
    }

    bool EditorGizmoRenderer::EnsureDeviceObjects(void* swapChain) noexcept
    {
        if (!impl_ || !swapChain) return false;
        if (impl_->device && impl_->context && impl_->translateBuffer && impl_->rotateBuffer && impl_->yawBuffer &&
            impl_->scaleBuffer && impl_->poseHelperBuffer && impl_->poseHelperSelectedBuffer &&
            impl_->poseAnatomyHelperBuffer && impl_->poseAnatomyHelperSelectedBuffer &&
            impl_->poseSemanticGuideBuffer &&
            impl_->perObjectBuffer && impl_->perFrameBuffer && impl_->vertexShader &&
            impl_->pixelShader && impl_->inputLayout && impl_->depthState &&
            impl_->poseXrayDepthState && impl_->blendState && impl_->rasterState) {
            return true;
        }
        auto* swap = reinterpret_cast<IDXGISwapChain*>(swapChain);
        if (FAILED(swap->GetDevice(__uuidof(ID3D11Device),
                reinterpret_cast<void**>(&impl_->device))) || !impl_->device) {
            return false;
        }
        impl_->device->GetImmediateContext(&impl_->context);
        if (!impl_->context) return false;

        ID3DBlob* vsBlob{};
        ID3DBlob* psBlob{};
        ID3DBlob* errors{};
        constexpr UINT compileFlags =
            D3DCOMPILE_ENABLE_STRICTNESS |
            D3DCOMPILE_OPTIMIZATION_LEVEL3 |
            D3DCOMPILE_PACK_MATRIX_COLUMN_MAJOR;

        auto hr = D3DCompile(
            kVertexShader, std::strlen(kVertexShader), "CinemaEditorWorldGizmoVS",
            nullptr, nullptr, "main", "vs_5_0", compileFlags, 0,
            &vsBlob, &errors);
        if (FAILED(hr)) {
            if (errors) {
                spdlog::error("M1_EDITOR_GIZMO shader=VS_FAIL text={}",
                    static_cast<const char*>(errors->GetBufferPointer()));
            }
            SafeRelease(errors);
            SafeRelease(vsBlob);
            return false;
        }
        SafeRelease(errors);
        hr = D3DCompile(
            kPixelShader, std::strlen(kPixelShader), "CinemaEditorWorldGizmoPS",
            nullptr, nullptr, "main", "ps_5_0", compileFlags, 0,
            &psBlob, &errors);
        if (FAILED(hr)) {
            if (errors) {
                spdlog::error("M1_EDITOR_GIZMO shader=PS_FAIL text={}",
                    static_cast<const char*>(errors->GetBufferPointer()));
            }
            SafeRelease(errors);
            SafeRelease(vsBlob);
            SafeRelease(psBlob);
            return false;
        }
        SafeRelease(errors);

        if (FAILED(impl_->device->CreateVertexShader(
                vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(),
                nullptr, &impl_->vertexShader)) ||
            FAILED(impl_->device->CreatePixelShader(
                psBlob->GetBufferPointer(), psBlob->GetBufferSize(),
                nullptr, &impl_->pixelShader))) {
            SafeRelease(vsBlob);
            SafeRelease(psBlob);
            return false;
        }
        const D3D11_INPUT_ELEMENT_DESC layout[]{
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
                D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12,
                D3D11_INPUT_PER_VERTEX_DATA, 0 }
        };
        hr = impl_->device->CreateInputLayout(
            layout, 2, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(),
            &impl_->inputLayout);
        SafeRelease(vsBlob);
        SafeRelease(psBlob);
        if (FAILED(hr)) return false;

        if (!CreateMeshBuffer(impl_->device,
                GeneratedGizmo::Translate, &impl_->translateBuffer) ||
            !CreateMeshBuffer(impl_->device,
                GeneratedGizmo::Rotate, &impl_->rotateBuffer) ||
            !CreateYawMeshBuffer(impl_->device, &impl_->yawBuffer, impl_->yawVertexCount) ||
            !CreateMeshBuffer(impl_->device,
                GeneratedGizmo::Scale, &impl_->scaleBuffer) ||
            !CreateMeshBuffer(impl_->device,
                GeneratedPoseBoneHelpers::Vertices, &impl_->poseHelperBuffer) ||
            !CreateMeshBuffer(impl_->device,
                GeneratedPoseBoneHelpers::SelectedVertices, &impl_->poseHelperSelectedBuffer) ||
            !CreateMeshBufferAlphaScale(
                impl_->device,
                GeneratedPoseBoneHelpers::Vertices,
                0.62F,
                &impl_->poseAnatomyHelperBuffer) ||
            !CreateMeshBufferAlphaScale(
                impl_->device,
                GeneratedPoseBoneHelpers::SelectedVertices,
                0.67F,
                &impl_->poseAnatomyHelperSelectedBuffer)) {
            return false;
        }
        D3D11_BUFFER_DESC semanticGuide{};
        semanticGuide.ByteWidth =
            static_cast<UINT>(sizeof(GpuVertex) * 2048U);
        semanticGuide.Usage = D3D11_USAGE_DYNAMIC;
        semanticGuide.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        semanticGuide.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(impl_->device->CreateBuffer(
                &semanticGuide, nullptr,
                &impl_->poseSemanticGuideBuffer))) {
            return false;
        }

        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = sizeof(MatrixBuffer);
        cb.Usage = D3D11_USAGE_DYNAMIC;
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(impl_->device->CreateBuffer(&cb, nullptr, &impl_->perObjectBuffer)) ||
            FAILED(impl_->device->CreateBuffer(&cb, nullptr, &impl_->perFrameBuffer))) {
            return false;
        }
        D3D11_DEPTH_STENCIL_DESC ds{};
        ds.DepthEnable = TRUE;
        ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        ds.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        if (FAILED(impl_->device->CreateDepthStencilState(&ds, &impl_->depthState))) {
            return false;
        }

        // SOMBodyPoseStudio default authoring presentation: Bone Helper X-Ray ON
        // and technical gizmo rendered without scene-depth rejection.
        D3D11_DEPTH_STENCIL_DESC poseDs{};
        poseDs.DepthEnable = FALSE;
        poseDs.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        poseDs.DepthFunc = D3D11_COMPARISON_ALWAYS;
        if (FAILED(impl_->device->CreateDepthStencilState(
                &poseDs, &impl_->poseXrayDepthState))) {
            return false;
        }

        D3D11_BLEND_DESC blend{};
        blend.RenderTarget[0].BlendEnable = FALSE;
        blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(impl_->device->CreateBlendState(&blend, &impl_->blendState))) {
            return false;
        }

        // R45P3V: Bone Helper vertices already carry deliberate alpha
        // (normal 0.18 / selected 0.42). Use that alpha instead of the old
        // opaque X-Ray presentation.
        D3D11_BLEND_DESC helperBlend{};
        helperBlend.RenderTarget[0].BlendEnable = TRUE;
        helperBlend.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        helperBlend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        helperBlend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        helperBlend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        helperBlend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        helperBlend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        helperBlend.RenderTarget[0].RenderTargetWriteMask =
            D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(impl_->device->CreateBlendState(
                &helperBlend, &impl_->poseHelperBlendState))) {
            return false;
        }

        D3D11_RASTERIZER_DESC raster{};
        raster.FillMode = D3D11_FILL_SOLID;
        raster.CullMode = D3D11_CULL_NONE;
        raster.DepthClipEnable = TRUE;
        raster.MultisampleEnable = TRUE;
        raster.DepthBias = -2000;
        raster.DepthBiasClamp = 0.0F;
        raster.SlopeScaledDepthBias = 0.0F;
        if (FAILED(impl_->device->CreateRasterizerState(&raster, &impl_->rasterState))) {
            return false;
        }

        // Helper geometry must respect the actor/scene depth exactly. Do not
        // pull it toward the camera with the gizmo depth bias or it will bleed
        // through skin at shallow angles.
        D3D11_RASTERIZER_DESC helperRaster = raster;
        helperRaster.DepthBias = 0;
        if (FAILED(impl_->device->CreateRasterizerState(
                &helperRaster, &impl_->poseHelperRasterState))) {
            return false;
        }

        spdlog::info(
            "M1_EDITOR_GIZMO renderer=DEVICE_READY architecture=WORLD_MESH translateVertices={} rotateVertices={} scaleVertices={} poseHelperVertices={} modelCB=b0 cameraCB=b1 worldToCam=GPU gizmoDepth=SCENE_LESS_EQUAL gizmoDepthWrite=OFF gizmoDepthBias=-2000 helperDepth=SCENE_LESS_EQUAL anatomyDepth=XRAY helperDepthWrite=OFF helperDepthBias=0 helperAlpha=0.18/0.42 anatomyAlphaScale=0.62/0.67 cpuProjectVertices=0",
            GeneratedGizmo::Translate.size(), GeneratedGizmo::Rotate.size(), GeneratedGizmo::Scale.size(), GeneratedPoseBoneHelpers::Vertices.size());
        return true;
    }

    void EditorGizmoRenderer::ReleaseDeviceObjects() noexcept
    {
        if (!impl_) return;
        SafeRelease(impl_->poseHelperRasterState);
        SafeRelease(impl_->rasterState);
        SafeRelease(impl_->poseHelperBlendState);
        SafeRelease(impl_->blendState);
        SafeRelease(impl_->poseXrayDepthState);
        SafeRelease(impl_->depthState);
        SafeRelease(impl_->inputLayout);
        SafeRelease(impl_->pixelShader);
        SafeRelease(impl_->vertexShader);
        SafeRelease(impl_->perFrameBuffer);
        SafeRelease(impl_->perObjectBuffer);
        SafeRelease(impl_->poseSemanticGuideBuffer);
        SafeRelease(impl_->poseAnatomyHelperSelectedBuffer);
        SafeRelease(impl_->poseAnatomyHelperBuffer);
        SafeRelease(impl_->poseHelperSelectedBuffer);
        SafeRelease(impl_->poseHelperBuffer);
        SafeRelease(impl_->scaleBuffer);
        SafeRelease(impl_->rotateBuffer);
        SafeRelease(impl_->yawBuffer);
        SafeRelease(impl_->translateBuffer);
        SafeRelease(impl_->context);
        SafeRelease(impl_->device);
    }

    bool EditorGizmoRenderer::Render(void* swapChain) noexcept
    {
        EditorGizmoTransform transform{};
        std::uint32_t formId{};
        EditorGizmoMode mode{};
        bool gizmoVisible{}, worldXray{};
        std::array<EditorPoseMarkerTransform, kMaxPoseMarkers> poseMarkers{};
        std::size_t poseMarkerCount{};
        EditorGizmoTransform poseGizmoTransform{};
        EditorPoseSemanticGuide poseSemanticGuide{};
        std::uint32_t poseActorFormId{};
        EditorGizmoMode poseGizmoMode{};
        bool poseVisible{};
        bool poseGizmoVisible{};
        {
            std::scoped_lock lock(mutex_);
            gizmoVisible = visible_ && formId_ != 0;
            transform = transform_;
            worldXray = worldXray_;
            formId = formId_;
            mode = mode_;
            poseMarkers = poseMarkers_;
            poseMarkerCount = poseMarkerCount_;
            poseGizmoTransform = poseGizmoTransform_;
            poseSemanticGuide = poseSemanticGuide_;
            poseActorFormId = poseActorFormId_;
            poseGizmoMode = poseGizmoMode_;
            poseVisible = poseVisible_ && poseActorFormId_ != 0 && poseMarkerCount_ != 0;
            poseGizmoVisible = poseGizmoVisible_ && poseVisible;
        }

        if (!gizmoVisible && !poseVisible) return true;
        if (!EnsureDeviceObjects(swapChain)) return false;
        auto* camera = RE::Main::WorldRootCamera();
        if (!camera) return true;

        MatrixBuffer perFrame{};
        MatrixBuffer perObject{};
        FillProjView(perFrame, camera->GetRuntimeData().worldToCam);
        if (!UpdateBuffer(impl_->context, impl_->perFrameBuffer, &perFrame, sizeof(perFrame))) {
            return false;
        }
        if (gizmoVisible) {
            FillModel(perObject, transform);
            if (!UpdateBuffer(impl_->context, impl_->perObjectBuffer, &perObject, sizeof(perObject))) {
                return false;
            }
        }

        ID3D11RenderTargetView* oldRTV{};
        ID3D11DepthStencilView* oldDSV{};
        impl_->context->OMGetRenderTargets(1, &oldRTV, &oldDSV);
        if (!oldRTV) {
            SafeRelease(oldDSV);
            return true;
        }

        ID3D11BlendState* oldBlend{};
        float oldBlendFactor[4]{};
        UINT oldSampleMask{};
        impl_->context->OMGetBlendState(&oldBlend, oldBlendFactor, &oldSampleMask);

        ID3D11DepthStencilState* oldDepth{};
        UINT oldStencilRef{};
        impl_->context->OMGetDepthStencilState(&oldDepth, &oldStencilRef);

        ID3D11RasterizerState* oldRaster{};
        impl_->context->RSGetState(&oldRaster);

        ID3D11InputLayout* oldLayout{};
        impl_->context->IAGetInputLayout(&oldLayout);
        ID3D11Buffer* oldVB{};
        UINT oldStride{}, oldOffset{};
        impl_->context->IAGetVertexBuffers(0, 1, &oldVB, &oldStride, &oldOffset);
        D3D11_PRIMITIVE_TOPOLOGY oldTopology{};
        impl_->context->IAGetPrimitiveTopology(&oldTopology);

        ID3D11VertexShader* oldVS{};
        ID3D11PixelShader* oldPS{};
        ID3D11GeometryShader* oldGS{};
        ID3D11HullShader* oldHS{};
        ID3D11DomainShader* oldDS{};
        impl_->context->VSGetShader(&oldVS, nullptr, nullptr);
        impl_->context->PSGetShader(&oldPS, nullptr, nullptr);
        impl_->context->GSGetShader(&oldGS, nullptr, nullptr);
        impl_->context->HSGetShader(&oldHS, nullptr, nullptr);
        impl_->context->DSGetShader(&oldDS, nullptr, nullptr);

        ID3D11Buffer* oldVSConstant0{};
        ID3D11Buffer* oldVSConstant1{};
        impl_->context->VSGetConstantBuffers(0, 1, &oldVSConstant0);
        impl_->context->VSGetConstantBuffers(1, 1, &oldVSConstant1);

        UINT oldViewportCount = 1;
        D3D11_VIEWPORT oldViewport{};
        impl_->context->RSGetViewports(&oldViewportCount, &oldViewport);

        auto* swap = reinterpret_cast<IDXGISwapChain*>(swapChain);
        DXGI_SWAP_CHAIN_DESC swapDesc{};
        float backBufferWidth = 0.0F;
        float backBufferHeight = 0.0F;
        if (swap && SUCCEEDED(swap->GetDesc(&swapDesc))) {
            backBufferWidth = static_cast<float>(swapDesc.BufferDesc.Width);
            backBufferHeight = static_cast<float>(swapDesc.BufferDesc.Height);
        }
        if (oldViewportCount > 0) {
            if (backBufferWidth <= 0.0F) backBufferWidth = oldViewport.TopLeftX + oldViewport.Width;
            if (backBufferHeight <= 0.0F) backBufferHeight = oldViewport.TopLeftY + oldViewport.Height;
        }

        // R45W2: acquisition and drag basis consume exactly the presented World frame.
        if (gizmoVisible && worldXray && oldViewportCount > 0 &&
            backBufferWidth > 0 && backBufferHeight > 0) {
            std::scoped_lock lock(mutex_);
            presentedWorldGizmoTransform_ = transform;
            presentedWorldGizmoMode_ = mode;
            presentedWorldFormId_ = formId;
            std::copy(std::begin(perFrame.m), std::end(perFrame.m), presentedWorldProjView_.begin());
            presentedWorldViewportX_ = oldViewport.TopLeftX;
            presentedWorldViewportY_ = oldViewport.TopLeftY;
            presentedWorldViewportWidth_ = oldViewport.Width;
            presentedWorldViewportHeight_ = oldViewport.Height;
            presentedWorldBackBufferWidth_ = backBufferWidth;
            presentedWorldBackBufferHeight_ = backBufferHeight;
            presentedWorldProjectionValid_ = true;
        }

        // R45P3M: freeze the exact frame that is about to become visible. Pose
        // picking reads this copy, never a separately reconstructed NiCamera
        // projection from a later gameplay-thread moment.
        if (poseVisible && oldViewportCount > 0 &&
            backBufferWidth > 0.0F && backBufferHeight > 0.0F) {
            std::scoped_lock lock(mutex_);
            presentedPoseMarkers_ = poseMarkers;
            presentedPoseMarkerCount_ = poseMarkerCount;
            presentedPoseGizmoTransform_ = poseGizmoTransform;
            presentedPoseGizmoMode_ = poseGizmoMode;
            presentedPoseGizmoVisible_ = poseGizmoVisible;
            presentedPoseSemanticGuide_ = poseSemanticGuide;
            presentedPoseActorFormId_ = poseActorFormId;
            std::copy(std::begin(perFrame.m), std::end(perFrame.m), presentedPoseProjView_.begin());
            presentedPoseViewportX_ = oldViewport.TopLeftX;
            presentedPoseViewportY_ = oldViewport.TopLeftY;
            presentedPoseViewportWidth_ = oldViewport.Width;
            presentedPoseViewportHeight_ = oldViewport.Height;
            presentedPoseBackBufferWidth_ = backBufferWidth;
            presentedPoseBackBufferHeight_ = backBufferHeight;
            presentedPoseProjectionValid_ = true;
        }

        // R48N7R12: publish the exact screen-space X/Y/Z axes produced by the
        // same model/projection matrices and D3D viewport used for the visible gizmo.
        EditorGizmoScreenSnapshot gpuScreen{};
        gpuScreen.formId = formId;
        gpuScreen.mode = mode;
        if (gizmoVisible && mode == EditorGizmoMode::Move && oldViewportCount > 0) {
            const bool pivotOk = ProjectGpuPoint(perObject, perFrame, 0.0F, 0.0F, 0.0F,
                oldViewport, backBufferWidth, backBufferHeight, gpuScreen.pivotX, gpuScreen.pivotY);
            constexpr float kAxisEndLocal = 480.0F;
            const float localAxis[3][3]{
                { kAxisEndLocal, 0.0F, 0.0F },
                { 0.0F, kAxisEndLocal, 0.0F },
                { 0.0F, 0.0F, kAxisEndLocal }
            };
            bool anyAxis = false;
            if (pivotOk) {
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    const bool ok = ProjectGpuPoint(perObject, perFrame,
                        localAxis[axis][0], localAxis[axis][1], localAxis[axis][2],
                        oldViewport, backBufferWidth, backBufferHeight,
                        gpuScreen.axisX[axis], gpuScreen.axisY[axis]);
                    const float dx = gpuScreen.axisX[axis] - gpuScreen.pivotX;
                    const float dy = gpuScreen.axisY[axis] - gpuScreen.pivotY;
                    gpuScreen.axisVisible[axis] = ok && std::isfinite(dx) && std::isfinite(dy) &&
                        (dx * dx + dy * dy) > 1.0e-6F;
                    anyAxis = anyAxis || gpuScreen.axisVisible[axis];
                }
            }
            gpuScreen.valid = pivotOk && anyAxis;
        }
        {
            std::scoped_lock lock(mutex_);
            if (formId_ == formId && mode_ == mode && visible_) screenSnapshot_ = gpuScreen;
        }

        if (oldViewportCount > 0) {
            D3D11_VIEWPORT viewport = oldViewport;
            viewport.MinDepth = 0.0F;
            viewport.MaxDepth = 1.0F;
            impl_->context->RSSetViewports(1, &viewport);
        }

        impl_->context->OMSetRenderTargets(1, &oldRTV, oldDSV);
        impl_->context->OMSetDepthStencilState(impl_->depthState, oldStencilRef);
        constexpr float blendFactor[4]{ 0.0F, 0.0F, 0.0F, 0.0F };
        impl_->context->OMSetBlendState(impl_->blendState, blendFactor, 0xFFFFFFFFU);
        impl_->context->RSSetState(impl_->rasterState);

        const auto gizmoVertexCount = [&](EditorGizmoMode value) -> UINT {
            switch (value) {
            case EditorGizmoMode::Yaw: return impl_->yawVertexCount;
            case EditorGizmoMode::Move: return static_cast<UINT>(GeneratedGizmo::Translate.size());
            case EditorGizmoMode::Scale: return static_cast<UINT>(GeneratedGizmo::Scale.size());
            case EditorGizmoMode::Rotate:
            default: return static_cast<UINT>(GeneratedGizmo::Rotate.size());
            }
        };
        const auto gizmoBuffer = [&](EditorGizmoMode value) -> ID3D11Buffer* {
            switch (value) {
            case EditorGizmoMode::Yaw: return impl_->yawBuffer;
            case EditorGizmoMode::Move: return impl_->translateBuffer;
            case EditorGizmoMode::Scale: return impl_->scaleBuffer;
            case EditorGizmoMode::Rotate:
            default: return impl_->rotateBuffer;
            }
        };
        const UINT vertexCount = gizmoVertexCount(mode);
        UINT stride = sizeof(GpuVertex);
        UINT offset = 0;
        impl_->context->IASetInputLayout(impl_->inputLayout);
        impl_->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        impl_->context->PSSetShader(impl_->pixelShader, nullptr, 0);
        impl_->context->GSSetShader(nullptr, nullptr, 0);
        impl_->context->HSSetShader(nullptr, nullptr, 0);
        impl_->context->DSSetShader(nullptr, nullptr, 0);

        if (gizmoVisible) {
            ID3D11Buffer* meshBuffer = gizmoBuffer(mode);
            // GWE selected-object controls remain visible inside architecture.
            // Existing Lighting keeps its original scene-depth presentation.
            impl_->context->OMSetDepthStencilState(worldXray ? impl_->poseXrayDepthState : impl_->depthState, oldStencilRef);
            impl_->context->IASetVertexBuffers(0, 1, &meshBuffer, &stride, &offset);
            impl_->context->VSSetShader(impl_->vertexShader, nullptr, 0);
            impl_->context->VSSetConstantBuffers(0, 1, &impl_->perObjectBuffer);
            impl_->context->VSSetConstantBuffers(1, 1, &impl_->perFrameBuffer);
            impl_->context->Draw(vertexCount, 0);
        }

        // R45P3V: Pose helpers are translucent world geometry that respects
        // scene depth. They no longer behave like an X-Ray overlay through the
        // actor. Technical gizmos/semantic guides remain high-visibility.
        if (poseVisible) {
            impl_->context->OMSetDepthStencilState(
                impl_->depthState, oldStencilRef);
            impl_->context->OMSetBlendState(
                impl_->poseHelperBlendState, blendFactor, 0xFFFFFFFFU);
            impl_->context->RSSetState(
                impl_->poseHelperRasterState);
            impl_->context->VSSetShader(impl_->vertexShader, nullptr, 0);
            impl_->context->VSSetConstantBuffers(1, 1, &impl_->perFrameBuffer);

            for (std::size_t i = 0; i < poseMarkerCount; ++i) {
                const auto meshIndex = static_cast<std::size_t>(poseMarkers[i].meshIndex);
                if (meshIndex >= GeneratedPoseBoneHelpers::Meshes.size())
                    continue;
                const auto& mesh = GeneratedPoseBoneHelpers::Meshes[meshIndex];

                // R45P4G: soft-tissue anatomy can grow around and swallow
                // its authored helper. Breast, Butt, Clitoral, Pussy, and
                // Anus controls therefore render as a deliberately faint
                // translucent X-Ray class. Geometry and CPU pick triangles
                // stay unchanged, so the visual can be subtle without making
                // the helper harder to acquire.
                const bool anatomyXray =
                    IsAnatomyXrayTarget(mesh.targetStem);
                impl_->context->OMSetDepthStencilState(
                    anatomyXray
                        ? impl_->poseXrayDepthState
                        : impl_->depthState,
                    oldStencilRef);

                FillModel(perObject, poseMarkers[i].transform);
                if (!UpdateBuffer(impl_->context, impl_->perObjectBuffer, &perObject, sizeof(perObject)))
                    continue;
                ID3D11Buffer* markerBuffer{};
                if (anatomyXray) {
                    markerBuffer = poseMarkers[i].selected
                        ? impl_->poseAnatomyHelperSelectedBuffer
                        : impl_->poseAnatomyHelperBuffer;
                } else {
                    markerBuffer = poseMarkers[i].selected
                        ? impl_->poseHelperSelectedBuffer
                        : impl_->poseHelperBuffer;
                }
                impl_->context->IASetVertexBuffers(0, 1, &markerBuffer, &stride, &offset);
                impl_->context->VSSetConstantBuffers(0, 1, &impl_->perObjectBuffer);
                impl_->context->Draw(
                    static_cast<UINT>(mesh.count),
                    static_cast<UINT>(mesh.first));

                // Log the exact immutable marker model used by this Draw.
                // Never read live NiNodes or mutate authoring from the render thread.
                const auto& audit = poseMarkers[i];
                static std::uint64_t lastBreastAuditSequence = 0U;
                static std::uint8_t lastBreastAuditPhase = 0xFFU;
                if (audit.breastAuditSequence != 0U &&
                    (audit.breastAuditSequence != lastBreastAuditSequence ||
                     audit.breastAuditPhase != lastBreastAuditPhase)) {
                    lastBreastAuditSequence = audit.breastAuditSequence;
                    lastBreastAuditPhase = audit.breastAuditPhase;
                    const auto& t = audit.transform;
                    spdlog::info(
                        "M1_ACTOR_POSE breastModeAudit=RENDER_DRAW seq={} actor={:08X} base={} phase={} bone='{}' mesh={} helperT=({:.4f},{:.4f},{:.4f}) helperR=[{:.5f},{:.5f},{:.5f};{:.5f},{:.5f},{:.5f};{:.5f},{:.5f},{:.5f}] helperScale={:.5f} authority=EXACT_DRAW_MODEL",
                        audit.breastAuditSequence,poseActorFormId,
                        audit.breastAuditReference ? "NEW_POSE" : "CURRENT_POSE",
                        audit.breastAuditPhase,mesh.targetStem,meshIndex,t.x,t.y,t.z,
                        t.rotation[0],t.rotation[1],t.rotation[2],
                        t.rotation[3],t.rotation[4],t.rotation[5],
                        t.rotation[6],t.rotation[7],t.rotation[8],t.scale);
                }
            }

            // Restore opaque/high-visibility states for gizmos and semantic
            // guides. Bone Helpers stay translucent; the anatomy subset above
            // may additionally use X-Ray depth while retaining identical picking.
            impl_->context->OMSetBlendState(
                impl_->blendState, blendFactor, 0xFFFFFFFFU);
            impl_->context->RSSetState(
                impl_->rasterState);

            if (poseGizmoVisible) {
                impl_->context->OMSetDepthStencilState(
                    impl_->poseXrayDepthState, oldStencilRef);
                FillModel(perObject, poseGizmoTransform);
                if (UpdateBuffer(impl_->context, impl_->perObjectBuffer, &perObject, sizeof(perObject))) {
                    ID3D11Buffer* poseGizmoBuffer = gizmoBuffer(poseGizmoMode);
                    impl_->context->IASetVertexBuffers(0, 1, &poseGizmoBuffer, &stride, &offset);
                    impl_->context->VSSetConstantBuffers(0, 1, &impl_->perObjectBuffer);
                    impl_->context->Draw(gizmoVertexCount(poseGizmoMode), 0);
                }
            }

            // R45P3Q: Anatomical Pose does not display the generic RGB DCC
            // rotate mesh. Draw the same semantic partial guides used by
            // SOMBodyPoseStudio: Bend/Swing/Twist/Orient are function-colored
            // and limited to the useful visible arc around the current value.
            if (poseSemanticGuide.visible) {
                // R45P4B: semantic controls are interaction overlays, not body
                // geometry. Keep them readable through skin/hair/clothes with
                // X-Ray depth, alpha blending, and a small multi-line halo.
                impl_->context->OMSetDepthStencilState(
                    impl_->poseXrayDepthState, oldStencilRef);
                impl_->context->OMSetBlendState(
                    impl_->poseHelperBlendState, blendFactor, 0xFFFFFFFFU);
                impl_->context->RSSetState(
                    impl_->poseHelperRasterState);

                std::array<GpuVertex, 2048> guideVertices{};
                std::size_t guideCount = 0;

                const auto colorFor =
                    [](EditorPoseSemanticKind kind,
                       bool highlighted,
                       bool active) noexcept {
                        std::array<float, 4> color{};
                        switch (kind) {
                        case EditorPoseSemanticKind::Bend:
                            color = { 0.98F, 0.38F, 0.67F, 0.30F };
                            break;
                        case EditorPoseSemanticKind::Swing:
                            color = { 0.50F, 0.88F, 0.35F, 0.28F };
                            break;
                        case EditorPoseSemanticKind::Twist:
                            color = { 1.00F, 0.72F, 0.22F, 0.28F };
                            break;
                        case EditorPoseSemanticKind::Orient:
                        default:
                            color = { 0.28F, 0.82F, 0.92F, 0.27F };
                            break;
                        }
                        if (highlighted) {
                            color[0] = std::min(1.0F, color[0] * 1.15F + 0.18F);
                            color[1] = std::min(1.0F, color[1] * 1.15F + 0.18F);
                            color[2] = std::min(1.0F, color[2] * 1.15F + 0.18F);
                            color[3] = active ? 0.58F : 0.48F;
                        }
                        return color;
                    };
                const auto localPoint =
                    [](std::size_t axis, float angle, float radius) noexcept {
                        std::array<float, 3> value{};
                        const std::size_t uAxis = (axis + 1U) % 3U;
                        const std::size_t vAxis = (axis + 2U) % 3U;
                        value[uAxis] = std::cos(angle) * radius;
                        value[vAxis] = std::sin(angle) * radius;
                        return value;
                    };
                const auto append =
                    [&](const std::array<float, 3>& p,
                        const std::array<float, 4>& c) noexcept {
                        if (guideCount >= guideVertices.size())
                            return;
                        guideVertices[guideCount++] = GpuVertex{
                            p[0], p[1], p[2],
                            c[0], c[1], c[2], c[3] };
                    };

                for (std::size_t axis = 0; axis < 3; ++axis) {
                    if (!poseSemanticGuide.axisVisible[axis])
                        continue;
                    const bool highlighted =
                        poseSemanticGuide.highlightAxis == axis;
                    const bool active =
                        highlighted &&
                        poseSemanticGuide.highlightActive;
                    const auto kind = poseSemanticGuide.kind[axis];
                    const auto color =
                        colorFor(kind, highlighted, active);
                    const float radius =
                        (kind == EditorPoseSemanticKind::Twist
                            ? 0.67F
                            : 0.84F) *
                        std::max(
                            1.0F,
                            poseSemanticGuide.radiusMultiplier[axis]);
                    const float start =
                        poseSemanticGuide.arcStart[axis];
                    const float end =
                        poseSemanticGuide.arcEnd[axis];
                    const float span =
                        std::max(0.001F, end - start);
                    const int segments = std::max(
                        12,
                        static_cast<int>(
                            std::ceil(38.0F * span / 3.14159265358979323846F)));

                    const auto appendArcAtRadius =
                        [&](float drawRadius,
                            const std::array<float, 4>& drawColor) noexcept {
                            drawRadius =
                                std::max(0.05F, drawRadius);
                            auto previous =
                                localPoint(axis, start, drawRadius);
                            for (int segment = 1;
                                 segment <= segments;
                                 ++segment) {
                                const float t =
                                    static_cast<float>(segment) /
                                    static_cast<float>(segments);
                                const float angle =
                                    start + span * t;
                                const auto next =
                                    localPoint(
                                        axis,
                                        angle,
                                        drawRadius);
                                append(previous, drawColor);
                                append(next, drawColor);
                                previous = next;
                            }
                        };

                    // D3D11 line width is fixed, so build visual thickness from
                    // three close concentric traces. Highlighted/active arcs
                    // also get a faint wider halo for a glow-like response.
                    const float halfThickness =
                        highlighted ? 0.018F : 0.011F;
                    appendArcAtRadius(
                        radius - halfThickness, color);
                    appendArcAtRadius(radius, color);
                    appendArcAtRadius(
                        radius + halfThickness, color);

                    if (highlighted) {
                        auto halo = color;
                        halo[0] =
                            std::min(1.0F, halo[0] + 0.20F);
                        halo[1] =
                            std::min(1.0F, halo[1] + 0.20F);
                        halo[2] =
                            std::min(1.0F, halo[2] + 0.20F);
                        halo[3] = active ? 0.20F : 0.14F;
                        appendArcAtRadius(
                            radius - 0.042F, halo);
                        appendArcAtRadius(
                            radius + 0.042F, halo);
                    }

                    // Current-value cross remains crisp and slightly wider.
                    const float current =
                        poseSemanticGuide.current[axis];
                    const auto inner =
                        localPoint(
                            axis,
                            current,
                            radius -
                                (highlighted ? 0.080F : 0.065F));
                    const auto outer =
                        localPoint(
                            axis,
                            current,
                            radius +
                                (highlighted ? 0.080F : 0.065F));
                    append(inner, color);
                    append(outer, color);

                    // Bend gets a cue at the anatomically positive endpoint.
                    if (kind == EditorPoseSemanticKind::Bend) {
                        const auto cueInner =
                            localPoint(
                                axis,
                                end,
                                radius - 0.050F);
                        const auto cueOuter =
                            localPoint(
                                axis,
                                end,
                                radius + 0.050F);
                        append(cueInner, color);
                        append(cueOuter, color);
                    }
                }

                if (guideCount > 0U &&
                    UpdateBuffer(
                        impl_->context,
                        impl_->poseSemanticGuideBuffer,
                        guideVertices.data(),
                        guideCount * sizeof(GpuVertex))) {
                    FillModel(perObject, poseSemanticGuide.transform);
                    if (UpdateBuffer(
                            impl_->context,
                            impl_->perObjectBuffer,
                            &perObject,
                            sizeof(perObject))) {
                        ID3D11Buffer* guideBuffer =
                            impl_->poseSemanticGuideBuffer;
                        impl_->context->IASetVertexBuffers(
                            0, 1, &guideBuffer, &stride, &offset);
                        impl_->context->IASetPrimitiveTopology(
                            D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
                        impl_->context->VSSetConstantBuffers(
                            0, 1, &impl_->perObjectBuffer);
                        impl_->context->Draw(
                            static_cast<UINT>(guideCount), 0);
                    }
                }
            }
        }

        impl_->context->VSSetConstantBuffers(0, 1, &oldVSConstant0);
        impl_->context->VSSetConstantBuffers(1, 1, &oldVSConstant1);
        impl_->context->IASetInputLayout(oldLayout);
        impl_->context->IASetVertexBuffers(0, 1, &oldVB, &oldStride, &oldOffset);
        impl_->context->IASetPrimitiveTopology(oldTopology);
        impl_->context->VSSetShader(oldVS, nullptr, 0);
        impl_->context->PSSetShader(oldPS, nullptr, 0);
        impl_->context->GSSetShader(oldGS, nullptr, 0);
        impl_->context->HSSetShader(oldHS, nullptr, 0);
        impl_->context->DSSetShader(oldDS, nullptr, 0);
        impl_->context->OMSetRenderTargets(1, &oldRTV, oldDSV);
        impl_->context->OMSetBlendState(oldBlend, oldBlendFactor, oldSampleMask);
        impl_->context->OMSetDepthStencilState(oldDepth, oldStencilRef);
        impl_->context->RSSetState(oldRaster);
        if (oldViewportCount > 0) impl_->context->RSSetViewports(1, &oldViewport);

        if (gizmoVisible && (impl_->lastDrawnFormId != formId || impl_->lastDrawnMode != mode)) {
            impl_->lastDrawnFormId = formId;
            impl_->lastDrawnMode = mode;
            spdlog::info(
                "M1_EDITOR_GIZMO renderer=DRAW ref={:08X} mode={} vertices={} architecture=DEBUGMOD_WORLD_MESH geometrySpace=LOCAL_WORLD_SHADER modelCB=b0 cameraCB=b1 cameraMatrix=NI_CAMERA_WORLDTOCAM_GPU cpuProjectVertices=0 depth={} depthWrite=OFF",
                formId,
                mode == EditorGizmoMode::Move ? "MOVE" : (mode == EditorGizmoMode::Scale ? "SCALE" : "ROTATE"),
                vertexCount, worldXray ? "SELECTED_OBJECT_XRAY" : (oldDSV ? "SCENE_LESS_EQUAL" : "NO_DSV_FALLBACK"));
        }

        if (poseVisible && (impl_->lastPoseActorFormId != poseActorFormId ||
                            impl_->lastPoseMarkerCount != poseMarkerCount ||
                            impl_->lastPoseMode != poseGizmoMode)) {
            impl_->lastPoseActorFormId = poseActorFormId;
            impl_->lastPoseMarkerCount = poseMarkerCount;
            impl_->lastPoseMode = poseGizmoMode;
            spdlog::info(
                "M1_ACTOR_POSE presentation=WORLD_3D_EXACT_BONEHELPER actor={:08X} helpers={} gizmo={} mode={} helperDepth=SCENE_LESS_EQUAL helperDepthWrite=OFF helperBlend=SRC_ALPHA_INV_SRC_ALPHA helperBias=0 gizmoDepth=XRAY semanticDepth=XRAY semanticDepthWrite=OFF semanticBlend=SRC_ALPHA semanticThickness=3TRACE semanticHighlight=HALO source=SOMBodyPoseStudio/BoneHelper projectionVisual=0 scaleform=RETIRED",
                poseActorFormId, poseMarkerCount, poseGizmoVisible ? 1 : 0,
                poseGizmoMode == EditorGizmoMode::Move ? "MOVE" : (poseGizmoMode == EditorGizmoMode::Scale ? "SCALE" : "ROTATE"));
        }

        SafeRelease(oldVSConstant1);
        SafeRelease(oldVSConstant0);
        SafeRelease(oldDS);
        SafeRelease(oldHS);
        SafeRelease(oldGS);
        SafeRelease(oldPS);
        SafeRelease(oldVS);
        SafeRelease(oldVB);
        SafeRelease(oldLayout);
        SafeRelease(oldRaster);
        SafeRelease(oldDepth);
        SafeRelease(oldBlend);
        SafeRelease(oldDSV);
        SafeRelease(oldRTV);
        return true;
    }
}
