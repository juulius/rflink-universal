#pragma once
// Universal RX acquisition contract. No hardware dependencies, heap allocation,
// or owned RAW copies. All borrowed views must remain valid during dispatch.
// This is an isolated foundation; no live receiver uses it yet.
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <string_view>
#include <type_traits>

namespace rflink::universal {
using Text = std::string_view;
enum class State : uint8_t {
  measured, estimated, not_measured, not_supported, unavailable, stale,
  invalid, not_applicable, reported, derived, not_recorded
};
constexpr bool has_value(State s) {
  return s==State::measured || s==State::estimated || s==State::reported || s==State::derived;
}
template<class T> class Field {
  T value_{};
  State state_=State::not_recorded;
  Text method_{},reason_="not_recorded";
 public:
  bool set(T value, State state, Text method, Text reason={}) {
    if(!has_value(state) || method.empty() || method.size()>128 || reason.size()>128)return false;
    if constexpr(std::is_floating_point_v<T>) {if(!std::isfinite(value))return false;}
    if constexpr(std::is_same_v<T,Text>) {if(value.empty() || value.size()>128)return false;}
    value_=value;state_=state;method_=method;reason_=reason;return true;
  }
  bool missing(State state, Text reason) {
    if(has_value(state) || reason.empty() || reason.size()>128 ||
       static_cast<uint8_t>(state)>static_cast<uint8_t>(State::not_recorded))return false;
    value_=T{};state_=state;method_={};reason_=reason;return true;
  }
  const T* value() const {return has_value(state_)?&value_:nullptr;}
  State state() const {return state_;}
  Text method() const {return method_;}
  Text reason() const {return reason_;}
};

// Raw view uses physical evidence type, not frequency or driver ID.
// An immutable borrowed payload is valid only for the synchronous sink call.
enum class EvidenceKind : uint8_t {none,signed_pulses_us,demodulated_bits,fifo_bytes};
class RxRawView {
  EvidenceKind kind_=EvidenceKind::none;
  const int32_t* pulses_=nullptr;
  const uint8_t* bytes_=nullptr;
  size_t count_=0,bit_count_=0;
 public:
  static RxRawView pulses(const int32_t* data,size_t n) {
    RxRawView v;
    if(!data || !n || n>1024)return v;
    for(size_t i=0;i<n;++i)if(!data[i])return v;
    v.kind_=EvidenceKind::signed_pulses_us;v.pulses_=data;v.count_=n;return v;
  }
  static RxRawView packed(EvidenceKind kind,const uint8_t* data,size_t n,size_t bits=0) {
    RxRawView v;
    if(!data || !n || n>384 || (kind!=EvidenceKind::fifo_bytes && kind!=EvidenceKind::demodulated_bits))return v;
    if((kind==EvidenceKind::demodulated_bits && (!bits || bits>n*8 || bits<=(n-1)*8)) ||
       (kind==EvidenceKind::fifo_bytes && bits!=0 && bits!=n*8))return v;
    v.kind_=kind;v.bytes_=data;v.count_=n;v.bit_count_=bits;return v;
  }
  EvidenceKind kind() const {return kind_;}
  size_t count() const {return count_;}
  size_t bit_count() const {return bit_count_;}
  const int32_t* pulses() const {return pulses_;}
  const uint8_t* bytes() const {return bytes_;}
};

struct RxIdentity {
  Field<Text> capture_id;
  Field<Text> device_scope;
  Field<Text> boot_id;
  Field<uint64_t> radio_id;
  Field<uint64_t> capture_sequence;
  Field<uint64_t> event_sequence;
  Field<uint64_t> rx_epoch;
  Field<Text> profile_id;
  Field<Text> profile_revision;
  Field<uint64_t> correlation_id;
  Field<uint64_t> callback_sequence;
};

struct RxRf {
  Field<uint64_t> frequency_hz;
  Field<Text> modulation;
  Field<uint64_t> bandwidth_hz;
  Field<uint64_t> data_rate_bps;
  Field<uint64_t> deviation_hz;
  Field<Text> transport;
  Field<Text> profile_snapshot_ref;
  Field<double> actual_frequency_hz;
};

struct RxTime {
  Field<uint64_t> start_us;
  Field<uint64_t> end_us;
  Field<uint64_t> duration_us;
  Field<uint64_t> observed_at_us;
  Field<Text> utc_timestamp;
  Field<uint64_t> utc_timestamp_ms;
  Field<Text> time_basis;
  Field<uint64_t> accuracy_us;
  Field<Text> clock_sync_state;
};

struct RxQuality {
  Field<double> rssi_last_dbm;
  Field<double> rssi_min_dbm;
  Field<double> rssi_max_dbm;
  Field<double> rssi_mean_dbm;
  Field<uint64_t> rssi_sample_count;
  Field<uint64_t> rssi_missed_samples;
  Field<uint64_t> first_sample_us;
  Field<uint64_t> last_sample_us;
  Field<double> sample_coverage;
  Field<uint64_t> max_sample_gap_us;
  Field<double> rssi_offset_db;
  Field<Text> calibration_state;
  Field<uint64_t> carrier_sample_count;
  Field<uint64_t> carrier_high_count;
  Field<Text> carrier_state;
  Field<double> noise_floor_dbm;
  Field<uint64_t> noise_sample_count;
  Field<uint64_t> noise_age_us;
  Field<double> snr_estimate_db;
  Field<uint64_t> lqi;
  Field<double> frequency_offset_hz;
  Field<Text> hardware_crc_state;
};

struct RxIntegrity {
  Field<Text> capture_state;
  Field<Text> frame_state;
  Field<Text> termination_reason;
  Field<bool> saturation;
  Field<bool> truncation;
  Field<bool> gap_before;
  Field<bool> gap_within;
  Field<uint64_t> dropped_units;
  Field<Text> dropped_unit;
  Field<bool> original_evidence_complete;
  Field<Text> acquisition_error;
  Field<Text> filter_outcome;
};

struct RxRawMetadata {
  Field<Text> evidence_kind;
  Field<Text> original_format;
  Field<Text> capture_phase;
  Field<uint64_t> count;
  Field<Text> count_unit;
  Field<uint64_t> bit_count;
  Field<Text> bit_order;
  Field<Text> polarity;
  Field<Text> payload_hash;
  Field<Text> hash_algorithm;
  Field<uint64_t> source_offset;
  Field<Text> source_offset_unit;
  Field<uint64_t> trigger_offset;
  Field<Text> trigger_offset_unit;
  Field<Text> window_boundary_method;
  Field<uint64_t> prehistory;
  Field<uint64_t> posthistory;
};

struct RxHealthIdentity {
  Field<Text> device_scope;
  Field<Text> boot_id;
  Field<uint64_t> radio_id;
  Field<uint64_t> rx_epoch;
  Field<Text> profile_id;
  Field<Text> profile_revision;
  Field<bool> present;
  Field<bool> listening;
  Field<Text> operation_state;
  Field<uint64_t> part_number;
  Field<uint64_t> version;
  Field<bool> readback_verified;
  Field<uint64_t> snapshot_us;
  Field<Text> counter_scope;
  Field<uint64_t> counter_reset_us;
};

struct RxHealthRf {
  Field<uint64_t> frequency_hz;
  Field<Text> modulation;
  Field<uint64_t> bandwidth_hz;
  Field<uint64_t> data_rate_bps;
  Field<uint64_t> deviation_hz;
  Field<Text> transport;
  Field<Text> profile_snapshot_ref;
  Field<uint64_t> spi_clock_hz;
  Field<Text> board_profile_hash;
};

struct RxHealthAcquisition {
  Field<uint64_t> captures;
  Field<uint64_t> complete_windows;
  Field<uint64_t> incomplete_windows;
  Field<uint64_t> bytes_received;
  Field<uint64_t> bits_received;
  Field<uint64_t> pulses_received;
  Field<uint64_t> symbols_received;
  Field<uint64_t> activity_periods;
  Field<uint64_t> receiver_errors;
  Field<uint64_t> hardware_overflows;
  Field<uint64_t> saturated_captures;
  Field<uint64_t> dropped_bytes;
  Field<uint64_t> dropped_bits;
  Field<uint64_t> dropped_captures;
  Field<uint64_t> queue_drops;
  Field<uint64_t> rearm_successes;
  Field<uint64_t> rearm_failures;
  Field<uint64_t> discontinuities;
  Field<Text> last_gap_reason;
  Field<uint64_t> restarts;
  Field<uint64_t> restore_failures;
  Field<uint64_t> listening_interruptions;
  Field<uint64_t> listening_interruption_us;
};

struct RxHealthScheduling {
  Field<uint64_t> queue_used;
  Field<uint64_t> queue_capacity;
  Field<uint64_t> queue_peak;
  Field<Text> queue_unit;
  Field<uint64_t> buffer_used_bytes;
  Field<uint64_t> buffer_capacity_bytes;
  Field<uint64_t> buffer_peak_bytes;
  Field<uint64_t> poll_count;
  Field<uint64_t> max_poll_gap_us;
  Field<uint64_t> max_service_us;
  Field<uint64_t> spi_errors;
  Field<uint64_t> spi_timeouts;
  Field<uint64_t> spi_contention;
  Field<uint64_t> fifo_deadline_risks;
  Field<uint64_t> worker_wakeups;
  Field<uint64_t> worker_coalesced_wakeups;
  Field<uint64_t> stack_free_min_bytes;
  Field<uint64_t> max_sample_read_us;
};

struct RxHealthQualityScope {
  Field<Text> scope;
  Field<uint64_t> start_us;
  Field<uint64_t> end_us;
};

struct RxHealthProcessing {
  Field<uint64_t> examined_captures;
  Field<uint64_t> skipped_captures;
  Field<uint64_t> candidate_count;
  Field<uint64_t> recognized_message_count;
  Field<uint64_t> ambiguous_count;
  Field<uint64_t> rejected_count;
  Field<uint64_t> duplicate_observations;
  Field<uint64_t> confirmed_repeats;
  Field<Text> decoder_coverage;
};

struct RxHealthRetention {
  Field<uint64_t> raw_capacity;
  Field<uint64_t> raw_used;
  Field<uint64_t> raw_peak;
  Field<uint64_t> raw_overwrites;
  Field<uint64_t> signal_capacity;
  Field<uint64_t> signal_used;
  Field<uint64_t> signal_peak;
  Field<uint64_t> signal_overwrites;
  Field<uint64_t> noise_used;
  Field<uint64_t> noise_overwrites;
  Field<uint64_t> sampled_out;
  Field<uint64_t> detail_evictions;
  Field<uint64_t> rejected_saves;
  Field<uint64_t> detail_bytes_used;
  Field<uint64_t> detail_missing;
};

// No decoder verdict or retention policy in the hardware acquisition object.
// Those are attached downstream to the same capture identity.
// Metadata is a staging view, not a per-record ring entry or ISR stack object.
// Measure target sizeof/stack usage before wiring; compact storage separately.
struct RxCapture {
  RxIdentity identity;
  RxRf rf;
  RxTime time;
  RxQuality quality;
  RxRawMetadata raw_metadata;
  RxIntegrity integrity;
  RxRawView raw;
};
struct RxHealth {
  RxHealthIdentity identity;
  RxHealthRf rf;
  RxHealthAcquisition acquisition;
  RxHealthScheduling scheduling;
  RxHealthQualityScope quality_scope;
  RxQuality quality;
  RxHealthProcessing processing;
  RxHealthRetention retention;
};
class RxCaptureSink {
 public:
  virtual ~RxCaptureSink()=default;
  virtual void on_capture(const RxCapture& capture)=0;
};
static_assert(std::is_trivially_copyable_v<RxCapture>);
static_assert(sizeof(RxRawView)<=40);
} // namespace rflink::universal
