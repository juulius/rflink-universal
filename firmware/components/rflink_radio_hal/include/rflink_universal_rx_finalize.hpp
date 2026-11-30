#pragma once
// Phase B1: common capture finalization, independent of acquisition transport.
// No allocation, no payload copy, no driver calls and no log/decoder side effects.
// The caller owns staging and all borrowed data until synchronous dispatch ends.
#include "rflink_universal_rx.hpp"

namespace rflink::universal {
enum class CaptureCheck : uint8_t {
  ok, missing_identity, invalid_raw, conflicting_raw_metadata,
  invalid_source_coordinates, invalid_time_interval
};

inline Text evidence_name(EvidenceKind kind) {
  switch(kind) {
    case EvidenceKind::signed_pulses_us: return "signed_pulses_us";
    case EvidenceKind::demodulated_bits: return "demodulated_bits";
    case EvidenceKind::fifo_bytes: return "fifo_bytes";
    default: return {};
  }
}
template<class T>
inline bool agrees(const Field<T>& field,T expected) {
  const auto* value=field.value();
  return !value || *value==expected;
}

// Only the number of bits actually stored is inferred for packed FIFO bytes.
// It is not the on-air frame length or number of received messages.
inline uint64_t stored_bit_count(const RxRawView& raw) {
  if(raw.kind()==EvidenceKind::fifo_bytes)return uint64_t(raw.count())*8u;
  if(raw.kind()==EvidenceKind::demodulated_bits)return raw.bit_count();
  return 0;
}

inline CaptureCheck check_capture(const RxCapture& c) {
  const auto* radio=c.identity.radio_id.value();
  const auto* seq=c.identity.capture_sequence.value();
  const auto* freq=c.rf.frequency_hz.value();
  if(!radio || *radio>255 || !seq || !*seq || !freq || !*freq ||
     !c.identity.capture_id.value() || !c.identity.boot_id.value() ||
     !c.identity.rx_epoch.value())return CaptureCheck::missing_identity;

  const auto kind=c.raw.kind();
  const Text name=evidence_name(kind);
  if(name.empty() || !c.raw.count())return CaptureCheck::invalid_raw;
  const bool pulses=kind==EvidenceKind::signed_pulses_us;
  const Text unit=pulses?"pulses":"bytes";
  const auto bits=stored_bit_count(c.raw);
  const auto& m=c.raw_metadata;
  if(!agrees(m.evidence_kind,name) || !agrees(m.count,uint64_t(c.raw.count())) ||
     !agrees(m.count_unit,unit) ||
     (pulses? m.bit_count.value()!=nullptr : !agrees(m.bit_count,bits)))
    return CaptureCheck::conflicting_raw_metadata;

  // A coordinate and its unit must be supplied together. A trigger, if known,
  // must refer to the same coordinate system and be inside the retained view.
  const auto* start=m.source_offset.value();
  const auto* start_unit=m.source_offset_unit.value();
  const auto* trigger=m.trigger_offset.value();
  const auto* trigger_unit=m.trigger_offset_unit.value();
  if(bool(start)!=bool(start_unit) || bool(trigger)!=bool(trigger_unit) ||
     (trigger && (!start || *trigger_unit!=*start_unit)))
    return CaptureCheck::invalid_source_coordinates;
  if(start) {
    uint64_t span=0;
    if(*start_unit==unit)span=c.raw.count();
    else if(!pulses && *start_unit=="bits")span=bits;
    if(!span || *start>UINT64_MAX-(span-1) ||
       (trigger && (*trigger<*start || *trigger-*start>=span)))
      return CaptureCheck::invalid_source_coordinates;
  }

  const auto* begin=c.time.start_us.value();
  const auto* end=c.time.end_us.value();
  const auto* duration=c.time.duration_us.value();
  if(begin && end && (*end<*begin || (duration && *duration!=*end-*begin)))
    return CaptureCheck::invalid_time_interval;
  // Do not infer the on-air start/end/duration or quality from log time,
  // pulse sums, nominal bitrate, raw bytes or radio index.
  return CaptureCheck::ok;
}

// Validation is transactional with respect to staging: rejected captures
// are not modified. Known raw shape facts are derived from the typed view,
// while producer-supplied matching provenance and missing measurements remain.
inline CaptureCheck finalize_capture(RxCapture& c) {
  const auto result=check_capture(c);
  if(result!=CaptureCheck::ok)return result;
  auto& m=c.raw_metadata;
  const auto kind=c.raw.kind();
  const bool pulses=kind==EvidenceKind::signed_pulses_us;
  if(!m.evidence_kind.value())m.evidence_kind.set(evidence_name(kind),State::derived,"typed_raw_view");
  if(!m.count.value())m.count.set(c.raw.count(),State::derived,"typed_raw_view");
  if(!m.count_unit.value())m.count_unit.set(pulses?"pulses":"bytes",State::derived,"typed_raw_view");
  if(pulses) {
    if(m.bit_count.state()==State::not_recorded)
      m.bit_count.missing(State::not_applicable,"raw_pulses_not_decoded_bits");
  } else if(!m.bit_count.value()) {
    m.bit_count.set(stored_bit_count(c.raw),State::derived,"stored_raw_bits");
  }
  return CaptureCheck::ok;
}

// Staging stays caller-owned and must not be queued by copying borrowed views.
// The sink runs synchronously outside the ISR/FIFO deadline worker.
inline CaptureCheck dispatch_capture(RxCapture& staging,RxCaptureSink& sink) {
  const auto result=finalize_capture(staging);
  if(result==CaptureCheck::ok)sink.on_capture(staging);
  return result;
}

// Explicit host/target compile-time ceiling for staging, NOT a ring allocation
// or a promise of free internal heap. Measure target ABI before live wiring.
static_assert(sizeof(RxCapture)<=4096,"capture staging exceeds 4 KiB ceiling");
static_assert(sizeof(RxHealth)<=6144,"health staging exceeds 6 KiB ceiling");
} // namespace rflink::universal
