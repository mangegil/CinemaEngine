#include "Control/CombatAIGatePolicy.h"
#include <atomic>
#include <cstdlib>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

using Cinema::Control::CombatAIGatePolicy;
static void Check(bool result,const char* label)
{if(!result){std::cerr<<"FAIL: "<<label<<'\n';std::exit(1);}}
int main()
{
    CombatAIGatePolicy gate;unsigned originalCalls{};unsigned weapon=3;
    const auto native=[&]{++originalCalls;weapon=0;};
    gate.Begin();
    for(unsigned i=0;i<500;++i)gate.Dispatch(true,native);
    Check(originalCalls==0&&weapon==3,"Cinema prevents AI's native combat-exit/sheathe decision and retains drawn stance");
    Check(gate.Suppressed()==500&&gate.Quiescent(),"suppressed combat jobs do not remain in flight");
    unsigned forwarded{};
    gate.Dispatch(false,[&]{++forwarded;});
    Check(forwarded==1,"Player, death cleanup and unavailable actors keep the original chain");
    gate.End();gate.Dispatch(true,native);
    Check(originalCalls==1&&weapon==0,"after Cinema close the original native chain resumes");
    {
        CombatAIGatePolicy pending;
        std::promise<void> entered,finish;
        auto done=finish.get_future().share();
        std::thread worker([&]{pending.Dispatch(true,[&]{entered.set_value();done.wait();});});
        entered.get_future().wait();pending.Begin();
        Check(!pending.Quiescent(),"entry recognizes a native job that started before the gate");
        unsigned late{};pending.Dispatch(true,[&]{++late;});
        Check(late==0&&!pending.Quiescent(),"new work is suppressed while the old native job drains");
        finish.set_value();worker.join();
        Check(pending.Quiescent(),"detection and action cancellation can proceed after the old job finishes");
    }
    {
        CombatAIGatePolicy concurrent;concurrent.Begin();std::atomic_uint32_t calls{};
        std::vector<std::thread> workers;
        for(unsigned t=0;t<8;++t)workers.emplace_back([&]{for(unsigned n=0;n<5000;++n)concurrent.Dispatch(true,[&]{calls.fetch_add(1);});});
        for(auto& w:workers)w.join();
        Check(calls.load()==0&&concurrent.Suppressed()==40000&&concurrent.Quiescent(),"parallel NPC combat jobs obey one session gate without actor-state access");
        concurrent.End();concurrent.Dispatch(true,[&]{calls.fetch_add(1);});
        Check(calls.load()==1,"release after parallel suppression restores forwarding");
    }
    {
        CombatAIGatePolicy exception;
        try{exception.Dispatch(true,[]{throw std::runtime_error("foreign predecessor");});}catch(const std::runtime_error&){}
        Check(exception.Quiescent(),"original-chain exception cannot strand the entry drain counter");
    }
    std::cout<<"PASS: stance preservation, original-chain resume, pre-entry job drain, player/cleanup forwarding and parallel combat gate\n";
}
