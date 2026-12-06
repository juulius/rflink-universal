"""433 MHz RMT-to-LogStore observability regressions.

RMT counters are capture counts, not decoded or retained log counts.
"""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT=pathlib.Path(__file__).resolve().parents[1]
HAL=ROOT/'firmware/components/rflink_radio_hal'
WEB=(ROOT/'firmware/main/rflink_web_ota.cpp').read_text()
APP=(ROOT/'firmware/main/webui/app.js').read_text()
HTML=(ROOT/'firmware/main/webui/index.html').read_text()


class RadioCaptureVisibility(unittest.TestCase):
    def test_precise_receive_stage_counters(self):
        header=(HAL/'include/rflink_rmt_rx.hpp').read_text()
        source=(HAL/'rflink_rmt_rx.cpp').read_text()
        for field in ('full_frames','filtered_frames','forwarded_frames','short_frames','last_full_symbols'):
            with self.subTest(field=field):
                self.assertIn(field,header)
                self.assertIn('stats_.'+field,source)
                self.assertIn('rx43342_'+field,WEB)
                self.assertIn('rx43392_'+field,WEB)
        # Queue drops use an ESP32-S3-safe ISR spinlock, not std::mutex.
        self.assertIn('portMUX_TYPE queue_drop_mux_',header)
        self.assertIn('queue_drops_isr_',header)
        self.assertIn('portENTER_CRITICAL_ISR(&self->queue_drop_mux_)',source)
        self.assertIn('portEXIT_CRITICAL_ISR(&self->queue_drop_mux_)',source)
        self.assertIn('portENTER_CRITICAL(&queue_drop_mux_)',source)
        self.assertIn('portEXIT_CRITICAL(&queue_drop_mux_)',source)
        self.assertNotIn('std::atomic<uint32_t>::is_always_lock_free',header)
        self.assertIn('rx43342_queue_drops',WEB)
        self.assertIn('rx43392_queue_drops',WEB)
        self.assertIn('if(filtered>=2 && filtered<scratch_.size())',source)
        self.assertIn('sink_->on_pulses',source)
        self.assertLess(source.index('++stats_.forwarded_frames'),source.index('sink_->on_pulses'))
        self.assertIn('event.symbols<kMaxSymbols',source)
        self.assertIn('++self->queue_drops_isr_',source)
        self.assertIn('snapshot.queue_drops=queue_drops_isr_;',source)
        self.assertIn('stats_.last_full_symbols=event.symbols',source)
        self.assertIn('const size_t filtered=filter_short_pulses_inplace(',source)

    def test_throttled_capture_outcome_events_enter_system_log(self):
        main=(ROOT/'firmware/main/main.cpp').read_text()
        ring=(ROOT/'firmware/main/rflink_log_store.hpp').read_text()
        self.assertIn('rx_capture_summary=35',ring)
        self.assertIn('case rflink::LogCode::rx_capture_summary:',WEB)
        self.assertIn('static void log_capture_outcomes()',main)
        self.assertIn('now_ms-last_capture_summary_ms)>=30000u',main)
        self.assertIn('rflink::LogStream::system,',main)
        self.assertIn('rflink::LogCode::rx_capture_summary,boot_uptime_ms()',main)
        self.assertIn('now.forwarded_frames-last.forwarded_frames',main)
        self.assertIn('now.filtered_frames-last.filtered_frames',main)
        self.assertIn('now.queue_drops-last.queue_drops',main)
        self.assertIn('(reason!=2 && reason!=4)',main)
        self.assertIn('reason==2 || reason==4',main)
        self.assertIn("const rxCaptureReasons=",APP)
        self.assertIn("e.code===35",APP)
        self.assertIn("code===35",APP)
        self.assertIn("'RMT completion queue full'",APP)
        self.assertIn("last_full_symbols",APP)
        self.assertIn("queue_drops",APP)

    def test_log_ui_explains_raw_capture_loss(self):
        for label in ('RX messages','RAW candidates','Inspect RX logs','log-capture-diagnostics'):
            self.assertIn(label,HTML)
        for label in ('renderLogCaptureDiagnostics','forwarded_frames',
                      'full_frames','filtered_frames','decode_pulses_',
                      "selected==='0'?'43342':'43392'",'matching events on this page',
                      "button.dataset.radioLog", "$('log-noise').checked=true"):
            with self.subTest(label=label):
                self.assertIn(label,APP)
        # The result filter is page-local: count only rows actually displayed.
        for app in (APP,(ROOT/'rflink_builder/static/rflink_web/app.js').read_text()):
            self.assertIn("const displayed=events.filter(eventIsVisible).slice().reverse();",app)
            self.assertIn("$('log-feedback').textContent=displayed.length+",app)
            self.assertIn("matching events on this page",app)
        self.assertIn("['radio','all'].includes(logSource)&&radio",APP)
        self.assertIn("p.set('radio',radio)",APP)
        self.assertIn("if(noise&&['all','radio'].includes(logSource))p.set('noise','1')",APP)

    @unittest.skipUnless(shutil.which('g++'), 'g++ required')
    def test_unknown_868_fifo_no_longer_evicts_433_noise_details(self):
        code=r'''
#include "rflink_log_store.hpp"
#include <cassert>
using namespace rflink;
int main(){
  LogStore logs;
  LogLimits limits{};
  limits.noise=4;
  assert(logs.configure(limits));
  logs.push(LogStream::noise,LogCode::raw_pulses,10,1);
  LogRecord records[48]{};
  LogQuery q{};q.stream=1;q.radio=1;q.include_noise=true;
  assert(logs.recent(records,48,q)==1);
  for(unsigned i=0;i<6;++i)
    logs.push(LogStream::noise,LogCode::unknown_packet,20+i,2);
  // Unknown 868 packets now belong to their own bounded FIFO metadata ring.
  // They must not overwrite any existing 433 tiny-noise event.
  assert(logs.recent(records,48,q)==1);
  assert(records[0].uptime_ms==10);
  for(unsigned i=0;i<6;++i)
    logs.push(LogStream::noise,LogCode::raw_pulses,50+i,1);
  // Same-category 433 noise remains FIFO-bounded and overwrites its own old entries.
  assert(logs.recent(records,48,q)==4);
  assert(records[0].uptime_ms==52);
  assert(records[3].radio==1);
  return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            src=pathlib.Path(d)/'test.cpp';exe=pathlib.Path(d)/'test'
            src.write_text(code)
            compile=subprocess.run(['g++','-std=c++17','-Wall','-Wextra','-Werror',
                                    '-I'+str(ROOT/'firmware/main'),str(src),'-o',str(exe)],
                                   capture_output=True,text=True,timeout=30)
            self.assertEqual(compile.returncode,0,compile.stderr)
            run=subprocess.run([str(exe)],capture_output=True,text=True,timeout=15)
            self.assertEqual(run.returncode,0,run.stderr)


if __name__=='__main__':
    unittest.main()
