#include "Control/EquipmentPolicy.h"
#include <cstdlib>
#include <iostream>

using namespace Cinema::Control::EquipmentPolicy;
static void Check(bool value) { if(!value) { std::cerr << "Equipment inventory contract failed\n";std::exit(1); } }
int main() {
    const auto shown=Identity(0x14,7);
    Check(Current(shown,0x14,7)); Check(!Current(shown,0x15,7)); Check(!Current(shown,0x14,8));Check(!Current(0,0,0));
    Check(MayToggle(false,true,true,true,true));Check(!MayToggle(false,true,true,false,true));
    Check(!MayToggle(true,true,true,true,true));Check(!MayToggle(false,false,true,true,true));Check(!MayToggle(false,true,false,false,false));
    // Regression: E1 flipped green with a worn flag and no actor model.
    Check(!Committed(true,true,true,true,false,true));
    Check(!Committed(true,true,true,false,true,true));
    Check(!Committed(true,true,true,true,true,false));
    Check(Committed(true,true,true,true,true,true));
    // Unequip must retire the old live model as well as the inventory flag.
    Check(!Committed(false,false,true,true,true,true));
    Check(!Committed(false,false,true,false,false,true));
    Check(Committed(false,false,true,true,false,true));
    Check(!Committed(false,true,true,true,false,true));
    // Ammo and genuinely model-less equipment still use native data state.
    Check(Committed(true,true,false,false,false,true));
    Check(Committed(false,false,false,false,false,true));
    Check(!Committed(true,false,false,true,true,true));
    Check(!ModelReady(true,true,false));Check(!ModelReady(true,false,true));
    Check(ModelReady(true,true,true));Check(ModelReady(false,false,false));
    Check(RepairModel(true,true,true,false));Check(RepairModel(true,true,false,false));
    Check(!RepairModel(true,true,true,true));Check(!RepairModel(false,true,true,false));
    Check(!RepairModel(true,false,false,false));
    for(std::size_t n=0;n<kCyberShoes.size();++n) {
        Check(CyberShoeBase(kCyberShoes[n])==kCyberShoes[n]);
        Check(CyberShoeBase(kCyberShoesNS[n])==kCyberShoes[n]);
        Check(CyberShoePartner(kCyberShoes[n])==kCyberShoesNS[n]);
        Check(CyberShoePartner(kCyberShoesNS[n])==kCyberShoes[n]);
    }
    Check(CyberShoeBase(0xE11)==0);Check(CyberShoePartner(0x84A)==0);
    // Owned additions are bounded; pre-existing or unrelated gained copies survive.
    Check(OwnedExcess(8,5,2)==2);Check(OwnedExcess(6,5,2)==1);
    Check(OwnedExcess(4,5,2)==0);Check(OwnedExcess(99,5,0)==0);
    Check(OwnedExcess(1,0,1)==1);Check(OwnedExcess(0,0,1)==0);
    Check(ArmorSlots(1U<<2)=="32 Body");Check(ArmorSlots((1U<<2)|(1U<<3))=="32 Body, 33 Hands");Check(ArmorSlots(1U<<31)=="61 Slot");
    Check(Offset(999,3,16)==0);Check(Offset(999,25,16)==9);Check(Offset(9,25,0)==0);
    Check(Matches("Steel Sword","Skyrim.esm","SWORD"));Check(Matches("Steel Sword","Skyrim.esm","skyrim"));Check(!Matches("Steel Sword","Skyrim.esm","robe"));
    std::cout << "Equipment inventory identity, native model commit and slot contracts passed\n";
}
