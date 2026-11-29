"""Host verification of the actual bounded FIFO stream pump, not RF hardware."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
HAL=ROOT/"firmware/components/rflink_radio_hal"

class FifoStreamRuntime(unittest.TestCase):
    @unittest.skipUnless(shutil.which("g++"),"C++ host compiler unavailable")
    def test_stream_fragments_and_faults(self):
        with tempfile.TemporaryDirectory() as d:
            exe=Path(d)/"fifo"
            cmd=["g++","-std=c++17","-Wall","-Wextra","-Werror","-I"+str(HAL/"include"),
                 str(ROOT/"firmware/tests/test_fifo_stream_runtime.cpp"),"-o",str(exe)]
            build=subprocess.run(cmd,capture_output=True,text=True,timeout=30)
            self.assertEqual(build.returncode,0,build.stderr)
            run=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(run.returncode,0,run.stderr)

    @unittest.skipUnless(shutil.which("g++"),"C++ host compiler unavailable")
    def test_manager_stream_lease_and_restore(self):
        with tempfile.TemporaryDirectory() as d:
            exe=Path(d)/"manager"
            cmd=["g++","-std=c++17","-Wall","-Wextra","-Werror","-pthread",
                 "-I"+str(HAL/"include"),str(HAL/"rflink_radio_manager.cpp"),
                 str(HAL/"rflink_rf_profiles.cpp"),
                 str(ROOT/"firmware/tests/test_fifo_stream_manager.cpp"),"-o",str(exe)]
            build=subprocess.run(cmd,capture_output=True,text=True,timeout=30)
            self.assertEqual(build.returncode,0,build.stderr)
            run=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(run.returncode,0,run.stderr)

    def test_native_candidate_is_selected_only_in_experimental(self):
        src=(HAL/"rflink_fifo_stream_rx.cpp").read_text()
        profiles=(HAL/"rflink_rf_profiles.cpp").read_text()
        stream=profiles.split("constexpr RegisterSetting kStream[]=",1)[1].split("};",1)[0]
        self.assertIn("{0x08,0x02}",stream)
        self.assertIn("{0x12,0x00}",stream)
        self.assertIn("esp_timer_start_periodic(timer_,1000)",src)
        self.assertIn("ulTaskNotifyTake(pdTRUE,portMAX_DELAY)",src)
        self.assertIn("xTaskNotifyGive(self->worker_)",src)
        self.assertIn("std::lock_guard<std::mutex>",src)
        self.assertIn("if(!timer_running_ || !pump_.stats().listening)continue",src)
        manager=(HAL/"rflink_radio_manager.cpp").read_text()
        self.assertIn("supports_stream_rx(radio,p)",manager)
        self.assertIn("return transport_.start_stream_rx(radio,p)",manager)
        self.assertIn("return transport_.stop_stream_rx(radio)",manager)
        self.assertIn("enter_rx_verified",src)
        self.assertIn("rflink_fifo_stream_rx.cpp",(HAL/"CMakeLists.txt").read_text())
        main=(ROOT/"firmware/main/main.cpp").read_text()
        self.assertIn("static rflink::FifoStreamRx868 stream_rx(bus)",main)
        self.assertIn("#if RFLINK_ENABLE_STREAM_868",main)
        self.assertIn("RfProfileId::stream_868_rx",main)
        self.assertIn("!stream_rx_ && !sync_rx_",main)
        self.assertIn("rflink_set_fifo_stream_provider(rx868stream)",main)
        web=(ROOT/"firmware/main/rflink_web_ota.cpp").read_text()
        self.assertIn("rx868_stream_mode",web)
        self.assertIn("worker_coalesced_wakeups",web)
        self.assertIn("bytes_popped",web)

if __name__=="__main__":
    unittest.main()
