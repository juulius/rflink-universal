#pragma once
// Independently implemented receive-only timing decoders. Protocol facts:
// ESPHome ByronSX protocol documentation (8 address + 4 command bits):
// https://api-docs.esphome.io/byronsx__protocol_8cpp_source
// Doorbell32 PWM and repetition:
// https://kat.karazajac.io/doorbell32.html
// No upstream implementation copied. No checksum, TX, device enrollment,
// hardware configuration, heap allocation, or public payload disclosure.
#include <cstddef>
#include <cstdint>

namespace rflink { namespace doorbell433 {
enum class Protocol : uint8_t { none, byron_sx, doorbell32 };
struct Frame {
  Protocol protocol=Protocol::none;
  uint32_t bits=0; // private transient comparison only
};
inline bool width(int32_t sample, int32_t nominal, int32_t tolerance) {
  return sample>=nominal-tolerance && sample<=nominal+tolerance;
}
// Decoder input may include the RMT worker's synthetic 5 ms idle space.
// It is not evidence of the physical guard duration. Exact frame shape
// only; do not scan arbitrary offsets, invert polarity or guess missing bits.
inline Frame decode(const int32_t* p,size_t n,uint32_t frequency) {
  if(!p || frequency!=433920000u)return {};
  if(n==25 || n==26) {
    if(!width(p[0],333,83) || (n==26 && p[25]>-3000))return {};
    uint32_t data=0;
    for(size_t i=0;i<12;++i) {
      const auto gap=p[1+2*i], mark=p[2+2*i];
      const bool one=width(gap,-666,166)&&width(mark,333,83);
      const bool zero=width(gap,-333,83)&&width(mark,666,166);
      if(one==zero)return {};
      data=(data<<1)|uint32_t(one);
    }
    return {Protocol::byron_sx,data};
  }
  if(n!=65 && n!=66)return {};
  if(!width(p[64],515,199) || (n==66 && p[65]>-3090))return {};
  uint32_t data=0;
  for(size_t i=0;i<32;++i) {
    const auto mark=p[2*i], gap=p[2*i+1];
    const bool zero=width(mark,515,199)&&width(gap,-1545,399);
    const bool one=width(mark,1545,399)&&width(gap,-515,199);
    if(one==zero)return {};
    data=(data<<1)|uint32_t(one);
  }
  if(!data)return {}; // reference repeat check excludes all-zero code
  return {Protocol::doorbell32,data};
}
// A bounded same-radio observation, not authentication or an action counter.
// Consumer uptime is not RF boundary time; there is no epoch in this API.
// No clock means no repeat claim. No stored payload leaves this object.
struct RepeatObservation {
  Frame previous{};
  uint32_t at_ms=0;
  bool seen=false;
  bool observe(Frame frame,uint32_t now,bool has_clock) {
    const bool repeat=has_clock && seen && frame.protocol!=Protocol::none &&
      frame.protocol==previous.protocol && frame.bits==previous.bits &&
      uint32_t(now-at_ms)<=300u;
    if(frame.protocol!=Protocol::none && has_clock) {
      previous=frame;at_ms=now;seen=true;
    } else {previous={};seen=false;}
    return repeat;
  }
};
}} // namespace rflink::doorbell433
