#include "Skyrim/ViewportPlacement.h"
#include "Control/MarkerPlacementPolicy.h"
#include <cmath>

namespace Cinema::Skyrim
{
    RE::TESObjectCELL* AttachedCellAt(const RE::NiPoint3& position) noexcept
    {
        using namespace Control::MarkerPlacementPolicy;
        auto* tes=RE::TES::GetSingleton();
        if(!tes || !Finite(position)) return nullptr;
        if(tes->interiorCell) return tes->interiorCell->IsAttached()?tes->interiorCell:nullptr;
        std::int32_t cx{},cy{};
        if(!tes->gridCells || !CellCoordinate(position.x,cx) || !CellCoordinate(position.y,cy)) return nullptr;
        const auto n=tes->gridCells->length;
        for(std::uint32_t x=0;x<n;++x) for(std::uint32_t y=0;y<n;++y) {
            auto* cell=tes->gridCells->GetCell(x,y);
            if(!cell || !cell->IsAttached() || cell->IsInteriorCell()) continue;
            const auto* exterior=cell->GetRuntimeData().cellData.exterior;
            if(exterior && exterior->cellX==cx && exterior->cellY==cy) return cell;
        }
        return nullptr;
    }

    bool BuildViewportDestinationPlacement(ViewportCreatePlacement& out,const char*& reason) noexcept
    {
        ViewportCreatePlacement pose{};
        if(!BuildViewportCreatePlacement(pose,reason))return false;
        auto* bhk=pose.cell?pose.cell->GetbhkWorld():nullptr;
        auto* world=bhk?bhk->GetWorld1():nullptr;
        reason="NO_GROUND_AT_VIEW_TARGET";
        if(!world)return false;
        constexpr float scale=0.0142875F;
        RE::NiPoint3 from=pose.position+RE::NiPoint3{0,0,96};
        const RE::NiPoint3 to=pose.position-RE::NiPoint3{0,0,4096};
        for(unsigned pass=0;pass<16;++pass){
            RE::hkpWorldRayCastInput input{};
            input.from=RE::hkVector4(from.x*scale,from.y*scale,from.z*scale,1);
            input.to=RE::hkVector4(to.x*scale,to.y*scale,to.z*scale,1);
            RE::hkpWorldRayCastOutput hit{};hit.Reset();world->CastRay(input,hit);
            if(!hit.HasHit()||!std::isfinite(hit.hitFraction)||hit.hitFraction<0||hit.hitFraction>1)return false;
            auto point=from+(to-from)*hit.hitFraction;
            auto* ref=hit.rootCollidable?RE::TESHavokUtilities::FindCollidableRef(*hit.rootCollidable):nullptr;
            if(ref&&ref->As<RE::Actor>()){
                from=point-RE::NiPoint3{0,0,8};if(from.z<=to.z)return false;continue;
            }
            pose.position=point+RE::NiPoint3{0,0,4};
            pose.cell=AttachedCellAt(pose.position);
            if(!pose.cell||!Control::MarkerPlacementPolicy::Finite(pose.position))return false;
            (void)Control::MarkerPlacementPolicy::ProjectCenter(pose.projection,pose.position,pose.screenX,pose.screenY);
            out=pose;reason="VIEW_TARGET_GROUND";return true;
        }
        return false;
    }

    bool BuildViewportCreatePlacement(ViewportCreatePlacement& out, const char*& reason) noexcept
    {
        using namespace Control::MarkerPlacementPolicy;
        reason="CAMERA_NOT_READY";
        auto* camera=RE::Main::WorldRootCamera();
        if(!camera) return false;
        ViewportCreatePlacement pose{};
        pose.eye=camera->world.translate;
        pose.cameraRotation=camera->world.rotate;
        for(unsigned r=0;r<4;++r) for(unsigned c=0;c<4;++c)
            pose.projection[c*4+r]=camera->GetRuntimeData().worldToCam[r][c];
        pose.distance=kCreateDistance;
        if(!CenterPose(pose.projection,pose.eye,pose.distance,pose.position,pose.direction)) return false;
        auto* eyeCell=AttachedCellAt(pose.eye);
        if(!eyeCell) {reason="CAMERA_CELL_NOT_LOADED";return false;}
        auto* bhk=eyeCell->GetbhkWorld();
        auto* world=bhk?bhk->GetWorld1():nullptr;
        if(!world) {reason="COLLISION_WORLD_NOT_READY";return false;}
        constexpr float scale=0.0142875F;
        float travelled=0.0F;
        bool rayResolved=false;
        for(unsigned pass=0;pass<16;++pass) {
            const auto from=pose.eye+pose.direction*travelled;
            const auto to=pose.eye+pose.direction*kCreateDistance;
            RE::hkpWorldRayCastInput input{};
            input.from=RE::hkVector4(from.x*scale,from.y*scale,from.z*scale,1);
            input.to=RE::hkVector4(to.x*scale,to.y*scale,to.z*scale,1);
            RE::hkpWorldRayCastOutput hit{};hit.Reset();world->CastRay(input,hit);
            if(!hit.HasHit()) {rayResolved=true;break;}
            if(!std::isfinite(hit.hitFraction)) break;
            const float distance=travelled+(kCreateDistance-travelled)*std::clamp(hit.hitFraction,0.0F,1.0F);
            auto* ref=hit.rootCollidable?RE::TESHavokUtilities::FindCollidableRef(*hit.rootCollidable):nullptr;
            // The player's own collision cannot relocate a Create from the
            // player's POV. Keep every other surface on the same center ray.
            if(ref && ref==RE::PlayerCharacter::GetSingleton()) {
                travelled=distance+8.0F;
                if(travelled>=kCreateDistance) break;
                continue;
            }
            if(!ShortenForSurface(distance,pose.distance)) {reason="NO_SPACE_IN_FRONT_OF_CAMERA";return false;}
            pose.shortened=pose.distance<kCreateDistance;
            rayResolved=true;break;
        }
        if(!rayResolved) {reason="CENTER_RAY_NOT_RESOLVED";return false;}
        if(!CenterPose(pose.projection,pose.eye,pose.distance,pose.position,pose.direction) ||
            !ProjectCenter(pose.projection,pose.position,pose.screenX,pose.screenY)) return false;
        pose.cell=AttachedCellAt(pose.position);
        if(!pose.cell) {reason="CREATE_CELL_NOT_LOADED";return false;}
        out=pose;reason="VIEW_CENTER";return true;
    }
}
