# Unified RFLink RX logging and detection roadmap

## Current priority — universal output (2026-11-30, owner confirmed)

The owner explicitly requires identical logged evidence and quality fields for every radio, and only the hardware driver may need to know how reception works. [Universal RX evidence and diagnostics contract](UNIVERSAL_RX_CONTRACT.md) is the normative design. Its implementation sequence A–E takes precedence over the earlier work order below; the earlier reliability gates and physical measurements remain relevant.

1. Phase A1 (#268) and A2 (#269) merged; inspected source checks and all four A2 workflows passed. The native types are not yet wired to live receivers.
2. B1 (#271), B2 (#273) and B3a (#275) merged; all inspected workflows passed. B3b1 adds RMT completion-local epoch, callback sequence and monotonic observation time to the driver and existing RAW detail export, with regression tests; CI pending. Next B3b2: connect both OOK receivers to the common retained capture stage and compatibility sink. Unlike FIFO, pulse finalization needs the original 4 KiB scratch and metadata simultaneously; resolve bounded ownership without aliasing, shrinking buffers silently or adding task-stack temporaries. Then integrate common private JSON/CSV output, missing-RAW records and downstream enrichment.
3. Unify RSSI/carrier/quality and health measurements, with explicit availability, coverage and safe scheduling. Address FIFO service deadlines separately; preserve the build 77 baseline.
4. Deliver identical Logviewer, CSV, capture JSON and Analyzer output and verify cross-radio parity plus older export compatibility.
5. Improve common observation/classification, offline deglitch/bit-pattern analysis and controlled RF validation before adding live decoders.

Checkpoint: #260/#262 merged. Build 77 is running; first doorbell test shows useful captures, but five reported actions cannot be individually confirmed. Distance/obstruction and actual missed reception remain unresolved. Keep build 77 for repeat tests at known distances with exact action times. #263, #264 and #267 are merged with passing inspected CI. Builder 0.6.69 is on main. Their analysis functions are reusable, not the final public contract. #265 is held as a draft; its OOK-specific RSSI public fields must be reworked before merge. Do not equate historical 868 sync RSSI with actual streaming FIFO RSSI. No changes to hardware or firmware made in this design checkpoint.

## Earlier approved roadmap — 2026-11-30 (historical work order; reliability gates retained)

This section records the earlier development order approved on 2026-11-30; the universal output checkpoint above supersedes its ordering. It supersedes the older phase numbering and receiver assumptions in the historical plan below. Preserve the earlier implementation notes as technical history; do not reactivate retired receivers merely because historical notes describe them.

**Start here in every new development conversation.** Read AGENTS.md, V0_7_STATUS.md, this roadmap, the latest main commits and open PRs. Verify the installed firmware/Builder versions and newest measurements separately. Update this checkpoint when a PR is merged or physical acceptance changes; record the next concrete action. A merged PR or passing host test is not a hardware acceptance result.

### Current checkpoint — 2026-11-30 (after merges)

PRs #260 and #262 are merged. All four inspected #260 workflows passed on head `20dc7595e9d11175a913127021e41fd4165a5d39`. Main now uses the fixed-slot 433 RMT A/B baseline; no new board measurements yet. Next physical action: compare ten spaced known 433 transmissions per available band with unchanged board/profile/SPI, export CSV, then expand to the full acceptance test. While awaiting board evidence, an independent Builder-only FIFO replay integrity increment adds adjacent offset comparison and bit statistics; a subsequent Builder 0.6.69 increment adds bounded shifted-pattern search at arbitrary bit offsets and both polarities, with shared source offsets excluded. CI and physical acceptance remain separate. FIFO service optimization remains open. No active receiver changes in this increment.

### Baseline and evidence (pre-merge snapshot)

- Main includes PRs #246, #248, #250, #252, #254, #256 and #258; Builder source 0.6.67. PR #260 is open at this checkpoint, testing the pre-#250 fixed-slot RMT backend. Its inspected Actions runs reported action_required; do not merge on that basis alone.
- Private diagnostic CSV and replay report from 2026-11-29 to 2026-11-30; installed Experimental build 76, approximately 27 h 43 min uptime. Last CSV event 2026-11-30 18:25:32 UTC; last replay capture 18:20:01 UTC. Only aggregate evidence is recorded here, never private CSV, identifiers or raw payloads.
- All three CC1101 modules present and SPI healthy at the tested local 6 MHz setting (not a change to the repository default). Zero SPI transfer errors. Minimum free internal heap 14,528 bytes; monitor under Wi-Fi/OTA load.
- 433.42: 81 callbacks and 81 successful rearms, max 48 us, no RMT errors. 433.92: 154 callbacks and 154 successful rearms, max 50 us, two saturated captures, no RMT errors. The dynamic backend therefore did not universally stall; later one-callback observations motivating #260 need a controlled reproduction. No causal conclusion yet.
- Replay: 641 captures (81 / 60 / 500 by radio), 112 insufficient pulse sequences, 29 no stable timing candidate and 500 FIFO observation-only windows. Zero verified protocols. Four 433.92 captures have 49 signed durations, total duration about 32.15 ms and similar timing; promising repeated signal, not a verified protocol/device. rtl_433 tested 29 eligible inputs, zero models. Preserve private reference samples locally.
- 868 stream: 478,593,482 bytes read, zero software-buffer dropped bytes, two hardware overflows, five gaps, zero I/O errors, 4,136 slow status pairs, maximum poll gap 19,135 us, peak ring usage 168 of 16,384 bytes. All 500 retained replay FIFO windows are observational evidence, not decoded packets. 980 older 868 RAW entries overwritten; 40 event details missing/expired and export sequence gaps disclosed. Do not equate retention eviction with transport loss or count stream bytes as RF messages.
- At nominal 38.4 kbit/s the 64-byte hardware FIFO fills in about 13.3 ms from empty; remaining service budget depends on occupancy. A 19.135 ms poll gap is a risk, but the cause of overflows is not established. Investigate Wi-Fi/scheduler/SPI contention rather than asserting causation.
- No controlled reception-rate or end-to-end RF integrity claim follows from this passive capture.

### Development order and acceptance

| Phase | Current state | Work and exit gate |
| --- | --- | --- |
| 1. Native infrastructure | Implemented in large part | Preserve native ESP-IDF, shared SPI ownership, profile identity, Builder, OTA and diagnostics. Verify safe boot, crash history and rollback before release. |
| 2. RAW logging and offline analysis | Implemented in large part | Preserve current Logviewer, CSV/JSON, 500 RAW records per radio, bounded memory and provenance. Distinguish retention from acquisition loss. Finish FIFO analyzer support and export integrity checks. |
| 3. Reliable 433 MHz RX | **Current priority** | Review #260 and get required CI green. Compare fixed slots with dynamic arena on identical board/profile/SPI, controlled repeatable known transmissions and passive baseline. Measure callbacks, rearm, saturation, drops, original pulse consistency and heap. If stalled, independently measure GDO2 activity. Select one proven active RMT backend; preserve alternatives in Git. |
| 4. Reliable 868 MHz RX | Next parallel workstream after isolated 433 A/B | Preserve continuous FIFO streaming. Investigate poll deadlines, slow status pairs, SPI arbitration and Wi-Fi scheduling. Evaluate GDO FIFO threshold wakeup with bounded periodic fallback, no SPI in ISR; validate overflow recovery and epochs. Keep 16 KiB stream ring initially. |
| 5. Generic signal recognition | Planned | Offline first: analyze FIFO bytes at bit offsets, polarity, informative repeated patterns, carrier trigger duplication and safe overlap using same boot/epoch/offset and exact byte agreement. Never stitch across gaps or assume windows are frames. Improve 433 timing families, distinguish noise from candidates; validate against known signals before changing filters or routing. |
| 6. Native decoder integration | Planned | Reuse existing Itho/RAMSES-II and 433 codecs and v0.6.6 comparison; require valid framing, length and integrity where available. Host fixtures plus real controlled captures; no automatic device learning from unverified patterns. |
| 7. Devices and UX | Planned | Simple web-based decoder/device creation, learning wizard, verified device identity, TX with measured RX restoration and Home Assistant integration. Keep local independent operation and normal Logviewer workflow. |
| 8. Stable release | Planned | Run long-duration physical tests, recovery/OTA/rollback, documentation, release review and retirement of obsolete live paths. Keep history and offline compatibility. Explicit promotion only. |

### Next work items (small independent PRs)

1. **Done:** #260 merged after green CI; #262 roadmap merged. Do not introduce unrelated receiver changes.
2. Run physical 433 A/B on identical settings; compare both radios independently. Use a known transmitter per band (e.g. 433.92 doorbell); label test timestamps and count actions, repeats and missed events. Compare latest build with build 76 and the fixed-slot baseline.
3. Improve 868 service deadline observability and scheduling in a separate PR. Prefer measurement before tuning; evaluate threshold GPIO wakeup plus bounded polling. Verify no SPI in ISR, bounded service and exclusive manager ownership.
4. Extend offline replay to understand fifo_stream_hex: byte-offset continuity, overlapping windows, informative shifted bit evidence, complete/incomplete and untested states. Maintain historical replay formats. No new live decoder yet.
5. Investigate double carrier triggers and 433 timing families; identify verified known-device evidence and document remaining uncertainty.
6. Reconcile stale current-status documentation and diagnostic labels; then advance through decoder/device/TX/release phases.

### Proposed quantitative acceptance targets (not achieved results)

- 72 h passive listening: zero unexpected resets, SPI errors, RMT rearm failures, software queue/ring drops or hardware FIFO overflows during normal RX.
- At least one suitable known transmitter per frequency and 100 spaced known actions per device, at least 99/100 correctly detected actions using a defined matching rule; do not count retransmitted frames as independent actions. Report false positives and missed actions. A 100-action result is a test target, not a statistical guarantee.
- Wi-Fi reconnect and web/CSV/JSON load must not stall receivers; test OTA update, rollback and deliberate recovery separately, marking intentional RX gaps.
- FIFO service margin must be measured against actual occupancy and configured bit rate. Verify monotonic offsets within epochs, explicit gaps, exact exported retained bytes and no unmarked loss; do not require infinite history from bounded rings.
- Record internal heap minimum, largest block, task stack headroom and buffer peaks under combined load. Do not increase buffers or change modem/SPI settings without evidence.
- All required source/host and real ESP-IDF checks green before recommending a test build. Hardware evidence is mandatory for promotion. Do not silently deploy or flash.

### Architectural guardrails

One maintained RX path per radio: OOK/RMT on both 433 bands, continuous FIFO streaming on 868 in Experimental; choose the RMT buffering backend on evidence, not preference. RC/Stable policy stays unchanged until explicit promotion. No runtime transport selector, automatic hopping, parallel legacy RX or decoder-specific hardware ownership. Preserve source, immutable releases, historical replay and shared codecs/TX in Git; retire superseded live code only after acceptance. No routine system-log RF spam, no private captures in GitHub, no new protocol migration until reception validation supports it. Keep current tested local SPI setting, RAW capacity and stream ring size unchanged initially.

## Historical roadmap and implementation notes (2026-11-25 onward)

The following sections are retained for engineering provenance. Their status and transport descriptions refer to their original increments, not necessarily today's active build.

Agreed development plan (2026-11-25). The three CC1101 radios use the same logical RX categories and dashboard counters, while their actual receive transports differ. Keep the firmware local, use the same local and trusted Ingress UI, and never gate existing decoders on an unvalidated classification heuristic.

| Phase | Scope | Acceptance |
| --- | --- | --- |
| 1 | Consolidate reception logging; separate Noise, RAW and Signal; remove routine System summaries | One ordinary receive record per 433 RMT capture, original RF evidence retained once; real driver failures remain observable |
| 2 | Bounded retention | RAW rings 500 per radio; Signal rings 250 each by default; shared Noise 2,000; System and Web 512 each; better use the existing byte arenas and stay within 30% PSRAM for details |
| 3 | 868 RX activity | Investigate CC1101 RSSI/carrier sense; count distinct RF activity periods, not continuously clocked bits; measure sampling gaps, shared SPI cost and RX losses |
| 4 | Generic signal classification | Observe timing, structure, completeness, RSSI/carrier where available and repetition. Correlate real 868 bursts with RAW evidence and protocol outcomes; tune only against measured data |
| 5 | Offline replay | Analyze exact original 433 timings and automatic 868 bit windows; preserve provenance, bit boundaries and unavailable evidence markers. Group repeated captures without silently losing distinct payloads |
| 6 | Hardware validation | Passive baseline, controlled transmissions on each radio, missed captures and counter accuracy, queue losses, memory/CPU/Wi-Fi/OTA stability; compare to exp.65 |
| 7 | Decoder and device expansion | Migrate and improve v0.6.6 protocols, expand user decoder/device tooling and verify on real hardware |

## Interpretation

RX activity counts acquisition events (433 RMT completions; 868 RF burst detection is pending). RAW candidates are unknown or ambiguous captures worth investigation, not proven messages. RX messages are recognized decoder events. 868 preamble evidence and native decoder hits are currently independent; do not add their totals as a count of unique physical messages.

For phases 1–2, a complete unknown 433 capture with at least six original and six decoder-input durations is retained as a RAW candidate; ambiguous matches also qualify. Recognized messages take precedence even if short. Short, filtered or incomplete captures go to Noise, with compact metadata and limited original-detail samples. This is a provisional conservative policy, not a claim of reliable RF structure classification. No changes to the actual receiver or decoder inputs.

The ordinary diagnostic export includes still-retained RAW evidence and sampled Noise for all radios without a management key. Keep separate manual frozen bench controls and OTA security unchanged. No personal captured RF data belongs in GitHub.

**Status:** phases 1–2 implemented in source on the development PR; host/ESP-IDF CI and physical acceptance pending. Phase 3 is merged with green CI; phase 4a is merged with green CI. Phase 4b adds observational carrier context; classification tuning and phases 5–7 remain planned.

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
