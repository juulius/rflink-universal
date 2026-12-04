#include <cstring>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "rflink_cc1101_spi.hpp"
#include "rflink_native_boot_guard.hpp"
#include "rflink_packet_rx.hpp"
#include "rflink_fifo_stream_rx.hpp"
#include "rflink_fifo_raw_window.hpp"
#include "rflink_sync_868_bench_rx.hpp"
#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
#include "rflink_sync868_live.hpp"
#include "rflink_sync868_raw_candidate.hpp"
#include "freertos/queue.h"
#endif
#include "rflink_radio_manager.hpp"
#include "rflink_rx_watchdog.hpp"
// Compile the universal contract and staging ceilings on the target ABI;
// no live acquisition or export call is connected in phase B2.
#include "rflink_universal_rx_json.hpp"
#include "rflink_universal_rx_bridge.hpp"
#include "rflink_universal_rx_budget.hpp"
#include "rflink_universal_rx_telemetry.hpp"
#include "rflink_rmt_rx.hpp"
#include "rflink_ook_rx.hpp"
#include "rflink_native_decoder.hpp"
#include "rflink_user_library_nvs.hpp"
#include "rflink_raw_capture.hpp"
#include "rflink_uart_tx.hpp"
#include "rflink_rmt_tx.hpp"
#include "rflink_packet_tx.hpp"
#include "rflink_native_safety.hpp"
#include <atomic>
#include "freertos/task.h"
#include "rflink_web_ota.hpp"
#include "rflink_mqtt.hpp"
#include "rflink_crash_report.hpp"
#include "rflink_time.hpp"
#include "rflink_status_led.hpp"
#include "rflink_log_store.hpp"
#include "rflink_log_details.hpp"
#include "nvs.h"
#include "esp_heap_caps.h"
#include <new>
// Selected by CMake from the immutable release identity: main/Experimental
// uses fixed synchronous 868 GDO DATA+CLOCK; RC/Stable retains the FIFO RX.
#ifndef RFLINK_ENABLE_SYNC_868_BENCH
#define RFLINK_ENABLE_SYNC_868_BENCH 0
#endif
#ifndef RFLINK_ENABLE_STREAM_868
#define RFLINK_ENABLE_STREAM_868 0
#endif
#if RFLINK_ENABLE_STREAM_868 && RFLINK_ENABLE_SYNC_868_BENCH
#error Only one 868 MHz RX transport can be active
#endif
namespace {
static std::atomic<uint32_t> rx_worker_cycles{0};
static uint32_t boot_uptime_ms(){return static_cast<uint32_t>(esp_timer_get_time()/1000);}
static void startup_memory_checkpoint(const char* stage) {
  (void)stage;  // Host syntax stubs discard ESP_LOGI arguments.
  // One-time early-boot observations only. The exp.16 failure followed an
  // NVS write in esp_partition_next(); detect main-stack exhaustion or a
  // damaged internal heap before the next flash write.
  const auto stack_low_water=static_cast<unsigned long>(
    uxTaskGetStackHighWaterMark(nullptr));  // ESP-IDF reports bytes.
  const auto internal_free=static_cast<unsigned long>(
    heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  const bool heap_ok=heap_caps_check_integrity(MALLOC_CAP_INTERNAL,false);
  ESP_LOGI("rflink.bootmem",
           "%s: main_stack_min_free=%lu B internal_heap_free=%lu B heap_integrity=%s",
           stage,stack_low_water,internal_free,heap_ok?"OK":"FAILED");
}

static rflink::PacketRx868* rx868=nullptr;
static rflink::FifoStreamRx868* rx868stream=nullptr;
static rflink::Cc1101Sync868BenchRx* rx868sync=nullptr;
static rflink::OokPulseReceiver* ook433a=nullptr;
static rflink::OokPulseReceiver* ook433b=nullptr;
static rflink::RadioManager* rx_manager=nullptr;
static rflink::Cc1101SpiBus* rx_bus=nullptr;
static rflink::LogStore* event_logs=nullptr;
static rflink::DetailStore* detail_logs=nullptr;
// One ordinary RX consumer owns both original pulse scratch and FIFO staging.
// No allocation in the acquisition task; the previous PSRAM budget is unchanged.
static rflink::universal::RetainedCaptureWorkspace* universal_workspace=nullptr;
static rflink::universal::RetainedCaptureStage* universal_metadata=nullptr;
static rflink::universal::MigrationSnapshot universal_state{};
static auto& universal_counts=universal_state.radios;
static rflink::universal::MigrationTelemetry universal_telemetry;
#if RFLINK_ENABLE_SYNC_868_BENCH
// The radio RX worker ONLY performs a zero-wait copy to a fixed queue.
// All codec work runs in a separate, lower-priority FreeRTOS task.
struct Sync868Work {
  rflink::ClockedBitBlock block{};
  uint32_t sequence=0;
};
static constexpr UBaseType_t kSync868QueueDepth=8;
static QueueHandle_t sync868_queue=nullptr;
static QueueHandle_t carrier_raw_queue=nullptr;
static bool forward_carrier_raw(void*,const rflink::CarrierRawWindow& window){
  return carrier_raw_queue && xQueueSend(carrier_raw_queue,&window,0)==pdTRUE;
}
static rflink::Sync868LiveDecoder sync868_live;
static rflink::Sync868RawCandidateDetector sync868_raw_detector;
static void forward_sync868_block(void*,const rflink::ClockedBitBlock& block,
                                  uint32_t sequence) {
  if(!sync868_queue)return;
  Sync868Work work{block,sequence};
  if(xQueueSend(sync868_queue,&work,0)!=pdTRUE)
    sync868_live.note_queue_drop();
}
// One compact record per completed observed carrier period, not per sample.
// No RAW buffer use or recognition count; no RF payload or heap allocation.
// The shared Noise stream hides unclassified activity by default.
static void log_sync868_activity(void*,const rflink::RxActivityPeriod& p){
  if(!event_logs)return;
  const uint64_t span=p.last_high_us-p.first_high_us;
  const uint8_t flags=(p.partial_start?1u:0u)|
    (p.end==rflink::RxActivityEnd::gap?2u:0u)|
    (p.end==rflink::RxActivityEnd::stopped?4u:0u);
  event_logs->push(rflink::LogStream::noise,rflink::LogCode::rx868_carrier_period,
    static_cast<uint32_t>(p.first_high_us/1000u),2,rflink::LogSeverity::info,
    static_cast<uint16_t>(p.high_samples>UINT16_MAX?UINT16_MAX:p.high_samples),
    static_cast<int32_t>(span>INT32_MAX?INT32_MAX:span),p.id,flags,
    static_cast<uint16_t>(p.max_rssi_x2),255,0,0,
    static_cast<uint16_t>(p.missed_samples>UINT16_MAX?UINT16_MAX:p.missed_samples));
}
static void log_sync868_candidate(void* context,
                                  const rflink::Sync868ReplayHit& hit) {
  auto* logs=static_cast<rflink::LogStore*>(context);
  if(!logs)return;
  const auto code=hit.protocol==rflink::Sync868ReplayProtocol::itho
    ?rflink::LogCode::rx868_sync_itho_candidate
    :rflink::LogCode::rx868_sync_ramses_valid;
  const uint8_t flags=(hit.inverted?1u:0u)|
      (hit.overlapping?2u:0u);
  logs->push(rflink::LogStream::signal,code,boot_uptime_ms(),
    static_cast<uint8_t>(rflink::RadioId::rf86830),
    hit.protocol==rflink::Sync868ReplayProtocol::itho
       ?rflink::LogSeverity::warning:rflink::LogSeverity::info,
    hit.span_bits,hit.value,0,flags,
    static_cast<uint16_t>(hit.detail));
}
// Only this lower-priority consumer owns the evidence detector. The
// existing unknown FIFO detail arena is idle in the synchronous build.
static void log_sync868_raw(void* context,const rflink::Sync868RawCandidate& raw) {
  auto* logs=static_cast<rflink::LogStore*>(context);
  if(!logs)return;
  const auto ms=boot_uptime_ms();
  const auto seq=logs->push(rflink::LogStream::signal,
    rflink::LogCode::rx868_sync_raw_candidate,ms,2,
    rflink::LogSeverity::info,raw.kBits,0);
  if(!seq || seq>UINT32_MAX || !detail_logs || !detail_logs->ready())return;
  constexpr uint64_t kSyncKey=(uint64_t(1)<<63)|(uint64_t(1)<<62);
  // Packed bits, NOT FIFO data. The separate key namespace and API
  // format distinguish this evidence from legacy FIFO packets.
  auto carrier=rflink::carrier_context_request(raw.epoch,raw.estimated_start_us,
      raw.estimated_end_us,raw.timing_valid);
  if(rx868sync)carrier=rx868sync->try_correlate_activity(carrier);
  (void)detail_logs->save_rf(true,2,kSyncKey|seq,ms,868300000u,
      nullptr,raw.bytes.data(),raw.bytes.size(),false,0,0,0,&carrier,sizeof(carrier));
}
static void log_carrier_raw(const rflink::CarrierRawWindow& w){
  if(!event_logs)return;
  const auto ms=static_cast<uint32_t>(w.trigger_us/1000u);
  const auto seq=event_logs->push(rflink::LogStream::signal,rflink::LogCode::rx868_carrier_raw,
    ms,2,rflink::LogSeverity::info,static_cast<uint16_t>(w.size*8u),
    static_cast<int32_t>(w.last_us-w.first_us),w.activity_id,
    (w.short_history?1u:0u)|(w.limited?2u:0u));
  if(!seq || seq>UINT32_MAX || !detail_logs || !detail_logs->ready())return;
  constexpr uint64_t kSyncKey=(uint64_t(3)<<62);
  auto c=rflink::carrier_context_request(w.epoch,w.first_us,w.last_us,true);
  if(rx868sync)c=rx868sync->try_correlate_activity(c);
  (void)detail_logs->save_rf(true,2,kSyncKey|seq,ms,868300000u,
    nullptr,w.bytes.data(),w.size,false,0,0,0,&c,sizeof(c),true);
}
static void sync868_decode_task(void*) {
  Sync868Work work{};
  rflink::CarrierRawWindow window{};
  while(true) {
    if(xQueueReceive(sync868_queue,&work,pdMS_TO_TICKS(50))==pdTRUE) {
      sync868_live.consume(work.block,work.sequence,
                           &log_sync868_candidate,event_logs);
      sync868_raw_detector.consume(work.block,work.sequence,
                                   &log_sync868_raw,event_logs);
    }
    if(carrier_raw_queue && xQueueReceive(carrier_raw_queue,&window,0)==pdTRUE)
      log_carrier_raw(window);
  }
}
#endif
static void* log_psram_alloc(size_t count,size_t size){
  return heap_caps_calloc(count,size,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
}
static void log_psram_free(void* ptr){heap_caps_free(ptr);}
static rflink::LogLimits saved_log_limits(){
  rflink::SavedLogLimits stored{};
  nvs_handle_t handle{};
  if(nvs_open("rf_logs",NVS_READONLY,&handle)!=ESP_OK)return {};
  size_t size=sizeof(stored);
  const esp_err_t e=nvs_get_blob(handle,"limits",&stored,&size);
  nvs_close(handle);
  if(e!=ESP_OK || size!=sizeof(stored) ||
     stored.magic!=rflink::kLogSettingsMagic || stored.version!=1 ||
     !rflink::LogStore::valid_limits(stored.limits))return {};
  return stored.limits;
}
// One RMT worker owns this staging record. Capture observer runs before
// filtering, decoder callbacks are synchronous, and poll_once returns
// before finalization. Only original durations are copied, to optional PSRAM.
struct Pending433Capture {
  bool active=false,decoded=false;
  uint8_t radio=0,stage=0;
  uint16_t count=0,symbols=0,decoder_count=0,command=0;
  uint32_t ms=0,decoder_sequence=0;
  rflink::LogCode code=rflink::LogCode::rmt_raw_capture;
  bool overlap=false;
  rflink::RmtCaptureMeta evidence{};
  rflink::RssiEvidence rssi{};
};
static Pending433Capture pending433{};
static rflink::NativeDecoder* rx_decoder=nullptr;
static void enrich_decoder_capture(rflink::universal::RxCapture& c){
  using namespace rflink::universal;
  const auto* radio=c.identity.radio_id.value();
  if(!pending433.active || !radio || *radio!=pending433.radio)return;
  c.identity.rx_epoch.set(pending433.evidence.epoch,State::reported,"rmt_completion_metadata");
  c.identity.callback_sequence.set(pending433.evidence.callback_sequence,State::reported,"rmt_completion_metadata");
  c.time.observed_at_us.set(pending433.evidence.completion_us,State::reported,"rmt_completion_callback");
  c.time.time_basis.set("rmt_completion_callback",State::reported,"receiver_adapter");
  project_rssi(c.quality,pending433.rssi);
  c.integrity.capture_state.set("complete_window",State::reported,"rmt_completion");
  c.raw_metadata.original_format.set("signed_pulses_us",State::reported,"filtered_decoder_input");
}
static int32_t* pending433_pulses=nullptr; // refreshed after each FIFO lease
static void log_rx_observer(void* ctx,rflink::RadioId radio,
                            rflink::EventKind kind,size_t count,
                            uint16_t command,bool overlap,uint32_t ms,uint32_t rx_sequence) {
  auto* log=static_cast<rflink::LogStore*>(ctx);
  const auto stream=(kind==rflink::EventKind::unknown_packet ||
                     kind==rflink::EventKind::raw_pulses)
                      ?rflink::LogStream::noise:rflink::LogStream::signal;
  const auto code=kind==rflink::EventKind::raw_pulses?rflink::LogCode::raw_pulses:
                  kind==rflink::EventKind::unknown_packet?rflink::LogCode::unknown_packet:
                  kind==rflink::EventKind::itho?rflink::LogCode::itho:
                  kind==rflink::EventKind::ramses?rflink::LogCode::ramses:
                  kind==rflink::EventKind::acurite_609txc?rflink::LogCode::acurite_609txc:
                  kind==rflink::EventKind::fineoffset_wh2?rflink::LogCode::fineoffset_wh2:
                  kind==rflink::EventKind::byron_sx_candidate?rflink::LogCode::byron_sx_candidate:
                  kind==rflink::EventKind::doorbell32_candidate?rflink::LogCode::doorbell32_candidate:
                  kind==rflink::EventKind::user_match?rflink::LogCode::user_rx_match:
                  rflink::LogCode::user_rx_ambiguous;
  if(pending433.active && pending433.radio==static_cast<uint8_t>(radio)){
    pending433.decoded=true;
    pending433.decoder_count=static_cast<uint16_t>(count);
    pending433.command=command;
    pending433.decoder_sequence=rx_sequence;
    pending433.code=code;
    pending433.overlap=overlap;
    return; // One finalized record, rather than an additional decoder-input row.
  }
  log->push(stream,code,ms,static_cast<uint8_t>(radio),
            overlap?rflink::LogSeverity::warning:rflink::LogSeverity::info,
            static_cast<uint16_t>(count),static_cast<int32_t>(command),rx_sequence,
            overlap?1:0);
}
// Copy full RF evidence before the decoder reuses its RMT/FIFO input.
 // Use the high bit to distinguish decoder event IDs from log-record IDs
 // (for example, a TX diagnostic) in the same radio detail arena.
static void log_rx_detail(void* ctx,rflink::RadioId radio,rflink::EventKind kind,
                          uint32_t rx_seq,uint32_t ms,uint32_t frequency_hz,
                          const int32_t* pulses,const uint8_t* packet,
                          size_t count,const rflink::RxPacketMetadata* quality) {
  auto* details=static_cast<rflink::DetailStore*>(ctx);
  if(!details || !rx_seq)return;
  const auto id=static_cast<uint8_t>(radio);
  if(pending433.active && pending433.radio==id && pulses)return;
  const bool noise=kind==rflink::EventKind::raw_pulses ||
                   kind==rflink::EventKind::unknown_packet;
  // Forwarded 433 decoder-input pulse trains belong in the same
  // per-radio PSRAM detail arena as pre-filter captures. Shared noise
  // must not evict their exact durations. RF packet retention is unchanged.
  const bool isolated_433_decoder_pulses=pulses!=nullptr && id<2;
  details->save_rf(noise && !isolated_433_decoder_pulses,
                   id,(uint64_t(1)<<63)|rx_seq,ms,frequency_hz,
                   pulses,packet,count,
                   quality && quality->has_quality,
                   quality?quality->rssi_dbm_x2:0,
                   quality?quality->lqi:0,
                   quality?quality->frequency_offset_hz:0);
}
// Rare 868 MHz FIFO failures are published *after* the existing SPI
// operation/recovery has finished, on the RX worker (never in an ISR).
// Compact system records include a timestamp, failure class and ESP-IDF
// recovery outcome; optional PSRAM detail records carry the MARCSTATE and
// RXBYTES snapshot. Never retain RF packet data or user identifiers here.
static void log_868_fifo_fault(void* context,rflink::PacketRxFault cause,
                               uint8_t marc,uint8_t rxbytes,esp_err_t outcome){
  auto* logs=static_cast<rflink::LogStore*>(context);
  if(!logs)return;
  const auto code=cause==rflink::PacketRxFault::fifo_overflow
    ?rflink::LogCode::rx868_fifo_overflow
    :cause==rflink::PacketRxFault::idle_rearmed
      ?rflink::LogCode::rx868_idle_rearmed
      :cause==rflink::PacketRxFault::fifo_read_error
        ?rflink::LogCode::rx868_fifo_read_error
        :rflink::LogCode::rx868_spi_status_error;
  const auto level=outcome==ESP_OK && cause!=rflink::PacketRxFault::status_spi_error
    ?rflink::LogSeverity::warning:rflink::LogSeverity::error;
  // On a failed SPI status read, RXBYTES=0xFF is a sentinel, not
  // evidence of 127 bytes in the FIFO. Mark that snapshot unavailable.
  const bool status_valid=cause!=rflink::PacketRxFault::status_spi_error;
  const uint16_t available_bytes=status_valid
    ?static_cast<uint16_t>(rxbytes&0x7f):0u;
  const auto seq=logs->push(rflink::LogStream::system,code,boot_uptime_ms(),
    static_cast<uint8_t>(rflink::RadioId::rf86830),level,
    available_bytes,static_cast<int32_t>(outcome));
  if(detail_logs && detail_logs->ready() && seq){
    char detail[192];
    const int len=snprintf(detail,sizeof(detail),
      "868 RX exception: reason=%u, status_valid=%s, MARCSTATE=0x%02X, RXBYTES=0x%02X; "
      "ESP-IDF status/recovery outcome=%ld; FIFO CRC check is disabled",
      unsigned(cause),status_valid?"yes":"no",unsigned(marc),unsigned(rxbytes),
      static_cast<long>(outcome));
    if(len>0)detail_logs->save_text(4,seq,detail,
      static_cast<size_t>(len)<sizeof(detail)?
        static_cast<size_t>(len):sizeof(detail)-1);
  }
}
// Capture original durations before the in-place software filter.
static void log_rmt_raw_capture(void* context,rflink::RadioId radio,
                                const int32_t* pulses,size_t count,
                                uint16_t rmt_symbols,uint8_t stage,const rflink::RmtCaptureMeta& evidence) {
  const auto index=static_cast<unsigned>(radio);
  if(!context || index>=2 || !pulses || !count || count>1024)return;
  pending433={};
  pending433.active=true;pending433.radio=static_cast<uint8_t>(index);
  pending433.stage=stage;pending433.count=static_cast<uint16_t>(count);
  pending433.symbols=rmt_symbols;pending433.ms=boot_uptime_ms();
  pending433.evidence=evidence;
  const auto* receiver=index==0?ook433a:ook433b;
  if(receiver)pending433.rssi=receiver->capture_rssi(evidence,pulses,count,stage!=2);
  if(pending433_pulses)
    std::memcpy(pending433_pulses,pulses,count*sizeof(int32_t));
}
// Conservative initial classification: never gate the existing decoders.
// Only after the synchronous decoder has run, route one physical capture.
static void finalize_433_capture(){
  if(!pending433.active)return;
  const auto c=pending433;pending433.active=false;
  if(!event_logs)return;
  const auto radio=c.radio;
  const auto disposition=rflink::classify_433_capture(c.stage,c.count,
      c.decoder_count,c.decoded,c.code);
  const bool recognized=disposition==rflink::Rx433Disposition::recognized;
  const bool ambiguous=c.decoded && c.code==rflink::LogCode::user_rx_ambiguous;
  const bool doorbell=c.decoded && rflink::is_doorbell_candidate(c.code);
  const bool noise=disposition==rflink::Rx433Disposition::noise;
  // Keep compact noise records. Sample exact noise details at most once
  // per band per 750 ms; counters still account for every RMT completion.
  static uint32_t last_noise_ms[2]={};
  static bool noise_seen[2]={};
  const bool sample_noise=!noise_seen[radio] ||
                         uint32_t(c.ms-last_noise_ms[radio])>=750u;
  if(noise && c.count<=2 && !sample_noise)return;
  if(noise && sample_noise){noise_seen[radio]=true;last_noise_ms[radio]=c.ms;}
  const auto code=recognized||ambiguous||doorbell?c.code:rflink::LogCode::rmt_raw_capture;
  const uint8_t outcome=c.stage==0 && noise?(c.decoded?5:3):c.stage;
  const auto seq=event_logs->push(noise?rflink::LogStream::noise:rflink::LogStream::signal,
      code,c.ms,radio,(c.stage==2 || c.overlap)?rflink::LogSeverity::warning:rflink::LogSeverity::info,
      c.count,recognized||ambiguous||doorbell?int32_t(c.command):int32_t(outcome),
      c.decoder_sequence,static_cast<uint8_t>(rflink::kUnified433Capture|(c.overlap?1:0)),
      c.symbols,255,0,0,c.decoder_count);
  if(!seq || seq>UINT32_MAX)return;
  if(noise && !sample_noise)return;
  if(!detail_logs || !pending433_pulses){
    ++universal_counts[radio].fallback[6];
    return;
  }
  constexpr uint64_t kPreFilterKey=(uint64_t(1)<<63)|(uint64_t(1)<<62);
  const rflink::RmtRawMeta raw_meta{c.evidence.completion_us,c.evidence.epoch,c.evidence.callback_sequence,c.rssi};
  using namespace rflink::universal;
  auto& stats=universal_counts[radio];
  const uint32_t frequency=radio==0?433420000u:433920000u;
  if(universal_metadata){
    LegacyPulseDetailSink sink(*detail_logs,kPreFilterKey|seq,c.ms,noise,
                              raw_meta.callback_sequence,raw_meta.rssi);
    const auto started_us=static_cast<uint64_t>(esp_timer_get_time());
    const auto result=dispatch_retained_pulses(*universal_metadata,rflink::time_boot_id(),
        seq,radio,frequency,pending433_pulses,c.count,c.stage,raw_meta,sink);
    if(result==CaptureCheck::ok){
      stats.note_dispatch(sink.saved,static_cast<uint64_t>(esp_timer_get_time())-started_us);
      return;
    }
    ++stats.fallback[static_cast<unsigned>(result)];
  }else ++stats.fallback[6];
  stats.note_legacy_save(detail_logs->save_rf(noise,radio,kPreFilterKey|seq,c.ms,
      frequency,pending433_pulses,nullptr,c.count,
      false,0,0,0,nullptr,0,false,&raw_meta));
}
// This observer is deliberately protocol-independent and receives no bytes,
// device identities or rolling keys. A driver result is never "on-air proof".
static void log_tx_trace(void* context,const rflink::TxTrace& event) {
  auto* logs=static_cast<rflink::LogStore*>(context);
  if(!logs)return;
  const auto radio=static_cast<uint8_t>(event.radio);
  const bool valid_radio=radio<3;
  const auto stream=valid_radio?rflink::LogStream::signal:rflink::LogStream::system;
  const auto code=event.phase==rflink::TxTracePhase::rejected
    ?rflink::LogCode::tx_rejected
    :event.phase==rflink::TxTracePhase::started
      ?rflink::LogCode::tx_started
      :event.error==rflink::ManagerError::restore_failure
        ?rflink::LogCode::tx_restore_failed
        :event.error==rflink::ManagerError::none
          ?rflink::LogCode::tx_driver_complete
          :rflink::LogCode::tx_failed;
  const uint8_t flags=(event.was_receiving?1:0)|
                      (event.rx_restored?2:0)|
                      (event.driver_attempted?4:0)|
                      (event.driver_accepted?8:0)|
                      (event.hardware_restored?16:0);
  const auto severity=event.error==rflink::ManagerError::none
    ?rflink::LogSeverity::info:rflink::LogSeverity::error;
  const auto seq=logs->push(stream,code,boot_uptime_ms(),
             valid_radio?radio:rflink::kAnyRadio,severity,
             event.units,static_cast<int32_t>(event.error),
             event.correlation_id,flags,
             static_cast<uint16_t>(event.profile),
             static_cast<uint8_t>(event.transport),
             static_cast<uint8_t>(event.stage),event.repeats);
  if(seq && detail_logs){
    char description[256];
    const int length=snprintf(description,sizeof(description),
      "TX phase=%u; radio=%u; profile=%u; transport=%u; units=%u; "
      "repeats=%u; failure_stage=%u; manager_error=%ld; "
      "driver_attempted=%u; driver_accepted=%u; rx_restored=%u; "
      "hardware_restored=%u. Driver success is not on-air proof.",
      unsigned(event.phase),unsigned(radio),unsigned(event.profile),
      unsigned(event.transport),unsigned(event.units),unsigned(event.repeats),
      unsigned(event.stage),static_cast<long>(event.error),
      unsigned(event.driver_attempted),unsigned(event.driver_accepted),
      unsigned(event.rx_restored),unsigned(event.hardware_restored));
    if(length>0)
      detail_logs->save_text(valid_radio?radio:4,valid_radio?radio:255,seq,
        description,static_cast<size_t>(length)<sizeof(description)?
        static_cast<size_t>(length):sizeof(description)-1);
  }
}
static void log_system_event(rflink::LogCode code,rflink::RadioId id,
                             rflink::LogSeverity severity,int32_t value=0){
  if(event_logs)event_logs->push(rflink::LogStream::system,code,boot_uptime_ms(),
                                static_cast<uint8_t>(id),severity,0,value);
}
// Retain only exceptional 433 RMT buffer saturation and queue loss in
// System. Routine forwarded/short/filtered totals remain live diagnostics.
// Reason values: 0=forwarded, 1=too short, 2=buffer full, 3=filtered,
// 4=completion queue full (ISR could not deliver the event).
static void log_capture_outcomes(){
  static rflink::PulseStats previous[2]{};
  const rflink::PulseStats current[2]={
    ook433a?ook433a->stats():rflink::PulseStats{},
    ook433b?ook433b->stats():rflink::PulseStats{}
  };
  for(unsigned radio=0;radio<2;++radio){
    const auto& now=current[radio];
    const auto& last=previous[radio];
    const uint32_t short_only_now=now.short_frames-now.full_frames;
    const uint32_t short_only_last=last.short_frames-last.full_frames;
    const uint32_t changes[5]={
      now.forwarded_frames-last.forwarded_frames,
      short_only_now-short_only_last,
      now.full_frames-last.full_frames,
      now.filtered_frames-last.filtered_frames,
      now.queue_drops-last.queue_drops
    };
    for(unsigned reason=0;reason<5;++reason){
      if((reason!=2 && reason!=4) || !changes[reason] || !event_logs)continue;
      // count is a bounded 16-bit field; leave cumulative exact totals in /api/status.
      const auto count=static_cast<uint16_t>(
        changes[reason]>65535u?65535u:changes[reason]);
      event_logs->push(rflink::LogStream::system,
        rflink::LogCode::rx_capture_summary,boot_uptime_ms(),
        static_cast<uint8_t>(radio),
        (reason==2 || reason==4)?rflink::LogSeverity::warning:rflink::LogSeverity::info,
        count,static_cast<int32_t>(reason));
    }
    previous[radio]=now;
  }
}

// A radio may appear after boot (bad contact or late power), or a running
// RMT/FIFO RX path may stop after an error. Check every five seconds by
// elapsed milliseconds, independent of the FreeRTOS scheduler tick rate.
// Never reset a radio currently managed for TX/switching.
// Report only intervals with migration failures, not ordinary RF activity.
// Numeric reasons belong to the common validation interface, not hardware.
static void log_universal_capture_outcomes(){
  static uint64_t previous[3][8]={};
  for(uint8_t radio=0;radio<3;++radio){
    const auto& stats=universal_counts[radio];
    const uint64_t total[8]={0,stats.fallback[1],stats.fallback[2],
      stats.fallback[3],stats.fallback[4],stats.fallback[5],
      stats.fallback[6],stats.storage_failures};
    for(unsigned reason=1;reason<8;++reason){
      const auto delta=total[reason]-previous[radio][reason];
      if(!delta || !event_logs)continue;
      const auto seq=event_logs->push(rflink::LogStream::system,
        rflink::LogCode::rx_universal_capture_fallback,boot_uptime_ms(),radio,
        rflink::LogSeverity::warning,static_cast<uint16_t>(delta>UINT16_MAX?UINT16_MAX:delta),
        static_cast<int32_t>(reason));
      if(seq && detail_logs){
        char detail[192];
        const int len=snprintf(detail,sizeof(detail),
          "Universal RX migration: reason=%u; interval=%llu; boot_total=%llu; validated_dispatches=%llu",
          reason,static_cast<unsigned long long>(delta),static_cast<unsigned long long>(total[reason]),
          static_cast<unsigned long long>(stats.dispatches));
        if(len>0 && size_t(len)<sizeof(detail))detail_logs->save_text(4,seq,detail,size_t(len));
      }
      previous[radio][reason]=total[reason];
    }
  }
}

static uint32_t rx_recovery_attempts[3]={};
static uint32_t rx_recovery_successes[3]={};
static uint8_t rx_health_failures[3]={}; // Three consecutive 5-second failures.
static bool read_only_radio_health(void* context,rflink::RadioId radio){
  auto* bus=static_cast<rflink::Cc1101SpiBus*>(context);
  uint8_t part=0xff,version=0xff;
  return bus->read_identity(radio,&part,&version)==ESP_OK &&
    part==0x00 && version!=0x00 && version!=0xff;
}
static void log_probe_result(rflink::RadioId radio,const rflink::ProbeResult& p){
  if(!event_logs)return;
  const uint16_t identity=uint16_t((uint16_t(p.partnum)<<8)|p.version);
  const auto seq=event_logs->push(rflink::LogStream::system,rflink::LogCode::radio_probe,
    boot_uptime_ms(),static_cast<uint8_t>(radio),
    p.plausible?rflink::LogSeverity::info:rflink::LogSeverity::warning,
    identity,int32_t(p.error),0,p.readback_verified?1:0);
  if(detail_logs && seq){
    char description[192];
    const int length=snprintf(description,sizeof(description),
      "CC1101 SPI identity: PARTNUM=0x%02X, VERSION=0x%02X, MARCSTATE=0x%02X; "
      "ESP-IDF result=%ld; readback verified=%s; plausible=%s",
      unsigned(p.partnum),unsigned(p.version),unsigned(p.marcstate),
      static_cast<long>(p.error),p.readback_verified?"yes":"no",
      p.plausible?"yes":"no");
    if(length>0)detail_logs->save_text(4,seq,description,
      static_cast<size_t>(length)<sizeof(description)?
        static_cast<size_t>(length):sizeof(description)-1);
  }
}
static rflink::RfProfileId receive_profile(rflink::RadioId id){
  return id==rflink::RadioId::rf86830
    ? (rx868stream ? rflink::RfProfileId::stream_868_rx :
       (rx868sync ? rflink::RfProfileId::sync_868_bench
                  : rflink::RfProfileId::itho_868_packet))
    : id==rflink::RadioId::rf43342
      ? rflink::RfProfileId::ook_43342_pulses
      : rflink::RfProfileId::ook_43392_pulses;
}
static bool receiver_listening(rflink::RadioId id){
  return id==rflink::RadioId::rf86830
    ? (rx868stream ? rx868stream->stats().listening :
       (rx868sync ? rx868sync->stats().listening
                  : (rx868 && rx868->stats().listening)))
    : id==rflink::RadioId::rf43342
      ? (ook433a && ook433a->stats().listening)
      : (ook433b && ook433b->stats().listening);
}
static void update_led_receiver_status() {
  if(!rx_manager)return;
  unsigned detected=0,active=0;
  for(unsigned i=0;i<3;i++){
    const auto radio=static_cast<rflink::RadioId>(i);
    const auto state=rx_manager->status(radio);
    if(state.present) ++detected;
    if(state.present && state.operation==rflink::RadioOperation::receiving &&
       receiver_listening(radio)) ++active;
  }
  rflink::status_led_set_radios(detected,active);
}
static void check_rx_recovery(rflink::RadioId radio) {
  if(!rx_manager || !rx_bus)return;
  const auto i=static_cast<unsigned>(radio);
  // Manager-serialized read: never sample while TX or mode switching owns SPI.
  bool healthy=false;
  if(rx_manager->sample_receiving_health(radio,read_only_radio_health,rx_bus,&healthy)){
    if(healthy)rx_health_failures[i]=0;
    else {
      if(rx_health_failures[i]<3)++rx_health_failures[i];
      if(rx_health_failures[i]>=3 && rx_manager->mark_hardware_lost(radio)){
        const auto spi=rx_bus->health(radio);
        ESP_LOGW("rflink.rxwatch",
          "radio%u no longer responds: part=%02x version=%02x ready_timeouts=%lu transfer_errors=%lu",
          i,unsigned(spi.last_partnum),unsigned(spi.last_version),
          static_cast<unsigned long>(spi.ready_timeouts),
          static_cast<unsigned long>(spi.transfer_errors));
        log_system_event(rflink::LogCode::radio_health_lost,radio,
                         rflink::LogSeverity::error,3);
        rx_health_failures[i]=0;
        return;
      }
    }
  }else rx_health_failures[i]=0; // An active TX is not a failed health check.
  const auto state=rx_manager->status(radio);
  const auto action=rflink::rx_watchdog_action(state,receiver_listening(radio));
  if(action==rflink::RxWatchdogAction::none)return;
  ++rx_recovery_attempts[i];
  if(action==rflink::RxWatchdogAction::stop_then_restart) {
    // Never reset a CC1101 that may be transmitting. stop_receive performs
    // the same manager-serialized operation as an ordinary RX->TX handover.
    const auto stop=rx_manager->stop_receive(radio);
    if(stop!=rflink::ManagerError::none){
      ESP_LOGW("rflink.rxwatch","radio%u stop for recovery failed=%u",i,unsigned(stop));
      log_system_event(rflink::LogCode::rx_restart_failure,radio,rflink::LogSeverity::error,int32_t(stop));
      return;
    }
    log_system_event(rflink::LogCode::rx_stopped,radio,rflink::LogSeverity::info);
  }
  if(action==rflink::RxWatchdogAction::probe_then_start) {
    // Read only PARTNUM/VERSION. Hardware reset (SRES) is boot-only.
    const auto probed=rx_bus->probe(radio);
    if(!probed.plausible){
      if(rx_recovery_attempts[i]%12==1){
        ESP_LOGW("rflink.rxwatch","radio%u offline: err=%s part=%02x version=%02x",
          i,esp_err_to_name(probed.error),probed.partnum,probed.version);
        log_probe_result(radio,probed);
        log_system_event(rflink::LogCode::radio_missing,radio,rflink::LogSeverity::warning,int32_t(probed.error));
      }
      return;
    }
    rx_manager->set_presence(radio,true,true);
    log_probe_result(radio,probed);
  }
  const auto started=rx_manager->start_receive(radio,receive_profile(radio));
  if(started==rflink::ManagerError::none){
    ++rx_recovery_successes[i];
    log_system_event(rflink::LogCode::rx_started,radio,rflink::LogSeverity::info);
    log_system_event(rflink::LogCode::rx_recovered,radio,rflink::LogSeverity::info,
                     static_cast<int32_t>(rx_recovery_attempts[i]));
    ESP_LOGI("rflink.rxwatch","radio%u RX recovered; attempt=%lu successes=%lu",
      i,static_cast<unsigned long>(rx_recovery_attempts[i]),
      static_cast<unsigned long>(rx_recovery_successes[i]));
  }else if(rx_recovery_attempts[i]%12==1){
    log_system_event(rflink::LogCode::rx_driver_error,radio,rflink::LogSeverity::error,int32_t(started));
    log_system_event(rflink::LogCode::rx_restart_failure,radio,rflink::LogSeverity::error,int32_t(started));
    ESP_LOGW("rflink.rxwatch","radio%u RX restart failed=%u after %lu attempts",
      i,unsigned(started),static_cast<unsigned long>(rx_recovery_attempts[i]));
  }
}
class NativePacketTransport final: public rflink::RadioTransport {
public:
  explicit NativePacketTransport(rflink::PacketRx868& rx, rflink::OokPulseReceiver& a, rflink::OokPulseReceiver& b, rflink::Cc1101GdoUartTx& tx,
    rflink::Cc1101GdoRmtTx& rmt_tx,rflink::Cc1101PacketTx& packet_tx,
    rflink::Cc1101Sync868BenchRx* sync_rx,rflink::FifoStreamRx868* stream_rx):
    rx_(rx),a_(a),b_(b),tx_(tx),rmt_tx_(rmt_tx),packet_tx_(packet_tx),
    sync_rx_(sync_rx),stream_rx_(stream_rx){}
  bool start_packet_rx(rflink::RadioId id,const rflink::RfProfile& p) override {
    return !stream_rx_ && !sync_rx_ && id==rflink::RadioId::rf86830 && p.id==rflink::RfProfileId::itho_868_packet && rx_.start()==ESP_OK;
  }
  bool stop_packet_rx(rflink::RadioId id) override { return id==rflink::RadioId::rf86830 && rx_.stop()==ESP_OK; }
  bool supports_sync_rx(rflink::RadioId id,const rflink::RfProfile& p) const override {
    return !stream_rx_ && sync_rx_ && id==rflink::RadioId::rf86830 &&
      p.id==rflink::RfProfileId::sync_868_bench;
  }
  bool start_sync_rx(rflink::RadioId id,const rflink::RfProfile& p) override {
    return sync_rx_ && sync_rx_->start(id,p)==ESP_OK;
  }
  bool stop_sync_rx(rflink::RadioId id) override {
    return sync_rx_ && sync_rx_->stop(id)==ESP_OK;
  }
  bool supports_stream_rx(rflink::RadioId id,const rflink::RfProfile& p) const override {
    return stream_rx_ && !sync_rx_ && id==rflink::RadioId::rf86830 &&
      p.id==rflink::RfProfileId::stream_868_rx;
  }
  bool start_stream_rx(rflink::RadioId id,const rflink::RfProfile& p) override {
    return supports_stream_rx(id,p) && stream_rx_->start(p)==ESP_OK;
  }
  bool stop_stream_rx(rflink::RadioId id) override {
    return stream_rx_ && id==rflink::RadioId::rf86830 && stream_rx_->stop()==ESP_OK;
  }
  bool start_pulse_rx(rflink::RadioId id,const rflink::RfProfile& p) override {
    if (id==rflink::RadioId::rf43342) return a_.start(p)==ESP_OK;
    if (id==rflink::RadioId::rf43392) return b_.start(p)==ESP_OK;
    return false;
  }
  bool stop_pulse_rx(rflink::RadioId id) override {
    if (id==rflink::RadioId::rf43342)return a_.stop()==ESP_OK;
    if (id==rflink::RadioId::rf43392)return b_.stop()==ESP_OK;
    return false;
  }
  rflink::PhysicalTxResult transmit_uart(rflink::RadioId id,const rflink::RfProfile& p,const rflink::EncodedTxFrame& f) override {
    return tx_.transmit(id,p,f);
  }
  rflink::PhysicalTxResult transmit_rmt(rflink::RadioId id,const rflink::RfProfile& p,const rflink::EncodedTxFrame& f) override {
    return rmt_tx_.transmit(id,p,f);
  }
  rflink::PhysicalTxResult transmit_packet(rflink::RadioId id,const rflink::RfProfile& p,const rflink::EncodedTxFrame& f) override {
    return packet_tx_.transmit(id,p,f);
  }
private:rflink::PacketRx868& rx_; rflink::OokPulseReceiver& a_; rflink::OokPulseReceiver& b_;
  rflink::Cc1101GdoUartTx& tx_; rflink::Cc1101GdoRmtTx& rmt_tx_;rflink::Cc1101PacketTx& packet_tx_;
  rflink::Cc1101Sync868BenchRx* sync_rx_;
  rflink::FifoStreamRx868* stream_rx_;
};
void radio_rx_task(void*) {
  // A 5 ms pdMS_TO_TICKS() conversion is ZERO at 100 Hz. vTaskDelay(0)
  // merely yields to other ready tasks and never lets CPU0 IDLE0 execute:
  // the task watchdog fires every five seconds even with healthy radios.
  // Round UP to a real tick; the RX worker must become BLOCKED each pass.
  constexpr TickType_t kPollDelayTicks=
    static_cast<TickType_t>(rflink::rx_poll_delay_ticks(configTICK_RATE_HZ));
  static_assert(kPollDelayTicks>=1,"RX worker must allow idle task to run");
  uint32_t last_recovery_ms=boot_uptime_ms();
  uint32_t last_capture_summary_ms=last_recovery_ms;
  uint32_t last_migration_snapshot_ms=last_recovery_ms;
  universal_state.applicable={{ook433a!=nullptr,ook433b!=nullptr,rx868stream!=nullptr}};
  universal_state.valid=true;
  universal_state.observed_us=static_cast<uint64_t>(esp_timer_get_time());
  (void)universal_telemetry.try_publish(universal_state);
#if RFLINK_ENABLE_SYNC_868_BENCH
  uint32_t last_sync_bench_log_ms=last_recovery_ms;
#endif
  while(true){
    if(rx868stream){
      // The dedicated FIFO task owns acquisition. Retain only bounded,
      // carrier-associated windows on the ordinary RX worker.
      static rflink::FifoRawCollector collector;
      auto emit=[](const rflink::FifoRawWindow& w){
        // Exclude the retained prehistory from signal-associated samples.
        const auto pre=w.trigger_offset>=w.offset?w.trigger_offset-w.offset:UINT64_MAX;
        const auto rssi=rx868stream->capture_rssi(w.epoch,w.trigger_offset,
          pre<w.size?w.size-static_cast<size_t>(pre):0);
        const auto observed_us=static_cast<uint64_t>(esp_timer_get_time());
        // Decoder input is independent of diagnostic retention availability.
        if(rx_decoder){
          using namespace rflink::universal;
          auto& capture=rx_decoder->begin_input(rflink::RadioId::rf86830,868299900u,
            w.size<=w.bytes.size()?RxRawView::packed(EvidenceKind::fifo_bytes,w.bytes.data(),w.size):RxRawView{},
            "carrier_associated_window","fsk2");
          describe_fifo_window(capture,w,observed_us,rssi);
          rx_decoder->on_capture(capture);
        }
        if(!event_logs)return;
        const auto ms=static_cast<uint32_t>(observed_us/1000); // consumer time, NOT on-air time
        const auto seq=event_logs->push(rflink::LogStream::signal,
          rflink::LogCode::rx868_fifo_stream_raw,ms,2,rflink::LogSeverity::info,
          static_cast<uint16_t>(w.size),0,w.epoch,w.incomplete?1:0);
        if(!seq)return;
        auto& migration=universal_counts[2];
        if(!detail_logs){++migration.fallback[6];return;}
        constexpr uint64_t kKey=(uint64_t(3)<<62);
        rflink::FifoRawMeta meta{};
        meta.offset=w.offset;meta.trigger_offset=w.trigger_offset;
        meta.epoch=w.epoch;meta.incomplete=w.incomplete;
        meta.observed_us=observed_us;meta.configured_frequency_hz=868299900u;
        meta.rssi=rssi;
        using namespace rflink::universal;
        if((universal_metadata || universal_workspace) && !pending433.active){
          // Prefer the shared metadata stage; the old FIFO lease is only
          // a fallback. Neither can overwrite a pending pulse capture.
          const auto started_us=static_cast<uint64_t>(esp_timer_get_time());
          CaptureCheck result;
          bool saved=false;
          if(universal_metadata){
            LegacyFifoDetailSink sink(*detail_logs,kKey|seq,ms,rssi);
            result=dispatch_retained_fifo(*universal_metadata,rflink::time_boot_id(),seq,
                observed_us,w,sink,rssi);
            saved=sink.saved;
          }else{
            RetainedCaptureWorkspace::FifoLease lease(*universal_workspace);
            LegacyFifoDetailSink sink(*detail_logs,kKey|seq,ms,rssi);
            result=dispatch_retained_fifo(lease.stage(),rflink::time_boot_id(),seq,
                observed_us,w,sink,rssi);
            saved=sink.saved;
          }
          if(universal_workspace)pending433_pulses=universal_workspace->pulses();
          if(result==CaptureCheck::ok){
            migration.note_dispatch(saved,static_cast<uint64_t>(esp_timer_get_time())-started_us);
            return;
          }
          ++migration.fallback[static_cast<unsigned>(result)];
        }else ++migration.fallback[6];
        // During migration a rejected envelope is not a reason to discard
        // original evidence. The existing detail store remains authoritative.
        // Malformed size must never make the fallback read beyond the collector.
        migration.note_legacy_save(w.size<=w.bytes.size() &&
          detail_logs->save_fifo_stream(kKey|seq,ms,w.bytes.data(),w.size,meta));
      };
      rflink::FifoStreamChunk chunk{};
      for(unsigned n=0;n<8 && rx868stream->pop(chunk);++n)
        collector.consume(chunk,emit);
      const auto st=rx868stream->stats();
      if(!st.pending_bytes && !st.listening)collector.reset(emit);
      static uint32_t last_fault_epoch=0;
      if(st.fault!=rflink::FifoStreamFault::none && st.epoch!=last_fault_epoch){
        last_fault_epoch=st.epoch;
        log_system_event(rflink::LogCode::rx_driver_error,rflink::RadioId::rf86830,
                         rflink::LogSeverity::error,static_cast<int32_t>(st.fault));
      }
    }else if(rx868sync)rx868sync->poll_once();
    else if(rx868)rx868->poll_once();
    if(ook433a){ook433a->poll_once();finalize_433_capture();}
    if(ook433b){ook433b->poll_once();finalize_433_capture();}
    const uint32_t now_ms=boot_uptime_ms();
#if RFLINK_ENABLE_SYNC_868_BENCH
    if(rx868sync && (uint32_t)(now_ms-last_sync_bench_log_ms)>=30000u) {
      last_sync_bench_log_ms=now_ms;
      // Ordinary clock activity is live telemetry, not a System log event.
      // Keep only exceptional decoder queue losses in the retained log.
      const auto live=sync868_live.stats();
      static uint32_t last_drops=0;
      const uint32_t new_drops=live.queue_drops-last_drops;
      last_drops=live.queue_drops;
      if(event_logs && new_drops) {
        event_logs->push(rflink::LogStream::system,
          rflink::LogCode::rx868_sync_queue_loss,now_ms,
          static_cast<uint8_t>(rflink::RadioId::rf86830),
          rflink::LogSeverity::warning,
          static_cast<uint16_t>(new_drops>UINT16_MAX?UINT16_MAX:new_drops),
          static_cast<int32_t>(live.discontinuities));
      }
      if(new_drops)ESP_LOGW("rflink.sync868",
        "Decoder queue dropped %lu blocks (boot total %lu)",
        static_cast<unsigned long>(new_drops),
        static_cast<unsigned long>(live.queue_drops));
    }
#endif
    if(rflink::rx_recovery_due(now_ms,last_recovery_ms)){
      last_recovery_ms=now_ms;
      for(unsigned i=0;i<3;i++)
        check_rx_recovery(static_cast<rflink::RadioId>(i));
      update_led_receiver_status();
    }
    if(static_cast<uint32_t>(now_ms-last_capture_summary_ms)>=30000u){
      last_capture_summary_ms=now_ms;
      log_capture_outcomes();
      log_universal_capture_outcomes();
    }
    if(uint32_t(now_ms-last_migration_snapshot_ms)>=1000u){
      universal_state.observed_us=static_cast<uint64_t>(esp_timer_get_time());
      if(universal_telemetry.try_publish(universal_state))last_migration_snapshot_ms=now_ms;
    }
    rflink::time_service_poll(); // at most one NVS time-anchor write per boot
    rx_worker_cycles.fetch_add(1,std::memory_order_relaxed);
    vTaskDelay(kPollDelayTicks);
  }
}
}
extern "C" void app_main(void) {
  // Capture ESP-IDF log lines before NVS, Wi-Fi and RF startup; firmware
  // bootstrap/ROM text before app_main remains USB-only.
  rflink_install_console_capture();
  esp_err_t e=nvs_flash_init();
  if(e==ESP_ERR_NVS_NO_FREE_PAGES || e==ESP_ERR_NVS_NEW_VERSION_FOUND){
    ESP_LOGE("rflink", "NVS incompatible; refusing to erase stored data");return;
  }
  if(e!=ESP_OK){ESP_LOGE("rflink","NVS init failed: %s",esp_err_to_name(e));return;}
  // Persist reboot reason and last valid crash PC/task before touching RF hardware.
  rflink::crash_report_record_boot();
  startup_memory_checkpoint("after crash history");
  // Regression exp.12..15: esp_ota_get_state_partition() enumerated OTA
  // partitions here, before early diagnostics, and caused LoadProhibited in
  // esp_partition_next() on the tested ESP32-S3. Defer the scan until after
  // log, network and radio initialization. Retain the ESP-IDF A/B rollback
  // validation and durable final health evidence below.
  ESP_LOGI("rflink","Startup: crash history ready; initializing early diagnostics");
  // The event buffers are allocated in external PSRAM. No per-event malloc,
  // no flash writes for incoming RF frames and no duplicated per-radio noise.
  static rflink::LogStore logs(&log_psram_alloc,&log_psram_free);
  if(!logs.configure(saved_log_limits()))
    ESP_LOGE("rflink.logs","Insufficient PSRAM for bounded log buffers");
  else logs.push(rflink::LogStream::system,rflink::LogCode::boot,boot_uptime_ms());
  event_logs=&logs;
  // Optional isolated detail arenas. Their combined PSRAM footprint is below
  // 30% of the board's 8 MiB, with 50% fallback when memory is fragmented.
  // Essential boot/OTA/RX behavior must remain available without them.
  void* detail_memory=heap_caps_calloc(1,sizeof(rflink::DetailStore),
                                     MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  if(detail_memory){
    detail_logs=new(detail_memory) rflink::DetailStore(
      &log_psram_alloc,&log_psram_free);
    // Preserve at least 4 MiB of *currently free* PSRAM for future features,
    // networking and decoders; the fixed 30% limit is only an upper bound.
    constexpr size_t kFreeFloor=4*1024*1024;
    constexpr size_t kFullArenas=2368*1024;
    constexpr size_t kStageBytes=1024*sizeof(int32_t);
    static_assert(sizeof(rflink::DetailStore)+kFullArenas+kStageBytes<=rflink::DetailStore::kMaxBudgetBytes,
                  "Detail arenas and 433 staging exceed the PSRAM budget");
    constexpr size_t kMetadataBytes=sizeof(rflink::universal::RetainedCaptureStage);
    static_assert(kMetadataBytes<=4096,"Universal metadata staging exceeds budget");
    // Reserve only the shortfall from the System detail arena, never RF arenas.
    // Try full RF capacity with and without metadata before reducing arenas.
    constexpr size_t kTotalFull=sizeof(rflink::DetailStore)+kFullArenas+kStageBytes+kMetadataBytes;
    constexpr size_t kReserveFull=kTotalFull>rflink::DetailStore::kMaxBudgetBytes
      ?kTotalFull-rflink::DetailStore::kMaxBudgetBytes:0;
    static_assert(kReserveFull<=4096,"System reservation exceeds limit");
    const bool configured=rflink::universal::configure_preferred_details(
      [&](unsigned percent,bool with_metadata){
        const size_t reserve=with_metadata && percent==100?kReserveFull:0;
        const size_t arenas=kFullArenas*percent/100-reserve;
        const size_t metadata_bytes=with_metadata?kMetadataBytes:0;
        if(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)<
           kFreeFloor+arenas+kStageBytes+metadata_bytes)return false;
        if(with_metadata){
          void* memory=heap_caps_calloc(1,kMetadataBytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
          if(!memory)return false;
          universal_metadata=new(memory) rflink::universal::RetainedCaptureStage();
        }
        if(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)>=kFreeFloor+arenas+kStageBytes &&
           detail_logs->configure(percent,reserve)){
          universal_state.metadata_bytes=metadata_bytes;
          universal_state.system_reserve_bytes=reserve;
          universal_state.detail_capacity_percent=percent;
          return true;
        }
        if(universal_metadata){
          universal_metadata->~RetainedCaptureStage();
          heap_caps_free(universal_metadata);universal_metadata=nullptr;
        }
        return false;
      });
    if(!configured){
      detail_logs->~DetailStore();heap_caps_free(detail_memory);
      detail_logs=nullptr;
    }else{
      const size_t metadata_bytes=universal_metadata?kMetadataBytes:0;
      const size_t reserve=universal_state.system_reserve_bytes;
      (void)reserve;(void)metadata_bytes; // Host syntax stubs discard log arguments.
      const auto stats=detail_logs->stats();
      size_t bytes=0;
      for(const auto count:stats.capacity)bytes+=count;
      ESP_LOGI("rflink.logs","Universal RX metadata=%lu B; System detail reserve=%lu B",
        static_cast<unsigned long>(metadata_bytes),
        static_cast<unsigned long>(stats.capacity[0]==512*1024?reserve:0));
      ESP_LOGI("rflink.logs",
        "Detailed PSRAM allocated=%lu B; free=%lu B; largest_block=%lu B",
        static_cast<unsigned long>(bytes+stats.object_bytes+metadata_bytes),
        static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
        static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)));
    }
  }
  if(detail_logs){
    void* memory=heap_caps_calloc(1,sizeof(rflink::universal::RetainedCaptureWorkspace),
                                  MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(memory){
      universal_workspace=new(memory) rflink::universal::RetainedCaptureWorkspace();
      pending433_pulses=universal_workspace->pulses();
      universal_state.pulse_workspace_bytes=sizeof(rflink::universal::RetainedCaptureWorkspace);
    }
  }
  if(!detail_logs || !pending433_pulses)
    ESP_LOGW("rflink.logs","433 original detail staging unavailable; compact logging continues");
  if(universal_workspace)ESP_LOGI("rflink.logs","Shared RX staging allocated=%lu B",
      static_cast<unsigned long>(sizeof(rflink::universal::RetainedCaptureWorkspace)));
  rflink_set_detail_store_provider(detail_logs);
  // Bring up essential diagnostics before any CC1101 SPI/GDO/RMT work. The
  // HTTP server runs in separate FreeRTOS tasks, so a long/hung RF init may
  // still be observable if Wi-Fi has time to connect. Persistent boot phases
  // remain the fallback when the firmware crashes before a network response.
  rflink_set_log_store_provider(&logs);
  startup_memory_checkpoint("after PSRAM log setup");
  // Native parity stage 1: Radio Gaga 0.6.6 pre-power high-impedance window,
  // safe CS/SCK/MOSI/MISO GPIO states, read-only CHIP_RDYn probes and a quiet
  // 25 ms handover before the shared SPI bus is initialized. This is NOT an
  // ESPHome runtime or an RX/TX implementation and runs only at startup.
  const auto radio_boot_guard=rflink::prepare_radio_pins_before_spi();
  if(!radio_boot_guard.gpio_setup_ok()){
    ESP_LOGE("rflink","Radio GPIO guard failed: %s; refusing unsafe SPI init",
             esp_err_to_name(radio_boot_guard.gpio_error));
    return;
  }
  startup_memory_checkpoint("after radio GPIO guard; before NVS phase write");
  rflink::crash_report_mark_boot_phase(rflink::BootPhase::starting_network);
  startup_memory_checkpoint("after NVS phase write");
  const bool web_ok=rflink_start_web_ota();
  ESP_LOGI("rflink","Early diagnostics: HTTP service %s; starting radio subsystem",
           web_ok?"ready":"unavailable");
  static rflink::Cc1101SpiBus bus;
  rflink::crash_report_mark_boot_phase(rflink::BootPhase::probing_radios);
  e=bus.begin();
  bool spi_ok=(e==ESP_OK);
  bool radio_detected[3]={false,false,false};
  if(e==ESP_OK){
    for(int i=0;i<3;i++){
      auto p=bus.boot_reset_and_probe(static_cast<rflink::RadioId>(i));
      radio_detected[i]=p.plausible;
      log_probe_result(static_cast<rflink::RadioId>(i),p);
      ESP_LOGI("rflink","SPI radio%d presence=%d part=0x%02x version=0x%02x readback=%d observed=0x%02x marc=0x%02x error=%s",
        i,p.plausible,p.partnum,p.version,p.readback_verified,p.readback_observed,
        p.marcstate,esp_err_to_name(p.error));
    }
  }else ESP_LOGE("rflink","SPI init: %s",esp_err_to_name(e));
  static rflink::NativeDecoder decoder;
  rx_decoder=&decoder;
  decoder.set_capture_context_provider(&enrich_decoder_capture);
  // Load only after NVS init and before the RX worker is created. A
  // corrupt/missing library must not stop healthy physical radio reception.
  // Recovered banks remain read-only; no TX permissions are restored.
  static rflink::UserLibrary boot_user_library;
  std::string user_library_error;
  const auto lib_state=rflink::UserLibraryNvs::load(boot_user_library,user_library_error);
  decoder.set_user_library_storage_state(static_cast<uint8_t>(lib_state.code));
  bool user_rx_installed=false;
  if(lib_state.code==rflink::UserLibraryReadCode::ready ||
     lib_state.code==rflink::UserLibraryReadCode::recovered) {
    user_rx_installed=decoder.install_user_library(boot_user_library,user_library_error);
  }
  if(!user_rx_installed &&
     (lib_state.code==rflink::UserLibraryReadCode::ready ||
      lib_state.code==rflink::UserLibraryReadCode::recovered))
    decoder.set_user_library_storage_state(4); // io_error / disabled, no partial install
  // Log numerical status only: never dump recipe names, keys or RF identities.
  ESP_LOGI("rflink.userlib","RX-only library state=%u enabled=%u generation=%lu",
    unsigned(decoder.snapshot().user_library_storage_state),
    unsigned(decoder.snapshot().user_decoders_enabled),
    static_cast<unsigned long>(lib_state.generation));
  // v0.7 detail buffers replace the 8-frame raw capture ring. Keep the
  // legacy ring only as a fallback when PSRAM detail allocation was refused.
  static rflink::RawCaptureHistory* raw_history=nullptr;
  if(!detail_logs && !raw_history){
    void* memory=heap_caps_calloc(1,sizeof(rflink::RawCaptureHistory),
                                  MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(memory)raw_history=new(memory) rflink::RawCaptureHistory();
  }
  decoder.set_raw_capture_history(raw_history);
  if(detail_logs)decoder.set_detail_observer(&log_rx_detail,detail_logs);
  decoder.set_uptime_provider(&boot_uptime_ms);
  decoder.set_event_observer(&log_rx_observer,&logs);
  static rflink::PacketRx868 packet_rx(bus);
  packet_rx.set_frame_sink(&decoder);
  packet_rx.set_fault_observer(&log_868_fifo_fault,&logs);
  static rflink::RmtPulseRx rmt_a;
  static rflink::RmtPulseRx rmt_b;
  rmt_a.set_frame_sink(&decoder);
  rmt_b.set_frame_sink(&decoder);
  rmt_a.set_capture_observer(&log_rmt_raw_capture,&logs);
  rmt_b.set_capture_observer(&log_rmt_raw_capture,&logs);
  static rflink::OokPulseReceiver ook_a(bus,rmt_a,rflink::RadioId::rf43342);
  static rflink::OokPulseReceiver ook_b(bus,rmt_b,rflink::RadioId::rf43392);
  static rflink::Cc1101GdoUartTx uart_tx(bus);
  static rflink::Cc1101GdoRmtTx rmt_tx(bus);
  static rflink::Cc1101PacketTx packet_tx(bus);
#if RFLINK_ENABLE_SYNC_868_BENCH
  // Instantiated on main/Experimental builds; RC/Stable excludes this path:
  // GPIO ISR/ring objects live in internal RAM, never PSRAM. No runtime
  // auto-switch. Production images leave this pointer null and use FIFO.
  static rflink::Cc1101Sync868BenchRx bench_sync_rx(bus);
  rx868sync=&bench_sync_rx;
  bench_sync_rx.set_activity_observer(&log_sync868_activity,nullptr);
  sync868_queue=xQueueCreate(kSync868QueueDepth,sizeof(Sync868Work));
  carrier_raw_queue=xQueueCreate(2,sizeof(rflink::CarrierRawWindow));
  if(sync868_queue &&
     xTaskCreate(sync868_decode_task,"rf868_decode",12288,nullptr,2,nullptr)==pdPASS) {
    bench_sync_rx.set_block_observer(&forward_sync868_block,nullptr);
    bench_sync_rx.set_carrier_raw_observer(&forward_carrier_raw,nullptr);
    ESP_LOGI("rflink.sync868","Live 868 parser started; bounded block queue depth=%u",
             unsigned(kSync868QueueDepth));
  } else {
    if(sync868_queue) {
      vQueueDelete(sync868_queue);
      sync868_queue=nullptr;
    }
    if(carrier_raw_queue){vQueueDelete(carrier_raw_queue);carrier_raw_queue=nullptr;}
    ESP_LOGE("rflink.sync868","Live decoder unavailable; RAW evidence and radio RX still available");
  }
#else
  rx868sync=nullptr;
#endif
#if RFLINK_ENABLE_STREAM_868
  static rflink::FifoStreamRx868 stream_rx(bus);
  rx868stream=&stream_rx;
#endif
  static NativePacketTransport transport(packet_rx,ook_a,ook_b,uart_tx,rmt_tx,packet_tx,rx868sync,rx868stream);
  static rflink::RadioManager manager(transport);
  manager.set_tx_trace_observer(&log_tx_trace,&logs);
  rx_bus=&bus;rx_manager=&manager;
  // Keep all receive objects addressable even if their initial start failed:
  // watchdog can detect and recover a late/unready module in place.
  rx868=&packet_rx;ook433a=&ook_a;ook433b=&ook_b;
  for(unsigned i=0;i<3;i++)manager.set_presence(static_cast<rflink::RadioId>(i),radio_detected[i],radio_detected[i]);
  rflink::crash_report_mark_boot_phase(rflink::BootPhase::starting_receivers);
#if RFLINK_ENABLE_STREAM_868
  const auto rx868_error=manager.start_receive(rflink::RadioId::rf86830,
                                               rflink::RfProfileId::stream_868_rx);
#elif RFLINK_ENABLE_SYNC_868_BENCH
  const auto rx868_error=manager.start_receive(rflink::RadioId::rf86830,
                                               rflink::RfProfileId::sync_868_bench);
#else
  // RC/Stable builds intentionally retain the old fixed FIFO transport.
  const auto rx868_error=manager.start_receive(rflink::RadioId::rf86830,rflink::RfProfileId::itho_868_packet);
#endif
  const auto rx433a_error=manager.start_receive(rflink::RadioId::rf43342,rflink::RfProfileId::ook_43342_pulses);
  const auto rx433b_error=manager.start_receive(rflink::RadioId::rf43392,rflink::RfProfileId::ook_43392_pulses);
  const rflink::ManagerError initial_results[3]={rx433a_error,rx433b_error,rx868_error};
  for(unsigned i=0;i<3;++i){
    const auto result=initial_results[i];
    log_system_event(result==rflink::ManagerError::none?
      rflink::LogCode::rx_started:rflink::LogCode::rx_driver_error,
      static_cast<rflink::RadioId>(i),
      result==rflink::ManagerError::none?rflink::LogSeverity::info:rflink::LogSeverity::error,
      static_cast<int32_t>(result));
  }
  ESP_LOGW("rflink","RX start: 43342=%u 43392=%u 86830=%u (0=OK)",
     unsigned(rx433a_error),unsigned(rx433b_error),unsigned(rx868_error));
  bool rx_worker_started=false;
  if(spi_ok){
    // Important: start even when ALL three initial RX starts failed. Otherwise
    // no background task exists to recover missing/late CC1101 modules.
    rx_worker_started=xTaskCreate(radio_rx_task,"rf_rx",8192,nullptr,5,nullptr)==pdPASS;
    if(!rx_worker_started)
      ESP_LOGE("rflink","RX worker creation failed; capture polling and recovery inactive");
  }
  rflink_set_manager_provider(&manager);
#if RFLINK_ENABLE_SYNC_868_BENCH
  // Raw RF evidence is available on Experimental/main builds only,
  // behind its existing authenticated diagnostic endpoints.
  // Never wire this endpoint/provider to the Home Assistant Builder proxy.
  rflink_set_sync_868_bench_provider(rx868sync);
  // A failed task allocation must be visible in diagnostics rather than
  // pretending that a running decoder simply found zero 868 messages.
  rflink_set_sync_868_live_provider(sync868_queue?&sync868_live:nullptr);
#endif
  rflink_set_radio_snapshot(spi_ok, radio_detected);
  rflink_set_spi_stats_provider(&bus);
  rflink_set_rx_stats_provider(&packet_rx);
  rflink_set_fifo_stream_provider(rx868stream);
  rflink_set_decoder_stats_provider(&decoder);
  rflink_set_decoder_library_provider(
    (lib_state.code==rflink::UserLibraryReadCode::empty ||
     lib_state.code==rflink::UserLibraryReadCode::ready ||
     lib_state.code==rflink::UserLibraryReadCode::recovered)?&boot_user_library:nullptr,
    user_rx_installed,lib_state.generation);
  rflink_set_rx_worker_cycles_provider(&rx_worker_cycles);
  rflink_set_universal_migration_provider(&universal_telemetry);
  rflink_set_ook_stats_providers(&ook_a,&ook_b);
  // Publish the radio state to the already-running HTTP service only after
  // all providers have been initialized. This prevents the diagnostic task
  // from dereferencing half-constructed driver objects.
  rflink_publish_radio_providers();
  // The optional LED TX RMT channel is allocated only AFTER both 433MHz
  // RMT receivers; failure cannot turn off RF reception.
  update_led_receiver_status();
  (void)rflink::status_led_start();
  ESP_LOGW("rflink","RADIOACTIVE STAGE 21 BENCH: bounded RX recovery enabled; TX transports still have NO UI/API trigger; do not replace v0.6.6");
  if(web_ok)rflink::mqtt_service_init();
  // Confirm an OTA only if web + SPI + at least one actual RX worker started.
  // Stabilization delay catches early task crashes; it is still NOT proof of RF
  // on-air performance or that the entire v0.6.6 feature set works.
  // WiFi connectivity itself is NOT required (AP/router may temporarily be down).
  const esp_partition_t* running=esp_ota_get_running_partition();
  esp_ota_img_states_t state{};
  bool startup_completed=web_ok;
  if (running && esp_ota_get_state_partition(running,&state)==ESP_OK &&
      state==ESP_OTA_IMG_PENDING_VERIFY) {
    startup_completed=false;
    rflink::crash_report_mark_boot_phase(rflink::BootPhase::verifying_ota);
    // This point is reached only for a pending OTA image, after the early
    // network and RF subsystems have started. No pre-network partition walk.
    rflink::crash_report_record_ota_health(
      rflink::OtaHealthOutcome::checking,spi_ok,web_ok,rx_worker_started,0,0,0);
    const uint32_t before=rx_worker_cycles.load(std::memory_order_relaxed);
    vTaskDelay(pdMS_TO_TICKS(10000));
    const uint32_t cycles=rx_worker_cycles.load(std::memory_order_relaxed)-before;
    // A started task alone is insufficient. Also check live RX state and
    // CC1101 SPI responsiveness without resetting or changing RF registers.
    unsigned active_rx=0,responsive=0;
    for(unsigned i=0;i<3;i++) {
      const auto radio=static_cast<rflink::RadioId>(i);
      if(!radio_detected[i])continue;
      const auto st=manager.status(radio);
      // The OTA health test must inspect the selected receive transport.
      // Experimental runs GDO DATA+CLOCK, not the idle old FIFO object.
      const bool listening=receiver_listening(radio);
      if(st.operation==rflink::RadioOperation::receiving && listening) ++active_rx;
      uint8_t part=0xff,version=0xff;
      if(bus.read_identity(radio,&part,&version)==ESP_OK &&
         part==0x00 && version!=0x00 && version!=0xff) ++responsive;
    }
    rflink::BootHealth health{spi_ok,web_ok,rx_worker_started,cycles,active_rx,responsive};
    if(rflink::passes_boot_health(health)) {
      const auto result=esp_ota_mark_app_valid_cancel_rollback();
      if(result==ESP_OK) {
        rflink::crash_report_record_ota_health(
          rflink::OtaHealthOutcome::valid,spi_ok,web_ok,rx_worker_started,
          cycles,active_rx,responsive);
        startup_completed=web_ok;
        ESP_LOGI("rflink","OTA validated: task loops=%lu active_RX=%u responsive_SPI=%u",
          static_cast<unsigned long>(cycles),active_rx,responsive);
      } else {
        rflink::crash_report_record_ota_health(
          rflink::OtaHealthOutcome::validation_error,spi_ok,web_ok,
          rx_worker_started,cycles,active_rx,responsive);
        rflink::status_led_signal_error();
        ESP_LOGE("rflink","OTA validation mark failed: %s",esp_err_to_name(result));
      }
    } else {
      ESP_LOGE("rflink","OTA health failed: spi=%d web=%d worker=%d cycles=%lu active_RX=%u responsive_SPI=%u; rollback",
        int(spi_ok),int(web_ok),int(rx_worker_started),
        static_cast<unsigned long>(cycles),active_rx,responsive);
      // Preserve exact failure metrics in NVS BEFORE rebooting into the old
      // partition. Log whether the commit succeeded for serial diagnostics.
      rflink::crash_report_record_ota_health(
        rflink::OtaHealthOutcome::failed,spi_ok,web_ok,rx_worker_started,
        cycles,active_rx,responsive);
      rflink::status_led_signal_error();
      const auto rollback=esp_ota_mark_app_invalid_rollback_and_reboot();
      ESP_LOGE("rflink","OTA rollback request returned: %s",esp_err_to_name(rollback));
    }
  }
  // "app_ready" means the HTTP app reached the end of startup; it is
  // explicitly not proof of a healthy CC1101, Wi-Fi link or on-air TX.
  // A failed OTA validation remains at its last attempted stage instead.
  if(startup_completed) {
    rflink::crash_report_mark_boot_phase(rflink::BootPhase::app_ready,true);
    rflink_publish_startup_complete();
    rflink::status_led_set_startup_complete(true);
  }
}
