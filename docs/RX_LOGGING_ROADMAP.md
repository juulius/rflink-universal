# RFLink Universal — active development roadmap

**Owner-approved direction, 2026-12-04:** finish a usable RF gateway, not an increasingly elaborate diagnostic platform. This is the single active work order for firmware, Builder, Analyzer and device functionality. [Current facts](V0_7_STATUS.md) and the [normative RX evidence contract](UNIVERSAL_RX_CONTRACT.md) remain separate. Earlier work orders and quantitative history are available in the [immutable pre-cleanup roadmap](https://github.com/juulius/rflink-universal/blob/f09ecf15eb61f55586144e4633392502c4a7a835/docs/RX_LOGGING_ROADMAP.md); they are not parallel backlogs.

## Current milestone: one independently verified device action

Use the current Experimental hardware and existing Analyzer. First validate #290, then recognize a known 433.92 MHz doorbell action through the same capture-to-decoder boundary used by the other radios. A suitable known transmitter at 433.42 MHz and a compatible 868.30 MHz transmitter (Orcon is a candidate, profile compatibility must be established) are independent follow-ups. Do not infer identity from an unlabeled pattern.

| Order | Deliverable | Exit evidence |
| --- | --- | --- |
| 1 — active | Board comparison and labeled captures | Exact firmware/Builder identity; passive baseline and ten spaced actions per selected transmitter; action-to-capture matches, missed actions, false matches and loss counters |
| 2 | Offline repeat recognition and a first known decoder | Existing timing families, shifted pattern comparison, rtl_433 or native codecs used first; labeled positives and unrelated negatives; reproducible result and no invented protocol or identity |
| 3 | First live RX-only device | Common capture input, bounded decoder, recognized action in Logs and a persisted device accessible after reboot; no separate radio-specific public pipeline |
| 4 | Add device and user decoders | Reuse native interpreter, library model and existing NVS support; simple web learning workflow, explicit save, sample replay and ambiguous-action rejection |
| 5 | Device control and Home Assistant | Existing TX manager, authorization, measured on-air result and RX restoration; approved MQTT discovery and real state/action integration; RX-only devices need no TX |
| 6 | Complete parity and release | Additional reference devices/decoders, local/Ingress parity, remove proven obsolete live paths, validate rollback and stable promotion |

These are vertical slices, not six mandatory global migrations. A first RX-only doorbell can progress before 868 is perfected; a new live decoder must have reliable labeled evidence for its own path. Existing known protocol handling must not regress. Do not make generic classification a mandatory gate that rejects captures before decoder validation.

## Current 868 decoder increment

Build 94 provided ten independently checksum-validated RAMSES-II telegrams across nine retained windows, including ventilation command/status. Owner approved enabling the live common decoder on the existing streaming RX path. Preserve receiver, RAW retention and the 433 milestone; validate ten spaced Orcon actions and a passive baseline, compare live results with private RAW replay, check memory and loss counters. The bounded decoder does not stitch separate windows, so absence of recognition is not proof of no reception. Do not equate protocol validity with verified device identity or a device action.

## Current decoder increment

Build 88 captured a time-correlated burst of repeated 32-bit PWM frames. Implement the two RX-only doorbell candidates (Byron SX and Doorbell32) via the existing decoder path now; use their log names and repeat status in the next labeled test instead of asking the owner to compare anonymous RAW manually. Do not equate protocol shape with verified device identity. Continue the acceptance tests and independent 868 follow-up.

## Decoder input consolidation (owner direction)

Before expanding the protocol library further, use `RxCapture` as the real common decoder entry, with a single input configuration shared by native codecs and user recipes. Retain the existing VM, NVS and codecs; no second engine. Streaming FIFO must enter the common decoder boundary independently of retention, but cannot be sent to a fixed-packet codec without validated framing. Keep one log record per acquisition. After #295, converge native/user results through the existing `DecodeResult` and a single redacted event projection. Deliver the single catalog/configuration screen using the existing library and the first verified device; no separate decoder engines. The merged catalog is followed by authorized, generation-checked custom recipe management using the existing NVS and codebook. Apply after reboot; no concurrent interpreter mutation. Use the Logviewer learning selection to feed the existing codebook editor without manual transcription. Next validate saved recipes on hardware and deliver device enrollment before further architectural expansion. Do not claim a timing candidate has an established identity or a structural Itho match has passed a checksum. Do not claim that common dispatch means stream framing or persistent user-facing configuration is finished. Remove obsolete entry implementations and update dependency tests; only remove transitional driver callbacks after all producers migrate. #293 is the doorbell prerequisite.

## Immediate board test

- Install the intended validated Experimental release containing #290 through the existing Builder; preserve recovery image and exact board/SPI settings. Verify reported version rather than assuming a merge installed it.
- Run a ten-minute passive baseline, then ten known actions spaced about ten seconds apart. Record local time with timezone, action label, radio/profile and distance. Start with the doorbell; test the 868 remote only if available, keep actions separate. Export full universal diagnostics promptly to avoid eviction; use local and Ingress exports where practical.
- Compare to build 87: FIFO overflow/gaps, RMT drops/rearm, SPI errors, minimum heap, retained capture integrity, RSSI coverage. Count a detected action once even if multiple frames repeat. Association coverage is informative, not a requirement for every capture.
- Use existing replay tools before writing another algorithm: `tools/rf_replay.py`, `tools/rf_signal_families.py`, `tools/rf868_similarity.py`, native codecs and the bounded rtl_433 comparison. Streaming FIFO remains observation-only in replay; frame extraction/profile validation is a real missing link, not an invitation to rebuild the Analyzer.

## Hold / defer

No new generic RX schema, storage migration, enlarged buffers, automatic transport switching, noise floor/SNR work, UI redesign, parallel decoder engine, or wholesale refactor unless a measured blocker requires it. Common RxHealth and remaining output parity are still contract obligations; complete the minimum required for a working slice and release, not extra telemetry for its own sake. No mandatory 100% RSSI coverage. New ideas go into this hold list only if actionable; avoid multiplying backlog documents.

## Bounded cleanup inventory

| Area | Finding / decision | Removal gate |
| --- | --- | --- |
| 433 fixed-slot RMT | Active on both radios; retain | No replacement planned |
| Dynamic RMT backend | Previous A/B alternative; investigate actual build dependencies | Fixed-slot known-action and stability acceptance, build both channels, remove only unused implementation/tests tied solely to it |
| 868 continuous FIFO | Active in main/Experimental; retain | Change only for demonstrated protocol or acquisition blocker |
| Fixed packet FIFO | RC/Stable selected in CMake | Explicit replacement validation and release-channel promotion |
| Sync/data-clock receiver, bench sampler/replay and UI | Historic live mode disabled by release policy, still compiled/listed in HAL/main CMake | Audit API, CI, bench and shared codec callers; keep offline format compatibility; delete only proven retired live paths after replacement acceptance |
| Legacy detail sinks / common metadata and serializers | Current retained path still uses compatibility sinks | Equivalent stored payloads, IDs, retention, privacy and local/Ingress/export behavior proven; no preparatory rewrite |
| Analyzer source and Builder mirror | Intentional distributed copies; existing tests enforce parity | Keep canonical source and deterministic packaging, not two separately maintained algorithms |
| Native user library / NVS / TX / MQTT | Foundations for device functionality, not dead code | Reuse and test before considering changes |
| Archived v0.6.6 and historical captures readers | Reference and replay compatibility | Preserve; not active runtime dependencies |
| Tests | No test identified as safe to delete merely because it is old | Trace actual obsolete dependency; preserve regression coverage |

Inventory is source-level, not a full linker reachability proof. See `firmware/components/rflink_radio_hal/CMakeLists.txt`, `firmware/main/CMakeLists.txt`, `firmware/main/main.cpp`, the existing replay modules and native UI. No blanket code deletion or build-system reorganization in the cleanup PR. Stop cleanup after this pass; later removal requires a specific, validated dependency and acceptance test. Do not create another cleanup-only phase before the labeled device test.

## Release acceptance (unchanged targets)

- 72 h passive listening: zero unexpected resets, SPI errors, RMT rearm failures, software queue/ring drops or hardware FIFO overflows during normal RX.
- One suitable known transmitter per frequency and 100 spaced known actions per device, at least 99/100 correctly detected actions using a defined matching rule; report false positives/misses. A ten-action smoke test is not this acceptance test.
- Measure FIFO service margin against configured bit rate and occupancy; no unmarked loss, no cross-epoch stitching, exact retained RAW and explicit gaps/evictions. Keep bounded memory and track minimum heap, largest block, stack and buffer peaks.
- Exercise Wi-Fi reconnect, concurrent web/export load, power cycle, TX restoration, OTA and rollback. Preserve privacy, authorization and release identity.
- Required CI, native ESP-IDF build and board evidence are separate gates; no automatic stable promotion.

## Project management

#289 and #290 superseded #265; the draft was closed without merging. Historical planning issue #163 was closed after #291, with links to the replacement roadmap. The final bounded CI cleanup consolidates duplicate Experimental builds without removing regression gates. Resume labeled device tests after this check; no further generic cleanup phase. Review every proposed change against [AGENTS.md](../AGENTS.md). Update the short status and active milestone, not an ever-growing chronological log.
