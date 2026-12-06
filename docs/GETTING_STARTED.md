# Getting Started with RFLink Universal v0.7

Welcome! **RFLink Universal** is a do-it-yourself gateway that listens to and controls compatible wireless devices. It uses an ESP32-S3 board and three small CC1101 radio modules.

You do **not** need to understand electronics to use the finished RFLink web interface. This page explains what to expect without assuming technical experience.

> **Not ready for normal installation:** v0.7.0 *Radioactive* is still an experimental native firmware. Official ESP-IDF compilation has passed, but radio, OTA and rollback hardware tests are pending. Only use a separate test ESP32-S3, never the working v0.6.6 gateway. Read the [Experimental bench test guide](EXPERIMENTAL_BENCH_V07.md) before flashing.

## What should using RFLink look like?

**This is our intended workflow, not a tested installation guide.**

1. **Install RFLink Builder** in Home Assistant once, from the project's GitHub app repository.
2. **Select your board profile.** The default pinout and SPI speed are supplied; your personal changes stay local.
3. **Choose a firmware version** from GitHub Releases. Five previous stable releases are shown by default; choose **All releases** to see the full history.
4. Select **Build firmware**. The Builder will compile the selected native ESP-IDF source.
5. Choose **USB · This PC** to flash from the browser on your computer, **USB · HA host** for a board connected to the server, **Update over Wi-Fi (OTA)** or **Download firmware**. Options will only be enabled if the firmware and board pass their safety checks.
6. Open the RFLink web interface to learn and control supported wireless devices.

**Want to go back?** Select an older compatible release and rebuild or reuse a verified previous build. Downgrade safety and settings compatibility still require testing.

**Where are settings?** Use **Devices → your RFLink → Firmware** for everyday builds and installation. **Advanced → Hardware & Wi-Fi** allows editing the saved profile *before* installation only. After flashing or linking the physical board, hardware and embedded Wi-Fi settings are locked to prevent an unsafe mismatch. A different configuration currently requires a separate setup and deliberate USB installation; changing Home Assistant's **Defaults for new RFLinks** never changes installed firmware. **Source & release history** is for development and recovery, not ordinary firmware updates.

## Test the new 868 MHz receiver (Experimental firmware)

For controlled comparisons with a known doorbell or ventilation remote, see the [physical receive test plan](RX_PHYSICAL_VALIDATION.md). Save a full diagnostic CSV before changing firmware or settings; the new RMT timing observations are evidence of callback behavior, not a guarantee of reception.

**New builds from main and new Experimental firmware releases** use the
fixed 868.30 MHz 2-FSK receiver with CC1101 **GDO0 DATA and GDO2 CLOCK**.
The Home Assistant Builder selects this automatically when building a newly
published Experimental tag. There is no UART/FIFO hopping and no need to
manually set a CMake option. A previously published Experimental tag is
immutable, so choose the new build rather than rebuilding an old tag.

1. Open **Devices → your RFLink → Firmware** in the Builder, select
   **Experimental**, press **Refresh**, and choose the newly published
   version. Ensure that its release/source date follows the enabling
   change on main. Select **Build firmware** for your saved board profile.
2. Keep a verified rollback firmware image available, verify the compiled
   GPIO pinout (reference: 868 MHz GDO0 GPIO16 / GDO2 GPIO17) and use USB
   recovery if Wi-Fi/OTA is unavailable. This firmware is intentionally
   **not yet hardware-validated**; do not depend on it for essential devices.
3. After installing, open the firmware console/diagnostics and check the
   868 synchronous receiver start and its clock-edge/drop counters. The
   protected 868 recording API can then capture real messages for analysis
   using [the 868 evidence guide](CC1101_868_SYNC_BIT_EVIDENCE.md).
4. On the device's **direct private-LAN web address**, open
   **Logs → Radio → 868.30 MHz → RAW bit capture**. Enter the local
   management key, select **Arm capture**, operate your 868 MHz remote,
   then select **Freeze** and **Analyze captured bits**. The native
   replay runs on the ESP32 in a separate low-priority task and displays
   candidate protocol matches in the log viewer.
5. Optionally **Export & inspect CSV** to keep the private raw sample and
   compare with the original PC-side
   `python firmware/tools/replay_sync_bits.py` offline analyzer.
   Neither path transmits nor changes the radio profile.

**What to expect:** 433.42 and 433.92 MHz keep their existing OOK/RMT
receivers. On 868 MHz the firmware currently **records raw bits**, but
does **not yet decode live Itho/RAMSES messages into devices**. The fixed
radio configuration, correct GDO clock edge and ~38,400 interrupts/second
still require measured hardware verification. A failed 868 initialization
must report a fault rather than silently switching back to FIFO.

Pre-release (RC) and Stable firmware deliberately retain the old 868
63-byte FIFO receiver until the new approach has been validated.

For the private recording steps, keep your management key and raw RF
captured data on a trusted local network only: RFLink's management HTTP
endpoint is not encrypted. Do not export RF captures over remote Ingress.

## Updating source code without replacing files one by one

The planned Builder compares a downloaded or uploaded source package with the existing project and shows what is **new**, **changed** or **unchanged**. It preserves unchanged files, keeps local overrides separate and offers a backup before replacing changed files. It must not silently delete files.

## What is stored where?

| Location | Information |
| --- | --- |
| Public GitHub repository | RFLink source, documentation, example/default pinout and SPI speed, published release history |
| Home Assistant Builder (local only) | Your optional GPIO and SPI speed overrides, Wi-Fi/MQTT/OTA secrets, build preferences and approved firmware builds |
| RFLink device | The configuration the firmware actually stores on your ESP32; backup and restore behavior still needs verification |

Never upload passwords, device-pairing secrets, private keys or personal diagnostic captures to a public repository.

## Diagnose an ESP32 that restarts before Wi-Fi

In Builder v0.6.22, open your device and select **Diagnosis**. While the device is online, **Wi-Fi** shows live in-memory events together with up to 12 previous reset reasons and a saved crash summary from the firmware. For a bootloop, connect the ESP32-S3 to the computer by a USB data cable, choose **USB** and **Connect**, and select its serial port in Chrome/Edge. Press the ESP32 reset button **after** the monitor connects so early startup text can be recorded. The read-only monitor attempts to reconnect if the USB port disappears during a reset.

If the ESP32 never boots, Wi-Fi cannot retrieve a new crash report; the USB console is the immediate diagnostic source. Crash history is intentionally separate from volatile Radio/System/Web events. Always review a copied USB log for secrets before sharing it. Neither a confirmed flash write nor a last-known reset entry guarantees working radio hardware.

## CC1101 radio detection (development; hardware testing required)

The **Diagnostics → CC1101 power & SPI checks** card shows three separate radios. A
working SPI controller is not proof that a CC1101 is physically responding.
At a cold boot, RFLink reads the chip identity and tests a writable channel
register, then restores its original value before starting reception. While
receiving, the firmware only reads identity registers; after three consecutive
failed checks it reports the radio unavailable and retries later. **Readback
does not measure the actual 3.3 V rail**. The result still needs verification
against the physical board.

To compare the powered and unpowered conditions:
1. Switch the **entire board off** before changing wiring or 3.3 V.
2. With the CC1101 3.3 V supply disconnected, power the ESP32 and open
   **Diagnostics** (or capture the USB boot log). All three modules should show
   **Not detected**. Check the recorded PARTNUM/VERSION and probe errors.
3. Switch everything off again. Reconnect 3.3 V and restart. The modules
   should pass the boot readback test and enter receive mode.
4. Check **Logs → System** (or **Logs → Radio** for radio-specific events)
   and expand a CC1101 identity probe row to see the raw sample.

Never hot-plug the radios or remove their supply while the ESP32 is running.
An SPI identity/readback test is not proof of successful over-the-air RX.

## Early diagnostics (Stage 28 development)

The device now attempts to start logging, Wi-Fi and the local HTTP diagnostic service **before** configuring the three CC1101 radios. When you open **Diagnosis** from the Home Assistant Builder, you can see **Radio initialization pending** while the device is still preparing its RF subsystem; the startup checkpoint remains saved in flash for later inspection. The firmware also offers its existing authenticated OTA upload handler earlier, but a very fast reboot loop may end the connection before an upload completes.

The Builder does not confuse **diagnostics reachable** with **fully booted**: it waits for the correct physical MAC, board/profile and firmware, plus the new startup_complete=true signal, before completing automatic post-flash enrollment. For older firmware that does not expose that signal, the original rules still apply.

If early diagnostics are not reachable, connect the USB serial monitor *before pressing reset* on the ESP32-S3. A last reached checkpoint identifies where progress stopped, not the underlying cause. These changes require bench validation and must not replace a known-good RFLink v0.6.6.

## Boot checkpoints (Stage 27 development)

When the ESP32 starts, it stores a few **last reached** startup milestones in flash: NVS ready, CC1101 radio probing, receiver startup, network initialization, optional OTA verification, and application ready. Open **Diagnosis** in the Builder or **Crashes and restarts** on the RFLink's own web page to see the checkpoint next to recent reset reasons. These records survive normal restarts and power loss when NVS writes succeed; the current firmware does not keep full serial output in flash.

A last reached checkpoint is **not proof** that the corresponding component caused the restart. For example, a watchdog during radio initialization can also be caused by earlier setup or an unrelated task. An app_ready milestone means the HTTP application reached the end of startup, **not** that CC1101 RF reception/transmission is functional. If firmware never reaches its own web service, connect the Builder's **USB diagnosis** at 115200 baud and press the physical reset button after connecting. Very early bootloader failures cannot be captured by this in-app journal.

This code remains experimental until deliberately tested through resets, crashes and power loss on the separate ESP32-S3 board. Automatic safe-mode recovery and full decoded backtraces are not yet implemented.

## Crash and firmware identity preview

The development page shows three short cards: the last restart reason,
the status of the saved crash dump, and which firmware's ELF hash the
saved dump identifies. Expand **Boot history and build identification** to
inspect the exact build hashes or save a redacted JSON diagnostic report.
A matching **prefix** is not a verified full SHA-256 match; after an OTA,
the saved crash may be from the previous firmware. No task stacks or
passwords are included in the download. Physical panic and watchdog
tests on the separate board are still pending.

## Full retained logbook (development; hardware testing required)

Open **Logs** on your RFLink web interface. Choose **All, Radio, System or Web**. To view the shared noise ring, enable **Include noise** under All or Radio; there is no separate Noise tab. Use the radio dropdown to select a frequency, then tap any event to expand technical details. Select **Older** repeatedly to inspect older retained events (up to 64 rows per page); use **Newer** or **Latest events** to return. The newest page updates live; older pages maintain their original sequence boundary for consistent browsing. **Export CSV** includes all retained rows matching the selected source, radio and noise filters, not only the visible page.

The separate buffers hold **250 events for each of three radios**, **2,000 shared noise events**, **512 system events** and **512 web events** by default. Under **Buffer usage**, the numbers show how full each buffer is and whether its *own* oldest records have been overwritten. On phones the six-buffer overview is collapsed by default; tap Buffer usage to expand it. **A full noise buffer cannot overwrite any radio or web events.** Logs live in RAM and disappear after a reboot; they are not an unlimited permanent audit history. The three radio and shared-noise limits are configurable under Settings subject to the memory cap.

The **Web** tab records browser navigation and other frontend actions, failed HTTP API requests and successful changes made via POST. If the ESP32 itself is offline, it cannot record an unsuccessful request that never reached its server; inspect the browser or Builder console for those transport failures. This is deliberately more selective for successful read-only API polling to keep the log useful. No passwords, RF keys, request bodies or URL query parameters are retained. The **Radio** tab includes radio-specific system diagnostics (startup, driver errors and recovery). On mobile, the desktop table becomes compact, expandable cards: the event title, precise uptime, stream, radio and a short description appear without sideways scrolling. Tap a card for every available technical field.

## Earlier read-only logbook development preview

On a separate Radioactive test board, the Stage 24 prototype adds a compact
logbook with filters for the three frequencies, system events and web actions.
The shared noise log is hidden by default. The Stage 25
prototype also has a filtered CSV log export, and records each **actual**
transmit attempt when the RadioManager API is invoked: request rejected,
driver action, error stage and whether the previous receiver came back.
This is not a user-facing Send control and driver success is not on-air proof. Log sizes can be changed with the
device management key; the Builder does not store radio event history for you.
Crashes and boot reasons use a separate flash/NVS history. Until hardware
validation, do not replace a working Radio Gaga v0.6.6 board.

## What can I do today?

Read the project status and follow development. The firmware **has compiled with official ESP-IDF** in GitHub Actions, but reliable live radio operation, wireless transmission, pairing and OTA rollback still need dedicated ESP32-S3/CC1101 hardware testing. Do not install the native prototype over a working device.

Stage 22 improves the internal transmission safety checks. It does **not** add a transmit button yet: while a receiver is listening, RFLink can verify whether a matching transmit profile is supported without interrupting reception. A future authorized send will pause and restore that same receiver. See the [TX readiness and RX restoration guide](TX_STAGE22.md).

## Common terms

- **Firmware:** Software that runs on the ESP32.
- **OTA (Over-the-Air):** Updating firmware using the local network instead of a USB cable.
- **USB:** A wired connection that can be used to initially install or recover firmware.
- **BOM (Bill of Materials):** The list of parts needed to build a board.
- **SPI (Serial Peripheral Interface):** The data connection between the ESP32 and the radio modules.
- **GitHub Release:** A saved version with notes and, after validation, downloadable firmware.

## Continue reading

- [Current feature and test status](V0_7_STATUS.md)
- [Documentation overview](README.md)
- [PCB, assembly and BOM status](../hardware/README.md)
- [Logging, crash reports and compact web UI acceptance criteria](LOGGING_AND_UI_V07.md)

## Experimental 868 automatic RAW candidates and RX counters

Status: implemented in source; host regression and official ESP-IDF build gates are required. Physical RF validation remains pending.

The Status dashboard now counts recognized RX message events since boot per radio, not RMT captures, FIFO reads or continuous clock bits. RAW candidate totals are a separate counter; the same transmission may generate both a RAW candidate and a recognized message. Itho structural-only sync matches and nested RAMSES logical messages are not counted as recognized physical messages. On older firmware the new counters are unavailable, not zero.

For 433 MHz the existing RMT capture/filter pipeline retains longer pulse sequences (six or more durations, or saturation). For Experimental 868 MHz a separate low-priority consumer detects 32 alternating bits and retains an exact 504-bit MSB-first evidence window (63 packed bytes). The 8192-bit holdoff bounds capture writes. A partial window is discarded on sequence loss, epoch change, discontinuity or explicit window end; independent windows are never stitched. This is an experimental preamble heuristic, not universal packet framing, carrier/RSSI validation or a guarantee of complete messages. It may miss other preambles, short frames and transmissions during holdoff, and may capture interference. It does not change RF profiles, SPI, ISR, FIFO/Stable, decoders or TX.

The metadata uses the formerly inactive unknown FIFO ring (now 500 entries) in sync mode; payloads use its existing 256 KiB detail arena, separate from recognized 868 messages. The Logs viewer groups both buffers in each radio tile. The RAW record is code 55, not a FIFO packet; the exact retained payload is exported as `clocked_bits_hex` with a bit count. Open Logs → Radio → 868.30 MHz and expand a RAW candidate, export its RF JSON or use Export full CSV. Both the local interface and trusted Home Assistant Ingress use the same read-only logging access as 433 MHz, with no additional management key. The full CSV includes all retained automatic RAW details by default. Manual frozen bench capture remains independent and requires explicit authorization. Keep the RFLink HTTP interface on a trusted network.

Bench validation: record idle baseline, operate a known 868 control ten times with spaced presses, compare candidate and recognized counts, inspect exact windows and compare with a manual frozen capture. Repeat with both 433 receivers and verify Wi-Fi, queue drops, memory and retention. Do not interpret a preamble-window count as an RF message count. A future RF-energy/carrier-aware framing stage needs physical measurements first.

## Unified RX logging and retention (roadmap phases 1–2)

The 433 MHz receiver now finalizes a single ordinary receive log record after decoder dispatch. Recognized messages use Signal; unknown complete captures with at least six original and six decoder-input durations (including the synthetic idle tail), plus ambiguous matches, use RAW; short, filtered, saturated or otherwise incomplete captures use Noise. This conservative retention heuristic does not change the RMT filter, protocol decoders or receiver hardware. It is not yet a universal signal-quality classifier.

Original 433 timings are copied before filtering into a single optional 4 KiB PSRAM staging area owned by the existing RX worker. A finalized record retains the exact original waveform once; the decoder-input count, outcome and capture/decoder IDs are metadata. Noise metadata is bounded and tiny noise/detail sampling is limited per radio to 750 ms. Full CSV includes all still-retained original evidence without a management key. Ordinary forwarded/short/filtered counters are live telemetry; System retains saturation/queue-loss warnings and real driver errors. Decoder-specific diagnostic event counters remain available.

All three RAW metadata rings now retain 500 entries each (including legacy 868 unknown FIFO retention). The two 433 detail indexes each allow 750 entries; recognized 868 has 250, 868 RAW has 500, shared Noise has 2,000 and System/Web have 512 each. Byte arenas stay at 2,368 KiB with the same 5,274 detail-index entries; total including staging remains within the existing 30% PSRAM ceiling. Byte pressure and configured signal limits can still reduce actual detail retention. Known and unknown 433 share a band-specific byte arena; metadata rings remain independent.

Status now shows RX activity (RMT completion totals on 433, unavailable on 868 until RF burst detection), RAW candidates and RX messages. On 433 RAW candidates count unknown/ambiguous signals, not recognized messages; on 868 the existing heuristic still counts independent preamble windows. 868 automatic RAW and decoder hits are not yet correlated into one physical frame; this needs phase 3–4. See [the approved RX roadmap](RX_LOGGING_ROADMAP.md).

Validation: source changes and regression tests prepared; official ESP-IDF and physical board validation remain pending. Compare idle and controlled transmissions with exp.65, check exact original timings, counters, retention, queue drops, heap and CSV. No modem, SPI, TX, OTA or authentication changes.

## Phase 3: passive 868 RF activity telemetry (Experimental)

Status: source implementation; host, official ESP-IDF and physical validation required.

The sync RX worker reads CC1101 RSSI (0x34) and PKTSTATUS.CS (0x38 bit 6) after draining the existing DATA+CLOCK sampler, at most once per 10 ms. Existing modem registers are unchanged (MDMCFG2=0x00, no hardware sync-word detection). The shared SPI bus uses an immediate lock attempt and a 50 µs CHIP_RDYn budget per optional read; missed pairs are counted. No FIFO access, strobe, ISR change, decoder gating or new sampling task. The two register reads are not an atomic RF measurement. See TI CC1101 data sheet, sections 17.3 and 17.4 and status register descriptions: https://www.ti.com/lit/ds/symlink/cc1101.pdf.

Dashboard RX activity on 868 counts sampled carrier-high periods, not clock blocks or validated frames. One high sample starts a period; two low samples end it. A gap greater than 30 ms or RX restart breaks continuity; a first high after such a boundary is counted as a partial start, not a proven onset. Counts are boot-total. Actual sampling cadence depends on RX worker scheduling; short bursts may be missed or nearby bursts merged. Carrier sense uses the existing modem's AGC threshold; RSSI is an approximate dBm reading (signed register/2 minus nominal 74 dB offset), not calibrated signal power. RSSI is observational, not a new acceptance threshold.

Advanced RX diagnostics and the full CSV status context report sample count, carrier-high samples, missed pairs, partial starts, gap resets, maximum valid-sample gap, maximum read time, last sample uptime in microseconds, last/min/max RSSI (half-dBm units in the API), and carrier state. Missing current readings are null, and the dashboard shows unavailable until the first sample. No routine activity events are written to System, Noise or RAW. Existing RAW preamble capture and live decoders remain independent; correlation with real burst boundaries is phase 4. FIFO/RC/Stable RX is unchanged.

Board acceptance: compare exp.65/phase 1–2 baseline with passive listening and spaced known 868 transmissions. Check actual max gap, missed pairs, carrier-high proportion, RSSI range, 433 captures, sync queue losses and Wi-Fi. If carrier sense stays high at idle or misses known signals, diagnose before changing any thresholds or gating RAW. Do not interpret the new counter as a packet count or proof of complete reception.

## Phase 4a: descriptive RF evidence observations

Status: source implementation; host/ESP-IDF CI and hardware validation required. Phases 1–3 are merged; the phase 3 CI gates passed, but RF activity sampling still needs measured board evidence.

Open an existing retained RF row in Logs. The expanded RAW details display a short descriptive observation above the exact waveform; Export RF capture JSON and Export full CSV include the same versioned observation object (`rflink-signal-observation-v1`) when the original detail is available. No new log events, receiver task, retention change, hardware reads, decoder input change or management-key requirement. The firmware calculates features only on a copied detail snapshot in the existing HTTP/CSV read paths. Old firmware and the legacy small capture fallback may omit observations.

- **433 MHz pulse timing:** measured sum/min/max of absolute signed durations, high/low/zero counts, level changes and sub-30-us durations. Nonzero widths of at least 30 us are the timing denominator. Rounded 50-us width bins are bounded to 0–63 per polarity; widths outside those bins remain in the denominator. The two most frequent bins per polarity provide a descriptive support count. Fewer than eight timing samples or fewer than two high/low durations are insufficient; otherwise at least 75% support is labeled concentrated timing, less is varied timing. This describes timing concentration, not a calibrated signal-quality estimate, protocol recognition, repetition across frames, or a reason to discard a waveform. Decoder-input evidence can include a synthetic idle tail; original pre-filter captures remain unchanged.
- **868 MHz automatic 504-bit synchronous windows:** number of ones, transitions, alternating prefix length and longest constant run, plus independent statistics for the 472 bits following the first 32 trigger bits. The latter are labeled long constant run if a run covers at least half the tail, predominantly alternating if at least 90% of adjacent tail pairs differ, or mixed bits otherwise. These are descriptive patterns, not validation or complete frame boundaries. Legacy FIFO packets are not treated as clocked windows. Capture-specific RSSI/carrier correlation is not fabricated from a live or later status reading.

Use these observations to compare known transmissions with the passive baseline; assess actual carrier sampling gaps, RSSI range, candidate count, and queue losses from phase 3 before choosing any filtering threshold. Phase 4b will need bounded timestamp/epoch-aware carrier correlation and measured classification evidence; cross-capture repetition analysis and offline replay belong to phase 5. Keep RAW/Noise/Signal routing and all decoders unchanged until validated.

## Phase 4b: correlate automatic 868 RAW evidence with sampled RF activity

Status: source implementation, CI and physical validation pending. Phase 4a is merged with green CI.

Expand an automatic 868 RAW candidate in Logs to inspect the original bits, descriptive bit pattern and carrier context. The same optional `carrier_context` object is included in the per-capture API, RF JSON export and full diagnostics CSV. It records the RX epoch, estimated start/end in boot microseconds, valid sample count, carrier-high sample count, missed read pairs, first/last included read interval boundaries, approximate min/max RSSI in half-dBm units, first/last observed carrier activity IDs and whether the retained history starts late.

The clocked block records only its first and last measured edge times. Candidate boundaries are estimated by interpolation of bit positions between those endpoints, including a preamble split across adjacent blocks. Invalid endpoint timing is explicitly unavailable. The existing decoder task queries at most 64 already recorded RSSI/CS read pairs using an immediate attempt at the receiver mutex. It includes only pairs whose entire read interval falls within the estimated window and whose epoch matches. No extra SPI read, new task, ISR change or blocking history query. Delayed processing, lock contention or sparse sampling can leave no matching samples; this is not evidence of no RF. Missing RSSI is null, never zero or a current status reading. The two register reads are not atomic, and activity IDs describe sampled carrier periods, not verified RF frames.

Store a bounded trailer of at most 64 bytes with the existing 63-byte synchronous RAW payload in its current detail arena. Original bytes and hash remain unchanged. No extra retention ring, log event, buffer capacity change or authorization. The receiver retains a small fixed history (at most 2,304 bytes); no heap allocation in the query. Legacy FIFO/pulse storage is unchanged. Older payload-only sync evidence reports not recorded. The legacy `quality_state` still refers to packet quality metadata, not this separate approximate carrier context.

The labels describe observations only. No RAW-to-Noise routing, RF threshold, decoder gate or recognition change has been made. Correlation of individual protocol hits with captures and tuning classification still require measured board data. Validate with a passive baseline and known spaced 868 transmissions; compare valid/missed samples, timing estimates, activity IDs, RSSI range, queue losses and heap. A low or absent carrier sample never justifies rejecting a candidate by itself.

## Phase 5: offline automatic 868 RAW replay (Builder 0.6.58)

Open the existing RF Replay page in Builder and analyze the device snapshot or upload a full diagnostics CSV or RF capture JSON. Automatic 868 `clocked_bits_hex` records (exactly 504 bits / 63 packed bytes) now enter the same replay engine as legacy FIFO bytes and 433 signed durations. The CLI and Builder use identical Python and C++ sources. The image builds the existing firmware synchronous scanner together with the legacy codecs. Each automatic window is scanned independently in both polarities; no concatenation, invented edges, carrier-based gating or hardware access. Manual frozen recording block rows are not stitched by this engine.

Itho structural matches, RAMSES checksum matches and embedded RAMSES matches remain separate. Only a non-embedded RAMSES checksum match in a non-truncated scan is reported as a protocol verdict for a clocked window. A missing match does not rule out a protocol because a fixed window can end before a complete message. `--structural-only` skips native decoding.

Reports include descriptive bit statistics, whitelisted existing signal observations and carrier context where present. Exact bit-window groups require equal full payload and frequency and at least two distinct capture IDs. All result rows remain; groups do not prove repeat transmissions or identify devices. No approximate merge of differing payloads. Consolidated 433 metadata exposes original/decoder-input duration counts without inventing a second waveform; legacy paired records remain supported. Existing 433 timing hypotheses and clustering thresholds are unchanged.

The existing compact diagnosis adds only aggregate 868 counts, without raw payloads. The private replay bundle retains exact samples for later decoder comparisons. Builder processes uploads locally and temporarily; no upload to external services. Existing size and capture limits remain. This is a Builder/tools change, not an ESP32 receiver change. CI and actual hardware data validation are required before stronger classification or decoder migration.

## Phase 6a: sampled carrier activity timeline and cadence validation

The RX worker retains its watchdog-safe blocking delay and its existing bit-drain/optional SPI order. The minimum interval between optional 868 RSSI/CS read attempts is reduced from 10 ms to 5 ms to avoid unnecessarily skipping eligible worker passes. This is **not** a guarantee of 5 ms sampling: scheduler ticks, receiver work and shared SPI determine the actual interval. No new task, busy wait, global scheduler change, ISR or modem change. Measure before attempting a more invasive timing optimization.

Status and full CSV device status include the requested minimum interval, sum/count of valid sample gaps, total optional read time (successful and failed pairs), and completed carrier periods. The UI shows mean valid gap. Read time includes SPI/driver overhead; it is not a CPU utilization measurement. Compare with the same board/profile and SPI settings before and after; check bit losses, queue drops, RMT counters, internal heap and watchdog resets.

Each completed observed carrier period now produces one metadata-only event (code 56) in the existing shared Noise stream, visible with Include noise enabled and in the full CSV. The name explicitly says unclassified: carrier alone is not a frame, a RAW candidate, or proof of noise. Records include activity ID, first sampled high timestamp, first-to-last high sample span, high sample count, peak approximate RSSI, missed read count, partial start and end reason (two lows, gap or receiver stop). A single high sample has span zero; exact RF onset, end and duration are unknown. Events are appended on completion and sequence ordering can therefore differ from first-high timestamp order. The CSV context JSON (schema rflink-carrier-period-v1) names these fields; raw numeric fields are compact encodings, not TX parameters. Count fields and spans saturate at their storage limits. No extra detail payload or buffer capacity, and no periodic sample-by-sample log entries. Continuous carrier yields one record only when the period closes. The ordinary shared Noise retention/overwrite policy applies. RAW captures and recognized counters are unchanged. Existing activity IDs allow comparison with the phase 4b RAW context; they do not establish one-to-one frame correspondence.

Decoders, RAW/Noise routing for existing captures and thresholds remain unchanged. Source implementation and tests prepared; CI and physical validation are required.

## Phase 6b: experimental carrier-triggered RAW windows (Builder 0.6.60)

Experimental synchronous RX keeps four recent complete clocked blocks in a bounded task-only history. A new sampled carrier activity starts one pending recording. Select original whole bytes with interpolated sample times from up to 30 ms before the first sampled high to 20 ms after the last sampled high, capped at 50 ms after the trigger and 384 bytes (3072 bits). The actual RF boundaries are unknown. Wait for completed blocks; reset on epoch changes, bit discontinuities, invalid boundaries or stop. Report missing prehistory, capture limit, aborted/skipped windows and zero-wait queue drops. One pending recording at a time; additional activity while awaiting a completed block may be skipped. Continuous carrier is bounded, not repeatedly logged.

A separate two-entry zero-wait queue hands the immutable window to the existing lower-priority decoder/logging task; the live codecs and modem remain unchanged. Code 57 uses the existing 500-entry 868 RAW ring and byte arena; code 56 remains the compact Noise activity timeline. Expand code 57 in Radio Logs, or export full CSV / RF JSON (`carrier_bits_hex`). The CSV includes activity ID, sampled span, missing prehistory and limit flags. Carrier context can be unavailable due to lock contention. Builder replay imports variable windows as observation-only evidence, not fixed-length native protocol inputs.

Preamble-triggered RAW remains independent. Do not discard either window based only on estimated timing; use activity IDs and timestamps for overlap analysis before implementing safe deduplication. No new classification or thresholds. Host tests and official firmware CI must pass before flashing; actual capture coverage, bit/queue loss and internal heap require board validation.

## Offline signal families (Builder 0.6.61)

RF Replay now groups original pre-filter 433 MHz captures by candidate pulse-distance, pulse-width or complementary timing model, polarity, bit length and close absolute timing centers. This is separate from the existing exact-shape clustering: values may change within a family. Only distinct capture IDs are counted. Families require two captures; up to 256 families and 16 per timing bucket are considered, with skipped candidates counted and the largest 40 repeated families reported. Per-family statistics include distinct candidate patterns, largest exact repeat, fixed/variable positions, a predefined inversion comparison of the first two 32-bit fields, and median boot-local interval (events less than 250 ms apart are combined for cadence only). These are hypotheses, not CRCs, device IDs or a reception-rate measurement. Use single-device exports for cadence; incomplete retention and mixed sources can distort it. No new raw values enter the family summary, no firmware changes, no transmission and no external service. rtl_433 protocol comparison and known-transmission validation remain follow-up work.

## Offline rtl_433 comparison (Builder 0.6.62)

RF Replay additionally compares retained original 433 MHz OOK pulse pairs with the separately installed Debian rtl-433 package (upstream: https://github.com/merbanan/rtl_433; pulse file specification: https://github.com/merbanan/rtl_433/blob/master/docs/IQ_FORMATS.md). No new ESP32 decoder or radio hardware access. The Builder runs the executable with an empty configuration, file input and local JSON output only. No internet destination or uploaded command options. Original durations are preserved; only unmatched boundary durations are omitted, without creating a sync gap. Neither 868 clocked bits nor FIFO bytes are converted to OOK. Default enabled upstream decoders only. At most 512 distinct OOK files and 25 seconds per report (2 seconds per invocation); duplicates reuse successful results. Untested captures and errors are counted separately. The CLI opts in via --rtl433; structural-only skips the external comparison. If the executable is unavailable, the existing replay still works.

A decoder match is separate from RFLink's native protocol verdict. Show model and decoder-reported integrity (not a separately verified CRC). When the decoder supplies an ID, group by radio, model, protocol, ID and channel in memory, and expose anonymous report-local D labels, never actual identifiers, measurements, or commands. Model matches without an ID are not individual devices. Multiple matches can remain ambiguous; model and device counts are not transmission counts. Only controlled known transmissions establish physical device identity and reception rate. No private captures are stored outside the existing temporary replay workspace. Actual rtl_433 compatibility and device identification require integration and hardware evidence.


For the dynamic 433 MHz capture arena and the separate planned 868 MHz streaming FIFO experiment, see [RX buffering and streaming](RX_BUFFERING_AND_FIFO_STREAM.md). The normal full CSV includes per-radio queue capacity, pending captures, peak use and drops. A larger queue does not remove the individual capture limit or prove RF reception.


The next 868 MHz continuous FIFO receiver is being developed in isolated increments. The first source increment implements safe byte acquisition and a bounded stream buffer, but does not change the receiver selected at boot. No configuration or flashing step is needed for this increment.

The candidate streaming FIFO now also has an independent timer-notified worker and a manager route. It is not enabled at boot yet, so there is still no new user option or required flashing step.


**Current Experimental receiver (source pending CI):** Streaming FIFO replaces the older DATA+CLOCK receiver at boot. In Diagnostics or Logs, select 868.30 MHz to see byte counts, overflow, ring use and service timings. Full CSV includes these counters. Bytes are drained for transport diagnostics only; the old synchronous capture controls are hidden. Keep a rollback image; do not interpret bytes as messages. RAW retention and hardware validation remain pending. RC/Stable keeps fixed packet FIFO.


New streaming RAW windows appear under Logs > 868.30 MHz. Expand a row or export the full CSV to inspect exact bytes, epoch and offsets. Carrier sampling is approximate; a window is not a message. The Analyzer accepts these records as observation-only; no automatic protocol recognition from streaming windows is claimed.


**Editing an installed RFLink (Builder 0.6.67):** Open Devices > RFLink > Advanced > Edit pinout & Wi-Fi. Select Hz, kHz or MHz and type the SPI speed. Save and build. Hardware/provisioning changes require USB on the same device; back up device settings before provisioning. The running configuration is not changed by saving. Existing OTA profile validation remains in place.


**433 MHz regression test:** the current test increment restores the earlier fixed-slot RMT receive backend. Keep your existing SPI speed and hardware profile. Build and install the next validated Experimental image, operate a known 433 MHz transmitter several times, and export the ordinary full diagnostic CSV. The 868 MHz streaming path and RAW logging remain unchanged. This is a controlled A/B test, not a proven hardware fix.


**Offline FIFO evidence (Builder 0.6.68):** Import a full diagnostics CSV from one RFLink in RF Replay. Compare retained streaming FIFO window overlaps and inspect FF/zero-byte counts. Conflicting overlapping bytes warrant investigation; identical bytes support export consistency, not on-air correctness. No additional device connection or decoder is needed for these observations. Windows may omit data between carrier triggers by design.


**Shifted FIFO patterns (Builder 0.6.69):** RF Replay compares informative bit patterns even when the bytes start at different bit positions or their polarity differs. It excludes known overlapping source ranges, shows search limits and reports candidates only. A matching pattern is not a decoded device, and a missing match is not proof of no reception.

### Signal strength during receive testing

The Experimental receiver distinguishes current channel RSSI (Received Signal Strength Indicator) from a capture-associated measurement. A capture without an eligible sample displays unknown signal strength, not the last idle reading. During board testing, export the universal diagnostics CSV after repeated known remote-control actions and compare reception, RSSI coverage and loss counters. The FIFO sampling coverage follow-up is pending hardware validation.

### Test the doorbell decoders (Experimental)

Open Logs > Radio > 433.92 MHz after installing a validated build containing the native doorbell increment. Press a known doorbell several times, with pauses, and look for **Byron SX (doorbell candidate)** or **Doorbell32 (doorbell candidate)**. A single timing match and a repeated matching code are distinguished; neither is an enrolled device or checksum-verified message. Export the universal CSV promptly and note the action times. No TX is enabled. Existing original RAW details remain available.

### Inspect the decoder library

Open **Decoders** in the RFLink menu (local or Builder Ingress). The same cards show built-in and custom recipes, RF input requirements and receiver availability. **Ready for RX** does not mean a physical device has been verified. **Needs packet framing** means fixed-packet decoders cannot yet consume Experimental streaming FIFO windows. Custom recipe names and codes are not included in public status. The cards show the running configuration. To edit custom recipes on a trusted LAN, open Manage custom decoders, enter the existing OTA password and load saved decoders. Create a draft from at least three independent labelled examples per action, or select an existing recipe to rename, replace its disabled rules, enable/disable or delete an unreferenced draft. Examples use `pressed: 500,-450,500,-450,...` (signed durations in microseconds, or decimal bytes for a complete fixed packet); the capture wizard is not yet available. Changes are verified in NVS and take effect after a manual restart. Packet recipes cannot be enabled on streaming firmware. Built-in settings and device enrollment remain pending. Do not use the management key over an untrusted connection.

### Learn from the Logviewer

Open Logs > Radio and expand a known received event. Set an action label in Decoder examples and select **Add as decoder example**. Resume live and repeat with separate presses spaced about ten seconds apart. Select one capture per press, at least three for each action. Only compatible complete inputs are accepted; a FIFO stream window is not a packet. The selection stays in browser memory until cleared or the page is reloaded; it is not saved automatically. Open the decoder editor, load the saved library with the existing key, use the selected examples, and create a draft or replace disabled rules. Explicitly enable and restart after validation. A saved recipe still needs a controlled positive/negative hardware test; timing matches do not establish device identity.

## Decoder results in Logs

Open Logs → Radio. Decoder and Result show the existing event verdict independently of frequency. A checksum, structural or recipe match does not establish an enrolled device; doorbell timing candidates are not checksum-validated. Select Result (this page) to narrow the currently loaded events and use Older or Newer to inspect other pages. Include noise remains independent. Export full CSV still exports all retained logs regardless of these display filters.

**Experimental RAMSES-II receive check:** After the new firmware passes CI, install on the test board using the existing Builder. In Logs select 868.30 MHz, operate the known ventilation remote ten times with spaced actions and record timestamps. Look for RAMSES-II command/status records and export the full CSV promptly. RAW windows remain available separately. A checksum-valid telegram is not a paired device or proof of a physical action; no new TX or automatic pairing is enabled.
