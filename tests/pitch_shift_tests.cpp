// SPDX-License-Identifier: Apache-2.0
#include "allocation_watch.hpp"
#include <cell/pitch_shift.hpp>
#include <cstring>
#include <iostream>
#include <random>

namespace {
using Audio = std::vector<std::vector<float>>;
constexpr double pi = std::numbers::pi;
void require(bool value, const char* why) {
    if (!value) throw std::runtime_error(why);
}
double amplitude(const std::vector<float>& x,double rate,double hz) {
    std::complex<double> sum{}; double weight=0;
    const auto first=x.size()/3,last=2*x.size()/3;
    for(auto i=first;i<last;++i) {
        const double w=.5-.5*std::cos(2*pi*(i-first)/double(last-first));
        sum+=double(x[i])*w*std::polar(1.,-2*pi*hz*i/rate);weight+=w;
    }
    return 2*std::abs(sum)/weight;
}
Audio process(const Audio& in, cell::pitch::ShiftConfig config) {
    config.channels=in.size();
    cell::pitch::OfflinePitchShift engine(config);
    Audio out(in.size(),std::vector<float>(in[0].size()));
    cell_test::allocations=cell_test::deletions=0;
    cell_test::audio=true;
    const bool ok=engine.render(in[0].size(),[&](auto c,auto n){return in[c][n];},
        [&](auto c,auto n,float v){out[c][n]=v;},[]{return false;});
    cell_test::audio=false;
    require(ok,"Original pitch render failed");
    require(!cell_test::allocations&&!cell_test::deletions,"Prepared pitch render allocated/freed memory");
    for(const auto& c:out)for(float v:c)require(std::isfinite(v),"Nonfinite pitch sample");
    return out;
}
void neutralityAndAdmission() {
    Audio source(2,std::vector<float>(3600));
    for(size_t i=0;i<source[0].size();++i){source[0][i]=float(.2*std::sin(.137*i));source[1][i]=-source[0][i];}
    cell::pitch::ShiftConfig c;c.sampleRate=12000;c.ratio=1;
    const auto out=process(source,c);
    for(size_t i=0;i<source.size();++i)
        require(!std::memcmp(source[i].data(),out[i].data(),source[i].size()*sizeof(float)),"Unity not sample-identical");
    c.ratio=1.25;
    const auto first=process(source,c),second=process(source,c);
    require(first==second,"Original pitch output is nondeterministic");
    c.workspaceLimitBytes=1;
    bool rejected=false;try{cell::pitch::OfflinePitchShift denied(c);}catch(const std::length_error&){rejected=true;}
    require(rejected,"Caller workspace allowance was not enforced");
    c.workspaceLimitBytes=0;c.ratio=0;
    rejected=false;try{cell::pitch::OfflinePitchShift denied(c);}catch(const std::invalid_argument&){rejected=true;}
    require(rejected,"Invalid pitch ratio accepted");
}
void tonesAndIndependentQuietChannels() {
    for(double rate:{12000.,48000.}) {
        Audio source(4,std::vector<float>(size_t(rate)));
        for(size_t n=0;n<source[0].size();++n){
            source[0][n]=float(.2*std::sin(2*pi*220*n/rate));
            source[1][n]=-source[0][n];
            source[2][n]=float(1e-7*std::sin(2*pi*329.6275569128699*n/rate));
            source[3][n]=float(1e-15*std::sin(2*pi*523.2511306011972*n/rate));
        }
        cell::pitch::ShiftConfig c;c.sampleRate=rate;c.ratio=std::exp2(.5/12);
        const auto out=process(source,c);
        require(amplitude(out[0],rate,220*c.ratio)>.18,"Small-correction tone lost level");
        require(amplitude(out[2],rate,329.6275569128699*c.ratio)>8.5e-8,"Loud channel masked independent quiet note");
        require(amplitude(out[3],rate,523.2511306011972*c.ratio)>8.5e-16,"Pitch detection imposed absolute signal floor");
        for(size_t n=0;n<out[0].size();++n)
            require(std::abs(out[0][n]+out[1][n])<2e-6,"Shared phase broke inverted pair");
        require(amplitude(out[2],rate,220*c.ratio)<1e-10,"Pitch shift mixed channel content");
    }
}
void attackClockAndAperiodicChannels() {
    constexpr double rate=12000;
    cell::pitch::ShiftConfig c;c.sampleRate=rate;c.ratio=2;
    for(size_t marker:{size_t(0),size_t(1700),size_t(3599)}) {
        Audio source(1,std::vector<float>(3600));source[0][marker]=1;
        const auto out=process(source,c);
        const auto peak=std::max_element(out[0].begin(),out[0].end());
        require(size_t(peak-out[0].begin())==marker&&*peak>.999,"Attack moved, smeared or vanished");
    }
    Audio source(2,std::vector<float>(12000));std::mt19937 rng(712);
    std::uniform_real_distribution<float> noise(-.03f,.03f);
    for(size_t n=0;n<source[0].size();++n){source[0][n]=float(.2*std::sin(2*pi*220*n/rate));source[1][n]=noise(rng);}
    const auto out=process(source,c);
    require(amplitude(out[0],rate,440)>.18,"Aperiodic channel prevented other channel pitch edit");
    double error=0;
    for(size_t n=0;n<source[1].size();++n)error=std::max(error,double(std::abs(out[1][n]-source[1][n])));
    require(error<1e-6,"Independent aperiodic channel lost protected waveform");
}
void cancellationAndLongVirtualSources() {
    cell::pitch::ShiftConfig c;c.sampleRate=12000;c.ratio=1.1;
    cell::pitch::OfflinePitchShift engine(c);const auto memory=engine.workspaceBytes();
    size_t calls=0,writes=0;
    require(!engine.render((uint64_t(1)<<34)+123,
        [](auto,auto n){return float(.2*std::sin(double(n)*.17));},
        [&](auto,auto,float){++writes;},[&]{return ++calls>100;}),"Long virtual source ignored cancellation");
    require(calls==101&&engine.workspaceBytes()==memory,"Long source changed cancellation or workspace");
    bool readOutside=false;
    require(engine.render(17,[&](auto,auto n){if(n>=17)readOutside=true;return n==0?1.f:0.f;},
        [](auto,auto,float){},[]{return false;}),"Short source was rejected");
    require(!readOutside,"Pitch engine read outside source range");
}
void mixedAttackAndNoPreEcho() {
    constexpr double rate=12000;
    constexpr size_t marker=4200;
    Audio pluck(1,std::vector<float>(12000));
    for(size_t n=marker;n<pluck[0].size();++n) {
        const double t=(n-marker)/rate;
        for(int k=1;k<=12;++k)
            pluck[0][n]+=float(.15/k*std::sin(2*pi*110*k*t)*std::exp(-t*(3+.12*k)));
    }
    cell::pitch::ShiftConfig config;config.sampleRate=rate;config.ratio=std::exp2(1./12);
    const auto shifted=process(pluck,config);
    for(size_t n=0;n<marker;++n)
        require(shifted[0][n]==0,"Pitch processing introduced sound before a source onset");
    for(size_t n=marker;n<marker+10;++n)
        require(std::abs(shifted[0][n]-pluck[0][n])<1e-6,"Protected attack changed before its hold interval");
    Audio steady(1,std::vector<float>(12000));
    for(size_t n=0;n<steady[0].size();++n)
        steady[0][n]=float(.2*std::sin(2*pi*220*n/rate));
    auto clicked=steady;clicked[0][marker]+=.8f;
    const auto plain=process(steady,config),withClick=process(clicked,config);
    double pre=0;size_t peak=marker;
    for(size_t n=marker-100;n<marker+100;++n) {
        const auto difference=withClick[0][n]-plain[0][n];
        if(n<marker)pre=std::max(pre,double(std::abs(difference)));
        if(std::abs(difference)>std::abs(withClick[0][peak]-plain[0][peak]))peak=n;
    }
    require(peak==marker,"Mixed impulse changed its physical sample position");
    require(pre<1e-5,"Mixed impulse contaminated preceding pitched audio");
    require(std::abs(withClick[0][marker]-plain[0][marker]-.8f)<1e-5,"Mixed impulse lost its source residual");
}
void expressiveVibrato() {
    constexpr double rate=12000;
    Audio source(1,std::vector<float>(24000));double phase=0;
    for(size_t n=0;n<source[0].size();++n) {
        const double cents=30*std::sin(2*pi*5*n/rate);
        phase+=2*pi*220*std::exp2(cents/1200)/rate;
        source[0][n]=float(.25*std::sin(phase));
    }
    cell::pitch::ShiftConfig c;c.sampleRate=rate;c.ratio=2;
    const auto out=process(source,c);
    // Measure the output waveform's interpolated cycle periods independently
    // of the engine's FFT or its estimated pitch/phase metadata.
    double previous=-1,sum=0,sine=0,cosine=0,weight=0;
    for(size_t n=1;n<out[0].size();++n)
        if(out[0][n-1]<=0&&out[0][n]>0) {
            const double crossing=n-1-double(out[0][n-1])/(out[0][n]-out[0][n-1]);
            if(previous>=0) {
                const double time=(previous+crossing)/(2*rate),period=(crossing-previous)/rate;
                if(time>=.5&&time<1.5) {
                    const double cents=1200*std::log2(1/(period*440));
                    sum+=cents*period;sine+=cents*period*std::sin(2*pi*5*time);
                    cosine+=cents*period*std::cos(2*pi*5*time);weight+=period;
                }
            }
            previous=crossing;
        }
    require(weight>.9,"Insufficient output cycles for vibrato measurement");
    const double depth=2*std::hypot(sine,cosine)/weight;
    require(std::abs(sum/weight)<1,"Expressive shift missed its mean pitch");
    require(depth>25&&depth<35,"Whole-signal shift flattened or exaggerated source vibrato");
    std::cout<<"original_vibrato source_depth_cents=30 octave_up_depth_cents="<<depth<<'\n';
}
void nyquistAndAliasRejection() {
    constexpr double rate=12000;
    Audio source(1,std::vector<float>(12000));
    for(size_t n=0;n<source[0].size();++n)source[0][n]=(n&1)?-.2f:.2f;
    cell::pitch::ShiftConfig config;config.sampleRate=rate;config.ratio=.5;
    auto output=process(source,config);
    require(amplitude(output[0],rate,3000)>.18,"Nyquist component was not transposed downward");
    for(size_t n=0;n<source[0].size();++n)
        source[0][n]=float(.2*std::sin(2*pi*4000*n/rate));
    config.ratio=2;output=process(source,config);
    double energy=0;for(size_t n=4000;n<8000;++n)energy+=double(output[0][n])*output[0][n];
    require(std::sqrt(energy/4000)<1e-5,"Out-of-band pitch folded back into the audible range");
}
}
int main()try {
    neutralityAndAdmission();tonesAndIndependentQuietChannels();attackClockAndAperiodicChannels();
    cancellationAndLongVirtualSources();mixedAttackAndNoPreEcho();expressiveVibrato();nyquistAndAliasRejection();
    std::cout<<"PASS original Cell pitch shift: prepared allocation-free workspace, exact unity, "
        "small shifts, independent quiet channels, protected impulse/noise clocks, "
        "determinism, cancellation and 64-bit virtual source\n";
}catch(const std::exception& e){cell_test::audio=false;std::cerr<<"FAIL "<<e.what()<<'\n';return 1;}
