# One maintained RFLink web UI

The device UI under `firmware/main/webui/` is the canonical source for all shared RFLink screens, controls and styles. The three files under `rflink_builder/static/rflink_web/` are generated release assets, not a second editable UI. The Builder image continues to serve trusted bundled files, not executable content from the LAN device.

After editing the native UI or an Ingress adapter, run:

```sh
python3 tools/sync_ingress_webui.py
python3 tools/sync_ingress_webui.py --check
```

Commit the generated files together with the source change. Repository source tests reject stale generated assets. The standalone Home Assistant image build context can therefore continue to package its existing static directory; it does not depend on files outside the app directory at runtime.

## Builder updates

Home Assistant installs the Builder independently of the ESP32 firmware. When generated Ingress assets change, the PR must increase the numeric Builder version in config.yaml, Dockerfile, static/index.html and CHANGELOG.md. CI compares the actual PR merge result with its base. Firmware-only changes that do not alter the generated UI do not require a Builder version bump. After merging, refresh the Home Assistant app repository and install the offered Builder update; update RFLink firmware separately as needed. This is not a guarantee of matching firmware capabilities.

## Explicit transport exceptions

- The Ingress adapter retains relative API routes and the existing CSRF protection. Device identity verification and the API allowlist remain in the Builder.
- Full CSV over Ingress retains the existing direct browser attachment, original filename, temporary bounded transfer, export progress token and status polling, error feedback, and five-second success dismissal. Do not replace it with a browser Blob download. The native ESP32 download retains its own implementation.
- The historic 868 synchronous bench remains local-only; its management-key UI and API are not exposed through Ingress. This does not remove ordinary 868 receive logs or universal CSV evidence.

The initial generation is intentionally byte-identical to all three existing Builder assets. No runtime, firmware, proxy, CSV or release version changes are required for this source-maintenance step. The generator fails on missing/ambiguous adapter anchors. Keep adapters small; when the old bench is retired, remove its generation exclusions together with the native code.

## Acceptance

The existing Ingress security, filename, progress and CSV transfer regression tests remain active. New checks enforce generated asset parity and propagation of shared UI changes. Before a release with actual UI changes, compare a local and an Ingress session against the same board/firmware, including both CSV formats, filename, completeness, progress, failure handling and ordinary device operations. A newer Builder and older firmware may have different capabilities; do not remove capability checks or claim unsupported features work. Browser and hardware acceptance is separate from source parity.
