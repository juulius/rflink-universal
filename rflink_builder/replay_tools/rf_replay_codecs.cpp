// Offline RFLink 868 MHz replay adapter. Deliberately links the SAME
// RAMSES-II and Itho source files as native firmware, without radio, SPI or TX.
// FIFO and SYNC lines contain 63 bytes; CARRIER lines contain 1..384 bytes.
// Outputs one small JSON verdict per line; no device addresses or raw secrets.
#include "rflink_ramses_codec.hpp"
#include "rflink_itho_codec.hpp"
#include "rflink_sync868_replay.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
constexpr size_t kPacketBytes=63;
constexpr uint8_t kPrefix[]={0x00,0xB3,0x2A,0xAB,0x2A};

int nibble(char c) {
  if(c>='0' && c<='9')return c-'0';
  if(c>='A' && c<='F')return c-'A'+10;
  if(c>='a' && c<='f')return c-'a'+10;
  return -1;
}

bool parse(const std::string& line,std::array<uint8_t,kPacketBytes>& bytes) {
  if(line.size()!=kPacketBytes*2)return false;
  for(size_t i=0;i<kPacketBytes;++i){
    const int hi=nibble(line[i*2]),lo=nibble(line[i*2+1]);
    if(hi<0 || lo<0)return false;
    bytes[i]=static_cast<uint8_t>(hi*16+lo);
  }
  return true;
}
void emit(const std::array<uint8_t,kPacketBytes>& packet) {
  for(size_t i=0;i<sizeof(kPrefix);++i){
    if(packet[i]!=kPrefix[i]){
      std::cout << R"({"protocol":null,"reason":"legacy_preamble_absent","hardware_crc_verified":false})" << '\n';
      return;
    }
  }
  rflink_ramses_ii::Frame ramses;
  const bool has_ramses=rflink_ramses_ii::decodePacked(packet.data(),packet.size(),ramses);
  rflink::itho::Decoded itho;
  const bool has_itho=rflink::itho::decode_packet(
    std::vector<uint8_t>(packet.begin(),packet.end()),itho) && itho.valid;

  // Preserve the live decoder's precedence: RAMSES-II wins if both pass.
  if(has_ramses){
    uint8_t mode=0;
    const bool has_mode=rflink_ramses_ii::extractMode(ramses,mode);
    std::cout << R"({"protocol":"ramses_ii","reason":"built_in_decoder_valid","hardware_crc_verified":false,"command":)"
              << ramses.command
              << R"(,"mode":)";
    if(has_mode)std::cout << unsigned(mode);
    else std::cout << "null";
    std::cout << R"(,"payload_length":)" << unsigned(ramses.payload_length)
              << R"(,"decoder_overlap":)" << (has_itho?"true":"false") << "}\n";
    return;
  }
  if(has_itho){
    std::cout << R"({"protocol":"itho_rft","reason":"built_in_decoder_valid","hardware_crc_verified":false,"itho_type":)"
              << unsigned(itho.type)
              << R"(,"speed":)" << unsigned(itho.speed)
              << R"(,"decoder_overlap":false})" << '\n';
    return;
  }
  // Missing user-installed recipes cannot be inferred from built-in codecs.
  std::cout << R"({"protocol":null,"reason":"built_in_decoder_rejected","hardware_crc_verified":false})" << '\n';
}
// Each automatic window is an independent fragment. Never concatenate
// separate rows or treat carrier context as protocol validation.
bool read_window(void* context,uint32_t index,rflink::ClockedBitBlock* out){
  const auto& blocks=*static_cast<const std::vector<rflink::ClockedBitBlock>*>(context);
  if(index>=blocks.size() || !out)return false;
  *out=blocks[index];return true;
}
void emit_sync(const std::vector<uint8_t>& packet){
  std::vector<rflink::ClockedBitBlock> blocks;
  for(size_t offset=0;offset<packet.size();){
    rflink::ClockedBitBlock block{};
    const size_t size=std::min(block.bytes.size(),packet.size()-offset);
    block.epoch=1;block.bit_count=static_cast<uint16_t>(size*8);
    block.first_sample_us=offset*8;block.last_sample_us=(offset+size)*8-1;
    block.window_end=(offset+size==packet.size());
    for(size_t i=0;i<size;++i)block.bytes[i]=packet[offset+i];
    blocks.push_back(block);offset+=size;
  }
  rflink::Sync868ReplayReport report{};
  if(!rflink::replay_sync868_frozen(static_cast<uint32_t>(blocks.size()),read_window,&blocks,true,&report)){
    std::cout << R"({"protocol":null,"reason":"sync_window_scan_failed","hardware_crc_verified":false})" << '\n';
    return;
  }
  // Embedded matches may be the same on-air evidence as an Itho structure.
  // Only a checksum-valid non-embedded RAMSES hit is a protocol verdict.
  const bool valid=report.ramses_outside_itho>0 && !report.hits_truncated;
  const char* reason=valid?"sync_ramses_checksum_valid":
    report.itho_structure_only?"sync_itho_structure_only":
    report.ramses_checksum_valid?"sync_ramses_overlap_or_partial":"sync_no_match_in_window";
  std::cout << "{\"protocol\":" << (valid?"\"ramses_ii\"":"null")
    << ",\"reason\":\"" << reason << "\""
    << ",\"hardware_crc_verified\":false,\"sync_scan\":{"
    << "\"itho_structure_only\":" << report.itho_structure_only
    << ",\"ramses_checksum_valid\":" << report.ramses_checksum_valid
    << ",\"ramses_embedded_in_itho\":" << report.ramses_embedded_in_itho
    << ",\"ramses_outside_itho\":" << report.ramses_outside_itho
    << ",\"hits_truncated\":" << (report.hits_truncated?"true":"false") << "}}\n";
}
}  // namespace

int main() {
  std::ios::sync_with_stdio(false);
  std::string line;
  std::array<uint8_t,kPacketBytes> packet{};
  while(std::getline(std::cin,line)){
    if(!line.empty() && line.back()=='\r')line.pop_back();
    const bool sync=line.rfind("SYNC:",0)==0;
    const bool carrier=line.rfind("CARRIER:",0)==0;
    if(carrier){
      const std::string hex=line.substr(8);
      std::vector<uint8_t> data;
      bool ok=!hex.empty() && hex.size()<=768 && hex.size()%2==0;
      for(size_t i=0;ok && i<hex.size();i+=2){
        const int hi=nibble(hex[i]),lo=nibble(hex[i+1]);
        if(hi<0 || lo<0){ok=false;break;}
        data.push_back(static_cast<uint8_t>(hi*16+lo));
      }
      if(ok)emit_sync(data);
      else std::cout << R"({"protocol":null,"reason":"invalid_fifo_hex_or_length","hardware_crc_verified":false})" << '\n';
      continue;
    }
    if(!parse(sync?line.substr(5):line,packet)){
      std::cout << R"({"protocol":null,"reason":"invalid_fifo_hex_or_length","hardware_crc_verified":false})" << '\n';
      continue;
    }
    if(sync)emit_sync(std::vector<uint8_t>(packet.begin(),packet.end()));else emit(packet);
  }
  return std::cin.bad()?1:0;
}
