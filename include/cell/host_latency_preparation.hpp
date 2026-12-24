#pragma once
#include <cstdint>
namespace cell {
// Optional prepared-graph contract for formats whose latency is fixed between
// activations (CLAP and activation-based VST3 hosts). Configure on the joined
// control thread before activation. Explicit host-query admission is separate.
// A DSP-changing request may be accepted/saved without replacing active audio;
// requestedHostLatency() lets the adapter ask for a host restart. prepare()
// commits the latest accepted target while audio is stopped. No audio locking.
class HostLatencyPreparation {
public:
 virtual ~HostLatencyPreparation()=default;
 virtual void deferHostLatencyChanges(bool)=0;
 virtual std::uint32_t requestedHostLatency()const noexcept=0;
 // Non-audio host control query for hosts that apply PDC at the next process
 // boundary instead of reactivating. Publishes an already prepared target;
 // active DSP/latency still change only on the next audio admission. A stale
 // expected target or backpressure must leave active/accepted state intact.
 virtual bool acceptHostLatency(std::uint32_t){return false;}
};
}
