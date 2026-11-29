#include "rflink_fifo_stream.hpp"
#include <cassert>
#include <deque>
#include <vector>

struct Fake {
  uint64_t time=0,step=20;
  uint8_t state=0x0d;
  bool count_ok=true,read_ok=true,overflow_after=false;
  std::deque<uint8_t> fifo,counts;
  std::vector<size_t> reads;
  bool carrier_high(){return false;}
  uint64_t now_us(){return time;}
  bool read_state(uint8_t& v){time+=step;v=state;return true;}
  bool read_count(uint8_t& v){
    time+=step;
    if(!count_ok)return false;
    if(!counts.empty()){v=counts.front();counts.pop_front();}
    else v=static_cast<uint8_t>(fifo.size());
    return true;
  }
  bool read_bytes(uint8_t* p,size_t n){
    time+=step;reads.push_back(n);
    assert(n>0 && n<fifo.size() && n<=32);
    if(!read_ok)return false;
    for(size_t i=0;i<n;++i){p[i]=fifo.front();fifo.pop_front();}
    if(overflow_after)state=0x11;
    return true;
  }
  void feed(unsigned n,unsigned first){for(unsigned i=0;i<n;++i)fifo.push_back(uint8_t(first+i));}
};
int main(){
  using namespace rflink;
  Fake io;FifoStreamPump<Fake,64,4> pump(io);FifoStreamChunk out;
  pump.start();auto epoch=pump.stats().epoch;
  io.feed(16,0);pump.poll();
  assert(io.fifo.size()==1 && io.reads.back()==15);
  io.feed(25,16);pump.poll();
  assert(io.fifo.size()==1 && pump.stats().pending_bytes==40);
  assert(pump.pop(out) && out.size==32 && out.offset==0 && out.epoch==epoch);
  for(unsigned i=0;i<32;++i)assert(out.bytes[i]==i);
  io.feed(25,41);pump.poll();
  assert(pump.pop(out) && out.size==32 && out.offset==32);
  for(unsigned i=0;i<32;++i)assert(out.bytes[i]==32+i);
  assert(pump.pop(out) && out.size==1 && out.bytes[0]==64);
  assert(!pump.pop(out));
  // Slow matching reads must not authorize a burst.
  io.feed(4,66);io.step=120;auto n=io.reads.size();pump.poll();
  assert(io.reads.size()==n && pump.stats().slow_status_pairs>0 && pump.stats().unstable_status==1);
  io.step=20;
  io.counts={2,3,4,5,2,3,4,5};pump.poll();
  assert(io.reads.size()==n && pump.stats().unstable_status==2);
  pump.poll();assert(pump.pop(out) && out.size==4 && out.offset==65);
  // Backpressure preserves old data and gives next accepted bytes a new epoch.
  io.feed(33,70);pump.poll();io.feed(31,103);pump.poll();
  assert(pump.stats().pending_bytes==64);
  io.feed(4,134);pump.poll();assert(pump.stats().dropped_bytes==4);
  assert(pump.pop(out) && out.epoch==epoch && out.offset==69);
  io.feed(5,138);pump.poll();
  assert(pump.pop(out) && out.epoch==epoch && out.offset==101);
  assert(pump.pop(out) && out.epoch!=epoch && out.offset==0 && out.size==5);
  // A failed post-read state discards the suspect chunk, no silent splice.
  io.feed(6,143);io.overflow_after=true;pump.poll();
  assert(!pump.stats().listening && pump.stats().overflows==1);
  assert(pump.stats().discarded_bytes==6 && !pump.pop(out));
  io.overflow_after=false;io.state=0x0d;io.fifo.clear();pump.start();
  io.feed(3,1);pump.poll();assert(pump.pop(out) && out.offset==0 && out.size==2);
  assert(out.epoch!=epoch);
  io.feed(3,4);io.read_ok=false;pump.poll();
  assert(!pump.stats().listening && pump.stats().fault==FifoStreamFault::fifo_io);
  assert(pump.stats().io_errors==1);
  // Descriptor pressure: pending older runs remain in order.
  FifoStreamBuffer<64,2> buf;uint8_t a[1]={42};
  buf.boundary();assert(buf.append(a,1));buf.boundary();assert(buf.append(a,1));
  buf.boundary();assert(!buf.append(a,1));assert(buf.pop(out) && out.epoch==1);
  assert(buf.append(a,1));assert(buf.pop(out) && out.epoch==2);
  assert(buf.pop(out) && out.epoch==3);
  return 0;
}
