"""Verify detail allocation preference and common migration telemetry."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
CPP=r'''
#include "rflink_universal_rx_budget.hpp"
#include "rflink_universal_rx_telemetry.hpp"
#include <cassert>
#include <algorithm>
#include <iostream>
#include <vector>
#include <utility>
using namespace rflink::universal;
int main() {
  using Attempt=std::pair<unsigned,bool>;
  const std::vector<Attempt> order={{100,true},{100,false},{50,true},{50,false}};
  for(unsigned success=0;success<=4;++success){
    std::vector<Attempt> calls;
    const bool configured=configure_preferred_details([&](unsigned percent,bool metadata){
      calls.emplace_back(percent,metadata);
      return calls.size()==success+1;
    });
    assert(configured==(success<4));
    assert(calls==std::vector<Attempt>(order.begin(),order.begin()+std::min(success+1,4u)));
  }
  MigrationTelemetry telemetry;
  assert(migration_snapshot_json(telemetry.snapshot())=="null");
  MigrationSnapshot s;
  s.valid=true;s.applicable={{true,true,false}};
  s.observed_us=123000;s.metadata_bytes=3000;s.pulse_workspace_bytes=4096;
  s.detail_capacity_percent=100;s.system_reserve_bytes=128;
  s.radios[0].note_dispatch(true,50);
  s.radios[0].note_dispatch(false,71);
  ++s.radios[0].fallback[1];
  s.radios[0].note_legacy_save(true);
  ++s.radios[0].fallback[6];
  ++s.radios[0].fallback[2];
  s.radios[0].note_legacy_save(false);
  assert(telemetry.try_publish(s));
  // Published counters are a coherent copy, not references into worker memory.
  s.radios[0].note_dispatch(true,100);
  auto copy=telemetry.snapshot();
  assert(copy.radios[0].dispatches==2 && copy.radios[0].max_dispatch_us==71);
  std::cout << migration_snapshot_json(copy) << '\n';
}
'''
class UniversalObservabilityTests(unittest.TestCase):
    def test_budget_and_snapshot(self):
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/"test.cpp"
            exe=Path(tmp)/"test"
            src.write_text(CPP)
            subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Werror","-pthread",
                            "-I",str(ROOT/"firmware/main"),str(src),"-o",str(exe)],check=True)
            data=json.loads(subprocess.check_output([str(exe)]))
        self.assertEqual(data["schema"],"rflink-rx-migration-v1")
        self.assertEqual(data["detail_capacity_percent"],100)
        self.assertEqual(data["observed_us"],123000)
        a,b,c=data["radios"]
        self.assertEqual([x["radio_id"] for x in (a,b,c)],[0,1,2])
        self.assertEqual(set(a),set(b))
        self.assertEqual(set(a),set(c))
        self.assertEqual(a["validated_dispatches"],2)
        self.assertEqual(a["universal_saved"],1)
        self.assertEqual(a["legacy_saved"],1)
        self.assertEqual(a["storage_failures"],2)
        self.assertEqual(a["max_dispatch_us"],71)
        self.assertEqual(a["fallback"]["missing_identity"],1)
        self.assertEqual(a["fallback"]["staging_or_detail_unavailable"],1)
        self.assertEqual(b["validated_dispatches"],0)
        self.assertIsNone(b["max_dispatch_us"])
        self.assertIsNone(c["validated_dispatches"])
        self.assertTrue(all(v is None for v in c["fallback"].values()))
    def test_existing_status_and_csv_share_snapshot(self):
        web=(ROOT/"firmware/main/rflink_web_ota.cpp").read_text()
        self.assertIn('snapshot+=",\\"rx_migration\\":";',web)
        self.assertIn("migration_snapshot_json(migration_provider->snapshot())",web)
        self.assertIn('emit_diagnostic_csv_context(req,"device_status",',web)
        main=(ROOT/"firmware/main/main.cpp").read_text()
        self.assertIn("configure_preferred_details(",main)
        self.assertIn("universal_telemetry.try_publish(universal_state)",main)
        self.assertIn("rflink_set_universal_migration_provider(&universal_telemetry)",main)
if __name__=="__main__":
    unittest.main()
