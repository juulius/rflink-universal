"""Test the same numeric conversion used by both Builder hardware editors."""
from pathlib import Path
import shutil
import subprocess
import unittest

ROOT=Path(__file__).resolve().parents[1]

class SpiSpeedUnits(unittest.TestCase):
    @unittest.skipUnless(shutil.which("node"),"Node.js unavailable")
    def test_real_conversion_functions(self):
        js=(ROOT/"rflink_builder/static/app.js").read_text()
        code=js[js.index("const spiFactors="):js.index("const boardStatus=")]
        code+="""
const assert=require('node:assert/strict');
for(const [v,u,hz] of [['6000000','Hz',6000000],['6000','kHz',6000000],['6','MHz',6000000],
                        ['0.6','MHz',600000],['600.001','kHz',600001],['0.100001','MHz',100001]]){
 assert.equal(spiSpeedHz(v,u),hz);
}
for(const [v,u] of [['','Hz'],['6.1','MHz'],['0.09','MHz'],['100000.1','Hz'],['5','invalid']]){
 assert.throws(()=>spiSpeedHz(v,u));
}
let value={},unit={};showSpiSpeed(value,unit,600000);
assert.equal(value.value,600);assert.equal(unit.value,'kHz');
showSpiSpeed(value,unit,6000000);
assert.equal(value.value,6);assert.equal(unit.value,'MHz');
"""
        p=subprocess.run(["node","-e",code],capture_output=True,text=True,timeout=15)
        self.assertEqual(p.returncode,0,p.stderr)
