#include "Control/PosePoleTransactionPolicy.h"
#include "Control/PoseBreastAuthorityPolicy.h"
#include "Control/PoseBreastSkinPolicy.h"
#include "Skyrim/GeneratedPosePoleHelpers.h"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace
{
    struct Point
    {
        float x{}, y{}, z{};
        Point operator+(const Point& p) const { return {x+p.x,y+p.y,z+p.z}; }
        Point operator-(const Point& p) const { return {x-p.x,y-p.y,z-p.z}; }
        Point operator*(float k) const { return {x*k,y*k,z*k}; }
    };
    struct Matrix
    {
        float entry[3][3]{{1,0,0},{0,1,0},{0,0,1}};
        Matrix Transpose() const
        {
            Matrix out{};
            for (unsigned r=0;r<3;++r) for (unsigned c=0;c<3;++c)
                out.entry[r][c]=entry[c][r];
            return out;
        }
        Point operator*(const Point& p) const
        {
            return {entry[0][0]*p.x+entry[0][1]*p.y+entry[0][2]*p.z,
                    entry[1][0]*p.x+entry[1][1]*p.y+entry[1][2]*p.z,
                    entry[2][0]*p.x+entry[2][1]*p.y+entry[2][2]*p.z};
        }
        Matrix operator*(const Matrix& m) const
        {
            Matrix out{};
            for (unsigned r=0;r<3;++r) for (unsigned c=0;c<3;++c) {
                out.entry[r][c]=0;
                for (unsigned k=0;k<3;++k) out.entry[r][c]+=entry[r][k]*m.entry[k][c];
            }
            return out;
        }
    };
    struct Frame {
        Matrix rotate{}; Point translate{}; float scale{1};
        Frame Invert() const {
            const auto inverse = rotate.Transpose();
            return {inverse, inverse*(translate*(-1.0F/scale)), 1.0F/scale};
        }
    };
    Frame Compose(const Frame& parent, const Frame& local)
    {
        Frame out{};
        out.rotate=parent.rotate*local.rotate;
        out.scale=parent.scale*local.scale;
        auto p=parent.rotate*(local.translate*parent.scale);
        out.translate={p.x+parent.translate.x,p.y+parent.translate.y,p.z+parent.translate.z};
        return out;
    }
    Frame operator*(const Frame& parent,const Frame& local) { return Compose(parent,local); }
    bool Near(float a,float b) { return std::abs(a-b)<0.0001F; }
    bool At(const Frame& f,float x,float y,float z,float scale)
    { return Near(f.translate.x,x)&&Near(f.translate.y,y)&&Near(f.translate.z,z)&&Near(f.scale,scale); }
    bool FrameNear(const Frame& a, const Frame& b) {
        const auto close=[](float x,float y) {return std::abs(x-y)<0.0006F;};
        if (!close(a.translate.x,b.translate.x)||!close(a.translate.y,b.translate.y)||
            !close(a.translate.z,b.translate.z)||!close(a.scale,b.scale)) return false;
        for (unsigned r=0;r<3;++r) for (unsigned c=0;c<3;++c)
            if (!close(a.rotate.entry[r][c],b.rotate.entry[r][c])) return false;
        return true;
    }
}

int main()
{
    using namespace Cinema::Control::PosePoleTransaction;
    const auto fail = [](const char* message) {
        std::cerr << message << '\n';
        return EXIT_FAILURE;
    };
    if (!AcceptPreview(0.02F, 0.5F, 0.04F) ||
        !AcceptPreview(0.20F, 1.0F, 0.6F) ||
        !AcceptPreview(0.0F, 0.0F, 0.0F))
        return fail("valid stationary-endpoint Pole preview rejected");
    if (AcceptPreview(10.2929F, 1.0F, 0.1F) ||
        AcceptPreview(0.2001F, 1.0F, 0.1F) ||
        AcceptPreview(0.02F, 0.1F, 1.8F))
        return fail("endpoint drift or worse bend plane accepted");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    if (AcceptPreview(nan, 0.5F, 0.1F) ||
        AcceptPreview(0.02F, nan, 0.1F) ||
        AcceptPreview(0.02F, 0.5F, nan) ||
        AcceptPreview(inf, 0.5F, 0.1F) ||
        AcceptPreview(0.02F, inf, 0.1F) ||
        AcceptPreview(0.02F, 0.5F, inf) ||
        AcceptPreview(-0.1F, 0.5F, 0.1F))
        return fail("invalid Pole metrics accepted");

    if (HasDragMotion(0.0F, 0.0F, 1920.0F, 1080.0F) ||
        HasDragMotion(1.0F/1920.0F, 1.0F/1080.0F, 1920.0F, 1080.0F) ||
        HasDragMotion(nan, 0.0F, 1920.0F, 1080.0F) ||
        HasDragMotion(0.1F, 0.0F, 0.0F, 1080.0F) ||
        !HasDragMotion(3.0F/1920.0F, 0.0F, 1920.0F, 1080.0F) ||
        !HasDragMotion(0.0F, -3.0F/1080.0F, 1920.0F, 1080.0F))
        return fail("Pole selection/jitter must not enter solver; actual drag must");

    // Use all four real NIF anchors. Pollute the previous output with a far
    // target, then make 1,000 alternating joint edits. Its local radius never
    // becomes the solver target radius or accumulates an earlier gesture.
    const Matrix rz90{{{0,-1,0},{1,0,0},{0,0,1}}};
    for (const auto& binding : Cinema::Skyrim::GeneratedPosePoleHelpers::Bindings) {
        const auto& a=binding.anchorLocal;
        const Point anchor{a[0],a[1],a[2]};
        Frame helper{};
        for (int i=0;i<1000;++i) {
            const bool turned=(i%2)==0;
            const float scale=0.5F+static_cast<float>(i%9)*0.3F;
            const Frame joint{turned?rz90:Matrix{}, {float(i),20,30},scale};
            helper.translate={100000,-100000,100000};
            if (!BuildAuthoredHelperFrame(joint,anchor,helper))
                return fail("valid authored helper frame rejected");
            const float x=float(i)+(turned?-anchor.y:anchor.x)*scale;
            const float y=20+(turned?anchor.x:anchor.y)*scale;
            if (!At(helper,x,y,30+anchor.z*scale,scale) ||
                !Near(helper.rotate.entry[1][0],turned?1.0F:0.0F))
                return fail("repeated Pole/joint edits moved mesh away from authored NIF anchor");
        }
        auto invalid=Frame{};
        invalid.scale=0;
        const auto before=helper;
        if (BuildAuthoredHelperFrame(invalid,anchor,helper) ||
            !At(helper,before.translate.x,before.translate.y,before.translate.z,before.scale))
            return fail("invalid scale changed visible helper state");
        invalid=Frame{};
        invalid.rotate.entry[0][0]=nan;
        if (BuildAuthoredHelperFrame(invalid,anchor,helper))
            return fail("nonfinite authored helper accepted");
    }

    using namespace Cinema::Control::PoseBreastAuthority;
    const Frame breastNative{Matrix{}, {1,2,3},1};
    const Frame manual{rz90,{4,5,6},1};
    const auto breastAuthored=breastNative*manual;
    if (!UsesPhysicsOverlay(false) || UsesPhysicsOverlay(true) ||
        !At(PresentationLocal(false,breastNative,manual),5,7,9,1) ||
        !At(PresentationLocal(true,breastAuthored,manual),5,7,9,1))
        return fail("New Pose breast writer/presentation doubled or lost manual edit");
    auto referencePresented=breastAuthored;
    for (int i=0;i<1000;++i)
        referencePresented=PresentationLocal(true,referencePresented,manual);
    if (!At(referencePresented,5,7,9,1) || !Near(referencePresented.rotate.entry[1][0],1))
        return fail("repeated New Pose breast presentation accumulated authoring");

    // Reproduce the real paused frame ordering: Cinema authors locals, the
    // chained FSMP wrapper overwrites worlds, then the outer finalizer runs.
    // Exercise both sides, parent TRS, three manual deltas, and a CME parent.
    struct Node { Node* parent{}; Frame local{}, world{}, previousWorld{}; };
    for (int side=0; side<2; ++side) {
        Node anchor{nullptr, {}, Frame{rz90,{100.0F*side,20,30},1.5F}, {}};
        Node b1{&anchor, breastNative*manual, {}, {}};
        Node cme{&b1, Frame{Matrix{}, {0,0,2},1}, {}, {}};
        Node b2{&cme, Frame{rz90,{2,3,4},0.8F}, {}, {}};
        Node b3{&b2, Frame{Matrix{}, {-1,5,2},1.1F}, {}, {}};
        const auto w1=anchor.world*b1.local;
        const auto wc=w1*cme.local;
        const auto w2=wc*b2.local;
        const auto w3=w2*b3.local;
        std::array<Node*,4> chain{&b1,&cme,&b2,&b3};
        std::array<Frame,4> expected{w1,wc,w2,w3};
        for (int frame=0; frame<1000; ++frame) {
            unsigned originalCalls=0,finalizeCalls=0;
            ChainThenFinalize([&] {
                ++originalCalls;
                for (auto* node : chain) node->world=Frame{Matrix{}, {9000,9000,9000},1};
            }, [&] {
                ++finalizeCalls;
                if (originalCalls!=1) finalizeCalls=99;
                for (auto* node : chain) (void)FinalizeReferenceWorld(true,node);
            });
            if (originalCalls!=1 || finalizeCalls!=1)
                return fail("late breast boundary must finish original once before finalization");
            for (std::size_t i=0; i<chain.size(); ++i) {
                const auto& w=expected[i];
                if (!At(chain[i]->world,w.translate.x,w.translate.y,w.translate.z,w.scale) ||
                    !At(chain[i]->previousWorld,w.translate.x,w.translate.y,w.translate.z,w.scale))
                    return fail("FSMP overwrite survived New Pose finalization or delta accumulated");
                for (unsigned r=0;r<3;++r) for (unsigned c=0;c<3;++c)
                    if (!Near(chain[i]->world.rotate.entry[r][c],w.rotate.entry[r][c]))
                        return fail("late breast rotation lost manual pose/parent inheritance");
            }
            if (!At(b1.local,5,7,9,1))
                return fail("late breast finalizer changed authored local");
        }
        const Frame physics{Matrix{}, {11,12,13},2};
        b1.world=physics;
        if (FinalizeReferenceWorld(false,&b1) || !At(b1.world,11,12,13,2) ||
            FinalizeReferenceWorld<Node>(true,nullptr) ||
            FinalizeReferenceWorld(true,&anchor))
            return fail("Current Animation/absent parent must bypass reference finalizer");
    }

    // P5ZS: real SOMBody Breast01-03 offsets must survive the generic race
    // reference. Its bind matrices expect these positions, not XPMSSE's offsets.
    using namespace Cinema::Control::PoseBreastSkinPolicy;
    const std::array<Point,3> rest{{
        {1.080443382F,3.090746880F,4.267825603F},
        {-1.780011654F,3.670181274F,-1.100003719F},
        {-2.526006460F,3.626280069F,-0.891011059F}}};
    const std::array<Point,3> genericRest{{
        {-1.120057F,3.090759F,-0.538383F},
        {-1.330020F,3.670190F,-0.524490F},
        {-1.314233F,3.626562F,0.583305F}}};
    const auto palettePoint = [](const Palette& p, const Point& v) {
        return Point{p[0]*v.x+p[1]*v.y+p[2]*v.z+p[3],
                     p[4]*v.x+p[5]*v.y+p[6]*v.z+p[7],
                     p[8]*v.x+p[9]*v.y+p[10]*v.z+p[11]};
    };
    for (unsigned side=0;side<2;++side) {
        for (unsigned bone=0;bone<3;++bone) {
            auto restPoint=rest[bone];
            if (side) restPoint.x=-restPoint.x;
            const Frame nativeLocal{rz90,restPoint,1.2F};
            const Frame genericLocal{Matrix{},genericRest[bone],1};
            const auto reference=ReferenceRestLocal(genericLocal,nativeLocal);
            if (!At(reference,restPoint.x,restPoint.y,restPoint.z,1) ||
                !Near(reference.rotate.entry[0][0],1))
                return fail("New Pose lost actor breast rest profile or captured native rotation/scale");
            const Frame bind{Matrix{},Point{3.25105F,-2.70043F,-101.494F},1};
            for (int edit=0;edit<1000;++edit) {
                const Frame world{edit%2?Matrix{}:rz90,
                    Point{100+float(edit),20+restPoint.y,30+restPoint.z},0.8F+float(edit%9)*0.07F};
                Palette authored{};
                if (!BuildWorldPalette(world,bind,authored))
                    return fail("valid authored skin matrix rejected");
                const Point vertex{7,11,103};
                const auto expected=world.rotate*(bind.rotate*(vertex*bind.scale)+bind.translate)*world.scale+world.translate;
                const auto actual=palettePoint(authored,vertex);
                const auto skinNear = [](float a,float b) {
                    return std::abs(a-b) <= 4.0F*std::numeric_limits<float>::epsilon()*
                        std::max(1.0F,std::max(std::abs(a),std::abs(b)));
                };
                if (!skinNear(actual.x,expected.x)||!skinNear(actual.y,expected.y)||!skinNear(actual.z,expected.z)) {
                    return fail("skin palette lost translation, rotation or scale of authored breast");
                }
                Palette nativePalette{1,0,0,2,0,1,0,3,0,0,1,4};
                const auto original=nativePalette;
                // P5ZT: actual SE order is SetupGeometry -> native calculation
                // -> GPU copy. The P5ZS fixture incorrectly copied during setup.
                Palette gpuUploaded{}, previousUploaded{};
                {
                    TemporaryPalette temporary;
                    if (!temporary.Apply(true,nativePalette.data(),authored))
                        return fail("reference skin publication rejected");
                }
                gpuUploaded=nativePalette; // Later consumer sees the restored native palette.
                if (gpuUploaded==authored || nativePalette!=original)
                    return fail("fixture must expose P5ZS publication being restored before GPU copy");
                Palette previousPalette{1,0,0,-12,0,1,0,-13,0,0,1,-14};
                auto calculated=original;
                calculated[3]=20+float(bone);
                calculated[7]=30+float(side);
                const auto calculatedPrevious=previousPalette;
                {
                    TemporaryPalette currentUpload, previousUpload;
                    // Calculation may replace/allocate these palettes. Apply only
                    // AFTER it, then retain both guards through the consumer.
                    nativePalette=calculated;
                    previousPalette=calculatedPrevious;
                    if (!currentUpload.Apply(true,nativePalette.data(),authored) ||
                        !previousUpload.Apply(true,previousPalette.data(),authored))
                        return fail("post-calculation current/previous publication rejected");
                    gpuUploaded=nativePalette;
                    previousUploaded=previousPalette;
                    if (gpuUploaded!=authored || previousUploaded!=authored)
                        return fail("native consumer missed current/previous authored breast palette");
                }
                if (nativePalette!=calculated || previousPalette!=calculatedPrevious)
                    return fail("upload scope failed to restore the post-calculation native palettes");
                TemporaryPalette current;
                TemporaryPalette currentPrevious;
                if (current.Apply(false,nativePalette.data(),authored) ||
                    currentPrevious.Apply(false,previousPalette.data(),authored) ||
                    nativePalette!=calculated || previousPalette!=calculatedPrevious)
                    return fail("Current Pose skin palette was modified by reference writer");
            }
        }
    }
    Palette untouched{1,0,0,0,0,1,0,0,0,0,1,0};
    const auto clean=untouched;
    auto invalidFrame=Frame{}; invalidFrame.scale=nan;
    if (BuildWorldPalette(invalidFrame,Frame{},untouched) || untouched!=clean)
        return fail("nonfinite authoring corrupted output skin palette");
    auto invalidPalette=clean; invalidPalette[5]=inf;
    TemporaryPalette invalidGuard;
    if (invalidGuard.Apply(true,untouched.data(),invalidPalette) || untouched!=clean ||
        invalidGuard.Apply(true,nullptr,clean))
        return fail("invalid/missing skin destination accepted");
    TemporaryPalette conflictGuard;
    if (!conflictGuard.Apply(true,untouched.data(),clean))
        return fail("valid conflict fixture rejected");
    untouched[3]=77;
    if (conflictGuard.Restore() || untouched[3]!=77)
        return fail("skin restoration overwrote a later renderer owner's change");

    // P5ZU: helper and native simulation are independent local chains. Use
    // different parent frames and noncommuting rotations to expose an incorrect
    // world-space additive offset or duplicated parent/manual transform.
    const Matrix rx90{{{1,0,0},{0,0,-1},{0,1,0}}};
    for (unsigned side=0;side<2;++side) {
        const Frame authoredAnchor{rz90,{25.0F*side,50,75},1.3F};
        const Frame physicsAnchor{rx90,{100.0F*side,10,20},0.9F};
        const std::array<Frame,3> nativeRest{{
            {Matrix{},rest[0],1},
            // Breast01 -> CME -> Breast02 is one collapsed local relationship.
            Frame{rx90,{0,0,2},1.1F} * Frame{rz90,rest[1],0.8F},
            {Matrix{},rest[2],1.05F}}};
        for (int frame=0;frame<1000;++frame) {
            auto authoredParent=authoredAnchor, physicsParent=physicsAnchor;
            auto resultParent=authoredAnchor, expected=authoredAnchor;
            for (unsigned bone=0;bone<3;++bone) {
                const Frame edit{frame%2?rx90:rz90,
                    {float((frame+bone)%7)*0.4F,float(side)-1.0F,0.7F},1.0F+0.02F*bone};
                const Frame dynamics{frame%3?rz90:rx90,
                    {0.15F*float(frame%9),-0.35F,0.2F*bone},1};
                const auto authored=authoredParent*(nativeRest[bone]*edit);
                const auto physics=physicsParent*(nativeRest[bone]*dynamics);
                Frame result{};
                expected=expected*(nativeRest[bone]*edit)*dynamics;
                if (!ComposePhysicsWorld(resultParent,authoredParent,authored,
                        nativeRest[bone],physicsParent,physics,result) || !FrameNear(result,expected))
                    return fail("native physics and helper TRS were lost/doubled in the breast chain");
                // Same raw inputs at paused/repeated evaluations are idempotent.
                Frame repeat{};
                if (!ComposePhysicsWorld(resultParent,authoredParent,authored,
                        nativeRest[bone],physicsParent,physics,repeat) || !FrameNear(repeat,result))
                    return fail("paused/repeated New Pose evaluation accumulated simulation/authoring");
                Frame neutral{};
                if (!ComposePhysicsWorld(authoredParent,authoredParent,authored,
                        nativeRest[bone],physicsParent,physicsParent*nativeRest[bone],neutral) ||
                    !FrameNear(neutral,authored))
                    return fail("neutral physics changed the working helper pose");
                Frame noEdit{};
                if (!ComposePhysicsWorld(authoredAnchor,authoredAnchor,authoredAnchor*nativeRest[bone],
                        nativeRest[bone],physicsParent,physics,noEdit) ||
                    !FrameNear(noEdit,authoredAnchor*(nativeRest[bone]*dynamics)))
                    return fail("zero helper edit suppressed native dynamics");
                Palette composedPalette{}, purePalette{};
                if (!BuildWorldPalette(result,Frame{},composedPalette) ||
                    !BuildWorldPalette(authored,Frame{},purePalette) || composedPalette==purePalette)
                    return fail("composed skin output remained authored-only despite native movement");
                authoredParent=authored; physicsParent=physics; resultParent=result;
            }
        }
    }
    Frame output=manual;
    auto invalidPhysics=Frame{}; invalidPhysics.scale=0;
    if (ComposePhysicsWorld(Frame{},Frame{},Frame{},Frame{},Frame{},invalidPhysics,output) ||
        !FrameNear(output,manual)) return fail("invalid physics corrupted authored result");
    invalidPhysics=Frame{}; invalidPhysics.translate.x=nan;
    if (ComposePhysicsWorld(Frame{},Frame{},Frame{},Frame{},Frame{},invalidPhysics,output) ||
        !FrameNear(output,manual)) return fail("nonfinite simulation was accepted");
    if (!SameFrame(manual,manual) || SameFrame(manual,invalidPhysics))
        return fail("invalid native frame comparison accepted");

    PaletteHistory motion;
    auto p0=clean,p1=clean,p2=clean;
    p0[3]=5; p1[3]=7; p2[3]=9;
    if (motion.Observe(p0,1,false)!=p0 || motion.Observe(p1,2,true)!=p0 ||
        motion.Observe(p1,2,true)!=p0 || motion.Observe(p2,3,true)!=p1 ||
        motion.Observe(p2,3,true)!=p1 || motion.Observe(p0,4,false)!=p0)
        return fail("previous composed physics palette advanced per shader or reused stale history");
    Palette currentNative=clean, previousNative=clean;
    currentNative[3]=100; previousNative[3]=90;
    const auto savedCurrent=currentNative, savedPrevious=previousNative;
    {
        TemporaryPalette currentUpload, previousUpload;
        const auto previousComposed=motion.Observe(p1,5,true);
        if (!currentUpload.Apply(true,currentNative.data(),p1) ||
            !previousUpload.Apply(true,previousNative.data(),previousComposed) ||
            currentNative!=p1 || previousNative!=p0)
            return fail("consumer lost distinct current/previous composed simulation palettes");
    }
    if (currentNative!=savedCurrent || previousNative!=savedPrevious)
        return fail("composed simulation upload mutated native renderer state after upload");

    // P5ZW: native CalcBoneMatrices can reuse the already calculated palette
    // while its live input pointer now aliases Cinema's authored bone world.
    // Keep that frame cache, decode bind space, then carry physics through the
    // independently authored parent. A pointer reread loses this simulation.
    for (int step=0;step<1000;++step) {
        const Frame nativeParent{rx90,{100,20,30},0.9F};
        const Frame authoredParent{rz90,{25,50,75},1.3F};
        const Frame base{Matrix{},rest[1],1};
        const Frame edit{rz90,{4.7402F,-4.5428F,-0.4675F},1.1F};
        const Frame dynamic{rx90,{0.1F*float(step%11),-0.4F,0.3F},1};
        const Frame bind{rz90,{-40,30,-20},1.2F};
        const auto authored=authoredParent*(base*edit);
        const auto physics=nativeParent*(base*dynamic);
        Palette nativePalette{}, parentPalette{};
        if (!BuildWorldPalette(physics,bind,nativePalette) ||
            !BuildWorldPalette(nativeParent,bind,parentPalette))
            return fail("native cached palette fixture failed");
        const auto savedNative=nativePalette;
        auto live=authored; // Calc's world pointer now aliases this authored output.
        const auto* aliasedInput=&live;
        Frame sample=manual, parentSample=manual;
        if (!SameFrame(*aliasedInput,authored) ||
            !DecodeNativePaletteWorld(nativePalette.data(),bind,sample) ||
            !DecodeNativePaletteWorld(parentPalette.data(),bind,parentSample) ||
            !FrameNear(sample,physics) || !FrameNear(parentSample,nativeParent) ||
            nativePalette!=savedNative)
            return fail("native frame cache was lost or decoded in the wrong bind space");
        Frame result{};
        if (!ComposePhysicsWorld(authoredParent,authoredParent,authored,base,parentSample,sample,result) ||
            !FrameNear(result,authored*dynamic))
            return fail("cached palette dynamics were lost/doubled over the helper edit");
        // Repeated material uploads restore the original cached physics matrix.
        for (unsigned shader=0;shader<3;++shader) {
            Palette composedPalette{};
            if (!BuildWorldPalette(result,bind,composedPalette))
                return fail("composed native palette failed");
            { TemporaryPalette upload;
              if (!upload.Apply(true,nativePalette.data(),composedPalette))
                  return fail("composed palette upload failed"); }
            if (nativePalette!=savedNative ||
                !DecodeNativePaletteWorld(nativePalette.data(),bind,sample) || !FrameNear(sample,physics))
                return fail("another shader consumed Cinema's temporary palette as physics");
        }
        // A neutral, unedited parent must not suppress a moving child.
        const auto neutralParent=authoredParent*base;
        Frame composedParent{};
        if (!ComposePhysicsWorld(authoredParent,authoredParent,neutralParent,base,
                nativeParent,nativeParent*base,composedParent) || !FrameNear(composedParent,neutralParent) ||
            !ComposePhysicsWorld(composedParent,neutralParent,neutralParent*(base*edit),base,
                nativeParent*base,(nativeParent*base)*(base*dynamic),result) ||
            !FrameNear(result,neutralParent*(base*edit)*dynamic))
            return fail("neutral parent suppressed its child's native dynamics");
        // A palette calculated from the authored local itself is an explicit
        // pose-only fallback, never an extra 6.58-unit simulation movement.
        const auto authorCopy=nativeParent*(base*edit);
        result=authored;
        if (!IsAuthoredPhysicsInput(authoredParent,authored,base,nativeParent,authorCopy) ||
            ComposePhysicsWorld(authoredParent,authoredParent,authored,base,nativeParent,authorCopy,result) ||
            !FrameNear(result,authored))
            return fail("native palette mistook copied helper authoring for simulation");
        if (!BuildWorldPalette(nativeParent*base,bind,nativePalette) ||
            !DecodeNativePaletteWorld(nativePalette.data(),bind,sample) ||
            !ComposePhysicsWorld(authoredParent,authoredParent,authored,base,nativeParent,sample,result) ||
            !FrameNear(result,authored))
            return fail("neutral native palette changed the working helper pose");
    }
    // Bad matrices must not fabricate a physics transform or modify output.
    Palette bad{};
    Frame decoded=manual;
    if (DecodeNativePaletteWorld<Frame>(nullptr,Frame{},decoded) ||
        DecodeNativePaletteWorld(bad.data(),Frame{},decoded) || !FrameNear(decoded,manual))
        return fail("missing/singular native palette accepted");
    if (!BuildWorldPalette(Frame{},Frame{},bad)) return fail("decoder fixture failed");
    bad[0]=nan;
    if (DecodeNativePaletteWorld(bad.data(),Frame{},decoded) || !FrameNear(decoded,manual))
        return fail("nonfinite native palette accepted");
    if (!BuildWorldPalette(Frame{},Frame{},bad)) return fail("decoder fixture failed");
    bad[1]=0.25F;
    if (DecodeNativePaletteWorld(bad.data(),Frame{},decoded)) return fail("sheared native palette accepted");
    if (!BuildWorldPalette(Frame{},Frame{},bad)) return fail("decoder fixture failed");
    bad[5]=2;
    if (DecodeNativePaletteWorld(bad.data(),Frame{},decoded)) return fail("nonuniform native palette accepted");
    if (!BuildWorldPalette(Frame{},Frame{},bad)) return fail("decoder fixture failed");
    bad[0]=-1;
    if (DecodeNativePaletteWorld(bad.data(),Frame{},decoded)) return fail("reflected native palette accepted");
    const Frame distant{rz90,{-15000,22000,1300},1.4F};
    const Frame distantBind{rx90,{120,-100,40},0.7F};
    if (!BuildWorldPalette(distant,distantBind,bad) ||
        !DecodeNativePaletteWorld(bad.data(),distantBind,decoded) || !SameFrame(decoded,distant))
        return fail("native palette decoder lost precision at Skyrim world coordinates");

    using Preferences = std::unordered_map<std::string, float>;
    const std::unordered_set<std::string> pins{"LeftFoot", "NewHand"};
    const Preferences before{{"LeftFoot", 0.3F}, {"RemovedRightFoot", 0.7F}};
    Preferences current{{"LeftFoot", 1.2F}, {"RemovedRightFoot", 1.5F},
                        {"NewHand", 2.0F}};
    RestoreActivePinPreferences(current, before, pins);
    if (current.size() != 1U || current.at("LeftFoot") != 0.3F ||
        current.contains("RemovedRightFoot") || current.contains("NewHand") ||
        pins.size() != 2U || !pins.contains("NewHand"))
        return fail("undo/cancel restored stale PIN prior or changed active pins");
    const Preferences after{{"LeftFoot", 1.2F}, {"RemovedRightFoot", 1.5F}};
    RestoreActivePinPreferences(current, after, pins);
    if (current.size() != 1U || current.at("LeftFoot") != 1.2F)
        return fail("redo failed to restore accepted Pole bend prior");
    RestoreActivePinPreferences(current, Preferences{}, pins);
    if (!current.empty() || pins.size() != 2U)
        return fail("older history must clear stale priors and preserve pins");
    std::cout << "PASS: 4 Pole anchors x1000; Breast FSMP ordering x1000/side; 6 breast skin/rest targets x1000 TRS edits; 6 helper+physics chains x1000; neutral/zero-helper/paused/CME regressions; cached native palette/bind/parent decode x1000; neutral-parent/alias/corrupt-matrix regressions; composed motion history; Current bypass/native restore; endpoint/PIN\n";
    return EXIT_SUCCESS;
}
