"""Keep Home Assistant add-on, image label and visible Builder version in sync."""
from pathlib import Path
import re
import os
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1] / "rflink_builder"


def builder_version(config):
    match = re.search(r"^version:\s*(\d+)\.(\d+)\.(\d+)\s*$", config, re.MULTILINE)
    if not match:
        raise ValueError("Invalid Builder config version")
    return tuple(map(int, match.groups()))


def check_ui_release(changed_paths, base_config, current_config):
    if any(path.startswith("rflink_builder/static/rflink_web/")
           for path in changed_paths):
        if builder_version(current_config) <= builder_version(base_config):
            raise ValueError("Generated Ingress UI changed: increase the Builder version "
                             "in config.yaml, Dockerfile, static/index.html and CHANGELOG.md")


class BuilderVersionConsistencyTests(unittest.TestCase):
    def test_release_versions_are_identical(self):
        config = (ROOT / "config.yaml").read_text(encoding="utf-8")
        docker = (ROOT / "Dockerfile").read_text(encoding="utf-8")
        page = (ROOT / "static/index.html").read_text(encoding="utf-8")
        notes = (ROOT / "CHANGELOG.md").read_text(encoding="utf-8")

        def version(pattern, data):
            match = re.search(pattern, data, re.MULTILINE)
            self.assertIsNotNone(match, pattern)
            return match.group(1)

        addon = version(r"^version:\s*(\d+\.\d+\.\d+)\s*$", config)
        image = version(r"^ARG BUILD_VERSION=(\d+\.\d+\.\d+)\s*$", docker)
        ui = version(r'<span class="version">v(\d+\.\d+\.\d+)</span>', page)
        self.assertEqual(addon, image)
        self.assertEqual(addon, ui)
        self.assertIn(f"## v{addon} ", notes)


    def test_ui_changes_require_a_new_builder_version(self):
        changed = ["rflink_builder/static/rflink_web/app.js"]
        base = "version: 0.6.71\n"
        for invalid in ("version: 0.6.71\n", "version: 0.6.70\n"):
            with self.assertRaisesRegex(ValueError, "increase the Builder version"):
                check_ui_release(changed, base, invalid)
        check_ui_release(changed, base, "version: 0.6.72\n")
        check_ui_release(changed, base, "version: 0.6.100\n")
        check_ui_release(["rflink_builder/default_source.zip"], base, base)
        check_ui_release(["firmware/main/rflink_web_ota.cpp"], base, base)

    @unittest.skipUnless(os.environ.get("GITHUB_EVENT_NAME") == "pull_request",
                         "Requires GitHub's PR merge checkout")
    def test_pr_generated_ui_release_version(self):
        repo = ROOT.parent
        parents = subprocess.check_output(
            ["git", "rev-list", "--parents", "-n", "1", "HEAD"],
            cwd=repo, text=True).split()
        self.assertEqual(len(parents), 3, "Expected GitHub PR merge commit")
        raw = subprocess.check_output(
            ["git", "diff", "--no-renames", "--name-only", "-z",
             "HEAD^1", "HEAD", "--"], cwd=repo)
        changed = raw.decode("utf-8").split("\0")
        if not any(path.startswith("rflink_builder/static/rflink_web/")
                   for path in changed):
            return
        base = subprocess.check_output(
            ["git", "show", "HEAD^1:rflink_builder/config.yaml"],
            cwd=repo, text=True)
        check_ui_release(changed, base, (ROOT / "config.yaml").read_text("utf-8"))


if __name__ == "__main__":
    unittest.main()
