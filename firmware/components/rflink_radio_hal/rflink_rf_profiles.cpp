#include "rflink_rf_profiles.hpp"
#include <array>
namespace rflink {
namespace {
// Explicit CC1101 register map (datasheet): PKTLEN=0x06,
// PKTCTRL1=0x07, PKTCTRL0=0x08. Previous Stage 5 had these shifted.
// ESPHome 2026.9 + archived Radio Gaga v0.6.6 868.2999 MHz 2-FSK
// receiver settings. C++ split_float rounds 203 kHz -> MDMCFG4 0x8A
// and 50 kHz FSK deviation -> DEVIATN 0x50 on a 26 MHz crystal.
// Preserve native FIFO polling and continuous RX-after-packet policy:
// IOCFG0=0x06 (not ESPHome GDO0=0x01), MCSM1=0x3C (not 0x30).
// The native RX owner/PLL, CHIP_RDYn, FIFO recover and diagnostics remain.
constexpr RegisterSetting kItho868[] = {
 {0x00,0x0d}, {0x02,0x06}, {0x03,0x0f},
 {0x04,0xab}, {0x05,0xfe}, {0x06,63}, {0x07,0x00}, {0x08,0x00},
 {0x0b,0x06}, {0x0c,0x00},
 {0x10,0x8a}, {0x11,0x83}, {0x12,0x02},
 {0x13,0x22}, {0x14,0xf8}, {0x15,0x50},
 {0x16,0x07}, {0x17,0x3c}, {0x18,0x14},
 {0x19,0x36}, {0x1a,0x6c},
 {0x1b,0xc7}, {0x1c,0x00}, {0x1d,0xb1}
};
// Receive-only *candidate* bench modem. Values follow the old 868 Itho
// 2-FSK symbol rate/filter/deviation but disable hardware sync framing and
// route demodulated data and clock to GDO0/GDO2. This is an UNVALIDATED RF
// hypothesis: it must not replace the packet FIFO profile at normal boot.
// IOCFG2 (0x00) = 0x0B clock, IOCFG0 (0x02) = 0x0C data.
// PKTCTRL0 (0x08) = 0x10 synchronous serial, MDMCFG2 (0x12) = 0x00
// without hardware sync gating. Never claim Itho/RAMSES compatibility yet.
constexpr RegisterSetting kSync868Bench[] = {
 {0x00,0x0b}, {0x02,0x0c}, {0x03,0x0f},
 {0x04,0xab}, {0x05,0xfe}, {0x06,63}, {0x07,0x00}, {0x08,0x10},
 {0x0b,0x06}, {0x0c,0x00},
 {0x10,0x8a}, {0x11,0x83}, {0x12,0x00},
 {0x13,0x22}, {0x14,0xf8}, {0x15,0x50},
 {0x16,0x07}, {0x17,0x3c}, {0x18,0x14},
 {0x19,0x36}, {0x1a,0x6c},
 {0x1b,0xc7}, {0x1c,0x00}, {0x1d,0xb1}
};
// Continuous FIFO candidate; no hardware sync/CRC/Manchester/whitening.
constexpr RegisterSetting kStream[]={
 {0x00,0x0e}, {0x02,0x00}, {0x03,0x03}, // GDO2 carrier sense, GDO0 RX threshold (16 bytes)
 {0x04,0xab}, {0x05,0xfe}, {0x06,0xff}, {0x07,0x00}, {0x08,0x02},
 {0x0b,0x06}, {0x0c,0x00},
 {0x10,0x8a}, {0x11,0x83}, {0x12,0x00},
 {0x13,0x22}, {0x14,0xf8}, {0x15,0x50},
 {0x16,0x07}, {0x17,0x3c}, {0x18,0x14},
 {0x19,0x36}, {0x1a,0x6c}, {0x1b,0xc7}, {0x1c,0x00}, {0x1d,0xb1}
};
// Radio Gaga v0.6.6 used ESPHome cc1101 defaults (2026.9) on both
// independent asynchronous 433 OOK / GDO2 receivers. Stage 9's native
// profile inadvertently used ~115 kbps and the chip-reset IF rather than
// ESPHome's 5000 baud and 153 kHz IF. These settings also influence ASK/OOK
// modem behavior *before* RMT sees the pulse train.
// See: esphome/components/cc1101/{__init__.py,cc1101.cpp,cc1101defs.h}
// at ESPHome tag 2026.9.0, and archived v0.6.6 rflink-universal.yaml.
// 26 MHz XTAL: MDMCFG4=0x87, MDMCFG3=0x93 => ~4996 baud; FSCTRL1=0x06
// => 152.3 kHz IF. ASK/OOK target=42 dB, default LNA gain, DVGA -3;
// LNA priority=false, ASK filter length=8dB, wait=32, hyst=medium.
// Preserve native async GDO mapping, RX-safe GDO0, calibration, CCA and
// TX-mode policy; this is *not* a blind ESPHome register-table import.
// On-air verification with known 433.92/433.42 sources remains mandatory.
constexpr RegisterSetting kOok433[] = {
 {0x00,0x0d}, {0x02,0x2e},
 {0x06,0xff}, {0x07,0x04}, {0x08,0x30},
 {0x0b,0x06}, // FSCTRL1: 153 kHz ESPHome IF (not reset 0x0f)
 {0x10,0x87}, {0x11,0x93}, {0x12,0x30},
 {0x15,0x00}, {0x17,0x00}, {0x18,0x18},
 {0x1b,0xc7}, {0x1c,0x00}, {0x1d,0xb1}
};
// Retained from the v0.6.6 lab TX configuration. Not yet hardware-validated
// in native ESP-IDF. The reserved bit of DEVIATN must remain clear.
constexpr UartTxPreset kRamsesUart{38400, 0x30, 0x5a, 0x83, 0x00, 0x40};
// Conservative LAB-only PA presets, not a product power calibration.
// ASK needs off/on entries; for packet FSK one entry is used.
constexpr uint8_t kOokPa[] = {0x00,0x60};
constexpr uint8_t kPacketPa[] = {0x60};
constexpr std::array<RfProfile,7> kProfiles{{
 {RfProfileId::itho_868_packet,"Itho 868 packet",868299900,Modulation::fsk2,RxTransport::packet_fifo,TxTransport::gdo_uart,kItho868,sizeof(kItho868)/sizeof(kItho868[0]),63,nullptr,nullptr,0},
 {RfProfileId::ramses_868_packet,"RAMSES-II 868",868299900,Modulation::fsk2,RxTransport::packet_fifo,TxTransport::gdo_uart,nullptr,0,0,&kRamsesUart,nullptr,0},
 {RfProfileId::ook_43342_pulses,"433.42 pulse RX",433420000,Modulation::ook,RxTransport::gdo_rmt,TxTransport::gdo_rmt,kOok433,sizeof(kOok433)/sizeof(kOok433[0]),0,nullptr,kOokPa,sizeof(kOokPa)},
 {RfProfileId::ook_43392_pulses,"433.92 pulse RX",433920000,Modulation::ook,RxTransport::gdo_rmt,TxTransport::gdo_rmt,kOok433,sizeof(kOok433)/sizeof(kOok433[0]),0,nullptr,kOokPa,sizeof(kOokPa)},
 {RfProfileId::packet_868_bench,"868 fixed FIFO TX BENCH",868299900,Modulation::fsk2,RxTransport::packet_fifo,TxTransport::packet_fifo,kItho868,sizeof(kItho868)/sizeof(kItho868[0]),16,nullptr,kPacketPa,sizeof(kPacketPa)},
 {RfProfileId::sync_868_bench,"868 fixed synchronous DATA+CLOCK BENCH",868299900,Modulation::fsk2,RxTransport::gdo_sync,TxTransport::gdo_uart,kSync868Bench,sizeof(kSync868Bench)/sizeof(kSync868Bench[0]),0,nullptr,nullptr,0},
 {RfProfileId::stream_868_rx,"868 continuous FIFO RX",868299900,Modulation::fsk2,RxTransport::fifo_stream,TxTransport::gdo_uart,kStream,sizeof(kStream)/sizeof(kStream[0]),0,nullptr,nullptr,0}
}};
}
const RfProfile& rf_profile(RfProfileId id) {
  const auto idx=static_cast<size_t>(id);
  return kProfiles[idx<kProfiles.size()?idx:0];
}
bool profile_compatible_with_radio(const RfProfile& p, RadioId radio) {
  const auto idx=static_cast<size_t>(radio);
  if(idx>=kRadioPins.size()) return false;
  const auto& hw=kRadioPins[idx];
  return p.frequency_hz==hw.frequency_hz ||
      (radio==RadioId::rf86830 && p.frequency_hz==868299900);
}
bool profile_has_registers(const RfProfile& p) {
  return p.modem_registers != nullptr && p.register_count > 0;
}
bool uart_tx_preset_valid(const RfProfile& p) {
  const auto* t = p.uart_tx;
  return p.tx_transport == TxTransport::gdo_uart && t &&
    t->baud >= 1200 && t->baud <= 115200 &&
    t->pktctrl0 == 0x30 && (t->deviatn & 0x08u) == 0;
}
bool rmt_tx_preset_valid(const RfProfile& p) {
  return p.tx_transport==TxTransport::gdo_rmt && p.modulation==Modulation::ook &&
    profile_has_registers(p) && p.pa_table && p.pa_table_len==2;
}
bool packet_tx_preset_valid(const RfProfile& p) {
  return p.tx_transport==TxTransport::packet_fifo &&
    profile_has_registers(p) && p.pa_table && p.pa_table_len==1 &&
    p.packet_length>=1 && p.packet_length<=63;
}
uint32_t cc1101_frequency_word(uint32_t hz) {
  return static_cast<uint32_t>((static_cast<uint64_t>(hz)<<16)/26000000u);
}
}
