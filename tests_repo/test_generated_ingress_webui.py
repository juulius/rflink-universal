"""Generated UI parity and preservation of the known-working Ingress CSV path."""
from pathlib import Path
import importlib.util
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools/sync_ingress_webui.py"
SPEC = importlib.util.spec_from_file_location("sync_ingress_webui", TOOL)
SYNC = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(SYNC)


class GeneratedIngressUiTests(unittest.TestCase):
    def test_committed_assets_match_the_canonical_source(self):
        subprocess.run([sys.executable, str(TOOL), "--check"], cwd=ROOT, check=True)

    def test_shared_changes_propagate_without_changing_ingress_csv(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for relative in (SYNC.NATIVE, SYNC.ADAPTERS):
                shutil.copytree(ROOT / relative, root / relative)
            original = SYNC.render_assets(root)
            for name in ("app.js", "index.html", "app.css"):
                path = root / SYNC.NATIVE / name
                marker = "\n<!-- shared test -->\n" if name.endswith(".html") else "\n/* shared test */\n"
                with path.open("a", encoding="utf-8") as file:
                    file.write(marker)
                self.assertEqual(SYNC.render_assets(root)[name], original[name] + marker)
            script = SYNC.render_assets(root)["app.js"]
            csv = (root / SYNC.ADAPTERS / "ingress_csv.js").read_text("utf-8")
            self.assertIn(csv, script)
            self.assertIn("X-RFLink-CSRF", script)
            self.assertNotIn("sync868-panel", script)
            self.assertNotIn("diagnostics/868-sync", script)

    def test_adapter_anchors_fail_closed(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for relative in (SYNC.NATIVE, SYNC.ADAPTERS):
                shutil.copytree(ROOT / relative, root / relative)
            path = root / SYNC.NATIVE / "app.js"
            path.write_text(path.read_text("utf-8").replace(
                "// Experimental 868 synchronous capture.", "// changed anchor"), "utf-8")
            with self.assertRaises(ValueError):
                SYNC.render_assets(root)

    def test_csv_transport_keeps_native_attachment_and_progress(self):
        csv = (ROOT / SYNC.ADAPTERS / "ingress_csv.js").read_text("utf-8")
        self.assertIn("downloadUrl.searchParams.set('export_id',token)", csv)
        self.assertIn("statusUrl.searchParams.set('export_id',token)", csv)
        self.assertIn("downloadUrl.searchParams.set('rx_schema','2')", csv)
        self.assertIn("This click intentionally leaves the native anchor default action intact", csv)
        self.assertIn("},5000)", csv)
        self.assertNotIn("URL.createObjectURL", csv)
        self.assertNotIn("new Blob(", csv)


if __name__ == "__main__":
    unittest.main()
