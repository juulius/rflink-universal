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

    def test_native_candidate_is_not_active(self):
        src=(HAL/"rflink_fifo_stream_rx.cpp").read_text()
        self.assertIn("{0x08,0x02}",src)
        self.assertIn("{0x12,0x00}",src)
        self.assertIn("enter_rx_verified",src)
        self.assertIn("rflink_fifo_stream_rx.cpp",(HAL/"CMakeLists.txt").read_text())
        self.assertNotIn("FifoStreamRx868",(ROOT/"firmware/main/main.cpp").read_text())

if __name__=="__main__":
    unittest.main()
