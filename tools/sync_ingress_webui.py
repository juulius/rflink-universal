#!/usr/bin/env python3
"""Generate the trusted Ingress assets from the native RFLink web UI.

Only the transport/security boundary differs. Keep the existing Ingress
attachment download verbatim; never proxy executable assets from a device.
"""
from pathlib import Path
import argparse
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
NATIVE = Path("firmware/main/webui")
MIRROR = Path("rflink_builder/static/rflink_web")
ADAPTERS = Path("tools/webui_adapters")


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"Expected one UI adapter anchor: {old!r}")
    return source.replace(old, new, 1)


def replace_region(source, start, end, replacement=""):
    if source.count(start) != 1 or source.count(end) != 1:
        raise ValueError(f"Missing or ambiguous UI adapter region: {start!r}")
    first = source.index(start)
    last = source.index(end, first + len(start))
    return source[:first] + replacement + source[last:]


def render_assets(root=ROOT):
    def read(path):
        return (root / path).read_bytes().decode("utf-8")

    script = read(NATIVE / "app.js")
    html = read(NATIVE / "index.html")
    css = read(NATIVE / "app.css")
    csrf = read(ADAPTERS / "ingress_csrf.js")
    csv = read(ADAPTERS / "ingress_csv.js")

    # The historic synchronous bench remains local-only by design. It is
    # not an Ingress API capability; never expose its management-key UI.
    script = replace_region(
        script, "// Experimental 868 synchronous capture.",
        "$('log-export').addEventListener", csv)
    for line in (
        "  $('sync868-panel').hidden=s.rx868_stream_mode===true;\n",
        "  if($('log-radio').value==='2'&&lastStatus?.rx868_stream_mode!==true)$('sync868-panel').open=true;\n",
        "    if(button.dataset.radioLog==='2'&&lastStatus?.rx868_stream_mode!==true)$('sync868-panel').open=true;\n",
        "  if(currentPage==='logs'&&lastStatus?.rx868_stream_mode!==true&&$('sync868-panel').open&&$('sync868-key').value){\n"
        "    refreshSync868();pollSync868Replay();\n  }\n",
    ):
        script = replace_once(script, line, "")
    script = replace_once(script, "'use strict';\n", "'use strict';\n" + csrf)
    # All API literals are root-relative natively, relative to the device's
    # authenticated route in Ingress. Keep the existing origin boundary.
    script = re.sub(r"""(['"])/(api/|setup(?=['"]))""", r"\1\2", script)
    if "sync868-panel" in script or "sync868-key" in script or "diagnostics/868-sync" in script:
        raise ValueError("Local-only bench reference survived Ingress generation")

    html = replace_region(
        html, '          <details class="log-buffer-details sync868-panel"',
        '          <details id="learning-tray">')
    html = replace_once(html, 'href="/app.css"', 'href="app.css"')
    html = replace_once(html, 'src="/app.js" defer></script>',
                        'src="app.js" defer></script>\n'
                        '  <meta name="builder-proxy-csrf" content="__RF_CSRF__">')
    html = replace_once(html, 'href="/api/logs.csv"', 'href="api/logs.csv"')
    css = replace_region(css, "/* Experimental 868 synchronous evidence:",
                         "/* Compact shared decoder library")
    return {"app.js": script, "index.html": html, "app.css": css}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="Fail if committed trusted Ingress assets differ")
    args = parser.parse_args()
    assets = render_assets()
    stale = []
    for name, content in assets.items():
        path = ROOT / MIRROR / name
        expected = content.encode("utf-8")
        if not path.is_file() or path.read_bytes() != expected:
            if args.check:
                stale.append(name)
            else:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(expected)
    if stale:
        print("Stale generated Ingress UI: " + ", ".join(stale), file=sys.stderr)
        print("Run python3 tools/sync_ingress_webui.py and commit the output.",
              file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
