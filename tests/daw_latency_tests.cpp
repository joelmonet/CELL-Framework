// SDK-only tests. No DAW, plug-in binary, or product graph required.
#include <cell/plugin.hpp>
#include <cell/host_latency_preparation.hpp>
#include <cell/compensated_automation.hpp>
#include <cell/detail/latency_notifications.hpp>
#include "allocation_watch.hpp"
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace cell;
void check(bool value, const char* why) { if(!value)throw std::runtime_error(why); }

void notifications() {
    using Sync=detail::LatencyNotifications;
    using A=Sync::Action;
    Sync s;
    check(s.observe(1,1,true,80,80,false,0,false)==A::none,"spurious restart");
    check(s.observe(2,1,true,144,80,false,1,false)==A::restart,"missed restart");
    check(s.observe(2,1,true,80,80,false,2,false)==A::none,"duplicate reply");
    check(s.observe(3,1,true,144,80,false,500,false)==A::none,"too early");
    check(s.observe(4,1,true,144,80,false,501,false)==A::restart,"default silently committed");
    check(s.observe(5,1,true,96,80,false,502,true)==A::restart,"superseding edit lost");
    check(s.observe(6,1,true,96,80,false,1002,true)==A::requestCommit,"fallback missed");
    check(s.observe(7,1,true,96,80,false,1502,true)==A::requestCommit,"backpressure stalled retry");
    check(s.observe(8,1,true,96,96,false,1503,true)==A::restart,"missing completion notice");
    check(s.observe(9,1,true,96,96,false,1504,true)==A::none,"duplicate completion");
    check(s.observe(10,2,true,144,96,true,1600,true)==A::restart,"new activation");
    check(s.observe(11,1,true,80,96,false,1620,true)==A::none,"stale activation");
    check(s.observe(12,2,true,144,96,true,1849,true)==A::none,"early query retry");
    check(s.observe(13,2,true,144,96,true,1850,true)==A::restart,"query retry absent");
    check(s.observe(14,2,false,144,96,true,2110,true)==A::none,"inactive restart");
}

void timing() {
    using Stage=ControlStage;
    CompensatedAutomation<4> old, next;
    std::array<ParameterEvent,8> observed{};
    unsigned n=0;
    auto sink=[&](ParameterEvent e) noexcept {observed[n++]=e;};
    // A change 77 samples from block start enters B after A's 40 samples.
    // B's output gain must wait another 24 samples.
    const auto allocations=cell_test::allocations, deletions=cell_test::deletions;
    cell_test::audio=true;
    const bool in=old.schedule(77,1,.25,40,24,Stage::input);
    const bool out=old.schedule(77,2,.5,40,24,Stage::output);
    old.drain(0,117,sink);
    const bool held=n==0;
    old.drain(117,11,sink);
    const bool moved=next.adopt(old,128,0);
    next.drain(0,13,sink);
    const bool boundary=n==1;
    next.drain(13,1,sink);
    cell_test::audio=false;
    check(in&&out&&held&&boundary&&moved&&!old.pending()&&!next.pending(),"handover timing");
    check(n==2&&observed[0].id==1&&observed[0].frame==0&&observed[1].id==2&&observed[1].frame==0,"edge offsets");
    check(cell_test::allocations==allocations&&cell_test::deletions==deletions,"heap traffic");
    check(next.schedule(10,3,.3,0,0,Stage::input),"zero latency");
    check(next.schedule(10,3,.4,0,0,Stage::input),"second event");
    check(next.schedule(10,4,.5,0,0,Stage::output),"simultaneous output");
    next.drain(8,4,sink);
    check(n==5&&observed[2].frame==2&&observed[2].value==.3&&observed[3].value==.4&&observed[4].id==4,"stable ties");
    check(next.schedule(50,3,.6,22,0,Stage::input)&&next.schedule(51,3,.7,0,0,Stage::input),"retimed events");
    next.drain(50,23,sink);
    check(n==7&&observed[5].frame==1&&observed[6].frame==22,"shorter path misordered");
    for(int i=0;i<4;++i)check(old.schedule(0,3,i,8,0,Stage::input),"early capacity");
    check(!old.schedule(0,3,8,8,0,Stage::input),"overflow was silent");
    double final=-1;
    old.flush([&](ParamId,double v) noexcept {final=v;});
    check(final==3&&!old.pending(),"flush lost accepted target");
    check(!old.schedule(UINT64_MAX,3,1,1,0,Stage::input),"time overflow");
}

struct Probe final:Processor, EditorAutomationMapping, HostLatencyPreparation {
    bool assigned{}, deferred{};
    unsigned active=80, requested=80, staged=80;
    unsigned rendered{},changedAt=UINT32_MAX;
    void prepare(const ProcessSpec&) override { active=staged=requested; }
    void reset() noexcept override {}
    unsigned latency() const noexcept override {return active;}
    void deferHostLatencyChanges(bool v)override{deferred=v;}
    unsigned requestedHostLatency()const noexcept override{return requested;}
    bool acceptHostLatency(unsigned expected)override{
        if(!deferred||requested!=expected)return false;
        staged=expected;return true;
    }
    std::optional<ParameterEdit> hostEditorEdit(ParameterEdit e)noexcept override {
        if(e.id==17&&!assigned)return {};
        if(e.id==17)e.id=18;
        return e;
    }
    void parameterChanged(ParamId id,double)noexcept override{if(id==18)changedAt=rendered;}
    void process(AudioBlock<float> b,const ParameterBank&,const Transport&,std::span<const MidiEvent>)noexcept override{
        active=staged;rendered+=b.frames;
    }
};
void host() {
    const std::array<Parameter,2> params{{{17,"private","Private","",0,1,0},{18,"lane","Lane","",0,1,0}}};
    PluginDescriptor desc{"test.pdc","PDC","SDK","1",2,params};
    auto probe=std::make_unique<Probe>();auto* p=probe.get();
    Engine e(desc,std::move(probe));p->deferHostLatencyChanges(true);e.prepare(48000,128,2);
    ParameterEdit event;
    check(e.editGesture(17,.25)&&!e.pollUiEdit(event)&&e.parameters().get(17)==.25,"private edit leaked");
    p->assigned=true;check(e.editGesture(17,.5),"mapped gesture rejected");
    for(auto kind:{EditType::begin,EditType::value,EditType::end})
        check(e.pollUiEdit(event)&&event.id==18&&event.type==kind,"incomplete mapped gesture");
    check(!e.pollUiEdit(event),"duplicate gesture");
    p->requested=144;check(!p->acceptHostLatency(96)&&p->latency()==80,"stale admission");
    check(p->acceptHostLatency(144)&&p->latency()==80,"changed before audio");
    AudioBuffer<float> a(2,128);a.block().clear();
    const std::array<ParameterEvent,1> changes{{{77,18,.75}}};
    e.process(a.block(),changes);
    check(p->latency()==144&&p->changedAt==77&&!e.pollUiEdit(event),"host playback timing or feedback");
    p->requested=80;e.prepare(48000,128,2);
    check(p->latency()==80,"reactivation failed");
}
}
int main(){
    try { notifications();timing();host();std::cout<<"PASS: notifications, stage timing, handover, overload, lane projection and host playback\n"; }
    catch(const std::exception& e){cell_test::audio=false;std::cerr<<e.what()<<'\n';return 1;}
}
