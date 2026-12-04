# RFLink Universal — Repository Instructions for AI Agents

Read this file, [docs/V0_7_STATUS.md](docs/V0_7_STATUS.md), the [current approved project roadmap](docs/RX_LOGGING_ROADMAP.md) and the [universal RX evidence contract](docs/UNIVERSAL_RX_CONTRACT.md) **before proposing or changing code**. These instructions apply to the entire repository. When a claim conflicts with the source code or measured results, investigate and describe the discrepancy; do not invent success.

## Mission and audience

Build a reliable, self-contained RF gateway based on ESP32-S3 N16R8 and **three CC1101 radios** at 433.42, 433.92 and 868.30 MHz. Both the Home Assistant Builder and the RFLink web interface must be understandable to a nontechnical user.

- Write **all repository content in English**: UI copy, documentation, README, comments, logs, release notes and agent instructions.
- Write plain-language guidance first: what the feature does, how to use it, what the user will see. Put registers, timing and raw diagnostics in clearly labeled Advanced sections.
- Everyday actions should generally require **at most three clicks**; a guided setup wizard may take more.
- Minimize scrolling and redundant controls. Use a clean, consistent, compact dark UI. Group related settings.
- Never describe a planned feature as available. Label **implemented**, **host-tested**, **ESP-IDF-built** and **hardware-validated** separately.

## Firmware architecture (non-negotiable)

1. **Native ESP-IDF**, not ESPHome. ESPHome must not own RFLink SPI, GPIO, UART, RMT, radio scheduling, web server or firmware lifecycle. No ESPHome runtime or YAML configuration in v0.7 firmware.
2. One **protocol-agnostic RX/TX radio engine**, shared by all three CC1101 modules and all built-in/user decoders. No decoder-specific hardware driver.
3. RF decoder/profile manifests specify frequency, modulation, registers, receive and transmit encoding, timing and transport (packet/FIFO, GDO/RMT or GDO/UART). The radio manager owns hardware operations.
4. Exactly one component owns shared SPI and hardware mode changes. Serialize access and guarantee deliberate RX-to-TX-to-RX transitions, recovery and observable error reasons.
5. Track **hardware presence** separately from **busy/mode/health**. Normal protocol switching is not "offline".
6. Both received and transmitted actions require traceable diagnostic events; a successful write to SPI/FIFO alone is not proof of an on-air transmission. Never claim on-air success without measurement.
7. Preserve compatibility with future first-party and user-created decoders and device profiles; maintain a path for promoting user decoders into tested firmware decoders.
8. Avoid regressions in the working v0.6.6 reference; it is a comparison source, **not the current firmware or documentation specification**.
9. **One maintained active receive path per radio.** Target: OOK/RMT capture on both 433 MHz radios (select fixed slots or dynamic arenas by controlled hardware validation) and continuous FIFO streaming for 868 MHz within a validated RF profile. Do not add automatic transport hopping, parallel legacy receivers, or new user-facing transport selectors. Keep superseded source and firmware reproducible through immutable Git history/release tags; keep offline replay compatible with old capture formats. Remove retired transport-only code, build switches and UI routes from the active firmware after its replacement passes the relevant validation gates. Until then keep the currently usable receiver intact. See [RX buffering and streaming](docs/RX_BUFFERING_AND_FIFO_STREAM.md).

10. **Universal RX output is mandatory.** Only the acquisition adapter knows how a radio receives. All radios deliver the same versioned RxCapture, RxQuality and RxHealth interface; logging, UI, export, Analyzer and decoder engine consume the common model, independent of frequency. Codecs declare supported typed evidence/profile; preserve original pulse/byte evidence rather than invent conversions. All measurement fields have units, method, availability and reason. Null is not zero; capture counts are not messages. No new transport-specific public output forks. Follow [the normative contract](docs/UNIVERSAL_RX_CONTRACT.md), with common schema/parity tests, before expanding quality or decoders.

## Hardware and configuration

- Default board profile and default SPI speed belong in version control. Board-specific personal GPIO/SPI overrides belong to the Builder's persistent **local** storage, never in GitHub.
- Current documented reference GPIOs: shared SCLK 12, MOSI 11, MISO 13; 433.42 CS/GDO0/GDO2 4/5/6; 433.92 9/8/14; 868.30 15/16/17. **200 kHz is the current conservative default SPI clock, not a hardware-validated maximum.** Confirm any change against the actual board and tests.
- Pin changes are build-time/profile operations, not ordinary runtime web toggles. SPI speed changes must never interrupt active radio work without a controlled stop and recovery path.
- Keep Wi-Fi credentials, MQTT users/passwords, OTA credentials, keys, paired identifiers and captures with private data out of Git. Never log secrets.
- Firmware OTA updates must check board/profile compatibility and support the ESP-IDF A/B rollback path; a downgrade may also require storage-migration safeguards.
- PCB revisions, schematic, PCB layout, verified BOM and manufacturing artifacts must be mutually consistent. Do not invent manufacturer part numbers, pricing, validation or assembly status.

## Native logging and visual density — mandatory migration requirements

- v0.7 must inherit the v0.6 logging capabilities as **standard built-in functionality**: three independent signal logs, one shared noise log filterable by radio without duplication, bounded memory, persistent runtime limits, and System/Web diagnostics. See [v0.7 logging acceptance contract](docs/LOGGING_AND_UI_V07.md).
- Persistent crash/reset reporting is a release blocker, not an optional experimental debug feature. Keep a flash core dump, last failure summary, and historical reset reasons, including after power cycles. Do not disclose raw stack memory or credentials via an unauthenticated web endpoint.
- Design web layouts for readability **and** proportion. An oversized Logging settings card must not stretch neighbouring Language, Status LED, or Build cards. Keep independent-height cards, concise labels, visible save feedback and an immediately discoverable crash report.
- Never claim a log exporter, an on-air TX log, or persisted crash history is hardware-validated without tests on the actual board.

## Home Assistant Builder and releases

- Home Assistant is a **build/management integration**; RFLink must keep operating independently of Home Assistant.
- The Builder must support source ZIP import with a **diff preview**, keep unchanged files intact, back up replacements, protect local edits/secrets and never silently delete files.
- Make firmware locally/build-host compilable using official ESP-IDF; do not require Docker or a Windows compiler on the user's PC for the Home Assistant workflow.
- Support both USB flashing and Wi-Fi OTA, plus downloading exact build artifacts, after appropriate compatibility/identity checks.
- GitHub Releases are the source of version history; show the previous **five** stable firmware releases by default, with an **All releases** view for older/newer releases and prereleases.
- Allow rebuilding a selected tagged release with local board settings in an isolated workspace; keep its original commit identity and a hash-verified build history.
- Keep **Builder version**, **firmware source version** and **published firmware version** distinct. Tags and immutable commit IDs matter.
- Use short semantic firmware versions and radio-themed release names (v0.6 Radio Gaga, v0.7 Radioactive); patch updates keep the release family name. Keep human-readable notes and a short build/source hash.

## Test, release and safety gates

- Before declaring work complete, run all available tests, compile with the **real** ESP-IDF toolchain when available and report the exact results. Host syntax checks do **not** prove a full firmware build.
- Test RF hardware, TX/RX restoration, reboot, Wi-Fi, web OTA and rollback **on a board** before recommending a general release.
- Do not publish a flash-ready or stable binary based only on mock tests or stub headers. Do not overwrite a known-working v0.6.6 device during early v0.7 tests.
- Show actionable errors and avoid silently accepting unsupported modem registers, missing profiles or TX transports.
- Keep source/license attribution and third-party decoder provenance under review before publicly publishing imported code. Do not assume prior-source permission merely because the repository is public.

## Documentation rules

- Documentation describes **v0.7 only** unless a previous version is explicitly being compared.
- Do **not** bulk-copy the v0.6 manuals. Migrate *concepts* only after verifying the v0.7 implementation; omit obsolete features, screenshots and instructions.
- When changing behavior, update the beginner guide, relevant technical guide and [implementation status](docs/V0_7_STATUS.md).
- Write numbered, actionable setup steps; expand acronyms at first use; label examples as examples; include troubleshooting and expected outcomes.
- Keep board design files and the BOM under [hardware/](hardware/README.md) when verified. No fabricated quantities, pinouts or build instructions.

## Decoder architecture — one input and configuration model

- All live decoder dispatch consumes the existing typed `RxCapture` independent of receiver transport. A codec declares evidence type, processing phase, modulation, frequency bounds and length constraints in the same `DecoderInputConfig` as user recipes. Do not select by RMT/FIFO driver or create separate 433/868 decoder libraries.
- Preserve original waveform evidence, filtered derivatives and fixed packets versus stream windows. Never pass an arbitrary FIFO window as a complete packet; framing and validation belong to compatible codecs. Acquisition continues when diagnostic storage is unavailable.
- Use one decoder catalog and configuration workflow for built-in and custom decoders; different protocol parameters are allowed. Keep device profiles separate. Reuse existing user VM, `DecodeResult`, NVS and log/event model; converge built-in results before adding a device-specific UI or a second API. A configuration that cannot execute on the active profile must be explicit, not silently enabled.
- Temporary driver callbacks belong only in the common adapter. Retire direct decoder methods and duplicate recipe dispatch checks as each caller moves to the unified input. Keep release-channel fallbacks and tests until the replacement is verified.

## Development focus — avoid complexity without an end result

- The [active roadmap](docs/RX_LOGGING_ROADMAP.md) is the single work order. The [status page](docs/V0_7_STATUS.md) records current evidence; historical documents are not competing backlogs. Technical contracts and safety gates still apply.
- Before a PR, name the concrete device/user outcome or measured blocker, inspect existing implementation and tests (including native user library and Analyzer), and explain why reuse or a smaller change is insufficient. Prefer the shortest end-to-end slice over another preparatory layer.
- Do not automatically implement every new suggestion, including agent suggestions. Classify it as required now, deferred, or unnecessary and explain tradeoffs. A new abstraction must replace complexity or have a demonstrated need and a clear retirement plan for temporary bridges.
- Freeze working acquisition, schema, retention and Builder behavior unless evidence demands change. Diagnostics support the gateway; 100% RSSI coverage, additional metadata and perfect generic classification are not prerequisites for a verified device action.
- A decoder may proceed for a validated evidence path while other bands remain under investigation. Keep protocol validation independent of heuristic classification; do not claim a capture is a recognized message.
- Cleanup is bounded: remove only proven-unused code with dependency and release-channel checks and preserve historical readers, reference versions and regression coverage. No blanket rewrite or repeated cleanup phases. Do not remove active/RC fallback paths before the documented replacement gate.
- Every PR describes the smallest change, reuse, verification, actual result and remaining limitation. Prefer one current status checkpoint over appending repeated plans. Keep the 72 h and controlled-action release acceptance targets intact.

## Starting a new task

1. Read this file, [README.md](README.md), [docs/V0_7_STATUS.md](docs/V0_7_STATUS.md), the [current approved RX roadmap](docs/RX_LOGGING_ROADMAP.md), the [universal RX evidence contract](docs/UNIVERSAL_RX_CONTRACT.md), and the relevant source. Check latest main commits and open PRs; resume the next unfinished roadmap item and update the checkpoint when merge or hardware evidence changes.
2. Identify whether the request concerns **firmware**, **Builder**, **hardware/BOM** or **documentation**, and check the current implementation.
3. Make focused changes and tests; keep unrelated or working features intact.
4. Report changed files, executed tests, limitations and whether the result is safe to build/flash.
5. Do not commit personal data. Do not automatically publish stable releases or flash hardware without explicit user approval.
