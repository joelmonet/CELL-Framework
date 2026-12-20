// SPDX-License-Identifier: Apache-2.0
#include <cell/macos_io.hpp>
#include "io_abi.hpp"
#define CELL_COREMIDI_VERIFY_LAYOUT
#include "CellCoreMidi.hpp"
#ifdef NDEBUG
#error Build the CoreAudio contracts with assertions enabled (-UNDEBUG).
#endif
#include <cassert>
#include <cstring>
#include <cmath>
#include <iostream>
#include <vector>
#include <future>
#include <atomic>
#include <thread>
struct __CFString {const char*text;};
namespace {
using namespace cell::macos;
std::atomic<bool> callbackEntered{},releaseCallback{};
UInt period=128;double rate=48000;bool failSet=false,failPeriod=false,failStart=false,failStop=false;
// Model a successful HAL write whose effects arrive on later reads.
bool delayed{}, ignoreRate{};
double pendingRate{}, staleStreamRate{};
UInt pendingPeriod{};
unsigned oldRateReads{}, oldPeriodReads{}, staleStreamReads{};
Audio::Callback proc{};void*context{};unsigned calls{};
__CFString uid{"fixture-device"},name{"Test HAL"};
Status get(UInt id,const Address*a,UInt,const void*qualifier,UInt*bytes,void*out){
 auto copy=[&](const auto&v){if(*bytes<sizeof(v))return Status(-50);std::memcpy(out,&v,sizeof(v));*bytes=sizeof(v);return Status(0);};
 if(a->selector==defaultInput||a->selector==defaultOutput)return copy(UInt(99));
 if(a->selector==nominalRate){
    if(oldRateReads && --oldRateReads == 0) {
        rate = pendingRate;
        period = 512; // The driver chooses a new default when the rate changes.
    }
    return copy(rate);
 }
 if(a->selector==bufferFrames){
    if(oldPeriodReads && --oldPeriodReads == 0) period = pendingPeriod;
    return copy(period);
 }
 if(a->selector==translateUid){auto key=*static_cast<const String*>(qualifier);return copy(UInt(std::strcmp(key->text,"fixture-device")==0?99:0));}
 if(a->selector==fourCC('d','e','v','#'))return copy(UInt(99));
 if(a->selector==fourCC('u','i','d',' '))return copy(String(&uid));
 if(a->selector==fourCC('l','n','a','m'))return copy(String(&name));
 if(a->selector==streams)return copy(UInt(id==99?100:0));
 if(a->selector==virtualFormat){StreamFormat f{staleStreamReads && --staleStreamReads ? staleStreamRate : rate,linearPcm,floatFlag,8,1,8,2,32,0};return copy(f);}
 return -50;
}
Status size(UInt,const Address*a,UInt,const void*,UInt*b){*b=(a->selector==streams||a->selector==fourCC('d','e','v','#'))?4:0;return 0;}
Status set(UInt,const Address*a,UInt,const void*,UInt n,const void*v){
    if(failSet || (failPeriod && a->selector == bufferFrames)) return -50;
    if(a->selector == nominalRate && n == sizeof(double)) {
        const auto value = *static_cast<const double*>(v);
        if(ignoreRate) return 0;
        if(delayed) {
            pendingRate = value;
            staleStreamRate = rate;
            oldRateReads = staleStreamReads = 3;
        } else rate = value;
    } else if(a->selector == bufferFrames && n == sizeof(UInt)) {
        const auto value = *static_cast<const UInt*>(v);
        if(delayed) {
            pendingPeriod = value;
            oldPeriodReads = 3;
        } else period = value;
    } else return -50;
    return 0;
}
Status create(UInt,Audio::Callback p,void*c,Audio::Callback*out){proc=p;context=c;*out=p;return 0;}
Status start(UInt,Audio::Callback){return failStart?-50:0;}
Status stop(UInt,Audio::Callback){return failStop?-50:0;}
Status destroy(UInt,Audio::Callback){proc=nullptr;context=nullptr;return 0;}
std::string createdText;__CFString created{};
String makeString(const __CFAllocator*,const char*value,UInt){createdText=value;created.text=createdText.c_str();return &created;}
void release(const void*){}
long length(String s){return std::strlen(s->text);}
long maximum(long n,UInt){return n*4;}
unsigned char cstring(String s,char*out,long n,UInt){if(n<=static_cast<long>(std::strlen(s->text)))return 0;std::strcpy(out,s->text);return 1;}
void callback(void*,float*out,const float*in,unsigned n)noexcept{++calls;for(unsigned i=0;out&&i<2*n;++i)out[i]=in?in[i]:float(i%17)/17;}
void blockingCallback(void*owner,float*out,const float*in,unsigned n)noexcept{callback(owner,out,in,n);callbackEntered=true;while(!releaseCallback.load())std::this_thread::yield();}
void pump(unsigned count,bool capture=false){std::vector<float> samples(count*2,0.125f),out(count*2,1.f);BufferList input{1,{{2,UInt(samples.size()*4),samples.data()}}},output{1,{{2,UInt(out.size()*4),out.data()}}};assert(proc);assert(proc(99,nullptr,capture?&input:nullptr,nullptr,&output,nullptr,context)==0);
 if(count<=4096){for(unsigned i=0;i<out.size();++i)assert(out[i]==(capture?0.125f:float(i%17)/17));}
 else for(float value:out)assert(value==0.f);
}
}
namespace cell::macosTest {
void* resolve(const char*n)noexcept {
#define API(s,f) if(!std::strcmp(n,s))return reinterpret_cast<void*>(&f)
 API("AudioObjectGetPropertyData",get);API("AudioObjectGetPropertyDataSize",size);API("AudioObjectSetPropertyData",set);
 API("AudioDeviceCreateIOProcID",create);API("AudioDeviceStart",start);API("AudioDeviceStop",stop);API("AudioDeviceDestroyIOProcID",destroy);
 API("CFStringCreateWithCString",makeString);API("CFRelease",release);API("CFStringGetLength",length);API("CFStringGetMaximumSizeForEncoding",maximum);API("CFStringGetCString",cstring);
 return nullptr;
}
}
void checkPacketStride() {
    namespace midi = cell::macos::midi1;
    midi::MIDIPacketList list{};
    const auto* bytes = reinterpret_cast<const std::byte*>(&list);
    auto& first = list.packet[0];
    first.length = 3;
    const auto* next = reinterpret_cast<const std::byte*>(midi::MIDIPacketNext(&first));
#if defined(__aarch64__) || defined(__arm64__)
    assert(next - bytes == 20);
#else
    assert(next - bytes == 17);
#endif
}
void checkDelayedConfiguration() {
    cell::audio::Device device;
    cell::audio::DeviceConfig config;
    config.inputChannels = 0;
    config.output = "fixture-device";
    config.periodFrames = 128;
    delayed = true;
    for (auto requested : {44100u, 48000u}) {
        config.sampleRate = requested;
        const auto format = device.open(config, callback, nullptr);
        assert(format.sampleRate == requested && period == config.periodFrames);
        assert(!oldRateReads && !oldPeriodReads && !staleStreamReads);
        device.close();
    }
    delayed = false;

    // A write acknowledged but never applied must not open a stale stream.
    ignoreRate = true;
    config.sampleRate = 44100;
    bool timedOut = false;
    try {
        device.open(config, callback, nullptr);
    } catch (const std::runtime_error& error) {
        timedOut = std::strstr(error.what(), "rate did not settle") != nullptr;
    }
    assert(timedOut && !device.isOpen() && !proc && rate == 48000 && period == 128);
    ignoreRate = false;
}
int main(){
 checkPacketStride();
 checkDelayedConfiguration();
 cell::audio::Device d;auto devices=d.enumerate();assert(devices.inputs.size()==1&&devices.outputs.size()==1&&devices.outputs[0].id=="fixture-device"&&devices.outputs[0].defaultDevice);
 cell::audio::DeviceConfig c;c.inputChannels=0;c.output="fixture-device";c.sampleRate=44100;c.periodFrames=128;
 auto f=d.open(c,callback,nullptr);assert(f.sampleRate==44100&&f.requestedPeriodFrames==128&&f.outputChannels==2&&d.isOpen());
 for(int epoch=0;epoch<5;++epoch){assert(d.start());for(int i=0;i<4;++i)pump(128);d.stop();assert(!d.stats().running);}
 // Noninterleaved hardware buffers retain sample identity on both channels.
 assert(d.start());
 float left[128],right[128],outLeft[128]{},outRight[128]{};
 for(unsigned i=0;i<128;++i){left[i]=float(i)/128;right[i]=-left[i];}
 struct Planar {UInt count;cell::macos::AudioBuffer buffers[2];};
 Planar pi{2,{{1,sizeof(left),left},{1,sizeof(right),right}}},po{2,{{1,sizeof(outLeft),outLeft},{1,sizeof(outRight),outRight}}};
 // Playback-only mode intentionally ignores capture and writes both outputs.
 proc(99,nullptr,reinterpret_cast<BufferList*>(&pi),nullptr,reinterpret_cast<BufferList*>(&po),nullptr,context);
 for(unsigned i=0;i<128;++i){assert(outLeft[i]==float((i*2)%17)/17);assert(outRight[i]==float((i*2+1)%17)/17);}
 d.stop();std::fill_n(outLeft,128,1.f);std::fill_n(outRight,128,1.f);
 proc(99,nullptr,nullptr,nullptr,reinterpret_cast<BufferList*>(&po),nullptr,context);
 for(unsigned i=0;i<128;++i)assert(outLeft[i]==0&&outRight[i]==0);
 assert(calls==21&&d.stats().frames==2688&&d.stats().maximumCallbackNanoseconds>0);d.close();assert(!d.isOpen()&&!proc);
 c.inputChannels=2;c.outputChannels=2;c.input="fixture-device";f=d.open(c,callback,nullptr);assert(d.start());pump(128,true);
 proc(99,nullptr,reinterpret_cast<BufferList*>(&pi),nullptr,reinterpret_cast<BufferList*>(&po),nullptr,context);
 for(unsigned i=0;i<128;++i)assert(outLeft[i]==left[i]&&outRight[i]==right[i]);
 assert(d.stats().missingInputCallbacks==0);pump(128);assert(d.stats().missingInputCallbacks==1);pump(8192);assert(d.stats().interrupted);d.close();
 c.inputChannels=0;c.periodFrames=256;failSet=true;bool failed=false;try{d.open(c,callback,nullptr);}catch(...){failed=true;}assert(failed&&!d.isOpen());failSet=false;
 const double previousRate=rate;
 c.sampleRate=48000;failPeriod=true;failed=false;
 try{d.open(c,callback,nullptr);}catch(...){failed=true;}
 assert(failed&&!d.isOpen()&&rate==previousRate);
 failPeriod=false;
 d.open(c,callback,nullptr);failStart=true;assert(!d.start()&&!d.error().empty()&&!d.stats().running);failStart=false;assert(d.start());pump(256);failStop=true;d.stop();
 assert(d.stats().interrupted&&!d.start()&&!d.error().empty());
 failStop=false;d.close();
 c.output="fixture-device";d.open(c,blockingCallback,nullptr);assert(d.start());
 auto audio=std::async(std::launch::async,[]{pump(256);});
 while(!callbackEntered.load())std::this_thread::yield();
 auto stopping=std::async(std::launch::async,[&]{d.stop();});
 assert(stopping.wait_for(std::chrono::milliseconds(50))==std::future_status::timeout);
 releaseCallback=true;audio.get();stopping.get();d.close();
 c.output="missing";failed=false;try{d.open(c,callback,nullptr);}catch(...){failed=true;}assert(failed&&!d.isOpen());
 std::cout<<"CoreAudio adapter: discovery, configuration, first start, 5 restarts, callback sizes, duplex, missing capture, interruption and failures passed\n";
}
