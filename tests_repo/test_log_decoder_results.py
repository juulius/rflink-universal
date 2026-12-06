"""Decoder result display uses actual RF event codes, not frequency guesses."""
from pathlib import Path
import shutil
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
UI = ROOT / "firmware/main/webui"
JS = (UI / "app.js").read_text("utf-8")
HTML = (UI / "index.html").read_text("utf-8")


class LogDecoderResultTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("node"), "Node.js required")
    def test_existing_event_codes_and_result_filters(self):
        pure = JS[JS.index("function logDecoderResult(e)"):JS.index("function logDetails(e)")]
        test = """
const assert=require('node:assert/strict');
const r=(code,value=0,stream='signal',radio=0)=>logDecoderResult({code,value,stream,radio});
for(const radio of [0,1,2]){
  assert.deepEqual(r(4,0,'signal',radio),{decoder:'RAMSES-II',result:'Checksum valid',group:'accepted'});
  assert.equal(r(3,0,'signal',radio).result,'Structural match');
  assert.equal(r(5,0,'signal',radio).group,'accepted');
  assert.equal(r(6,0,'signal',radio).group,'ambiguous');
}
assert.equal(r(60,1).result,'Repeated timing match');
assert.equal(r(61,0).group,'candidate');
assert.equal(r(52).result,'Structural match');
assert.equal(r(53).result,'Checksum valid');
assert.equal(r(7).result,'Checksum valid');
assert.equal(r(8).result,'Checksum valid');
for(const code of [1,2,46,55,56,57,58])assert.equal(r(code).group,'unknown');
assert.equal(r(46,2,'noise').result,'Incomplete / filtered');
assert.equal(r(32).group,'none');
assert.equal(r(4,0,'system').group,'none');
assert.equal(r(999).group,'none');
assert.ok(decoderResultMatches('accepted','matches'));
assert.ok(decoderResultMatches('candidate','matches'));
assert.ok(!decoderResultMatches('ambiguous','matches'));
assert.ok(!decoderResultMatches('candidate','accepted'));
assert.ok(decoderResultMatches('none','all'));
"""
        run = subprocess.run(["node", "-"], input="\\n".join([pure, test]).replace("\\n", "\n"),
                             text=True, capture_output=True, timeout=20)
        self.assertEqual(run.returncode, 0, run.stderr)

    def test_columns_and_page_filter_do_not_change_export(self):
        for marker in ('<th>Decoder</th>', '<th>Result</th>',
                       'id="log-decoder-result"', 'Result (this page)', 'colspan="7"'):
            self.assertIn(marker, HTML)
        self.assertIn("cell.colSpan=7", JS)
        self.assertIn("decoderResultMatches(logDecoderResult(event).group", JS)
        query = JS[JS.index("function selectedLogQuery"):JS.index("function eventIsVisible")]
        self.assertNotIn("log-decoder-result", query)
        self.assertIn("$('log-export').href='/api/logs.csv'", JS)


if __name__ == "__main__":
    unittest.main()
