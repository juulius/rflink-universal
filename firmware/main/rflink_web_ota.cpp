#include "rflink_packet_rx.hpp"
#include "rflink_fifo_stream_rx.hpp"
#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
#include "rflink_sync_868_bench_rx.hpp"
#include "rflink_sync868_replay.hpp"
#endif
#include "rflink_cc1101_spi.hpp"
#include "rflink_rmt_rx.hpp"
#include "rflink_ook_rx.hpp"
#include "rflink_native_decoder.hpp"
#include "rflink_decoder_catalog.hpp"
#include "rflink_decoder_edit.hpp"
#include "rflink_learning_sample.hpp"
#include "rflink_user_library_nvs.hpp"
#include "rflink_radio_manager.hpp"
#include "rflink_web_ota.hpp"
#include "rflink_universal_rx_telemetry.hpp"
#include "rflink_sync868_live.hpp"
#include "rflink_mdns.hpp"
#include "rflink_native_safety.hpp"
#include "rflink_mqtt.hpp"
#include "rflink_crash_report.hpp"
#include "rflink_time.hpp"
#include "rflink_status_led.hpp"
#include "rflink_ota_slot_guard.hpp"
#include "rflink_log_store.hpp"
#include "rflink_log_details.hpp"
#include "rflink_retained_identity.hpp"
#include "rflink_retained_export.hpp"
#include <memory>
#include "rflink_signal_observation.hpp"
#include "rflink_rx_carrier_history.hpp"
#include "rflink_native_ui_assets.hpp"
#include "cJSON.h"
#include <cstring>
#include <ctime>
#include <cstdio>
#include <cstdarg>
#include <cctype>
#include <cstdlib>
#include <string>
#include <array>
#include <algorithm>
#include <atomic>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_wifi.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "nvs.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {
constexpr char TAG[]="rflink_web_ota";
constexpr size_t MAX_IMAGE=4*1024*1024; // per-partition upper bound further checked dynamically
constexpr int MAX_FORM=512;
static bool provisioning=false;
static std::atomic<bool> sta_connected{false};
static std::atomic<bool> ota_busy{false};
static bool spi_bus_ready=false;
static const rflink::Cc1101SpiBus* spi_provider=nullptr;
static bool detected_radio[3]={false,false,false};
static rflink::PacketRx868* rx_stats_provider=nullptr;
static rflink::FifoStreamRx868* fifo_stream_provider=nullptr;
static rflink::Sync868LiveDecoder* sync_live_provider=nullptr;
#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
static rflink::Cc1101Sync868BenchRx* sync_bench_provider=nullptr;
#endif
static rflink::OokPulseReceiver* ook_stats_a=nullptr;
static rflink::OokPulseReceiver* ook_stats_b=nullptr;
static rflink::NativeDecoder* decoder_stats_provider=nullptr;
// Boot-owned immutable library; published with the existing radio providers.
static const rflink::UserLibrary* decoder_library_provider=nullptr;
static bool decoder_library_installed=false;
static uint32_t decoder_boot_generation=0;
static rflink::LogStore* log_provider=nullptr;
static rflink::DetailStore* detail_provider=nullptr;
static rflink::RadioManager* manager_provider=nullptr;
static const std::atomic<uint32_t>* worker_cycles_provider=nullptr;
static const rflink::universal::MigrationTelemetry* migration_provider=nullptr;
// HTTP/diagnostics may run before radio setup. A release/acquire handshake
// publishes all radio providers and their initial snapshot together.
static std::atomic<bool> radio_providers_published{false};
static std::atomic<bool> startup_complete_published{false};
static char update_key[65]={0};
static httpd_handle_t server=nullptr;
static esp_netif_t* station=nullptr;
static esp_netif_t* access_point=nullptr;

// Rolling, nonpersistent copy of ESP-IDF application console output. No RF
// payloads are added; access to these raw-ish lines requires the device's OTA
// access key. The captured ring omits lines that may contain secrets.
// Earlier ROM/panic output and raw core dumps remain USB-only.
static constexpr size_t CONSOLE_CAPACITY=16384;
static constexpr size_t CONSOLE_PAGE=8192;
static char console_ring[CONSOLE_CAPACITY]{};
static uint64_t console_written=0;
static uint32_t console_boot_id=0;
static portMUX_TYPE console_lock=portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t previous_log_writer=nullptr;
static bool console_capture_installed=false;
static bool unsafe_console_text(const char* line) {
  // Never copy provisioning secrets into the LAN-visible ring. The original
  // serial terminal still receives its output unchanged.
  char lower[384]{};
  for(size_t i=0;line[i] && i<sizeof(lower)-1;i++)
    lower[i]=static_cast<char>(tolower(static_cast<unsigned char>(line[i])));
  return strstr(lower,"password") || strstr(lower,"secret") ||
         strstr(lower,"token=") || strstr(lower,"key=") ||
         strstr(lower,"authorization") || strstr(lower,"credential");
}
static int console_vprintf(const char* format,va_list args) {
  char text[384]{};
  va_list copy;
  va_copy(copy,args);
  const int length=vsnprintf(text,sizeof(text),format,copy);
  va_end(copy);
  if(length>0 && !unsafe_console_text(text)) {
    const size_t count=std::min(static_cast<size_t>(length),sizeof(text)-1);
    portENTER_CRITICAL(&console_lock);
    for(size_t i=0;i<count;i++)
      console_ring[(console_written++)%CONSOLE_CAPACITY]=text[i];
    portEXIT_CRITICAL(&console_lock);
  }
  // Keep the actual USB logging behavior exactly as before.
  return previous_log_writer?previous_log_writer(format,args):vprintf(format,args);
}

// Prototype: HTTP local only. Never expose port 80 through NAT / reverse proxy without TLS.
// Numeric endpoint codes only: do NOT retain URI queries, headers, passwords,
// uploaded file names, private IP addresses or request bodies in log records.
static uint16_t web_endpoint_id(const char* path){
  if(!path)return 0;
  constexpr const char* routes[]={
    "/api/status", "/api/diagnostics/crashes", "/api/diagnostics/console",
    "/api/logs", "/api/logs.csv", "/api/logs/config", "/api/logs/ui",
    "/api/led", "/api/events", "/api/events.csv", "/api/mqtt/status",
    "/api/mqtt/config", "/api/ota", "/setup", "/api/radio/capture",
    "/api/diagnostics/868-sync", "/api/diagnostics/868-sync.csv",
    "/api/diagnostics/868-replay", "/api/decoders/manage"
  };
  for(size_t i=0;i<sizeof(routes)/sizeof(routes[0]);++i){
    const size_t size=strlen(routes[i]);
    if(strncmp(path,routes[i],size)==0 &&
       (path[size]=='\0' || path[size]=='?'))return uint16_t(i+1);
  }
  return 0; // Unknown API route, never capture raw URL.
}
static void record_web_api(httpd_req_t* req,rflink::LogCode code,int status){
  if(!log_provider||!req)return;
  const auto endpoint=web_endpoint_id(req->uri);
  const auto seq=log_provider->push(rflink::LogStream::web,code,
    static_cast<uint32_t>(esp_timer_get_time()/1000),
    rflink::kAnyRadio,status>=400?rflink::LogSeverity::error:rflink::LogSeverity::info,
    endpoint,status,0,req->method==HTTP_POST?1:0);
  if(detail_provider && seq){
    // Deliberately do NOT log request URI, query string, body, header or key.
    char description[160];
    const int n=snprintf(description,sizeof(description),
      "HTTP %s; allowlisted endpoint ID=%u; status=%d; event code=%u. "
      "Request contents and credentials are not retained.",
      req->method==HTTP_POST?"POST":"GET",unsigned(endpoint),status,unsigned(code));
    if(n>0)detail_provider->save_text(5,seq,description,
      static_cast<size_t>(n)<sizeof(description)?
        static_cast<size_t>(n):sizeof(description)-1);
  }
}
// httpd_err_code_t is an enum used by ESP-IDF's send_err API, not an
// HTTP status integer. Writing its raw value made 404 look like "6 / info".
static int http_status_for_error(httpd_err_code_t code){
  switch(code){
    case HTTPD_400_BAD_REQUEST:return 400;
    case HTTPD_403_FORBIDDEN:return 403;
    case HTTPD_404_NOT_FOUND:return 404;
    case HTTPD_500_INTERNAL_SERVER_ERROR:return 500;
    default:return 500;
  }
}
static esp_err_t send_api_error(httpd_req_t* req,httpd_err_code_t code,const char* message){
  record_web_api(req,rflink::LogCode::web_api_failed,http_status_for_error(code));
  return httpd_resp_send_err(req,code,message);
}
static esp_err_t reply(httpd_req_t *req,const char* type,const char* body){
  httpd_resp_set_type(req,type);
  httpd_resp_set_hdr(req,"Cache-Control","no-store");
  httpd_resp_set_hdr(req,"X-Content-Type-Options","nosniff");
  const auto result=httpd_resp_sendstr(req,body);
  if(req && req->method==HTTP_POST && web_endpoint_id(req->uri)!=7){
    record_web_api(req,result==ESP_OK?rflink::LogCode::web_api_success:
      rflink::LogCode::web_api_failed,result==ESP_OK?200:500);
  }
  return result;
}
static bool read_str(nvs_handle_t h,const char* key,char* buf,size_t cap){
  size_t l=cap; return nvs_get_str(h,key,buf,&l)==ESP_OK;
}
static bool read_credentials(char* ssid,size_t sn,char* pass,size_t pn){
  nvs_handle_t h;
  if(nvs_open("rf_net",NVS_READONLY,&h)!=ESP_OK)return false;
  bool ok=read_str(h,"ssid",ssid,sn) && read_str(h,"pass",pass,pn) && read_str(h,"update_key",update_key,sizeof(update_key));
  nvs_close(h); return ok;
}
static std::string random_hex(size_t nbytes){
  static const char* hex="0123456789abcdef";std::string s; s.reserve(nbytes*2);
  for(size_t i=0;i<nbytes;i++){uint8_t v=esp_random()&0xff;s+=hex[v>>4];s+=hex[v&15];}
  return s;
}
static int from_hex(char c){if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;if(c>='A'&&c<='F')return c-'A'+10;return -1;}
static std::string url_decode(const std::string& in){
  std::string s;for(size_t i=0;i<in.size();i++){
    if(in[i]=='+' )s+=' ';
    else if(in[i]=='%'&&i+2<in.size()&&from_hex(in[i+1])>=0&&from_hex(in[i+2])>=0){s+=(char)((from_hex(in[i+1])<<4)|from_hex(in[i+2]));i+=2;}
    else s+=in[i];
  }return s;
}
static std::string field(const std::string& form,const char* name){
  std::string k=std::string(name)+"=";size_t p=0;
  while(p<form.size()){
    size_t e=form.find('&',p);if(e==std::string::npos)e=form.size();
    if(form.compare(p,k.size(),k)==0)return url_decode(form.substr(p+k.size(),e-p-k.size()));
    p=e+1;
  }return "";
}
static bool key_ok(httpd_req_t* req){
  if(!update_key[0] || provisioning)return false;
  char input[96]={0};
  if(httpd_req_get_hdr_value_str(req,"X-RFLink-Update-Key",input,sizeof(input))!=ESP_OK)return false;
  // Fixed-size comparison; not a replacement for encrypted transport.
  size_t al=strlen(input),bl=strlen(update_key);unsigned diff=(unsigned)(al^bl);
  for(size_t i=0;i<64;i++){unsigned char a=i<al?(unsigned char)input[i]:0;unsigned char b=i<bl?(unsigned char)update_key[i]:0;diff|=(a^b);}
  return diff==0;
}
// User-facing label follows the ESP-IDF project version, which is tied to a
// pinned GitHub release tag. The raw board hash stays in technical details.
static const char* firmware_channel(const std::string& raw){
  if(raw.find("-exp.")!=std::string::npos)return "experimental";
  if(raw.find("-rc.")!=std::string::npos)return "pre-release";
  if(raw.find("-s20-")!=std::string::npos)return "development";
  return "stable";
}
static unsigned firmware_build_number(const std::string& raw){
  auto p=raw.find("-exp.");
  size_t prefix=5;
  if(p==std::string::npos){p=raw.find("-rc.");prefix=4;}
  if(p==std::string::npos)return 0;
  const auto end=raw.find('-',p+prefix);
  const std::string digits=raw.substr(p+prefix,end==std::string::npos?std::string::npos:end-(p+prefix));
  if(digits.empty() || digits.find_first_not_of("0123456789")!=std::string::npos)return 0;
  return static_cast<unsigned>(strtoul(digits.c_str(),nullptr,10));
}
static std::string firmware_display_version(const char* current){
  const std::string raw=current?current:"";
  auto board=raw.find("-n16r8");
  auto core=raw.substr(0,board);
  const auto exp=core.find("-exp.");
  const auto rc=core.find("-rc.");
  if(exp!=std::string::npos)return "v"+core.substr(0,exp)+" · Experimental · build "+core.substr(exp+5);
  if(rc!=std::string::npos)return "v"+core.substr(0,rc)+" · Pre-release · RC "+core.substr(rc+4);
  if(raw.find("-s20-")!=std::string::npos)return "v0.7.0 · Development";
  return "v"+core+" · Stable";
}
static rflink::OtaSlotDescriptor ota_slot_descriptor(const esp_partition_t* p) {
  if(!p)return {};
  return {true,static_cast<uint8_t>(p->subtype),
          static_cast<uint32_t>(p->address),static_cast<uint32_t>(p->size)};
}
struct NativeOtaLayout {
  rflink::OtaSlotPlan plan{};
  const esp_partition_t* running=nullptr;
  const esp_partition_t* target=nullptr;
  unsigned count=0;
};
static NativeOtaLayout inspect_ota_layout() {
  NativeOtaLayout layout{};
  layout.running=esp_ota_get_running_partition();
  const auto* zero=esp_partition_find_first(
    ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_APP_OTA_0,nullptr);
  const auto* one=esp_partition_find_first(
    ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_APP_OTA_1,nullptr);
  layout.count=unsigned(zero!=nullptr)+unsigned(one!=nullptr);
  layout.plan=rflink::choose_native_ota_slot(
    ota_slot_descriptor(layout.running),ota_slot_descriptor(zero),
    ota_slot_descriptor(one));
  if(layout.plan.safe) layout.target=layout.plan.target_index==0?zero:one;
  return layout;
}
// Share the same exact status snapshot between the API and CSV export.
// A current channel sample is not RSSI associated with a retained signal.
static std::string rssi_status_json(unsigned radio,bool supported,
    bool listening,uint32_t epoch,const rflink::RssiStatus& sample,uint64_t now){
  const bool fresh=supported && listening && sample.valid && sample.epoch==epoch &&
    now>=sample.last_us && now-sample.last_us<=100000;
  const auto counter=[supported](uint64_t value){return supported?std::to_string(value):std::string("null");};
  return "{\"radio_id\":"+std::to_string(radio)+
    ",\"scope\":\"boot\",\"rssi_last_dbm\":"+
    (fresh?std::to_string(sample.last_x2/2.0):std::string("null"))+
    ",\"state\":\""+(fresh?"estimated":!supported?"not_supported":!listening?"unavailable":
      sample.valid?"stale":"not_measured")+"\""+
    ",\"sample_count\":"+counter(sample.samples)+
    ",\"read_attempt_failures\":"+counter(sample.missed)+
    ",\"association_eligible_samples\":"+counter(sample.eligible_samples)+
    ",\"association_eligible_read_failures\":"+counter(sample.eligible_missed)+
    ",\"last_sample_us\":"+(supported && sample.samples?std::to_string(sample.last_us):std::string("null"))+
    ",\"max_read_us\":"+counter(sample.max_read_us)+
    ",\"sample_min_interval_us\":"+(supported?std::to_string(rflink::RssiHistory::kIntervalUs):std::string("null"))+
    ",\"method\":\"cc1101_register_nominal\"}";
}
static std::string status_snapshot_json(bool include_decoder_catalog){
  const esp_app_desc_t* app=esp_app_get_description();
  const std::string raw_version=app->version;
  const std::string friendly_version=firmware_display_version(app->version);
  const bool radio_ready=radio_providers_published.load(std::memory_order_acquire);
  auto rx=radio_ready && rx_stats_provider ? rx_stats_provider->stats() : rflink::PacketRxStats{};
  const auto live=radio_ready && sync_live_provider
    ?sync_live_provider->stats():rflink::Sync868LiveStats{};
#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
  const auto sync_rx=radio_ready && sync_bench_provider
    ?sync_bench_provider->stats():rflink::Sync868BenchStats{};
  const uint32_t sync_edges=sync_rx.sampler.transferred_edges;
#else
  const uint32_t sync_edges=0;
#endif
  // Experimental 868 RX uses GDO DATA+CLOCK. The packet/FIFO object
  // stays idle and must not make /api/status claim that 868 is offline.
  const bool stream_868_build=
#if defined(RFLINK_ENABLE_STREAM_868) && RFLINK_ENABLE_STREAM_868
    true;
#else
    false;
#endif
  const auto stream_rx=radio_ready && fifo_stream_provider
    ?fifo_stream_provider->stats():rflink::FifoStreamStats{};
  bool current_868_listening=stream_868_build?stream_rx.listening:rx.listening;
#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
  constexpr bool sync_868_build=true;
  if(radio_ready && sync_bench_provider)
    current_868_listening=sync_bench_provider->stats().listening;
#else
  constexpr bool sync_868_build=false;
#endif
  auto a=radio_ready && ook_stats_a ? ook_stats_a->stats() : rflink::PulseStats{};
  auto b=radio_ready && ook_stats_b ? ook_stats_b->stats() : rflink::PulseStats{};
  // Include failures originating in CC1101 SPI/configuration BEFORE RMT.
  const auto da=radio_ready && ook_stats_a ? ook_stats_a->start_diagnostics() : rflink::OokStartDiagnostics{};
  const auto db=radio_ready && ook_stats_b ? ook_stats_b->start_diagnostics() : rflink::OokStartDiagnostics{};
  auto dc=radio_ready && decoder_stats_provider ? decoder_stats_provider->snapshot() : rflink::DecodeCounters{};
  const auto m0=(radio_ready && manager_provider)?manager_provider->status(rflink::RadioId::rf43342):rflink::ManagedRadio{};
  const auto m1=(radio_ready && manager_provider)?manager_provider->status(rflink::RadioId::rf43392):rflink::ManagedRadio{};
  const auto m2=(radio_ready && manager_provider)?manager_provider->status(rflink::RadioId::rf86830):rflink::ManagedRadio{};
  const auto tx_stage=(radio_ready && manager_provider)?manager_provider->last_tx_stage(rflink::RadioId::rf86830):rflink::TxFailureStage::unsupported;
  const auto s0=(radio_ready && spi_provider)?spi_provider->health(rflink::RadioId::rf43342):rflink::SpiHealthCounters{};
  const auto s1=(radio_ready && spi_provider)?spi_provider->health(rflink::RadioId::rf43392):rflink::SpiHealthCounters{};
  const auto s2=(radio_ready && spi_provider)?spi_provider->health(rflink::RadioId::rf86830):rflink::SpiHealthCounters{};
  // The regular /api/status route and full CSV export both run on httpd.
  // A 4 KiB local printf buffer consumed half of its former 8 KiB stack.
  // Keep a larger bounded formatter in PSRAM, never in HTTP task stack.
  constexpr size_t kStatusJsonCapacity=8192;
  char* body=static_cast<char*>(heap_caps_calloc(1,kStatusJsonCapacity,
                                     MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!body)body=static_cast<char*>(heap_caps_calloc(1,kStatusJsonCapacity,
                                     MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
  if(!body){
    ESP_LOGE(TAG,"Status snapshot allocation failed");
    return "{\"error\":\"status_snapshot_memory_unavailable\"}";
  }
  const auto counts=log_provider?log_provider->rx_counts():rflink::RxLogCounts{};
  const auto httpd_stack_min_free=uxTaskGetStackHighWaterMark(nullptr);
  const auto led=rflink::status_led_snapshot();
  // Advertise a stable physical identity, separate from a Builder config ID.
  // This enables explicit pairing with a saved configuration after first USB flash.
  uint8_t hardware_mac[6]{};
  char physical_id[16]{};
  if(esp_read_mac(hardware_mac,ESP_MAC_WIFI_STA)==ESP_OK){
    snprintf(physical_id,sizeof(physical_id),"rf-%02x%02x%02x%02x%02x%02x",
      hardware_mac[0],hardware_mac[1],hardware_mac[2],
      hardware_mac[3],hardware_mac[4],hardware_mac[5]);
  }
  char hostname[20]{};
  if(physical_id[0])
    snprintf(hostname,sizeof(hostname),"rflink-%s",physical_id+3);
  char ipv4[16]{};
  if(station){
    esp_netif_ip_info_t address{};
    if(esp_netif_get_ip_info(station,&address)==ESP_OK && address.ip.addr)
      snprintf(ipv4,sizeof(ipv4),IPSTR,IP2STR(&address.ip));
  }
  const auto ota_layout=inspect_ota_layout();
  const auto* running=ota_layout.running;
  esp_ota_img_states_t ota_state{};
  const bool ota_state_known=running &&
    esp_ota_get_state_partition(running,&ota_state)==ESP_OK;
  const int written=snprintf(body,kStatusJsonCapacity,
    "{\"firmware\":\"%s\",\"device_id\":\"%s\",\"hostname\":\"%s\",\"ipv4\":\"%s\",\"firmware_display\":\"%s\",\"release_channel\":\"%s\",\"release_build\":%u,\"wifi_connected\":%s,\"mqtt_connected\":%s,\"spi_bus_ready\":%s,\"radio_initialized\":%s,\"startup_complete\":%s,"
    "\"uptime_s\":%llu,\"free_heap_bytes\":%lu,\"internal_total_bytes\":%lu,\"internal_free_bytes\":%lu,\"internal_min_free_bytes\":%lu,\"internal_largest_block_bytes\":%lu,\"psram_total_bytes\":%lu,\"psram_free_bytes\":%lu,\"psram_min_free_bytes\":%lu,\"psram_largest_block_bytes\":%lu,\"rx_worker_cycles\":%lu,\"ota_slot\":%lu,\"ota_state\":%d,\"led_gpio\":%d,\"led_enabled\":%s,\"led_brightness\":%u,\"led_driver_ready\":%s,\"led_mode\":\"%s\","
    "\"ota_slot_count\":%u,\"ota_update_safe\":%s,\"ota_target_slot\":%d,\"ota_running_address\":%lu,\"ota_target_address\":%lu,\"ota_layout_issue\":\"%s\","
    "\"cc1101_present\":[%s,%s,%s],\"cc1101_spi_healthy\":[%s,%s,%s],\"cc1101_partnum\":[%u,%u,%u],\"cc1101_version\":[%u,%u,%u],\"cc1101_boot_readback_verified\":[%s,%s,%s],\"spi_ready_timeouts\":[%lu,%lu,%lu],\"spi_transfer_errors\":[%lu,%lu,%lu],\"radio_operation\":[%u,%u,%u],\"tx_lab_stage\":%u,\"tx_lab_driver_present\":true,\"rx_implemented\":false,\"rx868_packet_diagnostic\":%s,\"rx868_sync_mode\":%s,\"rx868_listening\":%s,\"rx868_packets\":%lu,\"rx868_fifo_overflows\":%lu,\"rx868_spi_errors\":%lu,\"rx868_recoveries\":%lu,\"rx868_idle_rearms\":%lu,\"rx868_last_marcstate\":%u,\"rx868_last_length\":%u,\"rx868_crc_enabled\":false,\"tx_implemented\":false,"
    "\"rx43342_listening\":%s,\"rx43342_frames\":%lu,\"rx43342_full_frames\":%lu,\"rx43342_filtered_frames\":%lu,\"rx43342_forwarded_frames\":%lu,\"rx43342_short_frames\":%lu,\"rx43342_queue_drops\":%lu,\"rx43342_last_full_symbols\":%lu,\"rx43342_capture_capacity\":%lu,\"rx43342_last_symbols\":%lu,\"rx43342_last_forwarded_pulses\":%lu,\"rx43342_last_outcome\":%u,\"rx43342_rmt_error_stage\":%u,\"rx43342_rmt_error_code\":%d,\"rx43342_rmt_errors\":%lu,\"rx43342_start_error_stage\":%u,\"rx43342_start_error_code\":%d,\"rx43342_start_error_reg\":%d,\"rx43342_start_expected\":%d,\"rx43342_start_observed\":%d,\"rx43342_start_failures\":%lu,\"rx43392_listening\":%s,\"rx43392_frames\":%lu,\"rx43392_full_frames\":%lu,\"rx43392_filtered_frames\":%lu,\"rx43392_forwarded_frames\":%lu,\"rx43392_short_frames\":%lu,\"rx43392_queue_drops\":%lu,\"rx43392_last_full_symbols\":%lu,\"rx43392_capture_capacity\":%lu,\"rx43392_last_symbols\":%lu,\"rx43392_last_forwarded_pulses\":%lu,\"rx43392_last_outcome\":%u,\"rx43392_rmt_error_stage\":%u,\"rx43392_rmt_error_code\":%d,\"rx43392_rmt_errors\":%lu,\"rx43392_start_error_stage\":%u,\"rx43392_start_error_code\":%d,\"rx43392_start_error_reg\":%d,\"rx43392_start_expected\":%d,\"rx43392_start_observed\":%d,\"rx43392_start_failures\":%lu,\"decode_itho\":%lu,\"decode_ramses\":%lu,\"decode_unknown\":%lu,\"decode_unknown_prefix\":%lu,\"decode_unknown_payload\":%lu,\"decode_overlap\":%lu,\"decode_pulses_43342\":%lu,\"decode_pulses_43392\":%lu,\"last_ramses_command\":%u,\"user_rx_matches\":%lu,\"user_rx_ambiguous\":%lu,\"user_decoders_enabled\":%u,\"user_library_storage_state\":%u,\"ota_busy\":%s,\"board_id\":\"%s\",\"board_hash\":\"%s\",\"spi_clock_hz\":%lu,\"spi_pins\":[%d,%d,%d],\"radio_pins\":[[%d,%d,%d],[%d,%d,%d],[%d,%d,%d]],\"httpd_stack_min_free_bytes\":%lu,\"rx868_sync_edges\":%lu,\"rx868_sync_blocks\":%lu,\"rx868_sync_itho_candidates\":%lu,\"rx868_sync_ramses_valid\":%lu,\"rx868_sync_embedded\":%lu,\"rx868_sync_queue_drops\":%lu,\"rx868_sync_discontinuities\":%lu,\"rx868_sync_scan_errors\":%lu,\"rx868_sync_decoder_running\":%s,\"rx_messages\":[%llu,%llu,%llu],\"rx_raw_candidates\":[%llu,%llu,%llu]}",
    app->version,physical_id,hostname,ipv4,friendly_version.c_str(),firmware_channel(raw_version),firmware_build_number(raw_version),sta_connected?"true":"false",rflink::mqtt_is_connected()?"true":"false",(radio_ready&&spi_bus_ready)?"true":"false",radio_ready?"true":"false",startup_complete_published.load(std::memory_order_acquire)?"true":"false",
    static_cast<unsigned long long>(esp_timer_get_time()/1000000),
    static_cast<unsigned long>(esp_get_free_heap_size()),
    static_cast<unsigned long>(heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
    static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
    static_cast<unsigned long>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
    static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
    static_cast<unsigned long>(heap_caps_get_total_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
    static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
    static_cast<unsigned long>(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
    static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
    static_cast<unsigned long>(radio_ready && worker_cycles_provider ? worker_cycles_provider->load(std::memory_order_relaxed) : 0),
    running ? static_cast<unsigned long>(running->subtype) : 0ul,
    ota_state_known ? static_cast<int>(ota_state) : -1,
    rflink::kStatusLedGpio,led.settings.enabled?"true":"false",
    unsigned(led.settings.brightness),led.driver_ready?"true":"false",
    rflink::led_mode_name(led.mode),
    ota_layout.count,ota_layout.plan.safe?"true":"false",
    ota_layout.target?int(ota_layout.target->subtype):-1,
    static_cast<unsigned long>(running?running->address:0),
    static_cast<unsigned long>(ota_layout.target?ota_layout.target->address:0),
    ota_layout.plan.reason,
    (radio_ready&&(manager_provider?m0.present:detected_radio[0]))?"true":"false",
    (radio_ready&&(manager_provider?m1.present:detected_radio[1]))?"true":"false",
    (radio_ready&&(manager_provider?m2.present:detected_radio[2]))?"true":"false",
    m0.spi_healthy?"true":"false",m1.spi_healthy?"true":"false",m2.spi_healthy?"true":"false",
    unsigned(s0.last_partnum),unsigned(s1.last_partnum),unsigned(s2.last_partnum),
    unsigned(s0.last_version),unsigned(s1.last_version),unsigned(s2.last_version),
    s0.boot_readback_verified?"true":"false",
    s1.boot_readback_verified?"true":"false",
    s2.boot_readback_verified?"true":"false",
    (unsigned long)s0.ready_timeouts,(unsigned long)s1.ready_timeouts,(unsigned long)s2.ready_timeouts,
    (unsigned long)s0.transfer_errors,(unsigned long)s1.transfer_errors,(unsigned long)s2.transfer_errors,
    unsigned(m0.operation),unsigned(m1.operation),unsigned(m2.operation),unsigned(tx_stage),
    (sync_868_build || stream_868_build)?"false":"true",sync_868_build?"true":"false",
    current_868_listening?"true":"false", (unsigned long)rx.packets, (unsigned long)rx.fifo_overflows, (unsigned long)rx.spi_errors,
    (unsigned long)rx.recoveries, (unsigned long)rx.idle_rearms,
    unsigned(rx.last_marcstate),unsigned(rx.last_length),
    a.listening?"true":"false",(unsigned long)a.captures,
    (unsigned long)a.full_frames,(unsigned long)a.filtered_frames,
    (unsigned long)a.forwarded_frames,(unsigned long)a.short_frames,
    (unsigned long)a.queue_drops,(unsigned long)a.last_full_symbols,
    (unsigned long)a.capture_capacity_symbols,(unsigned long)a.last_symbols,
    (unsigned long)a.last_forwarded_pulses,unsigned(a.last_capture_outcome),
    unsigned(a.last_driver_stage),int(a.last_driver_error),(unsigned long)a.driver_errors,
    unsigned(da.stage),int(da.esp_error),int(da.register_address),
    int(da.expected),int(da.observed),(unsigned long)da.failures,
    b.listening?"true":"false",(unsigned long)b.captures,
    (unsigned long)b.full_frames,(unsigned long)b.filtered_frames,
    (unsigned long)b.forwarded_frames,(unsigned long)b.short_frames,
    (unsigned long)b.queue_drops,(unsigned long)b.last_full_symbols,
    (unsigned long)b.capture_capacity_symbols,(unsigned long)b.last_symbols,
    (unsigned long)b.last_forwarded_pulses,unsigned(b.last_capture_outcome),
    unsigned(b.last_driver_stage),int(b.last_driver_error),(unsigned long)b.driver_errors,
    unsigned(db.stage),int(db.esp_error),int(db.register_address),
    int(db.expected),int(db.observed),(unsigned long)db.failures,
    (unsigned long)dc.itho_messages,(unsigned long)dc.ramses_messages,(unsigned long)dc.unknown_packet_inputs,
    (unsigned long)dc.unknown_prefix_inputs,(unsigned long)dc.unknown_decode_inputs,
    (unsigned long)dc.overlapping_decodes,
    (unsigned long)dc.pulse_inputs_43342,(unsigned long)dc.pulse_inputs_43392,
    unsigned(dc.last_ramses_command),
    (unsigned long)dc.user_rx_matches,(unsigned long)dc.user_rx_ambiguous,
    unsigned(dc.user_decoders_enabled),unsigned(dc.user_library_storage_state),
    ota_busy?"true":"false", rflink::kBoardId, rflink::kBoardHash,
    static_cast<unsigned long>(rflink::kSpiPins.clock_hz),
    rflink::kSpiPins.sclk,rflink::kSpiPins.mosi,rflink::kSpiPins.miso,
    rflink::kRadioPins[0].cs,rflink::kRadioPins[0].gdo0,rflink::kRadioPins[0].gdo2,
    rflink::kRadioPins[1].cs,rflink::kRadioPins[1].gdo0,rflink::kRadioPins[1].gdo2,
    rflink::kRadioPins[2].cs,rflink::kRadioPins[2].gdo0,rflink::kRadioPins[2].gdo2,
    static_cast<unsigned long>(httpd_stack_min_free),
    static_cast<unsigned long>(sync_edges),
    static_cast<unsigned long>(live.blocks),
    static_cast<unsigned long>(live.itho_candidates),
    static_cast<unsigned long>(live.ramses_checksum_valid),
    static_cast<unsigned long>(live.ramses_embedded),
    static_cast<unsigned long>(live.queue_drops),
    static_cast<unsigned long>(live.discontinuities),
    static_cast<unsigned long>(live.scan_errors),
    (radio_ready && sync_live_provider)?"true":"false",
    static_cast<unsigned long long>(counts.messages[0]),
    static_cast<unsigned long long>(counts.messages[1]),
    static_cast<unsigned long long>(counts.messages[2]),
    static_cast<unsigned long long>(counts.candidates[0]),
    static_cast<unsigned long long>(counts.candidates[1]),
    static_cast<unsigned long long>(counts.candidates[2]));
  if(written<0 || static_cast<size_t>(written)>=kStatusJsonCapacity){
    heap_caps_free(body);
    ESP_LOGE(TAG,"Status snapshot JSON overflow/truncation (written=%d cap=%u)",
             written,unsigned(kStatusJsonCapacity));
    return "{\"error\":\"status_snapshot_format_failed\"}";
  }
  std::string snapshot(body,static_cast<size_t>(written));
  heap_caps_free(body);
  // The source is UTC SNTP, never the browser clock or a guessed uptime epoch.
  // An unsynchronized board explicitly reports null, not a plausible fake date.
  if(!snapshot.empty() && snapshot.back()=='}'){
    snapshot.pop_back();
    snapshot+=",\"rx868_stream_mode\":";
    snapshot+=stream_868_build?"true":"false";
    snapshot+=",\"rx868_stream\":";
    if(stream_868_build){
      snapshot+="{\"capacity_bytes\":16384"+std::string(",\"listening\":")+(stream_rx.listening?"true":"false")
        +",\"bytes_read\":"+std::to_string(stream_rx.bytes_read)
        +",\"bytes_popped\":"+std::to_string(stream_rx.bytes_popped)
        +",\"dropped_bytes\":"+std::to_string(stream_rx.dropped_bytes)
        +",\"discarded_bytes\":"+std::to_string(stream_rx.discarded_bytes)
        +",\"chunks\":"+std::to_string(stream_rx.chunks)
        +",\"gaps\":"+std::to_string(stream_rx.gaps)
        +",\"overflows\":"+std::to_string(stream_rx.overflows)
        +",\"io_errors\":"+std::to_string(stream_rx.io_errors)
        +",\"unstable_status\":"+std::to_string(stream_rx.unstable_status)
        +",\"slow_status_pairs\":"+std::to_string(stream_rx.slow_status_pairs)
        +",\"queue_drops\":"+std::to_string(stream_rx.queue_drops)
        +",\"epoch\":"+std::to_string(stream_rx.epoch)
        +",\"pending_bytes\":"+std::to_string(stream_rx.pending_bytes)
        +",\"peak_bytes\":"+std::to_string(stream_rx.peak_bytes)
        +",\"max_poll_gap_us\":"+std::to_string(stream_rx.max_poll_gap_us)
        +",\"max_service_us\":"+std::to_string(stream_rx.max_service_us)
        +",\"worker_wakeups\":"+std::to_string(stream_rx.worker_wakeups)
        +",\"worker_coalesced_wakeups\":"+std::to_string(stream_rx.worker_coalesced_wakeups)
        +",\"fault\":"+std::to_string(unsigned(stream_rx.fault))+"}";
    }else snapshot+="null";
    // Activity samples are read by the existing RX worker, not by HTTP.
#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
    const auto& activity=sync_rx.activity;
    snapshot+=",\"rx868_activity\":";
    if(radio_ready && sync_bench_provider){
      snapshot+="{\"bursts\":"+std::to_string(activity.bursts)+
        ",\"partial_starts\":"+std::to_string(activity.partial_starts)+
        ",\"samples\":"+std::to_string(activity.samples)+
        ",\"carrier_samples\":"+std::to_string(activity.carrier_samples)+
        ",\"missed_samples\":"+std::to_string(activity.missed_samples)+
        ",\"gap_resets\":"+std::to_string(activity.gap_resets)+
        ",\"max_gap_us\":"+std::to_string(activity.max_gap_us)+
        ",\"last_sample_us\":"+std::to_string(activity.last_sample_us)+
        ",\"max_read_us\":"+std::to_string(activity.max_read_us)+
        ",\"sample_min_interval_us\":"+std::to_string(rflink::RxActivityTracker::kSampleIntervalUs)+
        ",\"valid_gap_count\":"+std::to_string(activity.valid_gap_count)+
        ",\"valid_gap_sum_us\":"+std::to_string(activity.valid_gap_sum_us)+
        ",\"read_time_us\":"+std::to_string(activity.read_time_us)+
        ",\"completed_periods\":"+std::to_string(activity.completed_periods)+
        ",\"raw_started\":"+std::to_string(sync_rx.carrier_raw.started)+
        ",\"raw_queued\":"+std::to_string(sync_rx.carrier_raw.queued)+
        ",\"raw_aborted\":"+std::to_string(sync_rx.carrier_raw.aborted)+
        ",\"raw_skipped\":"+std::to_string(sync_rx.carrier_raw.skipped)+
        ",\"raw_queue_dropped\":"+std::to_string(sync_rx.carrier_raw.queue_dropped)+
        ",\"rssi_dbm_x2\":"+(activity.valid?std::to_string(activity.rssi_dbm_x2):std::string("null"))+
        ",\"min_rssi_dbm_x2\":"+(activity.samples?std::to_string(activity.min_rssi_dbm_x2):std::string("null"))+
        ",\"max_rssi_dbm_x2\":"+(activity.samples?std::to_string(activity.max_rssi_dbm_x2):std::string("null"))+
        ",\"carrier\":"+(activity.valid?(activity.carrier?"true":"false"):"null")+
        ",\"active\":"+(activity.valid?(activity.active?"true":"false"):"null")+"}";
    }else snapshot+="null";
#else
    snapshot+=",\"rx868_activity\":null";
#endif
    const auto now=rflink::time_now_epoch_ms();
    const auto started=rflink::time_boot_started_epoch_ms(rflink::time_boot_id());
    snapshot+=",\"boot_id\":"+std::to_string(rflink::time_boot_id());
    snapshot+=",\"clock_synced\":";
    snapshot+=rflink::time_synchronized()?"true":"false";
    snapshot+=",\"clock_source\":\"sntp_utc\"";
    snapshot+=",\"now_utc_ms\":"+(now?std::to_string(now):"null");
    snapshot+=",\"boot_started_utc_ms\":"+(started?std::to_string(started):"null");
    // RMT buffers are NOT protocol frames. Keep the original fields for
    // Builder compatibility and add explicit, unambiguous stage counters.
    // Include ISR rearm observations without changing radio registers or FIFO RX.
    const auto append_rmt_stages=[&snapshot](const char* channel,
                                            const rflink::PulseStats& stats){
      const std::string prefix=std::string(",\"rx")+channel;
      const uint32_t short_only=stats.short_frames>=stats.full_frames
        ?stats.short_frames-stats.full_frames:0;
      snapshot+=prefix+"_rmt_non_saturated\":"+std::to_string(
        stats.captures>=stats.full_frames?stats.captures-stats.full_frames:0);
      snapshot+=prefix+"_rmt_saturated\":"+std::to_string(stats.full_frames);
      snapshot+=prefix+"_raw_short_only\":"+std::to_string(short_only);
      snapshot+=prefix+"_last_raw_pulses\":"+std::to_string(stats.last_raw_pulses);
      snapshot+=prefix+"_last_filtered_pulses\":"+std::to_string(stats.last_filtered_pulses);
      snapshot+=prefix+"_rmt_callback_count\":"+std::to_string(stats.rmt_callback_count);
      snapshot+=prefix+"_rx_epoch\":"+std::to_string(stats.rx_epoch);
      // A/B baseline restores the previous three fixed receive slots.
      // Do not report retired dynamic-arena counters as zero measurements.
      snapshot+=prefix+"_rmt_buffer_mode\":\"fixed_slots_ab_baseline\"";
      snapshot+=prefix+"_rmt_buffer_capacity_bytes\":6144";
      snapshot+=prefix+"_rmt_capture_slots\":3";
      snapshot+=prefix+"_rmt_rearm_success_count\":"+std::to_string(stats.rmt_rearm_success_count);
      snapshot+=prefix+"_rmt_rearm_failure_count\":"+std::to_string(stats.rmt_rearm_failure_count);
      snapshot+=prefix+"_rmt_last_callback_us\":"+std::to_string(stats.rmt_last_callback_us);
      snapshot+=prefix+"_rmt_rearm_last_us\":"+std::to_string(stats.rmt_rearm_last_us);
      snapshot+=prefix+"_rmt_rearm_max_us\":"+std::to_string(stats.rmt_rearm_max_us);
      snapshot+=prefix+"_rmt_rearm_total_us\":"+std::to_string(stats.rmt_rearm_total_us);
    };
    append_rmt_stages("43342",a);
    append_rmt_stages("43392",b);
    // Strict built-in weather RX counts only. No RF address, temperature,
    // signal bits or device metadata in the unauthenticated status endpoint.
    snapshot+=",\"weather433_rx\":{\"acurite609txc\":"+
      std::to_string(dc.acurite_609txc_messages)+
      ",\"fineoffset_wh2\":"+
      std::to_string(dc.fineoffset_wh2_messages)+"}";
    snapshot+=",\"decoder_input\":{\"captures\":"+std::to_string(dc.capture_inputs)+
      ",\"stream_windows\":"+std::to_string(dc.stream_inputs)+
      ",\"unsupported_inputs\":"+std::to_string(dc.unsupported_inputs)+"}";
    const auto sample_now=static_cast<uint64_t>(esp_timer_get_time());
    snapshot+=",\"rx_rssi\":["+
      rssi_status_json(0,radio_ready && ook_stats_a,a.listening,a.rx_epoch,
        radio_ready && ook_stats_a?ook_stats_a->rssi_status():rflink::RssiStatus{},sample_now)+","+
      rssi_status_json(1,radio_ready && ook_stats_b,b.listening,b.rx_epoch,
        radio_ready && ook_stats_b?ook_stats_b->rssi_status():rflink::RssiStatus{},sample_now)+","+
      rssi_status_json(2,radio_ready && fifo_stream_provider,stream_rx.listening,stream_rx.epoch,
        radio_ready && fifo_stream_provider?fifo_stream_provider->rssi_status():rflink::RssiStatus{},sample_now)+"]";
    snapshot+=",\"rx_capture_export_v2\":true";
    snapshot+=",\"rx_migration\":";
    snapshot+=radio_ready && migration_provider
      ?rflink::universal::migration_snapshot_json(migration_provider->snapshot()):"null";
    if(include_decoder_catalog){
      const rflink::CatalogReceivers receivers{radio_ready && decoder_stats_provider,
        !stream_868_build && !sync_868_build,{{a.listening,b.listening,current_868_listening}},
        {{rflink::rf_profile(rflink::RfProfileId::ook_43342_pulses).frequency_hz,
          rflink::rf_profile(rflink::RfProfileId::ook_43392_pulses).frequency_hz,
          rflink::rf_profile(stream_868_build?rflink::RfProfileId::stream_868_rx:
            sync_868_build?rflink::RfProfileId::sync_868_bench:rflink::RfProfileId::itho_868_packet).frequency_hz}}};
      snapshot+=",\"decoder_catalog\":"+rflink::decoder_catalog_json(receivers,
        radio_ready?decoder_library_provider:nullptr,dc.user_library_storage_state,
        radio_ready && decoder_library_installed);
    }
    snapshot+='}';
  }
  return snapshot;
}
static std::string status_snapshot_json(){
  return status_snapshot_json(false);
}
static esp_err_t status_get(httpd_req_t* req){
  char query[80]{},value[8]{};
  const bool catalog=httpd_req_get_url_query_str(req,query,sizeof(query))==ESP_OK &&
    httpd_query_key_value(query,"decoder_catalog",value,sizeof(value))==ESP_OK &&
    strcmp(value,"1")==0;
  const auto body=catalog?status_snapshot_json(true):status_snapshot_json();
  return reply(req,"application/json",body.c_str());
}
static const char* event_kind_name(rflink::EventKind kind){
  switch(kind){
    case rflink::EventKind::raw_pulses:return "raw_pulses";
    case rflink::EventKind::unknown_packet:return "unknown_packet";
    case rflink::EventKind::itho:return "itho";
    case rflink::EventKind::ramses:return "ramses";
    case rflink::EventKind::acurite_609txc:return "acurite_609txc";
    case rflink::EventKind::fineoffset_wh2:return "fineoffset_wh2";
    case rflink::EventKind::byron_sx_candidate:return "byron_sx_candidate";
    case rflink::EventKind::doorbell32_candidate:return "doorbell32_candidate";
    case rflink::EventKind::user_match:return "user_rx_match";
    case rflink::EventKind::user_ambiguous:return "user_rx_ambiguous";
  }
  return "unknown";
}
static esp_err_t console_get(httpd_req_t* req) {
  // Read-only sanitized application log, available without the OTA/write key.
  // Raw USB/ROM text and core dump bytes are never exposed by this route.
  char query[80]={},value[32]={};
  uint64_t after=0;
  if(httpd_req_get_url_query_str(req,query,sizeof(query))==ESP_OK &&
     httpd_query_key_value(query,"since",value,sizeof(value))==ESP_OK) {
    if(value[0] && strspn(value,"0123456789")==strlen(value))
      after=strtoull(value,nullptr,10);
  }
  // Snapshot atomically, release spinlock before JSON serialization and HTTP.
  uint64_t end=0,begin=0;
  portENTER_CRITICAL(&console_lock);
  end=console_written;
  const uint64_t oldest=end>CONSOLE_CAPACITY?end-CONSOLE_CAPACITY:0;
  begin=after>end?oldest:std::max(after,oldest);
  if(end-begin>CONSOLE_PAGE)begin=end-CONSOLE_PAGE;
  portEXIT_CRITICAL(&console_lock);
  const bool truncated=after<=end && begin>after;
  const size_t size=static_cast<size_t>(end-begin);
  std::string fragment(size,'\0');
  portENTER_CRITICAL(&console_lock);
  const uint64_t stable_end=console_written;
  // HTTP may race a busy logger. If the requested bytes wrapped during
  // allocation, abandon this page rather than returning corrupted text.
  const bool valid=stable_end-begin<=CONSOLE_CAPACITY;
  if(valid) {
    for(size_t i=0;i<size;i++)
      fragment[i]=console_ring[(begin+i)%CONSOLE_CAPACITY];
  }
  portEXIT_CRITICAL(&console_lock);
  if(!valid)return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Console rolling buffer changed; retry");
  cJSON* json=cJSON_CreateObject();
  if(!json)return ESP_ERR_NO_MEM;
  cJSON_AddStringToObject(json,"text",fragment.c_str());
  cJSON_AddNumberToObject(json,"cursor",static_cast<double>(begin+size));
  cJSON_AddNumberToObject(json,"boot_id",console_boot_id);
  cJSON_AddBoolToObject(json,"truncated",truncated);
  cJSON_AddNumberToObject(json,"capacity",CONSOLE_CAPACITY);
  char* output=cJSON_PrintUnformatted(json);
  cJSON_Delete(json);
  if(!output)return ESP_ERR_NO_MEM;
  const auto err=reply(req,"application/json",output);
  cJSON_free(output);
  return err;
}
static esp_err_t crashes_get(httpd_req_t* req){
  // Only reset causes and a sanitized PC/task summary are exposed here.
  // Raw core dumps can contain Wi-Fi keys and task stack secrets and must
  // never be downloadable from an unauthenticated local HTTP route.
  const std::string json=rflink::crash_report_json();
  return reply(req,"application/json",json.c_str());
}
static const char* log_code_name(uint16_t code){
  switch(static_cast<rflink::LogCode>(code)){
    case rflink::LogCode::raw_pulses: return "Raw pulses";
    case rflink::LogCode::unknown_packet: return "Unknown packet";
    case rflink::LogCode::itho: return "Itho";
    case rflink::LogCode::ramses: return "RAMSES-II";
    case rflink::LogCode::acurite_609txc: return "Acurite 609TXC (RX CRC/checksum)";
    case rflink::LogCode::fineoffset_wh2: return "Fine Offset WH2 (RX CRC)";
    case rflink::LogCode::byron_sx_candidate: return "Byron SX (doorbell candidate)";
    case rflink::LogCode::doorbell32_candidate: return "Doorbell32 (doorbell candidate)";
    case rflink::LogCode::user_rx_match: return "User decoder RX match";
    case rflink::LogCode::user_rx_ambiguous: return "Ambiguous user RX match";
    case rflink::LogCode::boot: return "RFLink started";
    case rflink::LogCode::radio_missing: return "Radio not responding";
    case rflink::LogCode::rx_recovered: return "Receiver restored";
    case rflink::LogCode::rx_restart_failure: return "Receiver restore failed";
    case rflink::LogCode::wifi_connected: return "Wi-Fi connected";
    case rflink::LogCode::wifi_disconnected: return "Wi-Fi disconnected";
    case rflink::LogCode::setup_started: return "Setup started";
    case rflink::LogCode::settings_saved: return "Log settings saved";
    case rflink::LogCode::settings_rejected: return "Log settings rejected";
    case rflink::LogCode::ota_attempt: return "OTA requested";
    case rflink::LogCode::ota_rejected: return "OTA rejected";
    case rflink::LogCode::tx_rejected: return "TX rejected before driver";
    case rflink::LogCode::tx_started: return "TX operation started";
    case rflink::LogCode::tx_driver_complete: return "TX driver accepted (RF unverified)";
    case rflink::LogCode::tx_failed: return "TX driver failed";
    case rflink::LogCode::tx_restore_failed: return "TX/RX restoration failed";
    case rflink::LogCode::rx_capture_summary: return "433 RX capture summary";
    case rflink::LogCode::radio_probe: return "CC1101 identity probe (count=part/version)";
    case rflink::LogCode::radio_health_lost: return "CC1101 stopped responding";
    case rflink::LogCode::web_page_open: return "Web page opened";
    case rflink::LogCode::web_ui_action: return "Web user action";
    case rflink::LogCode::web_api_failed: return "API request failed";
    case rflink::LogCode::web_api_success: return "API write completed";
    case rflink::LogCode::web_client_error: return "Browser API error";
    case rflink::LogCode::rx_started: return "Receiver listening";
    case rflink::LogCode::rx_stopped: return "Receiver stopped";
    case rflink::LogCode::rx_driver_error: return "Receiver driver error";
    case rflink::LogCode::rmt_raw_capture: return "433 raw RMT capture (pre-filter)";
    case rflink::LogCode::rx868_fifo_overflow: return "868 RX FIFO overflow (recovery result)";
    case rflink::LogCode::rx868_idle_rearmed: return "868 RX unexpectedly IDLE (rearm result)";
    case rflink::LogCode::rx868_spi_status_error: return "868 RX SPI status read failed";
    case rflink::LogCode::rx868_fifo_read_error: return "868 RX FIFO read failed (rearm result)";
    case rflink::LogCode::rx868_sync_activity: return "868 sync DATA+CLOCK activity (not a packet)";
    case rflink::LogCode::rx868_sync_itho_candidate: return "868 Itho structural candidate (unverified)";
    case rflink::LogCode::rx868_sync_ramses_valid: return "868 RAMSES-II checksum-valid candidate";
    case rflink::LogCode::rx868_sync_queue_loss: return "868 decoder queue dropped bit blocks";
    case rflink::LogCode::rx868_sync_raw_candidate: return "868 RAW preamble candidate (unverified)";
    case rflink::LogCode::rx868_fifo_stream_raw: return "868 streaming FIFO RAW window (unverified)";
    case rflink::LogCode::rx_universal_capture_fallback: return "Universal RX capture migration warning";
    case rflink::LogCode::rx868_carrier_raw: return "868 RAW carrier window (unverified)";
    case rflink::LogCode::rx868_carrier_period: return "868 sampled carrier activity (unclassified)";
  }
  return "Other event";
}
static rflink::LogQuery log_query(httpd_req_t* req){
  rflink::LogQuery q{};
  char query[160]={};
  if(httpd_req_get_url_query_str(req,query,sizeof(query))!=ESP_OK)return q;
  char value[24]={};
  if(httpd_query_key_value(query,"stream",value,sizeof(value))==ESP_OK){
    if(strcmp(value,"signal")==0)q.stream=0;
    else if(strcmp(value,"noise")==0){q.stream=1;q.include_noise=true;}
    else if(strcmp(value,"system")==0)q.stream=2;
    else if(strcmp(value,"web")==0)q.stream=3;
  }
  if(httpd_query_key_value(query,"radio",value,sizeof(value))==ESP_OK){
    if(strcmp(value,"0")==0)q.radio=0;
    else if(strcmp(value,"1")==0)q.radio=1;
    else if(strcmp(value,"2")==0)q.radio=2;
  }
  if(httpd_query_key_value(query,"noise",value,sizeof(value))==ESP_OK){
    q.include_noise=strcmp(value,"1")==0;
  }
  if(httpd_query_key_value(query,"view",value,sizeof(value))==ESP_OK)
    q.radio_activity=strcmp(value,"radio")==0;
  return q;
}
static bool log_u64_param(httpd_req_t* req,const char* key,uint64_t* out){
  if(!out)return false;
  char query[200]{},raw[24]{};
  if(httpd_req_get_url_query_str(req,query,sizeof(query))!=ESP_OK ||
     httpd_query_key_value(query,key,raw,sizeof(raw))!=ESP_OK)return false;
  if(!raw[0])return false;
  uint64_t v=0;
  for(size_t i=0;raw[i];++i) {
    if(raw[i]<'0'||raw[i]>'9')return false;
    const uint64_t digit=uint64_t(raw[i]-'0');
    if(v>(UINT64_MAX-digit)/10)return false;
    v=v*10+digit;
  }
  *out=v;return true;
}
// Read-only and volatile. The compact Radio log links to full raw samples
// using the decoder event sequence, not the global LogStore sequence.
// Data can contain RF IDs/rolling counters; use only on a trusted LAN and
// never persist samples to flash. Full diagnostics CSV includes retained RF details.
// Same observation schema for the per-capture API and the full CSV.
// This is computed on a copied snapshot, outside the receive worker.
static std::string signal_observation_json(const rflink::DetailSnapshot& detail,
                                          const rflink::RfDetailMeta& meta,
                                          bool clocked){
  const auto* data=detail.bytes.data()+sizeof(meta);
  if(detail.format==rflink::DetailFormat::pulses && meta.count && meta.count<=1024){
    const auto o=rflink::observe_pulses(data,meta.count);
    return std::string("{\"schema\":\"rflink-signal-observation-v1\",\"kind\":\"pulse_timing\",\"pattern\":\"")+o.pattern()+
      "\",\"total_us\":"+std::to_string(o.total_us)+
      ",\"min_us\":"+std::to_string(o.min_us)+
      ",\"max_us\":"+std::to_string(o.max_us)+
      ",\"high\":"+std::to_string(o.high)+
      ",\"low\":"+std::to_string(o.low)+
      ",\"zero\":"+std::to_string(o.zero)+
      ",\"short_durations\":"+std::to_string(o.short_durations)+
      ",\"level_changes\":"+std::to_string(o.level_changes)+
      ",\"timing_samples\":"+std::to_string(o.timing_samples)+
      ",\"outside_bins\":"+std::to_string(o.outside_bins)+
      ",\"top_two_support\":"+std::to_string(o.top_two_support)+
      ",\"high_modes\":"+std::to_string(o.high_modes)+
      ",\"low_modes\":"+std::to_string(o.low_modes)+"}";
  }
  if(clocked && detail.format==rflink::DetailFormat::packet && meta.count==63){
    const auto o=rflink::observe_clocked_bits(data,meta.count);
    return std::string("{\"schema\":\"rflink-signal-observation-v1\",\"kind\":\"clocked_bits\",\"pattern\":\"")+o.pattern()+
      "\",\"bits\":"+std::to_string(o.bits)+
      ",\"ones\":"+std::to_string(o.ones)+
      ",\"transitions\":"+std::to_string(o.transitions)+
      ",\"alternating_prefix\":"+std::to_string(o.alternating_prefix)+
      ",\"longest_run\":"+std::to_string(o.longest_run)+
      ",\"tail_bits\":"+std::to_string(o.tail_bits)+
      ",\"tail_ones\":"+std::to_string(o.tail_ones)+
      ",\"tail_transitions\":"+std::to_string(o.tail_transitions)+
      ",\"tail_longest_run\":"+std::to_string(o.tail_longest_run)+"}";
  }
  return {}; // FIFO bytes and text are not clocked-waveform observations.
}

// Preserve old payload-only details and allow typed provenance trailers.
static bool valid_rf_detail_size(const rflink::DetailSnapshot& detail,
                                const rflink::RfDetailMeta& meta,bool clocked){
  const bool pulses=detail.format==rflink::DetailFormat::pulses;
  const size_t expected=sizeof(meta)+size_t(meta.count)*(pulses?4u:1u);
  if(detail.format==rflink::DetailFormat::fifo_stream)
    return clocked && meta.count>0 && meta.count<=384 &&
      detail.size==expected+sizeof(rflink::FifoRawMeta);
  if(pulses)return !clocked && meta.count>0 && meta.count<=1024 &&
      (detail.size==expected || detail.size==expected+sizeof(rflink::RmtRawMeta));
  const bool carrier=detail.format==rflink::DetailFormat::carrier_bits;
  if(carrier && (!clocked || !meta.count || meta.count>384))return false;
  if(clocked && !carrier && (pulses || meta.count!=63))return false;
  return detail.size==expected ||
    (clocked && detail.size==expected+sizeof(rflink::CaptureCarrierContext));
}
static std::string carrier_context_json(const rflink::DetailSnapshot& detail,
                                        const rflink::RfDetailMeta& meta){
  const size_t offset=sizeof(meta)+meta.count;
  if(!((meta.count==63 && detail.format==rflink::DetailFormat::packet) ||
       (meta.count>0 && meta.count<=384 && detail.format==rflink::DetailFormat::carrier_bits)) ||
     detail.size!=offset+sizeof(rflink::CaptureCarrierContext))
    return "{\"state\":\"not_recorded\"}";
  rflink::CaptureCarrierContext c{};
  std::memcpy(&c,detail.bytes.data()+offset,sizeof(c));
  const char* state="invalid_timing";
  switch(c.state){
    case rflink::CarrierContextState::history_unavailable:state="history_unavailable";break;
    case rflink::CarrierContextState::no_matching_samples:state="no_matching_samples";break;
    case rflink::CarrierContextState::sampled:state="sampled";break;
    default:break;
  }
  const bool timed=c.state!=rflink::CarrierContextState::invalid_timing;
  return std::string("{\"schema\":\"rflink-carrier-context-v1\",\"state\":\"")+state+
    "\",\"time_basis\":\"interpolated_block_endpoints\",\"epoch\":"+std::to_string(c.epoch)+
    ",\"estimated_start_us\":"+(timed?std::to_string(c.estimated_start_us):std::string("null"))+
    ",\"estimated_end_us\":"+(timed?std::to_string(c.estimated_end_us):std::string("null"))+
    ",\"samples\":"+std::to_string(c.samples)+
    ",\"carrier_samples\":"+std::to_string(c.carrier_samples)+
    ",\"missed_samples\":"+std::to_string(c.missed_samples)+
    ",\"history_starts_late\":"+(c.history_starts_late?"true":"false")+
    ",\"first_sample_us\":"+(c.samples?std::to_string(c.first_sample_us):std::string("null"))+
    ",\"last_sample_us\":"+(c.samples?std::to_string(c.last_sample_us):std::string("null"))+
    ",\"min_rssi_dbm_x2\":"+(c.samples?std::to_string(c.min_rssi_x2):std::string("null"))+
    ",\"max_rssi_dbm_x2\":"+(c.samples?std::to_string(c.max_rssi_x2):std::string("null"))+
    ",\"first_burst\":"+(c.carrier_samples?std::to_string(c.first_burst):std::string("null"))+
    ",\"last_burst\":"+(c.carrier_samples?std::to_string(c.last_burst):std::string("null"))+"}";
}

// Callback time is a completion observation, not a measured on-air boundary.
static std::string retained_rssi_json(const rflink::RssiEvidence& e){
  rflink::universal::RxQuality quality;
  rflink::universal::project_rssi(quality,e);
  std::string out;
  const auto append=[](void* context,rflink::universal::Text part)->bool{
    static_cast<std::string*>(context)->append(part.data(),part.size());return true;
  };
  if(!rflink::universal::serialize_quality_json(quality,append,&out))return {};
  return ",\"rx_quality\":"+out;
}
static std::string rmt_capture_meta_json(const rflink::DetailSnapshot& d,const rflink::RfDetailMeta& meta){
  const size_t offset=sizeof(meta)+size_t(meta.count)*sizeof(int32_t);
  if(d.format!=rflink::DetailFormat::pulses || d.size!=offset+sizeof(rflink::RmtRawMeta))
    return {};
  rflink::RmtRawMeta m{};
  std::memcpy(&m,d.bytes.data()+offset,sizeof(m));
  return std::string("\"rx_epoch\":")+std::to_string(m.epoch)+
    ",\"observed_at_us\":"+std::to_string(m.completion_us)+
    ",\"callback_sequence\":"+std::to_string(m.callback_sequence)+
    ",\"time_basis\":\"rmt_completion_callback\",\"configured_frequency_hz\":"+std::to_string(meta.frequency_hz)+retained_rssi_json(m.rssi);
}
// Use the same retained-event ID as the live capture stage. Legacy decoder
// sequence IDs belong to a different namespace and must not enter this path.
static std::string retained_identity_json(uint8_t radio,uint64_t sequence){
  const auto boot=rflink::time_boot_id();
  char id[64];
  if(!rflink::universal::retained_identity(id,sizeof(id),boot,radio,sequence))return {};
  return std::string("\"capture_id\":\"")+id+"\",\"boot_id\":"+std::to_string(boot)+
    ",\"capture_sequence\":"+std::to_string(sequence)+
    ",\"event_sequence\":"+std::to_string(sequence);
}
static std::string fifo_stream_meta_json(const rflink::DetailSnapshot& d,const rflink::RfDetailMeta& meta){
  rflink::FifoRawMeta m{};
  std::memcpy(&m,d.bytes.data()+sizeof(meta)+meta.count,sizeof(m));
  return std::string("\"stream_epoch\":")+std::to_string(m.epoch)+
    ",\"stream_offset\":"+std::to_string(m.offset)+
    ",\"trigger_offset\":"+std::to_string(m.trigger_offset)+
    ",\"incomplete\":"+(m.incomplete?"true":"false")+
    ",\"time_basis\":\"consumer_uptime\",\"rx_epoch\":"+std::to_string(m.epoch)+
    ",\"callback_sequence\":null,\"observed_at_us\":"+(m.configured_frequency_hz?std::to_string(m.observed_us):std::string("null"))+
    ",\"configured_frequency_hz\":"+(m.configured_frequency_hz?std::to_string(m.configured_frequency_hz):std::string("null"))+retained_rssi_json(m.rssi);
}
// Export-only PSRAM workspace. No retained JSON or duplicate RX buffer.
struct CaptureWorkspaceDeleter {
  void operator()(rflink::universal::RetainedExportWorkspace* p)const{
    if(p){p->~RetainedExportWorkspace();heap_caps_free(p);}
  }
};
using CaptureWorkspacePtr=std::unique_ptr<rflink::universal::RetainedExportWorkspace,CaptureWorkspaceDeleter>;
static CaptureWorkspacePtr make_capture_workspace(){
  using W=rflink::universal::RetainedExportWorkspace;
  void* memory=heap_caps_calloc(1,sizeof(W),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  return CaptureWorkspacePtr(memory?new(memory) W():nullptr);
}
// Coalesce small serializer fragments into HTTP chunks. CSV quoting is applied
// on the fly, so neither the complete JSON nor an escaped duplicate is held.
class CaptureChunkWriter {
  httpd_req_t* req_;
  char buffer_[1024]{};
  size_t used_=0;
 public:
  bool csv_quotes=false;
  explicit CaptureChunkWriter(httpd_req_t* req):req_(req){}
  bool flush(){
    if(!used_)return true;
    if(httpd_resp_send_chunk(req_,buffer_,used_)!=ESP_OK)return false;
    used_=0;return true;
  }
  bool one(char c){
    if(used_==sizeof(buffer_) && !flush())return false;
    buffer_[used_++]=c;return true;
  }
  bool append(rflink::universal::Text s){
    for(char c:s){
      if(csv_quotes && c=='"' && !one('"'))return false;
      if(!one(c))return false;
    }
    return true;
  }
  static bool callback(void* ctx,rflink::universal::Text s){
    return static_cast<CaptureChunkWriter*>(ctx)->append(s);
  }
};
static esp_err_t universal_raw_capture_get(httpd_req_t* req,uint8_t radio,uint64_t sequence){
  rflink::LogQuery q{};q.radio=radio;q.include_noise=true;
  rflink::LogRecord event{};
  if(!log_provider || log_provider->page_after(&event,1,sequence-1,sequence,q)!=1 ||
     event.sequence!=sequence || !rflink::universal::is_retained_capture_event(event))
    return send_api_error(req,HTTPD_404_NOT_FOUND,"Retained capture event unavailable");
  auto workspace=make_capture_workspace();
  if(!workspace)return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"No PSRAM for universal capture export");
  if(!workspace->project(rflink::time_boot_id(),event,detail_provider,
                          rflink::time_event_epoch_ms(event.uptime_ms)))
    return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Universal capture identity unavailable");
  httpd_resp_set_type(req,"application/json");
  httpd_resp_set_hdr(req,"Cache-Control","no-store");
  CaptureChunkWriter writer(req);
  if(!workspace->write(&CaptureChunkWriter::callback,&writer) || !writer.flush())return ESP_FAIL;
  return httpd_resp_send_chunk(req,nullptr,0);
}
// Explicit, read-only derivation from the existing retained evidence.
// Same privacy boundary as the existing per-event RAW export.
static esp_err_t learning_sample_get(httpd_req_t* req,uint8_t radio,uint64_t sequence){
  uint64_t boot=0;
  if(!log_u64_param(req,"boot",&boot) || boot!=rflink::time_boot_id())
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Capture belongs to another boot; refresh Logs");
  rflink::LogQuery q{};q.radio=radio;q.stream=0;
  rflink::LogRecord event{};
  if(!log_provider || log_provider->page_after(&event,1,sequence-1,sequence,q)!=1 ||
     event.sequence!=sequence || !rflink::learning_event_eligible(event))
    return send_api_error(req,HTTPD_404_NOT_FOUND,"No compatible retained decoder input");
  if(!detail_provider || !detail_provider->ready())
    return send_api_error(req,HTTPD_404_NOT_FOUND,"RF detail unavailable");
  auto* detail=static_cast<rflink::DetailSnapshot*>(heap_caps_calloc(
    1,sizeof(rflink::DetailSnapshot),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!detail)return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"No PSRAM for sample");
  const auto key=radio<2?(uint64_t(3)<<62)|sequence:
                         (uint64_t(1)<<63)|event.correlation_id;
  const bool found=radio<2?detail_provider->copy(radio,radio,key,detail):
    (detail_provider->copy(radio,radio,key,detail) ||
     detail_provider->copy(static_cast<uint8_t>(rflink::DetailStore::kUnknown868DetailBucket),radio,key,detail) ||
     detail_provider->copy(3,radio,key,detail));
  std::vector<int32_t> values;
  const bool valid=found && rflink::learning_sample_values(event,*detail,values);
  heap_caps_free(detail);
  if(!valid)return send_api_error(req,HTTPD_404_NOT_FOUND,"Sample overwritten or decoder input cannot be reconstructed");
  std::string result="{\"available\":true,\"boot_id\":"+std::to_string(boot)+
    ",\"sequence\":"+std::to_string(sequence)+",\"radio\":"+std::to_string(radio)+
    ",\"uptime_ms\":"+std::to_string(event.uptime_ms)+
    ",\"kind\":\""+(radio<2?std::string("raw"):std::string("packet"))+
    "\",\"values\":[";
  for(size_t i=0;i<values.size();++i){if(i)result+=',';result+=std::to_string(values[i]);}
  result+="]}";
  return reply(req,"application/json",result.c_str());
}
static esp_err_t raw_capture_get(httpd_req_t* req) {
  uint64_t radio=UINT64_MAX,sequence=0;
  if(!log_u64_param(req,"radio",&radio) ||
     !log_u64_param(req,"seq",&sequence) ||
     radio>=3 || sequence==0 || sequence>UINT32_MAX)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Expected radio 0..2 and valid RX event seq");
  uint64_t learning=0;
  if(log_u64_param(req,"learn",&learning) && learning==1)
    return learning_sample_get(req,static_cast<uint8_t>(radio),sequence);
  uint64_t schema=0;
  if(log_u64_param(req,"rx_schema",&schema) && schema==2)
    return universal_raw_capture_get(req,static_cast<uint8_t>(radio),sequence);
  uint64_t pre_filter=0,sync=0;
  const bool requested_sync=log_u64_param(req,"sync",&sync) && sync==1;
  if(requested_sync && radio!=2)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"RAW sync capture requires radio 2");
  const bool requested_pre_filter=log_u64_param(req,"pre",&pre_filter) && pre_filter==1;
  if(detail_provider && detail_provider->ready()){
    // Extended RF history replaces the old eight-per-radio snapshot ring.
    // Exactly one private arena owns this event; never scan across radios.
    auto* detail=static_cast<rflink::DetailSnapshot*>(
      heap_caps_calloc(1,sizeof(rflink::DetailSnapshot),
                       MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!detail)return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,
                                     "No PSRAM for detail snapshot");
    const uint64_t key=(uint64_t(1)<<63)|
                       ((requested_pre_filter||requested_sync)?(uint64_t(1)<<62):0)|sequence;
    const bool found=requested_sync
      ? detail_provider->copy(static_cast<uint8_t>(rflink::DetailStore::kUnknown868DetailBucket),2,key,detail)
      : requested_pre_filter
      ? (detail_provider->copy(static_cast<uint8_t>(radio),
                               static_cast<uint8_t>(radio),key,detail) ||
         detail_provider->copy(3,static_cast<uint8_t>(radio),key,detail))
      : ((radio==2 && detail_provider->copy(
            static_cast<uint8_t>(rflink::DetailStore::kUnknown868DetailBucket),
            static_cast<uint8_t>(radio),key,detail)) ||
         detail_provider->copy(3,static_cast<uint8_t>(radio),key,detail) ||
         detail_provider->copy(static_cast<uint8_t>(radio),
                               static_cast<uint8_t>(radio),key,detail));
    if(!found){
      heap_caps_free(detail);
      return reply(req,"application/json",
                   "{\"available\":false,\"reason\":\"detail_overwritten_or_unavailable\"}");
    }
    rflink::RfDetailMeta meta{};
    if(detail->size<sizeof(meta) ||
       (detail->format!=rflink::DetailFormat::pulses &&
        detail->format!=rflink::DetailFormat::packet &&
        detail->format!=rflink::DetailFormat::carrier_bits &&
        detail->format!=rflink::DetailFormat::fifo_stream)){
      heap_caps_free(detail);
      return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Invalid RF detail");
    }
    std::memcpy(&meta,detail->bytes.data(),sizeof(meta));
    if(!valid_rf_detail_size(*detail,meta,requested_sync)){
      heap_caps_free(detail);
      return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"RF detail size mismatch");
    }
    std::string result;
    result.reserve(detail->format==rflink::DetailFormat::pulses?13000:512);
    char head[256];
    snprintf(head,sizeof(head),
      "{\"available\":true,\"radio\":%u,\"seq\":%lu,\"uptime_ms\":%lu,"
      "\"frequency_hz\":%lu,\"count\":%u,\"hash\":%lu,\"format\":\"%s\",",
      unsigned(radio),static_cast<unsigned long>(sequence),
      static_cast<unsigned long>(meta.uptime_ms),
      static_cast<unsigned long>(meta.frequency_hz),unsigned(meta.count),
      static_cast<unsigned long>(meta.hash),
      requested_sync?(detail->format==rflink::DetailFormat::fifo_stream?"fifo_stream_hex":detail->format==rflink::DetailFormat::carrier_bits?"carrier_bits_hex":"clocked_bits_hex"):
      detail->format==rflink::DetailFormat::pulses?"signed_pulses_us":"fifo_bytes_hex");
    result=head;
    const auto observation=signal_observation_json(*detail,meta,requested_sync);
    if(!observation.empty())result+="\"observation\":"+observation+",";
    if(detail->format==rflink::DetailFormat::fifo_stream){
      const auto identity=retained_identity_json(static_cast<uint8_t>(radio),sequence);
      if(!identity.empty())result+=identity+",";
      result+="\"capture_phase\":\"fifo868_stream_window\",";
      result+=fifo_stream_meta_json(*detail,meta)+",";
    }else if(requested_sync){
      result+="\"bit_count\":"+std::to_string(meta.count*8u)+",";
      result+="\"carrier_context\":"+carrier_context_json(*detail,meta)+",";
    }
    if(detail->format==rflink::DetailFormat::pulses){
      const auto provenance=rmt_capture_meta_json(*detail,meta);
      if(!provenance.empty()){
        const auto identity=requested_pre_filter?retained_identity_json(static_cast<uint8_t>(radio),sequence):std::string{};
        if(!identity.empty())result+=identity+",";
        result+="\"capture_phase\":\"pre_filter_rmt\","+provenance+",";
      }
      result+="\"pulses_us\":[";
      for(size_t i=0;i<meta.count;++i){
        int32_t value=0;
        std::memcpy(&value,detail->bytes.data()+sizeof(meta)+i*4,4);
        if(i)result+=",";
        result+=std::to_string(value);
      }
      result+="]}";
    }else{
      static constexpr char hex[]="0123456789ABCDEF";
      result+="\"hex\":\"";
      for(size_t i=0;i<meta.count;++i){
        if(i)result+=' ';
        const uint8_t b=detail->bytes[sizeof(meta)+i];
        result+=hex[b>>4];result+=hex[b&15];
      }
      result+="\"";
      if(meta.has_quality){
        result+=",\"rssi_dbm\":"+std::to_string(meta.rssi_dbm_x2/2.0);
        result+=",\"lqi\":"+std::to_string(unsigned(meta.lqi));
        result+=",\"frequency_offset_hz\":"+
                  std::to_string(meta.frequency_offset_hz);
      }
      result+="}";
    }
    heap_caps_free(detail);
    return reply(req,"application/json",result.c_str());
  }
  if(requested_pre_filter || requested_sync)
    return reply(req,"application/json",
                 "{\"available\":false,\"reason\":\"pre_filter_capture_unavailable\"}");
  if(!radio_providers_published.load(std::memory_order_acquire) || !decoder_stats_provider ||
     !decoder_stats_provider->raw_capture_enabled())
    return reply(req,"application/json","{\"available\":false,\"reason\":\"capture_unavailable\"}");
  // Do not create ~4KB of captured waveform data on the 8KB HTTP task stack.
  auto* frame=static_cast<rflink::RawCaptureEntry*>(
    heap_caps_calloc(1,sizeof(rflink::RawCaptureEntry),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!frame)return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"No memory for capture snapshot");
  const bool found=decoder_stats_provider->raw_capture(
    static_cast<uint8_t>(radio),static_cast<uint32_t>(sequence),frame);
  if(!found){
    heap_caps_free(frame);
    return reply(req,"application/json","{\"available\":false,\"reason\":\"overwritten_or_not_retained\"}");
  }
  std::string result;
  result.reserve(frame->kind==rflink::RawCaptureKind::pulses?8192:512);
  char meta[256];
  snprintf(meta,sizeof(meta),
    "{\"available\":true,\"radio\":%u,\"seq\":%lu,\"uptime_ms\":%lu,"
    "\"frequency_hz\":%lu,\"count\":%u,\"hash\":%lu,\"format\":\"%s\",",
    unsigned(frame->radio),static_cast<unsigned long>(frame->sequence),
    static_cast<unsigned long>(frame->uptime_ms),
    static_cast<unsigned long>(frame->frequency_hz),
    unsigned(frame->count),static_cast<unsigned long>(frame->hash),
    frame->kind==rflink::RawCaptureKind::pulses?"signed_pulses_us":"fifo_bytes_hex");
  result=meta;
  if(frame->kind==rflink::RawCaptureKind::pulses) {
    result+="\"pulses_us\":[";
    for(size_t i=0;i<frame->count;++i){
      if(i)result+=",";
      result+=std::to_string(frame->pulses_us[i]);
    }
    result+="]}";
  } else {
    static constexpr char hex[]="0123456789ABCDEF";
    result+="\"hex\":\"";
    for(size_t i=0;i<frame->count;++i){
      if(i)result+=' ';
      result+=hex[frame->packet[i]>>4];
      result+=hex[frame->packet[i]&0x0f];
    }
    result+="\"";
    // Only report registers actually read. LQI is an estimate, NOT CRC OK.
    if(frame->quality.has_quality){
      result+=",\"rssi_dbm\":"+std::to_string(frame->quality.rssi_dbm_x2/2.0);
      result+=",\"lqi\":"+std::to_string(unsigned(frame->quality.lqi));
      result+=",\"frequency_offset_hz\":"+
        std::to_string(frame->quality.frequency_offset_hz);
    }
    result+="}";
  }
  heap_caps_free(frame);
  return reply(req,"application/json",result.c_str());
}
// Extra diagnostics are available only by explicit expansion. Never add
// private RF contents, passwords or request bodies to the standard log CSV.
static esp_err_t log_detail_get(httpd_req_t* req){
  uint64_t bucket=UINT64_MAX,radio=UINT64_MAX,sequence=0;
  if(!log_u64_param(req,"bucket",&bucket) ||
     !log_u64_param(req,"radio",&radio) ||
     !log_u64_param(req,"seq",&sequence) ||
     bucket>=6 || sequence==0 ||
     (bucket<4 ? radio>=3 : radio!=255))
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Invalid detail address");
  if(!detail_provider || !detail_provider->ready())
    return reply(req,"text/plain; charset=utf-8","Detailed log storage unavailable.");
  auto* snapshot=static_cast<rflink::DetailSnapshot*>(
    heap_caps_calloc(1,sizeof(rflink::DetailSnapshot),
                     MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!snapshot)return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,
                                      "No PSRAM for detail snapshot");
  const bool found=detail_provider->copy(static_cast<uint8_t>(bucket),
                                         static_cast<uint8_t>(radio),
                                         sequence,snapshot);
  if(!found || snapshot->format!=rflink::DetailFormat::text){
    heap_caps_free(snapshot);
    return reply(req,"text/plain; charset=utf-8",
                 "No additional details retained for this event (or overwritten).");
  }
  std::string result(reinterpret_cast<const char*>(snapshot->bytes.data()),
                     snapshot->size);
  heap_caps_free(snapshot);
  return reply(req,"text/plain; charset=utf-8",result.c_str());
}
static esp_err_t logs_get(httpd_req_t* req){
  constexpr size_t kPageSize=64;
  // One extra row determines whether another older page exists.
  rflink::LogRecord records[kPageSize+1]{};
  const auto snapshot_now=log_provider?log_provider->latest_sequence():0;
  uint64_t before=0,snapshot=snapshot_now;
  (void)log_u64_param(req,"before",&before);
  uint64_t requested=0;
  if(log_u64_param(req,"snapshot",&requested) && requested)
    snapshot=std::min(requested,snapshot_now);
  const size_t found=log_provider?
    log_provider->page_before(records,kPageSize+1,before,snapshot,log_query(req)):0;
  const bool has_more=found>kPageSize;
  const size_t first=has_more?1:0;
  const size_t count=found-first;
  std::string json="{\"events\":[";
  json.reserve(18000);
  char row[768];
  for(size_t i=first;i<found;++i){
    const auto& e=records[i];
    const char* stream=e.stream==0?"signal":e.stream==1?"noise":e.stream==2?"system":"web";
    const auto utc=rflink::time_event_epoch_ms(e.uptime_ms);
    const std::string stamp=utc?std::to_string(utc):"null";
    snprintf(row,sizeof(row),
      "%s{\"sequence\":%llu,\"uptime_ms\":%lu,\"stream\":\"%s\",\"radio\":%u,"
      "\"kind\":\"%s\",\"code\":%u,\"severity\":%u,\"count\":%u,"
      "\"value\":%ld,\"correlation_id\":%lu,\"flags\":%u,"
      "\"profile\":%u,\"tx_transport\":%u,\"tx_stage\":%u,\"tx_repeats\":%u,"
      "\"rx_decoder_count\":%u,"
      "\"tx_rx_previous\":%s,\"tx_rx_restored\":%s,"
      "\"tx_driver_attempted\":%s,\"tx_driver_accepted\":%s,"
      "\"tx_hardware_restored\":%s,\"timestamp_utc_ms\":%s,\"boot_id\":%lu}",
      i>first?",":"",static_cast<unsigned long long>(e.sequence),
      static_cast<unsigned long>(e.uptime_ms),stream,unsigned(e.radio),
      log_code_name(e.code),unsigned(e.code),unsigned(e.severity),
      unsigned(e.count),static_cast<long>(e.value),
      static_cast<unsigned long>(e.correlation_id),unsigned(e.flags),
      unsigned(e.profile),unsigned(e.transport),unsigned(e.tx_stage),
      unsigned(e.repeats),unsigned(e.rx_decoder_count),(e.flags&1)?"true":"false",(e.flags&2)?"true":"false",
      (e.flags&4)?"true":"false",(e.flags&8)?"true":"false",
      (e.flags&16)?"true":"false",stamp.c_str(),
      static_cast<unsigned long>(rflink::time_boot_id()));
    json+=row;
  }
  char footer[160]{};
  snprintf(footer,sizeof(footer),
    "],\"snapshot\":%llu,\"cursor\":%llu,\"has_more\":%s,\"page_size\":%u}",
    static_cast<unsigned long long>(snapshot),
    static_cast<unsigned long long>(count?records[first].sequence:0),
    has_more?"true":"false",unsigned(kPageSize));
  json+=footer;
  return reply(req,"application/json",json.c_str());
}
// Complete RFC4180 export from the six existing LogStore rings, with their
// already-retained DetailStore samples and live diagnostic snapshots.
// RF ISR and decoder threads are not changed; every HTTP write is lock-free.
static std::string log_config_snapshot_json();
using CsvDiagnosticRow=std::array<std::string,26>;
// Column order 0-23 remains backward-compatible with existing CSV consumers.
static std::string iso_utc_ms(uint64_t epoch){
  if(!epoch)return "";
  const time_t seconds=static_cast<time_t>(epoch/1000ULL);
  struct tm utc{};
  if(!gmtime_r(&seconds,&utc))return "";
  char text[32]{};
  if(!std::strftime(text,sizeof(text),"%Y-%m-%dT%H:%M:%S",&utc))return "";
  char fraction[16]{};
  snprintf(fraction,sizeof(fraction),".%03uZ",
    static_cast<unsigned>(epoch%1000ULL));
  return std::string(text)+fraction;
}
static constexpr char kDiagnosticCsvHeader[]=
  "record_type,sequence,uptime_ms,stream,radio,kind,code,severity,count,"
  "value,correlation_id,flags,profile,tx_transport,tx_stage,"
  "driver_attempted,driver_accepted,hardware_restored,rx_restored,repeats,"
  "detail_state,detail_type,detail_json,snapshot_json,event_utc,boot_id\n";
static std::string csv_escape_field(const std::string& value){
  std::string escaped;
  escaped.reserve(value.size()+2);
  escaped.push_back('"');
  // CSV must not execute formulas if opened in a spreadsheet.
  if(!value.empty() && (value[0]=='=' || value[0]=='+' ||
      value[0]=='@' || (value[0]=='-' && (value.size()<2 ||
      !std::isdigit(static_cast<unsigned char>(value[1]))))))
    escaped.push_back('\'');
  for(char c:value){
    if(c=='"')escaped.push_back('"');
    escaped.push_back(c);
  }
  escaped.push_back('"');
  return escaped;
}
static esp_err_t emit_diagnostic_csv_row(httpd_req_t* req,
                                         const CsvDiagnosticRow& fields){
  std::string line;
  size_t estimate=0;
  for(const auto& f:fields)estimate+=f.size()+3;
  line.reserve(estimate+1);
  for(size_t i=0;i<fields.size();++i){
    if(i)line.push_back(',');
    line+=csv_escape_field(fields[i]);
  }
  line.push_back('\n');
  return httpd_resp_send_chunk(req,line.data(),line.size());
}
static esp_err_t emit_universal_csv_row(httpd_req_t* req,const CsvDiagnosticRow& fields,
    const rflink::universal::RetainedExportWorkspace& workspace){
  CaptureChunkWriter writer(req);
  for(size_t i=0;i<fields.size();++i){
    if(i && !writer.append(","))return ESP_FAIL;
    if(i!=22){
      const auto escaped=csv_escape_field(fields[i]);
      if(!writer.append(escaped))return ESP_FAIL;
    }else{
      if(!writer.append("\""))return ESP_FAIL;
      writer.csv_quotes=true;
      if(!workspace.write(&CaptureChunkWriter::callback,&writer))return ESP_FAIL;
      writer.csv_quotes=false;
      if(!writer.append("\""))return ESP_FAIL;
    }
  }
  return writer.append("\n") && writer.flush()?ESP_OK:ESP_FAIL;
}
static bool export_copy_detail(const rflink::LogRecord& e,
                               rflink::DetailSnapshot* snapshot,
                               std::string* state,std::string* format,
                               std::string* output){
  if(!snapshot || !state || !format || !output)return false;
  const bool sync=e.code==55 || e.code==57 || e.code==58;
  const bool unified=e.radio<2 && (e.flags&rflink::kUnified433Capture);
  const bool rx=(e.code>=1 && e.code<=8) || e.code==46 || sync || unified;
  if(!detail_provider || !detail_provider->ready()){
    *state="detail_store_unavailable";return false;
  }
  const uint8_t radio=e.radio;
  bool found=false;
  if(rx){
    if(radio>=3){*state="invalid_radio";return false;}
    const bool pre=e.code==46 || sync || unified;
    const uint64_t index=pre?e.sequence:uint64_t(e.correlation_id);
    if(!index){*state="no_capture_link";return false;}
    const uint64_t key=(uint64_t(1)<<63)|
      (pre?(uint64_t(1)<<62):0)|index;
    found=sync
      ? detail_provider->copy(static_cast<uint8_t>(rflink::DetailStore::kUnknown868DetailBucket),radio,key,snapshot)
      : pre ? (detail_provider->copy(radio,radio,key,snapshot) ||
               detail_provider->copy(3,radio,key,snapshot))
      : ((radio==2 && detail_provider->copy(
             static_cast<uint8_t>(rflink::DetailStore::kUnknown868DetailBucket),
             radio,key,snapshot)) ||
         detail_provider->copy(3,radio,key,snapshot) ||
         detail_provider->copy(radio,radio,key,snapshot));
  }else{
    const uint8_t bucket=e.stream==0?radio:e.stream==1?3:e.stream==2?4:5;
    if(bucket>=6 || (bucket<4 && radio>=3)){
      *state="no_text_detail_recorded";return false;
    }
    found=detail_provider->copy(bucket,bucket<4?radio:255,e.sequence,snapshot);
  }
  if(!found){
    *state=rx?"not_retained_or_overwritten":"no_detail_or_overwritten";return false;
  }
  if(snapshot->format==rflink::DetailFormat::text){
    *format="text";*state="retained";
    std::string text(reinterpret_cast<const char*>(snapshot->bytes.data()),
                     snapshot->size);
    // Avoid depending on extra cJSON helpers in the native host stubs.
    // Escape arbitrary retained diagnostic bytes as an exact JSON string.
    *output="\"";
    static constexpr char hex[]="0123456789ABCDEF";
    for(unsigned char c:text){
      if(c=='"' || c=='\\'){output->push_back('\\');output->push_back(char(c));}
      else if(c=='\n')*output+="\\n";
      else if(c=='\r')*output+="\\r";
      else if(c=='\t')*output+="\\t";
      else if(c<0x20){
        *output+="\\u00";
        output->push_back(hex[c>>4]);output->push_back(hex[c&15]);
      }else output->push_back(char(c));
    }
    output->push_back('"');
    return true;
  }
  if(snapshot->size<sizeof(rflink::RfDetailMeta) ||
     (snapshot->format!=rflink::DetailFormat::pulses &&
      snapshot->format!=rflink::DetailFormat::packet &&
      snapshot->format!=rflink::DetailFormat::carrier_bits &&
      snapshot->format!=rflink::DetailFormat::fifo_stream)){
    *state="invalid_detail_format";return false;
  }
  rflink::RfDetailMeta meta{};
  std::memcpy(&meta,snapshot->bytes.data(),sizeof(meta));
  const bool pulses=snapshot->format==rflink::DetailFormat::pulses;
  if(!valid_rf_detail_size(*snapshot,meta,sync) || (pulses && meta.count>1024) ||
     (!pulses && meta.count>((e.code==57 || e.code==58)?384u:63u)) ||
     (e.code==58)!=(snapshot->format==rflink::DetailFormat::fifo_stream) ||
     (e.code==57)!=(snapshot->format==rflink::DetailFormat::carrier_bits)){
    *state="invalid_detail_length";return false;
  }
  *format=sync?(e.code==58?"fifo_stream_hex":e.code==57?"carrier_bits_hex":"clocked_bits_hex"):pulses?"signed_pulses_us":"fifo_bytes_hex";
  *state="retained";
  std::string json;
  json.reserve(pulses?12000:800);
  json+=std::string("{\"capture_phase\":\"")+(sync?(e.code==58?"fifo868_stream_window":e.code==57?"sync868_carrier_window":"sync868_preamble_window"):(e.code==46 || unified)?"pre_filter_rmt":"decoder_input")+
        "\",\"frequency_hz\":"+std::to_string(meta.frequency_hz)+
        ",\"uptime_ms\":"+std::to_string(meta.uptime_ms)+
        ",\"timestamp_utc_ms\":"+([&](){ const auto t=rflink::time_event_epoch_ms(meta.uptime_ms);return t?std::to_string(t):std::string("null"); }())+
        ",\"hash\":"+std::to_string(meta.hash)+
        ",\"count\":"+std::to_string(meta.count)+
        ",\"format\":\""+*format+"\"";
  const auto observation=signal_observation_json(*snapshot,meta,sync);
  if(!observation.empty())json+=",\"observation\":"+observation;
  if(e.code==58){
    const auto identity=retained_identity_json(radio,e.sequence);
    if(!identity.empty())json+=","+identity;
    json+=","+fifo_stream_meta_json(*snapshot,meta);
  }else if(sync){
    json+=",\"bit_count\":"+std::to_string(meta.count*8u);
    json+=",\"carrier_context\":"+carrier_context_json(*snapshot,meta);
  }
  if(e.code==57)json+=",\"activity_id\":"+std::to_string(e.correlation_id)+
      ",\"sampled_span_us\":"+std::to_string(e.value)+
      ",\"short_history\":"+((e.flags&1)?"true":"false")+
      ",\"limited\":"+((e.flags&2)?"true":"false");
  if(unified)json+=",\"decoder_input_count\":"+std::to_string(e.rx_decoder_count)+
                   ",\"rmt_symbols\":"+std::to_string(e.profile);
  if(pulses){
    const auto provenance=rmt_capture_meta_json(*snapshot,meta);
    if(!provenance.empty()){
      const auto identity=(e.code==46 || unified)?retained_identity_json(radio,e.sequence):std::string{};
      if(!identity.empty())json+=","+identity;
      json+=","+provenance;
    }
    json+=",\"pulses_us\":[";
    for(size_t i=0;i<meta.count;++i){
      int32_t duration=0;
      std::memcpy(&duration,snapshot->bytes.data()+sizeof(meta)+i*4,4);
      if(i)json+=",";
      json+=std::to_string(duration);
    }
    json+="]";
  }else{
    static constexpr char hex[]="0123456789ABCDEF";
    json+=",\"hex\":\"";
    for(size_t i=0;i<meta.count;++i){
      if(i)json+=' ';
      const uint8_t value=snapshot->bytes[sizeof(meta)+i];
      json+=hex[value>>4];json+=hex[value&15];
    }
    json+="\"";
    if(meta.has_quality){
      json+=",\"rssi_dbm\":"+std::to_string(meta.rssi_dbm_x2/2.0);
      json+=",\"lqi\":"+std::to_string(unsigned(meta.lqi));
      json+=",\"frequency_offset_hz\":"+std::to_string(meta.frequency_offset_hz);
    }else json+=",\"quality_state\":\"not_measured\"";
  }
  json+="}";
  *output=std::move(json);
  return true;
}
static esp_err_t emit_diagnostic_csv_context(httpd_req_t* req,
                                              const char* name,
                                              const std::string& json){
  CsvDiagnosticRow fields{};
  fields[0]="context";fields[5]=name;fields[23]=json;
  return emit_diagnostic_csv_row(req,fields);
}

#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
// Raw synchronous bits are sensitive: a regular unauthenticated CSV never
// includes them. Only an explicitly requested, key-authorized frozen capture
// may be embedded, without retaining any new samples or changing the radio.
struct SyncBenchExportLease {
  rflink::Cc1101Sync868BenchRx* receiver;
  ~SyncBenchExportLease(){if(receiver)receiver->end_evidence_export();}
};
static esp_err_t emit_full_csv_sync868_blocks(
    httpd_req_t* req,const rflink::SyncBitEvidenceStats& captured){
  static constexpr char hexchars[]="0123456789ABCDEF";
  for(uint32_t i=0;i<captured.used;++i){
    rflink::ClockedBitBlock block{};
    if(!sync_bench_provider->copy_evidence(i,&block))return ESP_FAIL;
    const size_t length=(block.bit_count+7u)/8u;
    if(!block.bit_count || block.bit_count>rflink::ClockedBitBlock::kBitCapacity)
      return ESP_FAIL;
    std::string json;
    json.reserve(280+length*2);
    json+="{\"schema\":\"rflink-sync-bits-v1\",\"generation\":"+
          std::to_string(captured.generation)+",\"index\":"+std::to_string(i)+
          ",\"epoch\":"+std::to_string(block.epoch)+
          ",\"bit_count\":"+std::to_string(block.bit_count)+
          ",\"first_us\":"+std::to_string(block.first_sample_us)+
          ",\"last_us\":"+std::to_string(block.last_sample_us)+
          ",\"discontinuity_before\":"+
          (block.discontinuity_before?"true":"false")+
          ",\"window_end\":"+(block.window_end?"true":"false")+
          ",\"hex_msb\":\"";
    for(size_t b=0;b<length;++b){
      json.push_back(hexchars[block.bytes[b]>>4]);
      json.push_back(hexchars[block.bytes[b]&0x0f]);
    }
    json+="\"}";
    CsvDiagnosticRow row{};
    row[0]="sync868_bit_block";
    row[2]=std::to_string(block.first_sample_us/1000ULL);
    row[3]="radio_raw";
    row[4]="2"; // 868.30 MHz; same radio index as events.
    row[5]="sync868_raw_bits";
    row[20]="retained";
    row[21]="sync_bits_msb_hex";
    row[22]=std::move(json);
    row[25]=std::to_string(rflink::time_boot_id());
    if(emit_diagnostic_csv_row(req,row)!=ESP_OK)return ESP_FAIL;
  }
  return ESP_OK;
}
#endif

static std::atomic<bool> csv_export_sync868{false};
static std::atomic<bool> csv_export_universal{false};
static esp_err_t logs_csv_get(httpd_req_t* req){
  const bool include_sync868=csv_export_sync868.load(std::memory_order_acquire);
  const bool universal_mode=csv_export_universal.load(std::memory_order_acquire);
#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
  SyncBenchExportLease sync_lease{nullptr};
  rflink::SyncBitEvidenceStats raw_capture{};
  if(include_sync868){
    if(!sync_bench_provider ||
       !sync_bench_provider->begin_evidence_export(&raw_capture))
      return send_api_error(req,HTTPD_400_BAD_REQUEST,
                            "Freeze the 868 capture before full CSV export");
    sync_lease.receiver=sync_bench_provider;
    if(!raw_capture.used)
      return send_api_error(req,HTTPD_400_BAD_REQUEST,
                            "No frozen 868 bits to include");
  }
#else
  if(include_sync868)
    return send_api_error(req,HTTPD_404_NOT_FOUND,
                          "868 synchronous capture unavailable");
#endif
  auto workspace=universal_mode?make_capture_workspace():CaptureWorkspacePtr{};
  if(universal_mode && !workspace)
    return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"No PSRAM for universal CSV workspace");
  // An event-count estimate is available before streaming, unlike the final
  // byte length. Retention may change during export, so it is not exact.
  const auto usage=log_provider?log_provider->stats():rflink::LogStats{};
  uint32_t estimated_events=0;
  for(const auto used:usage.used)estimated_events+=used;
  for(const auto used:usage.capture_used)estimated_events+=used;
  estimated_events+=usage.unknown868_used;
  char estimated_text[16]{};
  snprintf(estimated_text,sizeof(estimated_text),"%lu",
           static_cast<unsigned long>(estimated_events));
  httpd_resp_set_hdr(req,"X-RFLink-Export-Estimated-Events",estimated_text);
  httpd_resp_set_type(req,"text/csv; charset=utf-8");
  httpd_resp_set_hdr(req,"Cache-Control","no-store");
  httpd_resp_set_hdr(req,"X-Content-Type-Options","nosniff");
  httpd_resp_set_hdr(req,"Content-Disposition",universal_mode?
                     "attachment; filename=RFLink_Diagnostics_Universal.csv":
                     "attachment; filename=RFLink_Diagnostics_Full.csv");
  if(httpd_resp_send_chunk(req,kDiagnosticCsvHeader,
                         sizeof(kDiagnosticCsvHeader)-1)!=ESP_OK)return ESP_FAIL;
  const uint64_t snapshot_end=log_provider?log_provider->latest_sequence():0;
  if(emit_diagnostic_csv_context(req,"export_schema",
      "{\"name\":\"rflink-diagnostics-csv-v2\","
      "\"scope\":\"all_six_buffers_unfiltered\","
      "\"retention\":\"volatile_snapshot_non_atomic\","
      "\"rf_data\":\"retained_details_plus_authorized_frozen_868_bits\","
      "\"secrets\":\"excluded\"}")!=ESP_OK)return ESP_FAIL;
  if(universal_mode && emit_diagnostic_csv_context(req,"rx_capture_schema",
      "{\"schema\":\"rflink-rx-capture-v2\",\"scope\":\"retained_ook_and_streaming_fifo_events\",\"legacy_other_events\":true}")!=ESP_OK)return ESP_FAIL;
  if(emit_diagnostic_csv_context(req,"device_status",
                                 status_snapshot_json())!=ESP_OK)return ESP_FAIL;
  if(emit_diagnostic_csv_context(req,"log_buffer_usage",
                                 log_config_snapshot_json())!=ESP_OK)return ESP_FAIL;
  if(emit_diagnostic_csv_context(req,"sanitized_crash_history",
                                 rflink::crash_report_json())!=ESP_OK)return ESP_FAIL;
  const auto boot_started=rflink::time_boot_started_epoch_ms(rflink::time_boot_id());
  if(emit_diagnostic_csv_context(req,"time_anchor",
      std::string("{\"boot_id\":")+std::to_string(rflink::time_boot_id())+
      ",\"source\":\"sntp_utc\",\"synced\":"+
      (rflink::time_synchronized()?"true":"false")+
      ",\"boot_started_utc_ms\":"+
      (boot_started?std::to_string(boot_started):"null")+"}")!=ESP_OK)return ESP_FAIL;
  if(emit_diagnostic_csv_context(req,"export_cutoff",
      std::string("{\"last_sequence\":")+std::to_string(snapshot_end)+
      ",\"uptime_ms\":"+std::to_string(
        static_cast<unsigned long long>(esp_timer_get_time()/1000))+"}")!=ESP_OK)
    return ESP_FAIL;
#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
  const auto raw_state=sync_bench_provider?
    sync_bench_provider->evidence_stats():rflink::SyncBitEvidenceStats{};
  if(emit_diagnostic_csv_context(req,"sync868_capture",
      std::string("{\"mode\":\"experimental\",\"recording\":")+
      (raw_state.recording?"true":"false")+
      ",\"generation\":"+std::to_string(raw_state.generation)+
      ",\"full\":"+(raw_state.full?"true":"false")+
      ",\"available_blocks\":"+std::to_string(raw_state.used)+
      ",\"recorded_bits\":"+std::to_string(raw_state.recorded_bits)+
      ",\"raw_embedded\":"+(include_sync868?"true":"false")+
      ",\"raw_requires_management_key\":true}")!=ESP_OK)return ESP_FAIL;
#else
  if(emit_diagnostic_csv_context(req,"sync868_capture",
      "{\"mode\":\"not_compiled\",\"raw_embedded\":false}")!=ESP_OK)
    return ESP_FAIL;
#endif
  if(!log_provider && !include_sync868)
    return httpd_resp_send_chunk(req,nullptr,0);
  auto* detail=workspace?&workspace->snapshot:static_cast<rflink::DetailSnapshot*>(
    heap_caps_calloc(1,sizeof(rflink::DetailSnapshot),
                     MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!detail && detail_provider && detail_provider->ready()){
    (void)emit_diagnostic_csv_context(req,"export_warning",
        "{\"error\":\"detail_snapshot_allocation_failed\","
        "\"rf_detail_export\":\"unavailable\"}");
  }
  rflink::LogQuery all{};
  all.include_noise=true; // Ignore tabs, radio, noise and current page.
  uint64_t after=0;
  rflink::LogRecord records[16]{};
  size_t exported=0;
  bool lost=false;
  uint64_t last_exported_sequence=0; // Across pages, not the page cursor.
  while(log_provider && after<snapshot_end){
    const size_t count=log_provider->page_after(records,16,after,snapshot_end,all);
    if(!count)break;
    for(size_t i=0;i<count;++i){
      const auto& e=records[i];
      // 'after' remains fixed for all 16 rows of the current page. Using
      // it here falsely reports gaps on every row after the page's first.
      if(e.sequence>last_exported_sequence+1)lost=true;
      last_exported_sequence=e.sequence;
      CsvDiagnosticRow row{};
      row[0]="event";
      row[1]=std::to_string(e.sequence);
      row[2]=std::to_string(e.uptime_ms);
      row[3]=e.stream==0?"signal":e.stream==1?"noise":e.stream==2?"system":"web";
      row[4]=e.radio==rflink::kAnyRadio?"":std::to_string(e.radio);
      row[5]=log_code_name(e.code);
      row[6]=std::to_string(e.code);
      row[7]=std::to_string(e.severity);
      row[8]=std::to_string(e.count);
      row[9]=std::to_string(e.value);
      row[10]=std::to_string(e.correlation_id);
      row[11]=std::to_string(e.flags);
      row[12]=std::to_string(e.profile);
      row[13]=std::to_string(e.transport);
      row[14]=std::to_string(e.tx_stage);
      row[15]=(e.flags&4)?"true":"false";
      row[16]=(e.flags&8)?"true":"false";
      row[17]=(e.flags&16)?"true":"false";
      row[18]=(e.flags&2)?"true":"false";
      row[19]=std::to_string(e.repeats);
      row[24]=iso_utc_ms(rflink::time_event_epoch_ms(e.uptime_ms));
      row[25]=std::to_string(rflink::time_boot_id());
      if(e.radio<2 && (e.flags&rflink::kUnified433Capture))
        row[23]="{\"decoder_input_count\":"+std::to_string(e.rx_decoder_count)+
                ",\"rmt_symbols\":"+std::to_string(e.profile)+"}";
      if(workspace && rflink::universal::is_retained_capture_event(e)){
        if(!workspace->project(rflink::time_boot_id(),e,detail_provider,
                               rflink::time_event_epoch_ms(e.uptime_ms)))return ESP_FAIL;
        const auto* reason=workspace->info.reason.value();
        row[20]=reason?std::string(*reason):"retained";
        row[21]="rflink-rx-capture-v2";
        if(emit_universal_csv_row(req,row,*workspace)!=ESP_OK)return ESP_FAIL;
        ++exported;
        continue;
      }
      if(e.code==56){
        const int peak=e.profile<32768?int(e.profile):int(e.profile)-65536;
        row[23]="{\"schema\":\"rflink-carrier-period-v1\",\"activity_id\":"+std::to_string(e.correlation_id)+
          ",\"first_high_uptime_ms\":"+std::to_string(e.uptime_ms)+
          ",\"sampled_high_span_us\":"+std::to_string(e.value)+
          ",\"high_samples\":"+std::to_string(e.count)+
          ",\"missed_samples\":"+std::to_string(e.rx_decoder_count)+
          ",\"peak_rssi_dbm_x2\":"+std::to_string(peak)+
          ",\"partial_start\":"+((e.flags&1)?"true":"false")+
          ",\"end\":\""+((e.flags&2)?"gap":(e.flags&4)?"stopped":"two_low_samples")+"\"}";
        row[20]="metadata_only";
      }else if(detail){
        row[20]="not_recorded";
        (void)export_copy_detail(e,detail,&row[20],&row[21],&row[22]);
      }else row[20]="detail_snapshot_unavailable";
      if(emit_diagnostic_csv_row(req,row)!=ESP_OK){
        if(detail && !workspace)heap_caps_free(detail);
        return ESP_FAIL;
      }
      ++exported;
    }
    after=records[count-1].sequence;
  }
  if(detail && !workspace)heap_caps_free(detail);
  // The final retained entry may also have been overwritten during export.
  if(last_exported_sequence<snapshot_end)lost=true;
#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
  if(include_sync868 && emit_full_csv_sync868_blocks(req,raw_capture)!=ESP_OK)
    return ESP_FAIL;
#endif
  if(emit_diagnostic_csv_context(req,"export_summary",
      std::string("{\"exported_events\":")+std::to_string(exported)+
      ",\"snapshot_end\":"+std::to_string(snapshot_end)+
      ",\"sequence_gaps_detected\":"+(lost?"true":"false")+
      ",\"sync868_raw_embedded\":"+(include_sync868?"true":"false")+
      ",\"note\":\"ring_evictions_can_occur_during_stream\"}")!=ESP_OK)
    return ESP_FAIL;
  return httpd_resp_send_chunk(req,nullptr,0);
}
// The native ESP-IDF HTTP server dispatches normal routes on one task.
// Streaming a full CSV there can block status, logs and the UI for seconds.
// Run one bounded asynchronous request on a separate worker instead.
static std::atomic<bool> csv_export_busy{false};
static void csv_export_task(void* arg){
  auto* req=static_cast<httpd_req_t*>(arg);
  const esp_err_t result=logs_csv_get(req);
  if(result!=ESP_OK)
    ESP_LOGW(TAG,"CSV download disconnected or failed: %s",esp_err_to_name(result));
  // Mandatory on success and failure; frees the copied request and gives the
  // socket back to ESP-IDF. Otherwise new connections can become exhausted.
  const esp_err_t done=httpd_req_async_handler_complete(req);
  if(done!=ESP_OK)
    ESP_LOGW(TAG,"CSV async cleanup failed: %s",esp_err_to_name(done));
  csv_export_busy.store(false,std::memory_order_release);
  vTaskDelete(nullptr);
}
static esp_err_t logs_csv_async_get(httpd_req_t* req){
  // Explicit query opt-in, never inferred from an untrusted client.
  // Check the key on the original request, before HTTPD hands off its copy.
  char query[80]{},value[8]{};
  const bool include_sync868=
    httpd_req_get_url_query_str(req,query,sizeof(query))==ESP_OK &&
    httpd_query_key_value(query,"sync868_raw",value,sizeof(value))==ESP_OK &&
    strcmp(value,"1")==0;
  // Only the separate manual frozen bench recording requires a key.
  // Ordinary retained RF details are included for all radios.
  if(include_sync868 && !key_ok(req))
    return send_api_error(req,HTTPD_403_FORBIDDEN,
                          "Management key required for RAW 868 export");
#if !defined(RFLINK_ENABLE_SYNC_868_BENCH) || !RFLINK_ENABLE_SYNC_868_BENCH
  if(include_sync868)
    return send_api_error(req,HTTPD_404_NOT_FOUND,
                          "868 synchronous capture unavailable");
#endif
  bool expected=false;
  if(!csv_export_busy.compare_exchange_strong(expected,true,
       std::memory_order_acq_rel)){
    httpd_resp_set_status(req,"503 Service Unavailable");
    httpd_resp_set_hdr(req,"Retry-After","3");
    return reply(req,"application/json",
                 "{\"error\":\"Another diagnostics export is already running\"}");
  }
  csv_export_sync868.store(include_sync868,std::memory_order_release);
  uint64_t rx_schema=0;
  csv_export_universal.store(log_u64_param(req,"rx_schema",&rx_schema) && rx_schema==2,std::memory_order_release);
  httpd_req_t* copy=nullptr;
  const esp_err_t started=httpd_req_async_handler_begin(req,&copy);
  if(started!=ESP_OK){
    csv_export_busy.store(false,std::memory_order_release);
    return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,
                          "Unable to prepare diagnostics export");
  }
  // The existing HTTP stack is 16 KiB. Keep the CSV worker separate and
  // bounded (one concurrent download), with a comparable stack budget.
  if(xTaskCreate(csv_export_task,"csv_export",16384,copy,3,nullptr)!=pdPASS){
    (void)httpd_req_async_handler_complete(copy);
    csv_export_busy.store(false,std::memory_order_release);
    return ESP_FAIL;
  }
  return ESP_OK;
}
static std::string log_config_snapshot_json(){
  const auto stats=log_provider?log_provider->stats():rflink::LogStats{};
  // Includes the original six metadata rings, two additional RAW candidate
  // rings, and the unchanged detail-buffer statistics.
  char body[1900];
  snprintf(body,sizeof(body),
    "{\"ready\":%s,\"signal\":[%u,%u,%u],\"noise\":%u,\"allocated_bytes\":%lu,"
    "\"budget_bytes\":%lu,\"used\":[%lu,%lu,%lu,%lu,%lu,%lu],"
    "\"overwritten\":[%llu,%llu,%llu,%llu,%llu,%llu]}",
    stats.ready?"true":"false",unsigned(stats.limits.signal[0]),unsigned(stats.limits.signal[1]),
    unsigned(stats.limits.signal[2]),unsigned(stats.limits.noise),
    static_cast<unsigned long>(stats.allocated_bytes),
    static_cast<unsigned long>(rflink::kLogBudgetBytes),
    static_cast<unsigned long>(stats.used[0]),static_cast<unsigned long>(stats.used[1]),
    static_cast<unsigned long>(stats.used[2]),static_cast<unsigned long>(stats.used[3]),
    static_cast<unsigned long>(stats.used[4]),static_cast<unsigned long>(stats.used[5]),
    static_cast<unsigned long long>(stats.overwritten[0]),
    static_cast<unsigned long long>(stats.overwritten[1]),
    static_cast<unsigned long long>(stats.overwritten[2]),
    static_cast<unsigned long long>(stats.overwritten[3]),
    static_cast<unsigned long long>(stats.overwritten[4]),
    static_cast<unsigned long long>(stats.overwritten[5]));
  // Report two FIXED-capacity RAW candidate rings independently from the
  // six existing settings; do not alter NVS, device API query filters or CSV.
  {
    const size_t used=std::strlen(body);
    if(used && body[used-1]=='}'){
      body[used-1]='\0';
      snprintf(body+used-1,sizeof(body)-(used-1),
        ",\"raw433_capture\":{\"limit\":%lu,\"used\":[%lu,%lu],\"overwritten\":[%llu,%llu]}}",
        static_cast<unsigned long>(rflink::kRaw433CaptureRetention),
        static_cast<unsigned long>(stats.capture_used[0]),
        static_cast<unsigned long>(stats.capture_used[1]),
        static_cast<unsigned long long>(stats.capture_overwritten[0]),
        static_cast<unsigned long long>(stats.capture_overwritten[1]));
    }
  }
  // The 868 unknown noise stream has its own bounded FIFO packet metadata.
  {
    const size_t used=std::strlen(body);
    if(used && body[used-1]=='}'){
      body[used-1]='\0';
      snprintf(body+used-1,sizeof(body)-(used-1),
        ",\"unknown868_fifo\":{\"limit\":%lu,\"used\":%lu,\"overwritten\":%llu}}",
        static_cast<unsigned long>(rflink::kUnknown868Retention),
        static_cast<unsigned long>(stats.unknown868_used),
        static_cast<unsigned long long>(stats.unknown868_overwritten));
    }
  }
  // Detail allocations are separate from the original six metadata rings.
  const auto details=detail_provider?detail_provider->stats():rflink::DetailStats{};
  const size_t used=std::strlen(body);
  if(used && body[used-1]=='}'){
    body[used-1]='\0';
    snprintf(body+used-1,sizeof(body)-(used-1),
      ",\"details\":{\"ready\":%s,\"object_bytes\":%lu,"
      "\"budget_bytes\":%lu,"
      "\"capacity\":[%lu,%lu,%lu,%lu,%lu,%lu,%lu],"
      "\"used\":[%lu,%lu,%lu,%lu,%lu,%lu,%lu],"
      "\"evicted\":[%llu,%llu,%llu,%llu,%llu,%llu,%llu],"
      "\"rejected\":[%llu,%llu,%llu,%llu,%llu,%llu,%llu]}}",
      details.ready?"true":"false",
      static_cast<unsigned long>(details.object_bytes),
      static_cast<unsigned long>(rflink::DetailStore::kMaxBudgetBytes),
      static_cast<unsigned long>(details.capacity[0]),
      static_cast<unsigned long>(details.capacity[1]),
      static_cast<unsigned long>(details.capacity[2]),
      static_cast<unsigned long>(details.capacity[3]),
      static_cast<unsigned long>(details.capacity[4]),
      static_cast<unsigned long>(details.capacity[5]),
        static_cast<unsigned long>(details.capacity[6]),
      static_cast<unsigned long>(details.used[0]),
      static_cast<unsigned long>(details.used[1]),
      static_cast<unsigned long>(details.used[2]),
      static_cast<unsigned long>(details.used[3]),
      static_cast<unsigned long>(details.used[4]),
      static_cast<unsigned long>(details.used[5]),
        static_cast<unsigned long>(details.used[6]),
      static_cast<unsigned long long>(details.evicted[0]),
      static_cast<unsigned long long>(details.evicted[1]),
      static_cast<unsigned long long>(details.evicted[2]),
      static_cast<unsigned long long>(details.evicted[3]),
      static_cast<unsigned long long>(details.evicted[4]),
      static_cast<unsigned long long>(details.evicted[5]),
        static_cast<unsigned long long>(details.evicted[6]),
      static_cast<unsigned long long>(details.rejected[0]),
      static_cast<unsigned long long>(details.rejected[1]),
      static_cast<unsigned long long>(details.rejected[2]),
      static_cast<unsigned long long>(details.rejected[3]),
      static_cast<unsigned long long>(details.rejected[4]),
      static_cast<unsigned long long>(details.rejected[5]),
        static_cast<unsigned long long>(details.rejected[6]));
  }
  return std::string(body);
}
static esp_err_t log_config_get(httpd_req_t* req){
  const auto body=log_config_snapshot_json();
  return reply(req,"application/json",body.c_str());
}
static bool parsed_log_limit(const cJSON* obj,const char* key,unsigned maximum,uint16_t* out){
  const auto* item=cJSON_GetObjectItemCaseSensitive(obj,key);
  if(!cJSON_IsNumber(item)||item->valuedouble<0 ||
     item->valuedouble>maximum || item->valueint!=item->valuedouble)return false;
  *out=static_cast<uint16_t>(item->valueint);
  return true;
}
static bool browser_json_write(httpd_req_t* req) {
  // A regular HTML form cannot send this media type, and cross-origin
  // JavaScript cannot set it without a CORS preflight (not allowed by
  // the native server). Keep bounded, low-risk local UI settings keyless.
  char type[48]{};
  if(httpd_req_get_hdr_value_str(req,"Content-Type",type,sizeof(type))!=ESP_OK)
    return false;
  constexpr char expected[]="application/json";
  const size_t n=sizeof(expected)-1;
  return strncmp(type,expected,n)==0 && (type[n]=='\0' || type[n]==';');
}
// Authorized, explicit management requests only. The RX worker retains its
// boot library. Save and verified readback complete before reporting success.
static std::string decoder_saved_json(const rflink::UserLibrary& lib,uint32_t generation,
                                     bool writable,bool saved){
  std::string out="{\"generation\":"+std::to_string(generation)+
    ",\"boot_generation\":"+std::to_string(decoder_boot_generation)+
    ",\"restart_required\":"+(generation!=decoder_boot_generation?"true":"false")+
    ",\"writable\":"+(writable?"true":"false")+",\"saved\":"+(saved?"true":"false")+",\"decoders\":[";
  bool first=true;
  for(const auto& d:lib.decoders()){
    std::unique_ptr<cJSON,decltype(&cJSON_Delete)> row(cJSON_CreateObject(),cJSON_Delete);
    if(!row)return "{}";
    if(!cJSON_AddStringToObject(row.get(),"id",d.id.c_str()) ||
       !cJSON_AddStringToObject(row.get(),"name",d.name.c_str()) ||
       !cJSON_AddNumberToObject(row.get(),"radio",d.radio) ||
       !cJSON_AddStringToObject(row.get(),"kind",d.kind==rflink::FrameKind::PACKET?"packet":"raw") ||
       !cJSON_AddBoolToObject(row.get(),"enabled",d.enabled))return "{}";
    std::unique_ptr<char,decltype(&cJSON_free)> encoded(cJSON_PrintUnformatted(row.get()),cJSON_free);
    if(!encoded)return "{}";
    if(!first)out+=',';
    first=false;out+=encoded.get();
  }
  return out+"]}";
}
static esp_err_t decoder_manage_post(httpd_req_t* req){
  if(!key_ok(req) || !browser_json_write(req))
    return send_api_error(req,HTTPD_403_FORBIDDEN,"Management key and same-origin JSON required");
  if(!radio_providers_published.load(std::memory_order_acquire) ||
     !startup_complete_published.load(std::memory_order_acquire) || ota_busy.load())
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Wait for startup or OTA to finish");
  if(req->content_len<=0 || req->content_len>9216)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Invalid decoder request size");
  std::string body(static_cast<size_t>(req->content_len),'\0');
  size_t offset=0;int timeouts=0;
  while(offset<body.size()){
    const int n=httpd_req_recv(req,&body[offset],body.size()-offset);
    if(n==HTTPD_SOCK_ERR_TIMEOUT && ++timeouts<=3)continue;
    if(n<=0)return ESP_FAIL;
    offset+=static_cast<size_t>(n);
  }
  if(body.find('\0')!=std::string::npos || body.find("\\u0000")!=std::string::npos)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Invalid JSON text");
  std::unique_ptr<cJSON,decltype(&cJSON_Delete)> json(cJSON_ParseWithLength(body.data(),body.size()),cJSON_Delete);
  if(!json)return send_api_error(req,HTTPD_400_BAD_REQUEST,"Malformed JSON");
  const auto get=[&](const char* key)->const cJSON*{return cJSON_GetObjectItemCaseSensitive(json.get(),key);};
  const auto str=[&](const char* key)->std::string{
    const auto* item=get(key);return cJSON_IsString(item) && item->valuestring?item->valuestring:"";
  };
  const auto op=str("op");
  if(op!="list" && op!="enable" && op!="disable" && op!="rename" && op!="remove" &&
     op!="create" && op!="replace")
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Unsupported decoder operation");
  rflink::UserLibrary library;
  std::string error;
  const auto loaded=rflink::UserLibraryNvs::load(library,error);
  using Code=rflink::UserLibraryReadCode;
  const bool writable=loaded.code==Code::empty || loaded.code==Code::ready;
  if(!writable && loaded.code!=Code::recovered)
    return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Decoder storage unavailable; no reset performed");
  if(op=="list"){
    const auto result=decoder_saved_json(library,loaded.generation,writable,false);
    return reply(req,"application/json",result.c_str());
  }
  if(!writable)return send_api_error(req,HTTPD_400_BAD_REQUEST,"Recovered storage is read-only");
  const auto* gen=get("generation");
  if(!cJSON_IsNumber(gen) || gen->valuedouble!=double(loaded.generation))
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Library changed; reload before saving");
  uint8_t radio=255;
  auto kind=rflink::FrameKind::RAW;
  if(op=="create" || op=="replace"){
    const auto* r=get("radio");const auto k=str("kind");
    if(!cJSON_IsNumber(r) || r->valuedouble<0 || r->valuedouble>2 ||
       r->valuedouble!=r->valueint || (k!="raw" && k!="packet"))
      return send_api_error(req,HTTPD_400_BAD_REQUEST,"Invalid input configuration");
    radio=static_cast<uint8_t>(r->valueint);
    kind=k=="packet"?rflink::FrameKind::PACKET:rflink::FrameKind::RAW;
  }
  constexpr bool fixed_packet=
#if (defined(RFLINK_ENABLE_STREAM_868) && RFLINK_ENABLE_STREAM_868) || (defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH)
    false;
#else
    true;
#endif
  if(!rflink::edit_decoder(library,op,str("id"),str("name"),radio,kind,str("samples"),fixed_packet,error))
    return send_api_error(req,HTTPD_400_BAD_REQUEST,error.empty()?"Decoder edit rejected":error.substr(0,200).c_str());
  // Existing library backend rechecks generation and validates/readbacks the
  // complete snapshot. Do not retry automatically after an ambiguous failure.
  uint32_t committed=0;
  if(!rflink::UserLibraryNvs::save(library,loaded.generation,committed,error))
    return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Save not confirmed; reload saved library before retrying");
  const auto result=decoder_saved_json(library,committed,true,true);
  return reply(req,"application/json",result.c_str());
}
// Frontend-only audit. No arbitrary strings or request bodies enter the ring.
static esp_err_t web_ui_event_post(httpd_req_t* req){
  if(!log_provider)return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Log store unavailable");
  if(!browser_json_write(req))
    return send_api_error(req,HTTPD_403_FORBIDDEN,"Same-origin JSON required");
  if(req->content_len<=0 || req->content_len>192)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Invalid UI audit length");
  char body[193]{};
  int received=0,attempts=0;
  while(received<req->content_len){
    const int n=httpd_req_recv(req,body+received,req->content_len-received);
    if(n==HTTPD_SOCK_ERR_TIMEOUT && ++attempts<=3)continue;
    if(n<=0)return send_api_error(req,HTTPD_400_BAD_REQUEST,"UI audit body incomplete");
    received+=n;
  }
  cJSON* json=cJSON_ParseWithLength(body,static_cast<size_t>(received));
  const auto* action=json?cJSON_GetObjectItemCaseSensitive(json,"action"):nullptr;
  const auto* page=json?cJSON_GetObjectItemCaseSensitive(json,"page"):nullptr;
  const auto* value=json?cJSON_GetObjectItemCaseSensitive(json,"value"):nullptr;
  const auto* endpoint=json?cJSON_GetObjectItemCaseSensitive(json,"endpoint"):nullptr;
  constexpr const char* actions[]={
    "page_open","log_source","log_radio","log_noise","log_expand",
    "log_collapse","log_export","log_older","log_newer","log_latest",
    "console_connect","console_disconnect","console_clear",
    "diagnostics_refresh","settings_submit","led_submit",
    "ota_confirm","ota_result","api_client_error","radio_inspect"
  };
  constexpr const char* pages[]={
    "status","devices","logs","learn","diagnostics","settings","decoders"
  };
  uint16_t action_id=0,page_id=0;
  if(cJSON_IsString(action)&&action->valuestring)
    for(size_t i=0;i<sizeof(actions)/sizeof(actions[0]);++i)
      if(strcmp(actions[i],action->valuestring)==0){action_id=uint16_t(i+1);break;}
  if(cJSON_IsString(page)&&page->valuestring)
    for(size_t i=0;i<sizeof(pages)/sizeof(pages[0]);++i)
      if(strcmp(pages[i],page->valuestring)==0){page_id=uint16_t(i+1);break;}
  const bool valid_value=!value || (cJSON_IsNumber(value) &&
    value->valuedouble>=0 && value->valuedouble<=999 &&
    value->valueint==value->valuedouble);
  const bool valid_endpoint=!endpoint || (cJSON_IsNumber(endpoint) &&
    endpoint->valuedouble>=0 && endpoint->valuedouble<=14 &&
    endpoint->valueint==endpoint->valuedouble);
  const uint8_t endpoint_id=(endpoint&&cJSON_IsNumber(endpoint))?
    static_cast<uint8_t>(endpoint->valueint):0;
  const int status=(value&&cJSON_IsNumber(value))?value->valueint:0;
  if(json)cJSON_Delete(json);
  if(!action_id||!page_id||!valid_value||!valid_endpoint)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Unsupported UI audit event");
  log_provider->push(rflink::LogStream::web,
    action_id==1?rflink::LogCode::web_page_open:
      action_id==19?rflink::LogCode::web_client_error:rflink::LogCode::web_ui_action,
    static_cast<uint32_t>(esp_timer_get_time()/1000),
    rflink::kAnyRadio,action_id==19?rflink::LogSeverity::warning:rflink::LogSeverity::info,
    action_id,status,0,0,page_id,endpoint_id);
  return reply(req,"application/json","{\"ok\":true}");
}
static esp_err_t log_config_post(httpd_req_t* req){
  if(!log_provider)return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Log store unavailable");
  if(!browser_json_write(req))
    return send_api_error(req,HTTPD_403_FORBIDDEN,"Same-origin JSON required");
  if(ota_busy.load())return send_api_error(req,HTTPD_400_BAD_REQUEST,"OTA in progress");
  if(req->content_len<=0||req->content_len>320)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Invalid settings body");
  std::string body(static_cast<size_t>(req->content_len),'\0');
  size_t offset=0;int timeouts=0;
  while(offset<body.size()){
    int n=httpd_req_recv(req,&body[offset],body.size()-offset);
    if(n==HTTPD_SOCK_ERR_TIMEOUT && ++timeouts<=5)continue;
    if(n<=0)return ESP_FAIL;
    offset+=static_cast<size_t>(n);
  }
  cJSON* parsed=cJSON_ParseWithLength(body.data(),body.size());
  rflink::LogLimits limits{};
  bool valid=parsed &&
    parsed_log_limit(parsed,"signal_0",4000,&limits.signal[0]) &&
    parsed_log_limit(parsed,"signal_1",4000,&limits.signal[1]) &&
    parsed_log_limit(parsed,"signal_2",4000,&limits.signal[2]) &&
    parsed_log_limit(parsed,"noise",10000,&limits.noise) &&
    rflink::LogStore::valid_limits(limits);
  if(parsed)cJSON_Delete(parsed);
  if(!valid)return send_api_error(req,HTTPD_400_BAD_REQUEST,"Log limits exceed 1.5 MB memory cap or invalid");
  if(!log_provider->configure(limits))
    return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Not enough PSRAM for log limits");
  rflink::SavedLogLimits saved{};saved.limits=limits;
  nvs_handle_t handle{};
  bool persisted=false;
  if(nvs_open("rf_logs",NVS_READWRITE,&handle)==ESP_OK){
    persisted=nvs_set_blob(handle,"limits",&saved,sizeof(saved))==ESP_OK &&
              nvs_commit(handle)==ESP_OK;
    nvs_close(handle);
  }
  log_provider->push(rflink::LogStream::web,
    persisted?rflink::LogCode::settings_saved:rflink::LogCode::settings_rejected,
    static_cast<uint32_t>(esp_timer_get_time()/1000),rflink::kAnyRadio,
    persisted?rflink::LogSeverity::info:rflink::LogSeverity::warning);
  return reply(req,"application/json",persisted?
    "{\"applied\":true,\"saved\":true}":
    "{\"applied\":true,\"saved\":false,\"warning\":\"Settings only active until reboot\"}");
}

static esp_err_t led_config_get(httpd_req_t* req){
  const auto led=rflink::status_led_snapshot();
  char body[280]{};
  std::snprintf(body,sizeof(body),
    "{\"enabled\":%s,\"brightness\":%u,\"gpio\":%d,"
    "\"mode\":\"%s\",\"driver_ready\":%s,"
    "\"frames_sent\":%lu,\"errors\":%lu,\"last_error\":%ld}",
    led.settings.enabled?"true":"false",unsigned(led.settings.brightness),
    rflink::kStatusLedGpio,rflink::led_mode_name(led.mode),
    led.driver_ready?"true":"false",
    static_cast<unsigned long>(led.frames_sent),
    static_cast<unsigned long>(led.errors),
    static_cast<long>(led.last_error));
  return reply(req,"application/json",body);
}
static esp_err_t led_config_post(httpd_req_t* req){
  if(!browser_json_write(req))
    return send_api_error(req,HTTPD_403_FORBIDDEN,"Same-origin JSON required");
  if(ota_busy.load())
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"OTA in progress");
  if(req->content_len<=0 || req->content_len>128)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Invalid LED settings size");
  std::string body(static_cast<size_t>(req->content_len),'\0');
  size_t offset=0;int timeouts=0;
  while(offset<body.size()){
    const int count=httpd_req_recv(req,&body[offset],body.size()-offset);
    if(count==HTTPD_SOCK_ERR_TIMEOUT && ++timeouts<=5)continue;
    if(count<=0)return ESP_FAIL;
    offset+=static_cast<size_t>(count);timeouts=0;
  }
  cJSON* parsed=cJSON_ParseWithLength(body.data(),body.size());
  const cJSON* on=parsed?cJSON_GetObjectItemCaseSensitive(parsed,"enabled"):nullptr;
  const cJSON* bright=parsed?cJSON_GetObjectItemCaseSensitive(parsed,"brightness"):nullptr;
  const bool valid=cJSON_IsBool(on) && cJSON_IsNumber(bright) &&
    bright->valuedouble>=1 && bright->valuedouble<=100 &&
    bright->valueint==bright->valuedouble;
  rflink::LedSettings candidate{};
  if(valid){
    candidate.enabled=cJSON_IsFalse(on)?0:1;
    candidate.brightness=static_cast<uint8_t>(bright->valueint);
  }
  if(parsed)cJSON_Delete(parsed);
  if(!valid)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,
                               "LED enabled must be bool and brightness 1-100");
  if(!rflink::status_led_save_settings(candidate))
    return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,
                               "LED settings not persisted; unchanged");
  return reply(req,"application/json","{\"saved\":true}");
}
static esp_err_t events_get(httpd_req_t* req){
  rflink::RxRecentEvent events[rflink::kRecentEventCapacity]{};
  const size_t count=radio_providers_published.load(std::memory_order_acquire) && decoder_stats_provider ?
    decoder_stats_provider->recent_events(events,rflink::kRecentEventCapacity):0;
  std::string body="{\"events\":[";
  char line[192];
  for(size_t i=0;i<count;i++){
    const auto& ev=events[i];
    snprintf(line,sizeof(line),
      "%s{\"seq\":%lu,\"uptime_ms\":%lu,\"radio\":%u,\"kind\":\"%s\",\"count\":%u,\"command\":%u,\"overlap\":%s}",
      i?",":"",static_cast<unsigned long>(ev.sequence),static_cast<unsigned long>(ev.uptime_ms),
      unsigned(ev.radio),event_kind_name(ev.kind),unsigned(ev.count),unsigned(ev.command),
      ev.overlapping?"true":"false");
    body+=line;
  }
  body+="]}";
  return reply(req,"application/json",body.c_str());
}
static esp_err_t events_csv_get(httpd_req_t* req){
  // Only benign, numeric and enumerated metadata is exported, never RF raw
  // data, device addresses or rolling-code secrets.
  rflink::RxRecentEvent events[rflink::kRecentEventCapacity]{};
  const size_t count=radio_providers_published.load(std::memory_order_acquire) && decoder_stats_provider ?
    decoder_stats_provider->recent_events(events,rflink::kRecentEventCapacity):0;
  std::string csv="sequence,uptime_ms,radio,kind,count,command,overlap\n";
  char line[128];
  for(size_t i=0;i<count;i++){
    const auto& ev=events[i];
    snprintf(line,sizeof(line),"%lu,%lu,%u,%s,%u,%u,%u\n",
      static_cast<unsigned long>(ev.sequence),static_cast<unsigned long>(ev.uptime_ms),
      unsigned(ev.radio),event_kind_name(ev.kind),unsigned(ev.count),
      unsigned(ev.command),ev.overlapping?1:0);
    csv+=line;
  }
  httpd_resp_set_hdr(req,"Content-Disposition","attachment; filename=RFLink_rx_events.csv");
  return reply(req,"text/csv; charset=utf-8",csv.c_str());
}
// The management API uses the same installation key as OTA. Requests are
// authenticated but transmitted over plaintext HTTP: lab/trusted LAN only.
// Never include passwords in responses, diagnostics, or logs.
// Opt-in local bench ONLY. Raw demodulated bits can contain RF identifiers,
// messages and rolling codes. Require the management key on EVERY route.
// No normal firmware build registers these endpoints, and no Builder/cloud
// proxy is wired to them. HTTP on a trusted LAN is not encrypted transport.
#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
// On-device protocol replay is an EXPLICIT, manual operation on a frozen
// snapshot. It never runs inside the HTTP/ISR/radio RX task.
struct Sync868ReplayWorker {
  std::atomic<uint32_t> state{0}; // 0 idle, 1 running, 2 complete, 3 failed
  std::atomic<uint32_t> processed{0};
  uint32_t total=0;
  uint32_t generation=0;
  bool inverted=false;
  SemaphoreHandle_t report_lock=nullptr;
  rflink::Sync868ReplayReport report{};
  rflink::Cc1101Sync868BenchRx* receiver=nullptr;
};
static Sync868ReplayWorker sync868_replay;
static bool sync868_copy_block(void* receiver,uint32_t index,
                               rflink::ClockedBitBlock* out){
  return static_cast<rflink::Cc1101Sync868BenchRx*>(receiver)->
    copy_evidence(index,out);
}
static void sync868_replay_progress(void* worker,uint32_t blocks){
  auto* current=static_cast<Sync868ReplayWorker*>(worker);
  current->processed.store(blocks,std::memory_order_relaxed);
  // Low priority and cooperative delay: UI, radio RX and Wi-Fi take precedence.
  vTaskDelay(1); // One real RTOS tick even when the tick rate is 100 Hz.
}
static void sync868_replay_task(void* arg){
  auto* worker=static_cast<Sync868ReplayWorker*>(arg);
  rflink::Sync868ReplayReport result{};
  const bool success=rflink::replay_sync868_frozen(
    worker->total,sync868_copy_block,worker->receiver,worker->inverted,
    &result,sync868_replay_progress,worker);
  result.source_generation=worker->generation;
  // Keep export lease until the final read/decoder has completely finished.
  worker->receiver->end_evidence_export();
  xSemaphoreTake(worker->report_lock,portMAX_DELAY);
  worker->report=result;
  xSemaphoreGive(worker->report_lock);
  worker->state.store(success?2u:3u,std::memory_order_release);
  vTaskDelete(nullptr);
}
static esp_err_t sync868_replay_post(httpd_req_t* req){
  if(!key_ok(req))
    return send_api_error(req,HTTPD_403_FORBIDDEN,"Management key required");
  if(!sync_bench_provider)
    return send_api_error(req,HTTPD_404_NOT_FOUND,"Sync bench unavailable");
  if(req->content_len<7 || req->content_len>16)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,
                          "Expected analyze or analyze-inverted");
  char action[20]{};
  size_t received=0;
  while(received<static_cast<size_t>(req->content_len)){
    const int n=httpd_req_recv(req,action+received,
             static_cast<size_t>(req->content_len)-received);
    if(n<=0)return send_api_error(req,HTTPD_400_BAD_REQUEST,
                                  "Incomplete replay action");
    received+=static_cast<size_t>(n);
  }
  const bool inverted=strcmp(action,"analyze-inverted")==0;
  if(strcmp(action,"analyze")!=0 && !inverted)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Invalid replay action");
  auto& worker=sync868_replay;
  if(worker.state.load(std::memory_order_acquire)==1)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Replay already running");
  if(!worker.report_lock)worker.report_lock=xSemaphoreCreateMutex();
  if(!worker.report_lock)
    return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Replay mutex unavailable");
  rflink::SyncBitEvidenceStats captured{};
  if(!sync_bench_provider->begin_evidence_export(&captured))
    return send_api_error(req,HTTPD_400_BAD_REQUEST,
                          "Freeze the RAW capture before replay");
  if(captured.used==0 || captured.used>256){
    sync_bench_provider->end_evidence_export();
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"No frozen bits to analyze");
  }
  worker.receiver=sync_bench_provider;
  worker.total=captured.used;
  worker.generation=captured.generation;
  worker.inverted=inverted;
  worker.processed.store(0,std::memory_order_relaxed);
  worker.state.store(1,std::memory_order_release);
  // IDF FreeRTOS stack size is specified in bytes. Keep the decoder
  // off the HTTP server task and never allocate a full capture in RAM.
  if(xTaskCreate(sync868_replay_task,"rflink868replay",8192,&worker,
                 1,nullptr)!=pdPASS){ // Explicit low-priority task (above idle).
    worker.state.store(3,std::memory_order_release);
    sync_bench_provider->end_evidence_export();
    return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,
                          "Cannot start replay worker");
  }
  return reply(req,"application/json","{\"accepted\":true,\"state\":\"running\"}");
}
static esp_err_t sync868_replay_get(httpd_req_t* req){
  if(!key_ok(req))
    return send_api_error(req,HTTPD_403_FORBIDDEN,"Management key required");
  if(!sync_bench_provider)
    return send_api_error(req,HTTPD_404_NOT_FOUND,"Sync bench unavailable");
  const auto& worker=sync868_replay;
  const uint32_t status=worker.state.load(std::memory_order_acquire);
  std::string json="{\"schema\":\"rflink-sync-replay-device-v1\",\"state\":\"";
  json+=status==1?"running":status==2?"complete":status==3?"failed":"idle";
  json+="\",\"progress_blocks\":"+std::to_string(worker.processed.load());
  json+=",\"total_blocks\":"+std::to_string(worker.total);
  json+=",\"source_generation\":"+std::to_string(worker.generation);
  json+=",\"try_inverted\":";json+=(worker.inverted?"true":"false");
  if(status==2 && worker.report_lock){
    xSemaphoreTake(worker.report_lock,portMAX_DELAY);
    const auto& r=worker.report;
    json+=",\"report\":{";
    json+="\"source_generation\":"+std::to_string(r.source_generation);
    json+=",\"blocks\":"+std::to_string(r.blocks);
    json+=",\"recorded_bits\":"+std::to_string(r.recorded_bits);
    json+=",\"segments\":"+std::to_string(r.segments);
    json+=",\"discontinuities\":"+std::to_string(r.discontinuities);
    json+=",\"candidate_itho_structure_only\":"+std::to_string(r.itho_structure_only);
    json+=",\"checksum_valid_ramses_ii\":"+std::to_string(r.ramses_checksum_valid);
    json+=",\"ramses_ii_embedded_in_itho\":"+std::to_string(r.ramses_embedded_in_itho);
    json+=",\"ramses_ii_outside_itho\":"+std::to_string(r.ramses_outside_itho);
    json+=",\"overlapping_matches\":"+std::to_string(r.overlapping_matches);
    json+=",\"hits_truncated\":";json+=(r.hits_truncated?"true":"false");
    json+=",\"hardware_verified\":false,\"matches\":[";
    for(uint32_t i=0;i<r.hit_count;++i){
      const auto& m=r.hits[i];
      json+=(i?",{":"{");
      json+="\"segment\":"+std::to_string(m.segment);
      json+=",\"epoch\":"+std::to_string(m.epoch);
      json+=",\"bit_offset\":"+std::to_string(m.bit_offset);
      json+=",\"span_bits\":"+std::to_string(m.span_bits);
      json+=",\"protocol\":\"";
      json+=m.protocol==rflink::Sync868ReplayProtocol::itho?"itho":"ramses_ii";
      json+="\",\"evidence\":\"";
      json+=m.protocol==rflink::Sync868ReplayProtocol::itho?
        "structure_only":"checksum_valid";
      json+="\",\"polarity\":\"";json+=(m.inverted?"inverted":"normal");
      json+="\",\"embedded_in_itho_candidate\":";
      json+=(m.embedded_in_itho?"true":"false");
      json+=",\"overlapping\":";
      json+=(m.overlapping?"true":"false");
      char detail[48]{};
      switch(m.detail){
        case rflink::Sync868ReplayDetail::speed:
          snprintf(detail,sizeof(detail),"speed=%u",unsigned(m.value));break;
        case rflink::Sync868ReplayDetail::timer_minutes:
          snprintf(detail,sizeof(detail),"timer_minutes=%u",unsigned(m.value));break;
        case rflink::Sync868ReplayDetail::fan_percent:
          snprintf(detail,sizeof(detail),"fan_percent=%u",unsigned(m.value));break;
        case rflink::Sync868ReplayDetail::humidity_percent:
          snprintf(detail,sizeof(detail),"humidity_percent=%u",unsigned(m.value));break;
        case rflink::Sync868ReplayDetail::command:
          snprintf(detail,sizeof(detail),"command=0x%04X",unsigned(m.value));break;
        default:strcpy(detail,"type=unknown");break;
      }
      json+=",\"summary\":\"";json+=detail;json+="\"}";
    }
    json+="]}";
    xSemaphoreGive(worker.report_lock);
  }
  json+="}";
  return reply(req,"application/json",json.c_str());
}

static esp_err_t sync_bench_status_get(httpd_req_t* req) {
  if(!key_ok(req))
    return send_api_error(req,HTTPD_403_FORBIDDEN,"Management key required");
  if(!sync_bench_provider)
    return send_api_error(req,HTTPD_404_NOT_FOUND,"Sync bench receiver unavailable");
  const auto e=sync_bench_provider->evidence_stats();
  const auto r=sync_bench_provider->stats();
  std::string json="{\"schema\":\"rflink-sync-bits-v1\",\"mode\":\"BENCH_ONLY\",";
  json+="\"receiver_listening\":"; json+=(r.listening?"true":"false");
  json+=",\"recording\":";json+=(e.recording?"true":"false");
  json+=",\"full\":";json+=(e.full?"true":"false");
  json+=",\"generation\":"+std::to_string(e.generation);
  json+=",\"capacity_blocks\":"+std::to_string(e.capacity);
  json+=",\"used_blocks\":"+std::to_string(e.used);
  json+=",\"recorded_bits\":"+std::to_string(e.recorded_bits);
  json+=",\"capture_discontinuities\":"+std::to_string(e.recorded_discontinuities);
  json+=",\"recording_discarded_newest\":"+std::to_string(e.discarded_newest);
  json+=",\"ring_dropped_total\":"+std::to_string(r.sampler.ring_dropped);
  json+=",\"clock_missing_reported_total\":"+std::to_string(r.capture.reported_missing_edges);
  json+=",\"capture_blocks_dropped_total\":"+std::to_string(r.capture.dropped_blocks);
  json+=",\"epoch\":"+std::to_string(r.epoch)+"}";
  httpd_resp_set_hdr(req,"Cache-Control","no-store");
  return reply(req,"application/json",json.c_str());
}

static esp_err_t sync_bench_action_post(httpd_req_t* req) {
  if(!key_ok(req))
    return send_api_error(req,HTTPD_403_FORBIDDEN,"Management key required");
  if(!sync_bench_provider)
    return send_api_error(req,HTTPD_404_NOT_FOUND,"Sync bench receiver unavailable");
  // Intentionally accept only exact small literal commands, no JSON parser,
  // no form fields or unauthenticated GET-triggered recording changes.
  if(req->content_len < 3 || req->content_len > 6)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Expected arm or freeze");
  char action[8]={};
  size_t copied=0;
  while(copied<static_cast<size_t>(req->content_len)) {
    const int n=httpd_req_recv(req,action+copied,
                         static_cast<size_t>(req->content_len)-copied);
    if(n<=0)return send_api_error(req,HTTPD_400_BAD_REQUEST,"Incomplete command");
    copied+=static_cast<size_t>(n);
  }
  bool success=false;
  if(strcmp(action,"arm")==0)success=sync_bench_provider->arm_evidence();
  else if(strcmp(action,"freeze")==0)
    success=sync_bench_provider->freeze_evidence();
  else return send_api_error(req,HTTPD_400_BAD_REQUEST,"Expected arm or freeze");
  if(!success)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,
                          "No active bench RX, not recording, or export busy");
  httpd_resp_set_hdr(req,"Cache-Control","no-store");
  return reply(req,"application/json","{\"ok\":true,\"mode\":\"BENCH_ONLY\"}");
}

static esp_err_t sync_bench_csv_get(httpd_req_t* req) {
  if(!key_ok(req))
    return send_api_error(req,HTTPD_403_FORBIDDEN,"Management key required");
  if(!sync_bench_provider)
    return send_api_error(req,HTTPD_404_NOT_FOUND,"Sync bench receiver unavailable");
  rflink::SyncBitEvidenceStats snapshot{};
  if(!sync_bench_provider->begin_evidence_export(&snapshot))
    return send_api_error(req,HTTPD_400_BAD_REQUEST,
                          "Freeze the bench recording before exporting");
  SyncBenchExportLease lease{sync_bench_provider};
  httpd_resp_set_type(req,"text/csv; charset=utf-8");
  httpd_resp_set_hdr(req,"Cache-Control","no-store");
  httpd_resp_set_hdr(req,"Content-Disposition",
                      "attachment; filename=RFLink_868_SyncBits_Bench.csv");
  char line[720]{};
  int used=snprintf(line,sizeof(line),
    "#schema,rflink-sync-bits-v1\n#radio,868.30 MHz\n#mode,BENCH_ONLY\n"
    "#generation,%lu\n#blocks,%lu\n#capacity,%lu\n"
    "#full,%u\n#recorded_bits,%lu\n"
    "index,epoch,bit_count,first_us,last_us,discontinuity_before,window_end,hex_msb\n",
    static_cast<unsigned long>(snapshot.generation),
    static_cast<unsigned long>(snapshot.used),
    static_cast<unsigned long>(snapshot.capacity),
    unsigned(snapshot.full),static_cast<unsigned long>(snapshot.recorded_bits));
  if(used<=0 || static_cast<size_t>(used)>=sizeof(line))
    return ESP_ERR_INVALID_ARG;
  esp_err_t result=httpd_resp_send_chunk(req,line,static_cast<size_t>(used));
  static constexpr char hex[]="0123456789ABCDEF";
  for(uint32_t i=0; result==ESP_OK && i<snapshot.used; ++i) {
    rflink::ClockedBitBlock block{};
    if(!sync_bench_provider->copy_evidence(i,&block))
      return ESP_FAIL;
    const size_t byte_count=(block.bit_count+7u)/8u;
    used=snprintf(line,sizeof(line),"%lu,%lu,%u,%llu,%llu,%u,%u,",
      static_cast<unsigned long>(i),
      static_cast<unsigned long>(block.epoch),unsigned(block.bit_count),
      static_cast<unsigned long long>(block.first_sample_us),
      static_cast<unsigned long long>(block.last_sample_us),
      unsigned(block.discontinuity_before),unsigned(block.window_end));
    if(used<=0 || static_cast<size_t>(used)+byte_count*2+2>sizeof(line))
      return ESP_ERR_INVALID_ARG;
    size_t pos=static_cast<size_t>(used);
    for(size_t b=0;b<byte_count;++b) {
      line[pos++]=hex[block.bytes[b]>>4];
      line[pos++]=hex[block.bytes[b]&0x0f];
    }
    line[pos++]='\n';
    result=httpd_resp_send_chunk(req,line,pos);
  }
  if(result!=ESP_OK)return result;
  return httpd_resp_send_chunk(req,nullptr,0);
}
#endif  // RFLINK_ENABLE_SYNC_868_BENCH

static esp_err_t mqtt_status_get(httpd_req_t* req){
  rflink::MqttSettings settings{};
  const bool configured=rflink::mqtt_load_settings(&settings);
  char body[400];
  snprintf(body,sizeof(body),
    "{\"configured\":%s,\"connected\":%s,\"tls_supported\":false,"
    "\"password_saved\":%s,\"host\":\"%s\",\"port\":%u}",
    configured?"true":"false",rflink::mqtt_is_connected()?"true":"false",
    configured && settings.password[0]?"true":"false",configured?settings.host:"",
    configured?unsigned(settings.port):0);
  return reply(req,"application/json",body);
}
static esp_err_t mqtt_config_post(httpd_req_t* req){
  if(!key_ok(req))return send_api_error(req,HTTPD_403_FORBIDDEN,"RFLink management key required");
  if(ota_busy.load())return send_api_error(req,HTTPD_400_BAD_REQUEST,"OTA in progress");
  if(req->content_len<=0 || req->content_len>1200)return send_api_error(req,HTTPD_400_BAD_REQUEST,"Invalid JSON size");
  std::string json(static_cast<size_t>(req->content_len),'\0');
  size_t offset=0;int failures=0;
  while(offset<json.size()){
    const int n=httpd_req_recv(req,&json[offset],json.size()-offset);
    if(n==HTTPD_SOCK_ERR_TIMEOUT && ++failures<=5)continue;
    if(n<=0)return ESP_FAIL;
    offset+=static_cast<size_t>(n);failures=0;
  }
  cJSON* obj=cJSON_ParseWithLength(json.data(),json.size());
  if(!obj)return send_api_error(req,HTTPD_400_BAD_REQUEST,"Malformed JSON");
  const auto* host=cJSON_GetObjectItemCaseSensitive(obj,"host");
  const auto* username=cJSON_GetObjectItemCaseSensitive(obj,"username");
  const auto* password=cJSON_GetObjectItemCaseSensitive(obj,"password");
  const auto* port=cJSON_GetObjectItemCaseSensitive(obj,"port");
  const auto* tls=cJSON_GetObjectItemCaseSensitive(obj,"tls");
  bool ok=cJSON_IsString(host)&&cJSON_IsString(username)&&cJSON_IsString(password)&&
          cJSON_IsNumber(port)&&port->valuedouble>=1&&port->valuedouble<=65535&&
          port->valuedouble==static_cast<int>(port->valuedouble)&&cJSON_IsBool(tls)&&cJSON_IsFalse(tls);
  rflink::MqttSettings candidate{};
  if(ok){
    const size_t hn=strlen(host->valuestring),un=strlen(username->valuestring),pn=strlen(password->valuestring);
    ok=hn<sizeof(candidate.host)&&un<sizeof(candidate.username)&&pn<sizeof(candidate.password);
    if(ok){
      memcpy(candidate.host,host->valuestring,hn);
      memcpy(candidate.username,username->valuestring,un);
      memcpy(candidate.password,password->valuestring,pn);
      candidate.port=static_cast<uint16_t>(port->valueint);
      ok=rflink::mqtt_valid_settings(candidate);
    }
  }
  cJSON_Delete(obj);
  if(!ok)return send_api_error(req,HTTPD_400_BAD_REQUEST,"Unsupported or invalid MQTT settings (TLS requires a future verified-certificate build)");
  if(!rflink::mqtt_save_settings(candidate))return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"NVS write failed");
  httpd_resp_set_hdr(req,"Cache-Control","no-store");
  httpd_resp_set_type(req,"application/json");
  httpd_resp_sendstr(req,"{\"ok\":true,\"restart_required\":true}");
  record_web_api(req,rflink::LogCode::web_api_success,200);
  xTaskCreate([](void*){vTaskDelay(pdMS_TO_TICKS(1500));esp_restart();},"mqtt_restart",3072,nullptr,4,nullptr);
  return ESP_OK;
}
// Keep the known-working provisioning form and technical recovery view.
static esp_err_t native_index_get(httpd_req_t* req);
static esp_err_t native_styles_get(httpd_req_t* req){
  return reply(req,"text/css; charset=utf-8",
               rflink::kNativeUiCss);
}
static esp_err_t native_script_get(httpd_req_t* req){
  return reply(req,"application/javascript; charset=utf-8",
               rflink::kNativeUiJs);
}
// Keep the WPA2 provisioning screen for new boards, without any legacy
// radio polling or duplicate Advanced diagnostics.
static esp_err_t provisioning_index_get(httpd_req_t* req){
  constexpr const char* page=R"RFHTML(<!doctype html><html lang="nl">
<head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>RFLink · Wi-Fi installatie</title>
<style>body{font:15px/1.6 system-ui;max-width:540px;margin:35px auto;padding:20px;background:#101d28;color:#e9f2f5}
section{background:#14242f;border:1px solid #34515d;border-radius:14px;padding:22px}
h1{margin:0 0 8px}p{color:#a5b8c3}label{display:block;margin:15px 0 4px}
input{display:block;box-sizing:border-box;width:100%;padding:11px;background:#0b1c27;color:#fff;border:1px solid #3b5764;border-radius:8px}
button{background:#35b8ba;border:0;border-radius:9px;padding:12px 20px;margin-top:18px;font-weight:700}
</style></head><body><section><h1>RFLink Universal</h1>
<p>Initial setup: connect this board to your Wi-Fi network. The temporary setup access point is disabled after saving and restarting.</p>
<form method="post" action="/setup">
<label>Wi-Fi SSID<input name="ssid" maxlength="32" required></label>
<label>Wi-Fi password<input name="pass" type="password" maxlength="63"></label>
<label>OTA administrator password (12–64 characters)<input name="admin" type="password" minlength="12" maxlength="64" required></label>
<button type="submit">Save and restart</button></form></section></body></html>)RFHTML";
  return reply(req,"text/html; charset=utf-8",page);
}
static esp_err_t native_redirect_get(httpd_req_t* req){
  // Redirect stale bookmarks rather than starting old /rflink API polling.
  httpd_resp_set_status(req,"302 Found");
  httpd_resp_set_hdr(req,"Location","/");
  return reply(req,"text/plain; charset=utf-8","RFLink has moved to /");
}
static esp_err_t setup_post(httpd_req_t* req){
  if(!provisioning)return send_api_error(req,HTTPD_403_FORBIDDEN,"Already configured");
  if(req->content_len<=0||req->content_len>MAX_FORM)return send_api_error(req,HTTPD_400_BAD_REQUEST,"Bad form size");
  std::string body(req->content_len,'\0');size_t off=0;
  while(off<body.size()){int n=httpd_req_recv(req,&body[off],body.size()-off);if(n<=0)return ESP_FAIL;off+=n;}
  auto ssid=field(body,"ssid"),password=field(body,"pass"),admin=field(body,"admin");
  if(ssid.empty()||ssid.size()>32||password.size()>63||admin.size()<12||admin.size()>64)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Invalid SSID/password/admin length");
  nvs_handle_t h;
  if(nvs_open("rf_net",NVS_READWRITE,&h)!=ESP_OK)return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"NVS unavailable");
  auto e=nvs_set_str(h,"ssid",ssid.c_str());
  if(e==ESP_OK)e=nvs_set_str(h,"pass",password.c_str());
  if(e==ESP_OK)e=nvs_set_str(h,"update_key",admin.c_str());
  if(e==ESP_OK)e=nvs_commit(h);
  nvs_close(h);
  if(e!=ESP_OK)return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,"NVS write error");
  httpd_resp_sendstr(req,"Saved. Device will restart. Open its IP on your WiFi network.");
  xTaskCreate([](void*){vTaskDelay(pdMS_TO_TICKS(1000));esp_restart();},"setup_restart",3072,nullptr,4,nullptr);
  return ESP_OK;
}
static esp_err_t ota_post(httpd_req_t* req){
  if(!key_ok(req))return send_api_error(req,HTTPD_403_FORBIDDEN,"Update password required");

  const auto ota_layout=inspect_ota_layout();
  // Select the other physical slot by its known flash address. With only
  // one live OTA partition the round-robin helper may return the running app.
  // Never overwrite the executing firmware or erase its NVS to fix this.
  if(!ota_layout.plan.safe || !ota_layout.target) {
    ESP_LOGE(TAG,"OTA preflight rejected: %s count=%u running=0x%lx",
             ota_layout.plan.reason,ota_layout.count,
             static_cast<unsigned long>(ota_layout.running?
                                        ota_layout.running->address:0));
    return send_api_error(req,HTTPD_400_BAD_REQUEST,
      "OTA blocked: no safe inactive partition. Check actual flash partition "
      "table; full USB recovery may be required. Running firmware unchanged.");
  }
  const esp_partition_t* next=ota_layout.target;
  ESP_LOGI(TAG,"OTA partition preflight: running=%s @0x%lx target=%s @0x%lx count=%u",
           ota_layout.running->label,
           static_cast<unsigned long>(ota_layout.running->address),
           next->label,static_cast<unsigned long>(next->address),ota_layout.count);
  if(req->content_len<256 || static_cast<size_t>(req->content_len)>next->size ||
     static_cast<size_t>(req->content_len)>MAX_IMAGE)
    return send_api_error(req,HTTPD_400_BAD_REQUEST,"Invalid image length for OTA slot");
  if(ota_busy.exchange(true))return send_api_error(req,HTTPD_400_BAD_REQUEST,"Update in progress");
  rflink::status_led_set_ota_active(true);
  esp_ota_handle_t h=0;
  esp_err_t e=esp_ota_begin(next,req->content_len,&h);
  if(e!=ESP_OK) {
    ota_busy=false;
    rflink::status_led_set_ota_active(false);
    rflink::status_led_signal_error();
    ESP_LOGE(TAG,"OTA begin failed: %s running=0x%lx target=0x%lx",
             esp_err_to_name(e),static_cast<unsigned long>(ota_layout.running->address),
             static_cast<unsigned long>(next->address));
    return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,
                                esp_err_to_name(e));
  }
  size_t received=0;uint8_t buffer[2048];int timeout_count=0;
  while(e==ESP_OK && received<(size_t)req->content_len){
    int n=httpd_req_recv(req,(char*)buffer,std::min(sizeof(buffer),(size_t)req->content_len-received));
    if(n==HTTPD_SOCK_ERR_TIMEOUT){if(++timeout_count<10)continue;e=ESP_ERR_TIMEOUT;break;}
    if(n<=0){e=ESP_FAIL;break;}timeout_count=0;
    if(received==0 && buffer[0]!=0xE9){e=ESP_ERR_INVALID_ARG;break;}
    e=esp_ota_write(h,buffer,n);
    received+=n;
  }
  if(e==ESP_OK)e=esp_ota_end(h);
  else if(h)esp_ota_abort(h);
  if(e==ESP_OK){
    // Reject a valid ESP32 app from a different project before activating it.
    esp_app_desc_t candidate{};
    const esp_app_desc_t* running=esp_app_get_description();
    e=esp_ota_get_partition_description(next,&candidate);
    if(e==ESP_OK && !rflink::native_ota_identity_accepted(
         candidate.project_name,sizeof(candidate.project_name),
         candidate.version,sizeof(candidate.version))){
      ESP_LOGE(TAG,"OTA candidate rejected: project/board identity mismatch");
      e=ESP_ERR_INVALID_ARG;
    }
    // Cross-check metadata of the running firmware, too. This deliberately
    // prevents OTA from an incompatible development build to the native N16R8
    // track. It does not establish cryptographic image authenticity.
    if(e==ESP_OK && !rflink::native_ota_identity_accepted(
         running->project_name,sizeof(running->project_name),
         running->version,sizeof(running->version))) {
      ESP_LOGE(TAG,"Running image does not belong to the N16R8 native track");
      e=ESP_ERR_INVALID_STATE;
    }
  }
  if(e==ESP_OK){
    esp_app_desc_t candidate{};
    e=esp_ota_get_partition_description(next,&candidate);
    if(e==ESP_OK && !rflink::same_board_profile_for_ota(
        esp_app_get_description()->version,sizeof(esp_app_get_description()->version),
        candidate.version,sizeof(candidate.version))){
      ESP_LOGE(TAG,"OTA refused: board pinout or SPI speed differs from running image");
      e=ESP_ERR_INVALID_ARG;
    }
  }
  if(e==ESP_OK){
    // esp_ota_set_boot_partition validates the app image. Hardware revision must be
    // validated separately before this becomes an official migration route.
    e=esp_ota_set_boot_partition(next);
  }
  // Once a new boot slot has been selected, refuse another upload until
  // the scheduled reboot. A second upload could otherwise clobber the slot.
  if(e!=ESP_OK){
    ota_busy=false;
    rflink::status_led_set_ota_active(false);
    rflink::status_led_signal_error();
    ESP_LOGE(TAG,"OTA failure: %s",esp_err_to_name(e));
    return send_api_error(req,HTTPD_500_INTERNAL_SERVER_ERROR,esp_err_to_name(e));
  }
  record_web_api(req,rflink::LogCode::web_api_success,200);
  httpd_resp_sendstr(req,"Update geschreven. Opnieuw opstarten...");
  xTaskCreate([](void*){vTaskDelay(pdMS_TO_TICKS(1500));esp_restart();},"ota_restart",3072,nullptr,4,nullptr);
  return ESP_OK;
}
// Wi-Fi diagnostics omit credentials and keep event records bounded.
static void event_handler(void*,esp_event_base_t base,int32_t id,void* data){
  const uint32_t now=static_cast<uint32_t>(esp_timer_get_time()/1000);
  if(base==WIFI_EVENT && id==WIFI_EVENT_STA_START){
    ESP_LOGI(TAG,"Wi-Fi STA started; connecting (waiting for authentication and DHCP)");
    esp_wifi_connect();
  }else if(base==WIFI_EVENT && id==WIFI_EVENT_STA_CONNECTED){
    ESP_LOGI(TAG,"Wi-Fi associated with access point; waiting for DHCP IPv4");
  }else if(base==WIFI_EVENT && id==WIFI_EVENT_STA_DISCONNECTED){
    const auto* disconnected=static_cast<const wifi_event_sta_disconnected_t*>(data);
    const unsigned reason=disconnected?static_cast<unsigned>(disconnected->reason):0u;
    sta_connected=false;
    rflink::status_led_set_wifi_connected(false);
    ESP_LOGW(TAG,"Wi-Fi disconnected: reason=%u; reconnecting",reason);
    if(log_provider)log_provider->push(rflink::LogStream::system,
      rflink::LogCode::wifi_disconnected,now,rflink::kAnyRadio,rflink::LogSeverity::warning,
      0,static_cast<int32_t>(reason));
    esp_wifi_connect();
  }else if(base==IP_EVENT && id==IP_EVENT_STA_GOT_IP){
    const auto* got=static_cast<const ip_event_got_ip_t*>(data);
    sta_connected=true;
    rflink::status_led_set_wifi_connected(true);
    rflink::time_service_start(); // Nonblocking; later SNTP callbacks update UTC

    if(got){
      const auto& ip=got->ip_info;
      ESP_LOGI(TAG,"Wi-Fi READY: IP=" IPSTR " subnet=" IPSTR " gateway=" IPSTR
        " | Web http://" IPSTR "/ | API http://" IPSTR "/api/status",
        IP2STR(&ip.ip),IP2STR(&ip.netmask),IP2STR(&ip.gw),IP2STR(&ip.ip),IP2STR(&ip.ip));
      if(log_provider)log_provider->push(rflink::LogStream::system,
        rflink::LogCode::wifi_connected,now,rflink::kAnyRadio,rflink::LogSeverity::info,
        0,static_cast<int32_t>(ip.ip.addr));
    }else{
      ESP_LOGI(TAG,"Wi-Fi connected and IPv4 assigned; use /api/status to check address");
    }
  }
}
static esp_err_t native_index_get(httpd_req_t* req){
  // A fresh board must still expose the original Wi-Fi + OTA-key provisioning
  // form until the device has credentials. No false empty setup page.
  if(provisioning)return provisioning_index_get(req);
  return reply(req,"text/html; charset=utf-8",
               rflink::kNativeUiHtml);
}
// Log migration mistakes with bounded URL/referrer metadata. Not a
// legacy API compatibility layer and never expose query-string secrets.
static esp_err_t native_unknown_uri(httpd_req_t* req,httpd_err_code_t error){
  if(error==HTTPD_404_NOT_FOUND && req &&
     strncmp(req->uri,"/rflink/",8)==0){
    char path[96]{},referer[96]{},agent[64]{};
    snprintf(path,sizeof(path),"%.95s",req->uri);
    path[strcspn(path,"?#")]=0;
    if(httpd_req_get_hdr_value_str(req,"Referer",referer,sizeof(referer))==ESP_OK)
      referer[strcspn(referer,"?#")]=0;
    if(httpd_req_get_hdr_value_str(req,"User-Agent",agent,sizeof(agent))!=ESP_OK)
      agent[0]=0;
    ESP_LOGW(TAG,"Legacy API 404: path=%s referer=%s agent=%s",
             path,referer[0]?referer:"(none)",agent[0]?agent:"(none)");
    return send_api_error(req,HTTPD_404_NOT_FOUND,
              "Legacy RFLink API unavailable: native UI is / and API is /api/");
  }
  return send_api_error(req,HTTPD_404_NOT_FOUND,"Not Found");
}
static bool start_http(){
  httpd_config_t cfg=HTTPD_DEFAULT_CONFIG();
  // The httpd server also performs diagnostic export and OTA. Keep headroom
  // for ESP-IDF HTTP internals and callback frames, even under heavy RX.
  cfg.stack_size=16384;cfg.max_uri_handlers=31;cfg.recv_wait_timeout=10;
  esp_err_t result=httpd_start(&server,&cfg);
  if(result!=ESP_OK){ESP_LOGE(TAG,"HTTP server failed: %s",esp_err_to_name(result));return false;}
  httpd_uri_t root={};root.uri="/";root.method=HTTP_GET;root.handler=native_index_get;
  httpd_uri_t advanced{};advanced.uri="/advanced";advanced.method=HTTP_GET;advanced.handler=native_redirect_get;
  httpd_uri_t legacy{};legacy.uri="/rflink";legacy.method=HTTP_GET;legacy.handler=native_redirect_get;
  httpd_uri_t legacy_slash{};legacy_slash.uri="/rflink/";legacy_slash.method=HTTP_GET;legacy_slash.handler=native_redirect_get;
  httpd_uri_t styles{};styles.uri="/app.css";styles.method=HTTP_GET;styles.handler=native_styles_get;
  httpd_uri_t script{};script.uri="/app.js";script.method=HTTP_GET;script.handler=native_script_get;
  httpd_uri_t provision={};provision.uri="/setup";provision.method=HTTP_POST;provision.handler=setup_post;
  httpd_uri_t ota={};ota.uri="/api/ota";ota.method=HTTP_POST;ota.handler=ota_post;
  httpd_uri_t status{};status.uri="/api/status";status.method=HTTP_GET;status.handler=status_get;
  httpd_uri_t crashes{};crashes.uri="/api/diagnostics/crashes";crashes.method=HTTP_GET;crashes.handler=crashes_get;
  httpd_uri_t console{};console.uri="/api/diagnostics/console";console.method=HTTP_GET;console.handler=console_get;
  httpd_uri_t raw_capture{};raw_capture.uri="/api/radio/capture";raw_capture.method=HTTP_GET;raw_capture.handler=raw_capture_get;
  httpd_uri_t logs{};logs.uri="/api/logs";logs.method=HTTP_GET;logs.handler=logs_get;
  httpd_uri_t log_detail{};log_detail.uri="/api/logs/detail";log_detail.method=HTTP_GET;log_detail.handler=log_detail_get;
  httpd_uri_t logs_csv{};logs_csv.uri="/api/logs.csv";logs_csv.method=HTTP_GET;logs_csv.handler=logs_csv_async_get;
  httpd_uri_t web_ui{};web_ui.uri="/api/logs/ui";web_ui.method=HTTP_POST;web_ui.handler=web_ui_event_post;
  httpd_uri_t log_conf_get{};log_conf_get.uri="/api/logs/config";log_conf_get.method=HTTP_GET;log_conf_get.handler=log_config_get;
  httpd_uri_t log_conf_post{};log_conf_post.uri="/api/logs/config";log_conf_post.method=HTTP_POST;log_conf_post.handler=log_config_post;
  httpd_uri_t led_get{};led_get.uri="/api/led";led_get.method=HTTP_GET;led_get.handler=led_config_get;
  httpd_uri_t led_post{};led_post.uri="/api/led";led_post.method=HTTP_POST;led_post.handler=led_config_post;
  httpd_uri_t events{};events.uri="/api/events";events.method=HTTP_GET;events.handler=events_get;
  httpd_uri_t events_csv{};events_csv.uri="/api/events.csv";events_csv.method=HTTP_GET;events_csv.handler=events_csv_get;
  httpd_uri_t mqtt_get{};mqtt_get.uri="/api/mqtt/status";mqtt_get.method=HTTP_GET;mqtt_get.handler=mqtt_status_get;
  httpd_uri_t mqtt_post{};mqtt_post.uri="/api/mqtt/config";mqtt_post.method=HTTP_POST;mqtt_post.handler=mqtt_config_post;
  httpd_uri_t decoder_manage{};decoder_manage.uri="/api/decoders/manage";decoder_manage.method=HTTP_POST;decoder_manage.handler=decoder_manage_post;
  if(httpd_register_uri_handler(server,&root)!=ESP_OK ||
     httpd_register_uri_handler(server,&advanced)!=ESP_OK ||
     httpd_register_uri_handler(server,&legacy)!=ESP_OK ||
     httpd_register_uri_handler(server,&legacy_slash)!=ESP_OK ||
     httpd_register_uri_handler(server,&styles)!=ESP_OK ||
     httpd_register_uri_handler(server,&script)!=ESP_OK ||
     httpd_register_uri_handler(server,&provision)!=ESP_OK ||
     httpd_register_uri_handler(server,&ota)!=ESP_OK ||
     httpd_register_uri_handler(server,&status)!=ESP_OK ||
     httpd_register_uri_handler(server,&crashes)!=ESP_OK ||
     httpd_register_uri_handler(server,&console)!=ESP_OK ||
     httpd_register_uri_handler(server,&raw_capture)!=ESP_OK ||
     httpd_register_uri_handler(server,&logs)!=ESP_OK ||
     httpd_register_uri_handler(server,&log_detail)!=ESP_OK ||
     httpd_register_uri_handler(server,&logs_csv)!=ESP_OK ||
     httpd_register_uri_handler(server,&web_ui)!=ESP_OK ||
     httpd_register_uri_handler(server,&log_conf_get)!=ESP_OK ||
     httpd_register_uri_handler(server,&log_conf_post)!=ESP_OK ||
     httpd_register_uri_handler(server,&led_get)!=ESP_OK ||
     httpd_register_uri_handler(server,&led_post)!=ESP_OK ||
     httpd_register_uri_handler(server,&events)!=ESP_OK ||
     httpd_register_uri_handler(server,&events_csv)!=ESP_OK ||
     httpd_register_uri_handler(server,&mqtt_get)!=ESP_OK ||
     httpd_register_uri_handler(server,&mqtt_post)!=ESP_OK ||
     httpd_register_uri_handler(server,&decoder_manage)!=ESP_OK ||
     httpd_register_err_handler(server,HTTPD_404_NOT_FOUND,&native_unknown_uri)!=ESP_OK){
    httpd_stop(server);server=nullptr;return false;
  }
#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
  httpd_uri_t sync_get{};sync_get.uri="/api/diagnostics/868-sync";
  sync_get.method=HTTP_GET;sync_get.handler=sync_bench_status_get;
  httpd_uri_t sync_post{};sync_post.uri="/api/diagnostics/868-sync";
  sync_post.method=HTTP_POST;sync_post.handler=sync_bench_action_post;
  httpd_uri_t sync_csv{};sync_csv.uri="/api/diagnostics/868-sync.csv";
  sync_csv.method=HTTP_GET;sync_csv.handler=sync_bench_csv_get;
  httpd_uri_t replay_get{};replay_get.uri="/api/diagnostics/868-replay";
  replay_get.method=HTTP_GET;replay_get.handler=sync868_replay_get;
  httpd_uri_t replay_post{};replay_post.uri="/api/diagnostics/868-replay";
  replay_post.method=HTTP_POST;replay_post.handler=sync868_replay_post;
  if(httpd_register_uri_handler(server,&sync_get)!=ESP_OK ||
     httpd_register_uri_handler(server,&sync_post)!=ESP_OK ||
     httpd_register_uri_handler(server,&sync_csv)!=ESP_OK ||
     httpd_register_uri_handler(server,&replay_get)!=ESP_OK ||
     httpd_register_uri_handler(server,&replay_post)!=ESP_OK) {
    httpd_stop(server);server=nullptr;return false;
  }
#endif
  return true;
}
} // namespace
void rflink_install_console_capture(){
  if(!console_capture_installed){
    // Set once, in app_main before any project startup actions.
    console_boot_id=esp_random();
    previous_log_writer=esp_log_set_vprintf(console_vprintf);
    console_capture_installed=true;
  }
}
void rflink_set_manager_provider(rflink::RadioManager* manager) { manager_provider=manager; }
void rflink_set_sync_868_bench_provider(rflink::Cc1101Sync868BenchRx* receiver) {
#if defined(RFLINK_ENABLE_SYNC_868_BENCH) && RFLINK_ENABLE_SYNC_868_BENCH
  sync_bench_provider=receiver;
#else
  (void)receiver;
#endif
}
void rflink_publish_radio_providers(){
  radio_providers_published.store(true,std::memory_order_release);
}
void rflink_publish_startup_complete(){
  startup_complete_published.store(true,std::memory_order_release);
}
void rflink_set_radio_snapshot(bool spi_ok,const bool present[3]){
  spi_bus_ready=spi_ok;
  for(int i=0;i<3;i++)detected_radio[i]=present[i];
}
bool rflink_start_web_ota(){
  char ssid[33]={0},pass[64]={0};
  provisioning=!read_credentials(ssid,sizeof(ssid),pass,sizeof(pass));
  ESP_ERROR_CHECK(esp_netif_init());ESP_ERROR_CHECK(esp_event_loop_create_default());
  wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
  if(provisioning){
    access_point=esp_netif_create_default_wifi_ap();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    wifi_config_t w={};strcpy((char*)w.ap.ssid,"RFLink-Setup");w.ap.ssid_len=12;
    // Generated per-boot password, visible on serial console; no open AP.
    auto ap_password=random_hex(8);strncpy((char*)w.ap.password,ap_password.c_str(),sizeof(w.ap.password)-1);
    w.ap.authmode=WIFI_AUTH_WPA2_PSK;w.ap.max_connection=1;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP,&w));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGW(TAG,"SETUP AP SSID=RFLink-Setup password=%s; open http://192.168.4.1",ap_password.c_str());
  }else{
    station=esp_netif_create_default_wifi_sta();
    rflink_set_dhcp_hostname(station);
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,&event_handler,nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,IP_EVENT_STA_GOT_IP,&event_handler,nullptr));
    wifi_config_t w={};strncpy((char*)w.sta.ssid,ssid,sizeof(w.sta.ssid));strncpy((char*)w.sta.password,pass,sizeof(w.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA,&w));
    ESP_ERROR_CHECK(esp_wifi_start());
  }
  const bool web_ready=start_http();
  if(!provisioning && web_ready) {
    // A native board can announce itself before a Builder device is
    // configured or Home Assistant is even reachable. mDNS is optional.
    (void)rflink_start_service_discovery();
  }
  ESP_LOGI(TAG,"RFLink HTTP API: %s (port 80, endpoint /api/status)",web_ready?"ready":"NOT AVAILABLE");
  return web_ready;
}

void rflink_set_rx_stats_provider(rflink::PacketRx868* receiver) { rx_stats_provider=receiver; }
void rflink_set_fifo_stream_provider(rflink::FifoStreamRx868* receiver) { fifo_stream_provider=receiver; }
void rflink_set_sync_868_live_provider(rflink::Sync868LiveDecoder* decoder) {
  sync_live_provider=decoder;
}

void rflink_set_ook_stats_providers(rflink::OokPulseReceiver* a, rflink::OokPulseReceiver* b){ook_stats_a=a;ook_stats_b=b;}

void rflink_set_decoder_stats_provider(rflink::NativeDecoder* decoder){decoder_stats_provider=decoder;}
void rflink_set_decoder_library_provider(const rflink::UserLibrary* library,bool installed,uint32_t generation){
  decoder_library_provider=library;decoder_library_installed=installed;decoder_boot_generation=generation;
}

void rflink_set_rx_worker_cycles_provider(const std::atomic<uint32_t>* counter){worker_cycles_provider=counter;}
void rflink_set_universal_migration_provider(const rflink::universal::MigrationTelemetry* telemetry){migration_provider=telemetry;}

void rflink_set_spi_stats_provider(const rflink::Cc1101SpiBus* bus){spi_provider=bus;}

void rflink_set_log_store_provider(rflink::LogStore* logs) { log_provider=logs; }
void rflink_set_detail_store_provider(rflink::DetailStore* details) { detail_provider=details; }
