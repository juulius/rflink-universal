## RSSI coverage follow-up — source implemented; CI and board validation pending

Build 87 passive board checkpoint (1192 s): all 25 retained captures used universal storage, no storage refusals or legacy fallbacks. RSSI reads succeeded 49093/48163/1733 times on radio IDs 0/1/2, but none of the retained captures had an associated sample. The three OOK captures are single pulses; they cannot establish association behavior on real telegrams. FIFO uses a separate opportunistic lifecycle try-lock and may be starved by the deadline task; the CSV cannot establish whether contention, carrier eligibility or coordinate mismatch explains missing association. This change uses the ordinary consumer's existing pop lock for nominal RSSI reads, with no new task or deadline-worker SPI. FIFO reads are capped at one attempt per 20 ms during carrier activity and per 200 ms when idle; both carrier checks and same-epoch coordinate matching remain mandatory. The common status exposes adapter-prequalified successful/failed attempts separately from per-capture association. OOK cadence, profiles, RAW and schemas are unchanged. Extra reads can still delay FIFO service, so compare controlled board runs before acceptance. Host regression assertions added; real target build, release and RF tests pending.

## Common RSSI measurement and capture association — source implemented; CI pending

#284 and #287 merged with all four inspected PR-head workflows green; #286 CI tracker fix also merged with green source checks. Universal preview export is source/CI validated, not yet board/Ingress validated. This increment implements actual nominal CC1101 RSSI reads for both active OOK/RMT receivers and Experimental continuous FIFO. A common bounded 16-sample history per radio allows at most one read per 20 ms, after an epoch settling interval, through the existing opportunistic shared SPI lock. The ordinary RX consumer performs the reads, not ISR or dedicated FIFO worker. OOK selects samples in a conservative estimated callback-relative interval; FIFO selects same-epoch service frontier samples within the carrier-associated part of the window, with carrier high before and after the read. These are associations, not measured on-air boundaries or exact byte RSSI. No eligible sample means unavailable/unknown RSSI; do not copy the latest unrelated value. Counts represent retained matching samples/attempts, not full coverage. History lookup contention is explicit. Nominal signed register conversion uses 74 dB offset, 0.5 dB resolution; no board calibration.

Retained pulse/FIFO trailers carry the same compact quality evidence without changing RF arena capacities. Record bytes grow; effective retention can change. One shared RxQuality projection and serializer supply minimum/maximum/last/mean dBm, sample and missed-attempt counts, observation times, method and calibration state. Existing status and full CSV context include current channel RSSI and boot-scoped successful/failed read counts, distinct from capture RSSI. Both local and Ingress Logs interfaces display capture RSSI; Builder 0.6.71 imports whitelisted quality from either capture format and reports associated sample coverage/peak ranges. Alternate RC packet/sync paths retain existing behavior. Noise floor, SNR, LQI, CRC and sample coverage fraction are not inferred. No register profile changes, decoder additions, new tasks or ISR SPI reads. Additional history RAM and SPI activity are real costs; opportunistic SPI and a short readiness budget do not guarantee a hard wall-clock deadline, especially during preemption. Board comparison with build 84 and actual local/Ingress export tests remain mandatory. Host regression fixtures added; CI/target build pending. #265 remains draft pending replacement validation.

## Live universal capture output — merged; CI passed

The existing full diagnostics CSV and individual RAW JSON routes now support `rx_schema=2`. Both Logs interfaces expose the optional Universal capture format (preview) when the device advertises support. Existing CSV columns, event rows, System/Web context and historical default export remain; the selected mode writes the shared capture-v2 envelope into detail_json for retained consolidated OOK and streaming FIFO events, including absent/invalid RAW. The same compact DetailStore snapshot projection and serializer serve standalone JSON. The Analyzer source and Builder mirror import this mode at their existing input boundary; original RAW values are retained, opaque analysis IDs remain distinct from the explicit device-local retained ID. Existing legacy analysis/decoders remain unchanged. Other/alternate-mode events stay legacy in this preview.

One export-only PSRAM workspace (compile-time limit 16 KiB) holds a snapshot, common stage and aligned signed pulse scratch, not additional retained evidence. 1 KiB HTTP chunks are CSV-escaped while streaming; no materialized large common JSON or escaped duplicate. Capture callback sequence, observation time, configured frequency, epoch, existing hash provenance, retention and known log disposition are represented. Unmeasured RSSI and unattached decoder/observation fields remain null. No RF acquisition/settings change. Builder 0.6.70 supports explicit Ingress mode and historical input. Synthetic end-to-end fixture added; target compilation, host CI, actual board export/Ingress performance and reception under export load pending. Next actual common RSSI/health integration after this output gate; do not introduce more preparatory identity layers. #284 is a dependency, #265 remains draft.

## Retained RX provenance parity — source implemented; CI pending

#282 merged and passed all four inspected PR-head workflows, including 599 repository tests, 26 additional tests and native ESP-IDF build. Experimental build 84 passive run lasted 46862.955 s; all 3220 offered retained captures validated and saved without migration fallback or storage refusal. Full detail capacity, 2464 B metadata stage, 4096 B pulse workspace, 160 B System reservation; max validated dispatch 1275 us. Known physical loss remains (10 RMT queue drops on radio 1 and one FIFO overflow). No independently identified doorbell capture or 72 h acceptance yet.

This source increment retains exact FIFO consumer observation time and configured frequency in the existing volatile compact trailer (no duplicate RAW, existing legacy frequency label and hash unchanged). The same retained-v1 boot/radio/event formatter is used by common staging and the existing RAW JSON/CSV detail. Both supply capture-local epoch, observation time, configured frequency and callback sequence where applicable. Offline normalizer verifies explicit IDs against source components; historical exports retain their previous ID namespace. New fields are additive compatibility metadata, not the finished universal capture-v2 output; no active Analyzer or UI switch yet. Host fixtures cover stored provenance and ID parity; CI and board validation pending. Next canonical snapshot projection, missing-RAW representation and live shared serialization, followed by common quality/health. #265 stays draft.

## Universal RX retained OOK adapters — phase B3b2, merged; CI passed

Both 433 radios now attempt the same native RxCapture finalizer and synchronous sink interface as streaming 868 retained windows. Their existing pre-filter pulse scratch stays intact alongside a separate shared metadata stage (at most 4 KiB). The full detail budget remains at its existing ceiling: only an actual shortfall is reserved from the System detail byte arena, at most 4 KiB, with startup diagnostics. RF arena capacities and entry limits are unchanged. Metadata allocation/configuration failure retains legacy storage and the prior FIFO workspace fallback. Per-radio migration warning counts distinguish missing staging/validation from detail-save refusal. Existing raw bytes/pulses, capture-local RMT provenance, retention sampling, decoder calls, legacy CSV/JSON and RF configuration remain unchanged. The common stage uses completion callback observation time for OOK, consumer time for FIFO, and retained-event IDs rather than physical transmission IDs. This connects retained RAW detail paths on main/Experimental, not every acquisition, the legacy RC packet path, nor live universal output yet. No RSSI measurement added. Host fixtures test both pulse adapters and shared staging across the three radio IDs. #279 merged at 620743c02fda3b8f245c3a5c6678eaca01656534; all four PR-head workflows passed (597 repository tests, 26 additional tests and native ESP-IDF build gate). No board test of this stack is recorded. #265 stays draft. See the architecture review in RX_LOGGING_ROADMAP.md: common serialization is still unattached, retained identity/time/provenance needs parity, and optional metadata must not force half-size detail arenas before retrying legacy full allocation.

## Universal RX RMT provenance — phase B3b1, merged; CI passed

Both RMT drivers tag each queued completion with its boot-local RX epoch, callback sequence and observed callback time in microseconds. The epoch advances on new start and after queue loss, saturation or rearm failure; old queued completions retain their original tag. A normal idle termination/rearm does not prove continuous RF coverage. The epoch is not an RF frame ID. The callback observation is not the first/last on-air edge; legacy log uptime and UTC remain consumer timestamps. The existing pre-filter detail record adds a 16-byte typed trailer, exported by both existing RAW JSON and CSV; original signed pulses and legacy hash are unchanged. Current epoch appears in existing status fields. The offline universal normalizer imports the recorded epoch/time without inferring capture duration. Older details remain readable. Ring capacities and sampling policy are unchanged; larger individual pulse details may marginally reduce retained detail count. Queue descriptors grow to carry provenance; ISR timing and board memory still need measurement. Host tests cover backlog, loss, saturation, rearm failure, restart, exact stored payload and old/new normalization. The common retained-capture sink is not wired for 433 yet: original pulse scratch and staging metadata must coexist safely within the budget. #275 is merged with four green workflows; #265 stays draft.

## Universal RX live adapter — phase B3a, merged; CI passed

The existing Experimental streaming FIFO consumer now attempts common retained-capture finalization and synchronous dispatch to a legacy DetailStore compatibility sink. The producer uses the existing persistent boot ID, log-event sequence as a device-local retained-capture sequence, FIFO epoch/offset/trigger, and consumer monotonic observation time; no packet boundary or RSSI inference. The configured stream frequency (868299900 Hz) is represented in the common model; legacy storage retains its existing 868300000 Hz label. Original RAW bytes, legacy hash, metadata, keys and retention policy are unchanged. A shared RAII lease alternates between the existing 4 KiB pre-filter RMT scratch and FIFO staging on the single ordinary RX worker; it is not used by the FIFO deadline worker, ISR, HTTP or other tasks. Compile-time bound keeps the existing scratch budget; no extra per-capture allocation or RAW copy. If staging/identity/validation is unavailable the old save is attempted exactly once; storage refusal is counted separately. Code 59 System warnings summarize migration failures per 30 s interval, with exact totals in optional detail text. No successful-capture log spam. Host regression fixtures compare stored fields, hash and payload, test malformed input and scratch restoration; CI and board tests pending. 433 capture callbacks remain legacy until real epoch provenance is supplied. The live Logviewer/CSV schema is still legacy, not yet universal output; this is a migration bridge, not a second receiver. #273 merged with four green workflows; #265 stays draft.

## Universal RX JSON serialization — phase B2, merged; CI passed

The shared rflink_universal_rx_json.hpp writes the same capture v2 and health v1 fields, units, states, methods and reasons for every radio. It streams fragments to a synchronous caller-provided writer with a 128 KiB per-document limit, exact signed pulse/packed-byte values, JSON string escaping, UTF-8 validation and explicit failure. This is a private diagnostic writer; the caller must discard/abort a partial document and must not run it in ISR or deadline-sensitive acquisition code. Missing downstream observation/decode/retention values are explicit nulls; enrichment and missing-RAW export remain follow-ups. Host fixtures parse actual native JSON and compare all field names, units and primitive types to both schemas. The serializer header is included by main.cpp for target compile-time staging size checks only; no runtime path is connected. Actual target footprint, export performance, staging ownership and live adapter wiring remain pending. No new RF reads, allocations in the acquisition path, buffer changes or public output changes. #271 merged with four green workflows; #265 stays draft.

## Universal RX capture finalization — phase B1, merged; CI passed

The shared rflink_universal_rx_finalize.hpp checks explicit capture identity (producer-supplied ID, boot, sequence, radio, epoch and configured frequency), typed RAW shape, offset units/range and supplied time boundaries. It derives only known stored RAW facts and dispatches the same const capture synchronously, with no payload copy or hardware call. It does not derive on-air duration, RSSI, frame validation or missing measurements. Rejection leaves staging unchanged; no active driver calls it yet. Host regression fixtures exercise all three radio IDs and evidence kinds, conflicting metadata and missing values. Capture/health staging ceilings are 4/6 KiB at compile time, not measured target memory usage or ring allocations. Host ABI sizes are printed by the new test; actual target ABI and serializer parity remain next-step gates. No live RF, buffer, SPI or log changes. #268 and #269 are merged with inspected green CI; #265 remains draft.

## Universal RX native contract — phase A2, merged; CI passed

Adds schemas/rx_health_v1.json and the hardware-independent rflink_universal_rx.hpp. Common RxCapture, RxQuality and RxHealth staging types use explicit unavailable fields and borrowed bounded views; RxCaptureSink has one on_capture callback for every radio. Capture and health quality schema fields match, and host tests compare native member names/types with the schemas and compile a synthetic shared sink. No driver is wired, no new runtime allocation or sampling. This is a staging interface, not a compact log record; lifetime, target memory/stack footprint, typed raw metadata consistency and native serialization parity must be verified before wiring. Observation/decode/retention capture sections remain downstream, not driver responsibilities. Health snapshots use a declared common counter scope; split scope or mark unavailable if needed. No active firmware behavior changes. A1 (#268) and A2 (#269) merged; inspected workflows passed, including the official build gate. The unused header's target runtime footprint is not established.

## Universal RX capture contract — phase A1, merged; CI passed

The first isolated contract increment adds `schemas/rx_capture_v2.json` and `tools/rf_rx_model.py`. Nine common groups use typed nullable values, unit, state, method and reason on every radio. Synthetic tests cover both OOK radios, streaming FIFO, old packet/carrier evidence, stable event identity and missing details. Legacy normalization is explicitly source-scoped; no source frequency/quality/timing defaults, no fabricated physical identity or loss counts. The existing legacy parser is used only for validation of old payloads; its frequency defaults are not exported by the adapter. This is a private offline foundation, not yet connected to the active Analyzer report, Builder or firmware. RxHealth schema and native bounded types/parity follow in A2. No live receiver, SPI, modem, logging, export or firmware changes in A1. #264/#267 merged with inspected green CI; #265 remains draft for common-model rework.

## Streaming FIFO shifted pattern evidence — merged, CI passed (Builder 0.6.69)

Offline FIFO-only comparison uses the existing informative 48-bit seed search with normal and inverted polarity. It examines up to 128 distinct windows (up to 4096 bits each, 32 seed extensions per pair, 40 reported pairs), explicitly counts excluded/untested windows and skips all known same-boot/epoch pairs with overlapping source byte ranges. Single-device exports only; missing provenance and nearby times are not independent-transmission proof. Historical synchronous results remain separate; no stitching, decoder validation, live RF settings or firmware changes. Full and compact replay reports expose the bounded observations. Synthetic tests added; CI pending.

## Offline FIFO integrity observations — merged, CI passed (Builder 0.6.68)

The offline Analyzer reports per-window bit counts, ones, transitions, longest constant run and FF/zero bytes for `fifo_stream_hex`. Adjacent windows sorted by offset within the same radio/frequency/known boot/epoch are compared only over overlapping bytes; exact and conflicting overlaps are reported separately. Duplicates are excluded from aggregate counts. Missing boot identity excludes offset comparison. Only single-device exports are suitable; adjacent comparisons are not exhaustive. Gaps between retained windows do not prove RX loss. No stitching, new protocol verdict, firmware or radio changes. Full and compact reports and the existing replay UI expose the summary. Synthetic tests added; CI and board evidence pending.

## 433 MHz RMT regression A/B — merged, CI passed; board test pending

Restore the former three-slot receive backend as the sole active 433
path after repeated single-completion field observations. Preserve
rearm/RAW/decoder diagnostics; status identifies the 6144-byte fixed-slot
baseline instead of reporting obsolete dynamic occupancy values. No
868 FIFO, SPI default, modem or decoder changes. The cause is not yet
proven. Compare controlled board captures before reintroducing any
dynamic allocation. See [RX buffering](RX_BUFFERING_AND_FIFO_STREAM.md).

## One-file full CSV with authorized frozen 868 MHz RAW evidence (PR pending)

The native Logs > Export full CSV can embed the exact bounded, frozen 868 MHz synchronous bit blocks in the ordinary 26-column diagnostic export. The client selects this only from the direct private LAN when the user supplied the management key in the RAW capture panel; the server checks the key **before** dispatching the asynchronous CSV task, leases the frozen capture and streams it one block per row. Each `sync868_bit_block` row preserves epoch, bit count, timestamps, discontinuity markers, window endings and MSB-first hex data. The `sync868_capture` context and `export_summary` disclose whether RAW was embedded. Routine/keyless and Builder Ingress exports remain unchanged except for that explicit status; their CSV never leaks protected bits. No continuous one-hour RF bit retention, capture rearming or TX/RX change is introduced. **Source implementation pending CI and physical board verification**. See [full diagnostic CSV](FULL_DIAGNOSTICS_CSV.md).

# RFLink Universal v0.7 Radioactive — implementation status

## Universal RX output decision — normative target, implementation pending

The project owner requires identical log/quality/health output for all three radios, with receive mechanism confined to acquisition adapters. See [the universal RX evidence contract](UNIVERSAL_RX_CONTRACT.md) and current roadmap. Main still contains separate pulse/packet callbacks and streaming FIFO RAW finalization; the new common model is not implemented. #265 is an OOK sampling prototype awaiting common-interface revision, not an accepted public schema. No receiver changes in this decision.

## RX architecture decision — one maintained path per radio

Target: OOK/RMT capture on both 433 MHz radios (fixed-slot A/B baseline active; dynamic arena retained in Git) and continuous FIFO streaming on 868 MHz. The streaming transport foundation is implemented in source, not an active receiver. Older transport implementations are preserved in Git history and releases, not maintained as parallel runtime alternatives after replacement validation. Preserve the currently active receivers until their replacements meet hardware/release gates, and preserve offline replay, shared codecs, TX and OTA. See [current architecture decision](RX_BUFFERING_AND_FIFO_STREAM.md).

## Streaming FIFO RAW evidence — source, CI pending

The existing GDO2 wire now supplies CC1101 carrier sense (IOCFG2=0x0E).
The pump samples it near each successful FIFO burst, not at individual
on-air byte boundaries. A bounded consumer keeps up to 64 previous bytes
and at most 384 total contiguous bytes per rising sample run; windows
never join across stream epochs or offset gaps. The existing isolated
868 RAW history and PSRAM detail bucket retain these as
`fifo_stream_hex` with stream epoch/offset, trigger offset, incomplete
flag and consumer timestamp. Logviewer, full CSV and offline replay
accept the format as observation-only, not a decoded packet. No new
decoder or TX, no additional log arena. Hardware and CI pending.

## 868 MHz streaming FIFO activation — historical source increment

Main/Experimental now selects the streaming profile at build time. The
RadioManager exclusively starts/stops it and restores the same profile
after TX. RC/Stable retains fixed packet FIFO. Historical DATA+CLOCK
routes are not enabled in release builds of this source. The existing
RX worker drains at most eight 32-byte chunks per pass for diagnostic
purposes only; no RAW retention or message decoding yet. The full CSV
status snapshot and native Logviewer/Diagnostics expose stream health,
timing, queue occupancy and faults. Board timing and internal RAM
headroom are not yet verified. No stable promotion or flashing.
The sections below describing previous activation are historical.

## 868 MHz streaming FIFO worker and manager contract — historical source increment

A dedicated 1 ms timer-notified worker and an exclusive RadioManager
profile route are implemented. The native boot transport does not yet
offer the new profile. The current active RX paths are unchanged. Timing,
internal RAM, SPI service and recovery remain physical gates; RAW evidence
and boot integration are pending. See [RX buffering and streaming](RX_BUFFERING_AND_FIFO_STREAM.md).

## 868 MHz streaming FIFO foundation — source implementation

The bounded 16 KiB FIFO stream buffer, safe status/burst pump and native
CC1101 adapter are implemented but not instantiated in live firmware.
No active receiver, TX, decoder or log change. See [RX buffering and streaming](RX_BUFFERING_AND_FIFO_STREAM.md). Host/ESP-IDF CI and dedicated worker, RadioManager integration, RAW evidence and physical validation remain required.

## Dynamic 433 MHz RX arena — source implementation

Each RMT receiver uses a 16 KiB symbol arena with up to 128 completed capture descriptors instead of three fixed 512-symbol slots. Each capture still has a 512-symbol maximum, including the contiguous active reservation. Short captures consume their actual length. Oldest pending data stays pinned until copied; on insufficient space or descriptors the newest capture is dropped and counted. The status/full CSV report occupancy, peak occupancy and captures discarded at stop. No RF register, filtering, TX or 868 transport change. Host/ESP-IDF and hardware acceptance pending. See [RX buffering and streaming plan](RX_BUFFERING_AND_FIFO_STREAM.md).

## Physical RX validation, first measurement increment

Source adds per-band RMT callback and rearm timing observations to status/full CSV without changing radio settings, filters or decoder behavior. These measurements do not prove on-air continuity. Host and real ESP-IDF CI required; physical validation pending. Follow the [controlled A/B protocol](RX_PHYSICAL_VALIDATION.md) before tuning modem registers or sampling edges.


## Fixed 868 MHz synchronous receiver enabled in new Experimental builds

Main development builds (no immutable release tag) and new
`firmware/v0.7.0-exp.N` Experimental releases now select
`RFLINK_ENABLE_SYNC_868_BENCH=ON` **at compile time**, including through
the normal Home Assistant Builder's tagged-release workflow. The
CC1101 868.30 MHz receiver starts with candidate fixed 2-FSK synchronous
GDO0 DATA / GDO2 CLOCK. No automatic SPI FIFO/UART transport switch is
introduced; 433.42 and 433.92 MHz continue on their existing OOK/RMT paths.

RC and Stable tags enforce **OFF**, retaining 868 fixed 63-byte FIFO RX.
CMake refuses a stale, conflicting build cache. Host tests exercise the
channel rule and official Experimental ESP-IDF CI compiles the resulting
synchronous receiver. No physical RF test has been completed.
Existing immutable Experimental tags are **not changed** by this update.

The protected local 868 sync evidence API can arm/freeze/export bit
captures for offline decoding. There is no automatic Itho/RAMSES device
recognition on this path yet. This is **code/CI validation only, not
on-air hardware validation**: the actual GDO edge timing, CPU load,
bit loss and both protocols sharing one 2-FSK profile remain to be
tested. See [Experimental receiver instructions](GETTING_STARTED.md)
and [private evidence capture](CC1101_868_SYNC_BIT_EVIDENCE.md).


## Experimental 868 sync capture and on-device native replay in Logs

**Implementation in PR #212, not merged or hardware-validated.** The
existing 868 GDO synchronous recorder is now accessible from the native
device **Logs → Radio → 868.30 MHz** page. The existing management-key
protected `/api/diagnostics/868-sync` status/arm/freeze and private CSV
export are used without changing the fixed radio profile or ISR.

A new management-key-protected
`GET/POST /api/diagnostics/868-replay` API starts a separate,
low-priority FreeRTOS worker only on a frozen capture. It holds an
immutable evidence-export lease, reads at most 256 blocks with one
adjacent-block lookahead and yields between blocks; no RF GPIO/SPI access
or sample-copying to an unbounded buffer is introduced. An entire
capture is never copied or scanned on the HTTP task stack.

Native firmware Itho and RAMSES-II codecs scan arbitrary bit offsets.
The replay **never bridges** a known discontinuity, window end or RX
epoch boundary. Itho remains `structure_only`; RAMSES-II requires
UART framing, Manchester and native checksum/length acceptance.
Nested RAMSES interpretations are marked as overlapping Itho rather
than independent RF events. Inverted polarity is opt-in and does NOT
switch the CC1101 sample edge. The response contains only bounded
metadata (at most 40 detailed candidates, with explicit truncation
status), no raw RF bytes/addresses/rolling codes, and never triggers
automatic device learning, TX or Home Assistant commands.

The separate retained Radio/Noise/System/Web log buffers and full
general CSV remain unchanged. On-device protocol replay is manual on
frozen evidence, **not automatic live streaming decode**. Source
contracts and synthetic native-codec host fixtures cover segment
boundaries and overlap. Actual ESP-IDF build and N16R8 hardware
reception/load/OTA tests remain mandatory. Do not promote to RC/Stable
before the physical 868 MHz capture and runtime load are verified.

## Offline native 868 bitstream protocol replay (PC-only; no hardware changes)

A local Python tool (`firmware/tools/replay_sync_bits.py`) now validates the
private `rflink-sync-bits-v1` export, splits it at all known loss/window/
receive-epoch boundaries and invokes host-compiled **actual native C++**
Itho and RAMSES-II receive decoders at arbitrary bit alignment.

The native Itho speed fixture contains a nested, checksum-valid RAMSES-II
logical telegram. Offline replay now reports cross-decoder overlap and
separates nested matches from standalone logical matches rather than
promoting both interpretations to independent RF events. Without a valid
outer Itho header, physical protocol origin remains unresolved.

RAMSES-II results are only accepted after the native logical checksum and
framing checks. The current Itho decoder does **not** validate a full
checksum: its hits remain `structure_only` **candidates**, not proved
messages. Reports omit raw RF data, IDs and payloads, and optional inverted
bit polarity is explicitly labelled. Host tests generate synthetic frames
with the native encoders, including segmentation, bad frames and shifted bits.

**No firmware RX, Builder, radio registers, UART/FIFO modes, HTTP routes,
OTA or device controls are changed.** On-air reception of both Itho and
RAMSES-II on one fixed 2-FSK profile has not been physically demonstrated.
See [private offline sync replay](CC1101_868_SYNC_OFFLINE_REPLAY.md).


## Bench-only 868 MHz raw bit evidence — armed capture + private CSV

The opt-in synchronous DATA+CLOCK receiver now retains **up to 256**
2,048-bit blocks in a fixed PSRAM budget only after an explicit authenticated
`arm` command; it freezes manually or automatically on capacity. Old blocks
are preserved (drop newest / stop storing when full). Every block contains
epoch, exact bit count, timestamps and discontinuity/window-end markers.
The ISR does not allocate or write to this store.

A local, management-key-protected **bench-only** HTTP route provides
capture status and `arm` / `freeze`, plus a private CSV export that does
not reconfigure the radio. An offline standard-library Python script
validates the CSV and divides bits into contiguous runs without joining
across known losses, TX-related epochs or window ends. It deliberately
**does not identify Itho/RAMSES frames** or assume packet-aligned 2,048-bit
blocks. See [private 868 bit evidence and offline input](CC1101_868_SYNC_BIT_EVIDENCE.md).

**RC/Stable firmware still uses the fixed FIFO receiver** and registers
no synchronous capture endpoints; main/Experimental firmware now selects
the manager-owned synchronous RX and its protected evidence API.
No unprotected raw console logging or source-controlled captures. Physical
clock polarity, ISR load, bit loss, real Itho/RAMSES reception and TX
restoration remain unverified on the user's board. CI cannot establish
hardware reliability.


## Fixed synchronous 868-MHz RX under RadioManager (Experimental enabled)

A new `RxTransport::gdo_sync` and `sync_868_bench` receive-only profile
allow RadioManager to own the same synchronous 868-MHz radio transport
through start, stop, watchdog recovery, hardware-loss release and
RX -> TX -> **same synchronous RX** restoration. No automatic FIFO/UART
time-sharing or silent fallback has been added.

A native `Cc1101Sync868BenchRx` now configures candidate GDO0 DATA/GDO2
CLOCK registers, verifies the programmed CC1101 modem profile and RX/PLL,
uses the already-compiled bounded ISR sampler, and reports only numerical
clock-edge, dropped-data and bit-block evidence. C++ mocks test successful
and failed TX, failed restart, unavailable radio and absence of FIFO
fallback.

The manager-owned receiver is selected automatically in **main and newly
published Experimental builds**. RC/Stable stay on the fixed FIFO receiver.
The Builder uses its pinned release tag to select the correct mode; there
is no extra radio-mode toggle in the UI. Both 433 OOK/RMT receivers remain
unchanged.

**NOT hardware-validated:** the proposed rising clock edge, fixed 2-FSK
modem parameters, heavy per-symbol GPIO ISR, ability to decode real Itho
and RAMSES on one profile, under-load capture and TX->same-RX restoration
all require actual ESP32-S3 bench testing. No live protocol decoder is
attached to the captured stream, and no flash-ready firmware release is
claimed. See [experimental fixed-sync manager bench](CC1101_868_SYNC_MANAGER_BENCH.md).


## Previous milestone: GDO clock ISR adapter (inactive in normal firmware)

A new ESP-IDF adapter samples CC1101 synchronous DATA (GDO0) on CLOCK
(GDO2) GPIO edges and transfers fixed-size events through an internal-memory
single-producer/single-consumer queue into the previously merged bit capture.
The queue drops newest when full and propagates exact discontinuity markers.
The native HAL compiles this physical GPIO sampling code and host tests
exercise ordering, overflow and concurrent producer/consumer integrity.

**RC/Stable builds do not construct or start the synchronous adapter.**
Main/Experimental builds now deliberately start it in place of 868 FIFO;
no real RF messages have yet been verified. The 433/TX/OTA/LED code remains
unchanged. This ISR-per-bit approach may be too expensive at ~38.4 ksym/s;
scope, CPU/drop and on-air RX tests remain. See
[experimental GDO clock sampler bench plan](CC1101_868_GDO_CLOCK_ISR_BENCH.md).

## Fixed 868 MHz synchronous bit capture (development; NOT active RX)

The shared decoder core now also includes the **host-tested RAMSES-II 8N1 wire-byte framer** from merged PR #196. It does not own a physical UART receiver and it is not connected to the live 868 data path. The fixed synchronous RX design was recorded in merged PR #195. FIFO-only diagnostics PR #198 was closed without merging after the no-mode-hopping decision.

The new **fixed 2-FSK data+clock receive approach** replaces the proposed
automatic FIFO/UART timeshare in the *future design*. The first software
increment is a native, bounded, host-testable bit capture buffer with epoch
isolation and explicit dropped-bit/discontinuity counters. See
[`CC1101_868_FIXED_CLOCKED_RX.md`](CC1101_868_FIXED_CLOCKED_RX.md).

**At the PR #200 milestone:** only pure capture plus synthetic native
Itho/RAMSES fixtures were present. The subsequent GDO ISR and manager-owned
bench transport above extend that foundation, but still do not validate
physical RF reception or connect live software decoders. Default firmware
runs the original fixed-63-byte FIFO receiver. No experimental mode is
exposed to ordinary users.


## Builder v0.6.33 embedded RFLink web UI (development)

A new authenticated Home Assistant Ingress view presents a Builder-bundled copy of the native web UI and proxies allowlisted HTTP API operations to a saved private LAN RFLink only after physical identity, board and profile checks. Native ESP32 code, RF drivers, radio scheduling and OTA layout are unchanged. The browser no longer requires LAN access to the ESP32; the Home Assistant host still does. No device HTML/JavaScript is served from the LAN. Remote write requests must pass the existing Builder CSRF gate and re-check identity; OTA still needs an explicitly entered RFLink key. Legacy IP-bound devices are blocked. **Source implemented in a development PR; CI, real Ingress/cloud/mobile, live logs and hardware interactions are not yet verified.**


This page distinguishes **code present**, **host-tested**, **built with official ESP-IDF**, and **verified on hardware**. Native v0.7 remains a development prototype and is **not** verified for production hardware.

| Area | v0.7 state |
| --- | --- |
| Native ESP-IDF project | **Official ESP-IDF v5.5.6 build passed** in GitHub Actions [run #10](https://github.com/juulius/rflink-universal/actions/runs/42224090381) on 2026-11-06; no hardware test yet |
| Three CC1101 radios / shared SPI | **Development branch, not hardware-validated:** cold-boot PARTNUM/VERSION plus boot-only two-pattern CHANNR readback/restore. A manager-serialized read-only identity check samples each active receiver around every 5 seconds; three consecutive failures release RX and mark that radio unavailable. Radio-specific System events, raw identity samples and a compact Diagnostics panel report the evidence. No changes to the radio GPIO profile, SPI clock or OTA safety checks. Full ESP-IDF CI and powered/unpowered hardware acceptance pending. A radio may take up to approximately 15 seconds after loss of SPI response to show unavailable; this is not a rail-voltage measurement. |
| RX 433.42 and 433.92 MHz via RMT | Experimental, Stage 21 manager watchdog restarts stopped RMT captures; host regression tests, hardware verification pending |
| RX 868.30 MHz packet FIFO | Experimental, Stage 21 lost-IDLE recovery and 3-consecutive-SPI-error fail-closed handling with host simulation; hardware verification pending |
| Universal UART, RMT, FIFO transmit | Stage 22 TX preflight permits already-receiving radios; RX pause failures are distinct from physical TX failures, prior RX is restored after recoverable UART/RMT/FIFO TX. Host regression on all three radios pending CI; web TX and RF on-air verification pending |
| Itho and RAMSES-II decoding | Both use the existing shared 868.30 MHz 63-byte packet RX; RAMSES-II does not need a separate RX profile. Host-tested, but overlapping classification (some Itho frames also parse as RAMSES) and end-to-end RF verification remain pending |
| Web status and firmware upload | Prototype; security and hardware tests pending |
| Crash reporting and boot history | Stage 23 merged: native ELF flash core dumps, bounded NVS boot history, redacted crash summary and compact prototype cards. Official ESP-IDF compile passed; real panic/watchdog/OTA verification pending |
| Native logbooks | **New development PR (CI/hardware pending)**: three isolated 250-entry signal rings, one shared 2,000-entry noise ring, **separate 512-entry System and Web rings**, bounded 64-entry pages across the complete retained history, matching filtered CSV export, per-ring usage/overwrite counters, four All/Radio/System/Web views with one optional Include noise filter and detailed client/server Web API audits. The 1.5 MiB RAM cap and NVS limits for radio/noise remain; no RF payload or passwords are stored. Each full ring overwrites only its own oldest entries. Web and radio operation require actual hardware validation. |
| Universal TX diagnostics and CSV | Stage 25 merged and official ESP-IDF build passed: every real transmit_encoded attempt is tagged with a correlation ID and records preflight rejection or start/completion, selected UART/RMT/FIFO, driver outcome and exact RX restore/failure stage. All six rings support filtered chronological CSV export. No web TX button exists, and driver success **does not** prove on-air RF transmission |
| Crash build identity | Stage 26 merged: show the crashing ELF hash from the checksum-verified core dump, the running firmware version and ELF hash, and whether hashes match fully, only by prefix, or differ. Distinguish missing from invalid/unreadable crash data. Download redacted metadata as JSON. Host/official IDF build passed in CI; hardware tests pending |
| Durable startup checkpoints (Stage 27 PR) | **New development code, unverified on hardware**: separate versioned 12-boot NVS phase journal for last reached stage (NVS, radio probing, RX start, network, OTA validation, app ready); included in sanitized crash API and Builder diagnosis. No persistent serial-text log, safe mode or claim of crash causality. Host regression and official ESP-IDF CI must be green before review; physical crash tests pending |
| Early diagnostic services (Stage 28 PR) | **New development code:** crash history, in-RAM logs, Wi-Fi and HTTP status/crash/logs/OTA begin before CC1101 SPI/RMT startup. Radio-status consumers use a release/acquire publication gate and report radio_initialized and startup_complete separately. Builder v0.6.23 defers MAC-based post-flash auto-link until full startup, while showing early diagnostics. Official ESP-IDF CI and hardware bootloop tests pending; no safe mode yet |
| OTA A/B rollback | Code present; end-to-end update and rollback tests pending |
| MQTT client / hub discovery | Code present; broker integration and hardware tests pending |
| Native device registry, pairing and controls | Not completely migrated |
| Browser USB first-install (Builder v0.6.13 PR) | Browser-PC Web Serial handoff implemented: device-verified private factory image (bootloader, partition table, NVS, OTA data and app), sent to official ESPHome Web HTTPS tab. Host tests and first actual Windows/ESP32-S3 USB install pending. Previous HA-host USB path retained |\n| Home Assistant Builder | v0.6.12 (new test-stage code, CI pending) stamps pinned release tags into the native ESP-IDF build and cross-checks its package identity. v0.6.11 release channel picker passed CI. v0.6.10 adds safe removal of disposable ESP-IDF build workspace after all firmware jobs, and distinguishes raw container RAM from an inactive-file-cache-adjusted working-set estimate. Earlier v0.6.9 limits discovery memory pressure using 12 full-scan / 4 health-check workers and opener reuse. Home Assistant post-build savings still need measurement; GHCR publication remains disabled |
| PR-driven release automation | Development PR adds a release-plan CI check, post-merge publication after successful main CI and official ESP-IDF rebuild, immutable incrementing Experimental tags, and one-shot PR requests for RC/Stable promotion. No end-to-end workflow execution or hardware validation yet |
| GitHub release selector | Stable, Pre-release and Experimental labels and pinned source selection implemented in Builder v0.6.11; the first Experimental release has not yet been published; the manual promotion workflow and install flow are not hardware-validated |

Crash reports are retained locally and do not depend on the Home Assistant Builder. The flash dump and NVS boot history must be tested through restarts and power loss before this stage is marked hardware-validated.

## Builder v0.6.31 idle memory release (development)

The Home Assistant Builder attempts a one-time Python garbage collection and glibc heap trim only after a firmware build, LAN scan or known-device health check returns to a ten-second idle window. The existing memory monitor reports the measured process RSS before/after; it does not purge the ESP-IDF toolchain, compiled firmware packages or Linux filesystem cache. This behavior is host-testable, but reduced RSS on Home Assistant OS has **not** yet been measured or validated. A stable plateau, not zero RAM use, is the acceptance goal after repeated builds and device scans.

## Builder v0.6.32 OTA progress and firmware checks (development)

The Builder tags each OTA/USB install with a unique deployment ID, so late HTTP replies from a previous installation cannot overwrite the current device's progress. OTA upload occupies 0–90% of an overall progress meter; acknowledgement and boot verification occupy the remaining portion, and 100% requires the new ESP32 to report healthy OTA status. Transfer bytes are shown exactly alongside the overall bar. The existing HA Builder device monitor also checks published releases hourly, and the device Firmware view refreshes the catalog every 15 minutes while visible. GitHub backoff and cache limits remain. Host tests and cross-platform Builder image checks are required; physical UI timing and OTA behavior must be verified on a test board. Native ESP-IDF firmware and CC1101 logic are unchanged.

## Unified Builder health and ESP-IDF console — Builder v0.6.24 (development)

The Builder now performs fast saved-IP identity-checked health probes on page
reload instead of automatically scanning entire LAN subnets. A full scan
remains a deliberate operator action or a bounded post-flash enrollment step.
A pending probe is shown as **Checking**, not prematurely **Offline**.

A small, volatile firmware ring mirrors normal application ESP-IDF log output
via `esp_log_set_vprintf` from the start of `app_main`. The
`/api/diagnostics/console` endpoint is explicitly management-key protected
and bounded; the Home Assistant Builder first checks board signature and
physical RFLink identity before passing that key to the correct device.
Wi-Fi Diagnosis and OTA post-flash console can display this same application
log alongside the existing structured logs and persistent boot/crash history.

This does **not** make the ROM bootloader, a pre-application crash or a
pre-network failure visible as live Wi-Fi serial output. Such failures still
need USB or the existing saved reset/crash metadata. Older images do not
have the protected endpoint and use the previous structured log fallback.
The rolling log may overwrite lines and filtering may suppress sensitive
entries. Privacy, exact board identity, official ESP-IDF build, flash/boot
stability, OTA restarts and physical multi-radio operation still require CI
and separate hardware acceptance. **Not yet hardware validated.**

## ESPHome/native architecture feasibility — shadow-decoder experiment

**Hardware evidence (November 9, 2026):** On the same ESP32-S3 and three
CC1101 modules, the user re-flashed **v0.6.6 Radio Gaga** and all radios
came online. Native **v0.7 Experimental build 7** continued to report
`ManagerError::driver_failure` for both 433 MHz receivers during startup
and periodic recovery. Neither a successful GitHub ESP-IDF compile nor a
CC1101 SPI probe demonstrates functioning packet/pulse reception.

Because the existing native-first approach has not yet reached hardware
parity with this known-working system, a **separate, non-production
feasibility experiment** now lives under
[`experiments/esphome_hybrid/`](../experiments/esphome_hybrid/README.md).
It prepares a fresh copy of the locally supplied v0.6.6 source ZIP, with
ESPHome retaining exclusive ownership of CC1101, GPIO, SPI, RMT, OTA,
Wi-Fi and TX. The v0.7 pure C++ `NativeDecoder` receives a read-only
copy of the *existing* 868 MHz `on_packet` callback and produces only
metadata counters; the original legacy callback still runs first.
The 433 MHz paths are untouched.

**Hybrid source integration correction:** the v0.6.6 ESPHome decoder packs
already link their own `rflink_ramses_ii` codec, which has the same global
function names as the native v0.7 port. The isolated preparation script now
renames the **copied** native decoder's RAMSES symbols only, avoiding a
duplicate-symbol linker error without touching the radio or legacy codec.
The source generator can export a standalone ZIP and refuses to overwrite
an existing experiment. An actual provided v0.6.6 source ZIP was confirmed
with SHA-256 `d91dde4f579a92e5313b13e6499de45ff4758ad149045817f6014b444a519a8f`.
Local C++ smoke tests linked both RAMSES codecs in one process, and YAML
structure/config checks passed. Full ESPHome firmware compilation and
physical three-radio validation remain **outstanding**.

**Status:** host-tested (four new regression checks passed in GitHub Actions [run #42617448547](https://github.com/juulius/rflink-universal/actions/runs/42617448547)), not yet compiled with ESPHome,
not flashed, and **not hardware-validated**. This does **not** change the
native-only production rule in `AGENTS.md`, modify the native firmware,
switch the Builder, or release a new firmware binary. A hybrid production
pivot requires explicit decision after verified ESPHome compile, 3-radio
hardware reception and controls/OTA regression tests. Keep working v0.6.6
as the physical fallback.

## Native port of the working v0.6.6 radio stack — first implementation stage

**Architecture correction:** keep the standalone native ESP-IDF v0.7 firmware,
with the *complete operational behavior* of the working Radio Gaga v0.6.6
CC1101/SPI/RMT/RX/TX/recovery code as the verified reference. No ESPHome
runtime, YAML or firmware dependency in production. The previous ESPHome
hybrid decoder trial is not the selected production architecture.

The first native parity component, `rflink_native_boot_guard.cpp`, ports
v0.6.6's 200 ms high-impedance radio-pin delay, safe CSn/SCK/MOSI/MISO
setup, one-at-a-time 5 × 10 ms SO/CHIP_RDYn checks, and 25 ms quiet gap
before SPI. A missing radio is optional; GPIO configuration errors stop
radio startup. This runs once before CC1101 and network initialization
and does not assert radio reception or modify decoder logic.

**Status:** source implemented with simulated GPIO/ready-signal regression;
official ESP-IDF CI and physical test remain independent gates. This
does **not** fix the known 433 RMT startup failure until the remaining
radio/RMT/GDO/recovery paths are ported and hardware checked.

See [full v0.6.6-to-native fidelity matrix](NATIVE_RADIOGAGA_PARITY_PORT.md).

## Confirmed 433 MHz RMT start failure — Stage 34 (native fix awaiting bench)

**Hardware evidence (November 9, 2026, v0.7.0-exp.9):**
A fresh USB flash booted, all three CC1101 modules passed the Radio Gaga
pre-SPI boot guard and SPI identity probes, and Wi-Fi came online.
**Both 433 MHz receivers failed specifically at ESP-IDF RMT receive-arm,
not at CC1101 SPI/register programming.** Actual serial output:

```text
rmt_receive: signal_range_min_ns too big, should be less than 3187 ns
rflink.rmt: radio=0 GDO2=6 start stage=6, ESP_ERR_INVALID_ARG (0x102)
rflink.ook: radio0 RX start FAILED step=9, esp_err=258
rflink.rmt: radio=1 GDO2=14 start stage=6, ESP_ERR_INVALID_ARG (0x102)
```

**Root cause:** The native RMT RX driver passed Radio Gaga's
`filter: 30us` directly as `signal_range_min_ns=30000`. On ESP32-S3
and ESP-IDF 5.5.6 the actual RMT *source clock* (typically 80 MHz),
rather than the 1 MHz symbol resolution, limits the hardware filter
to 255 ticks (~3.187 µs). That invalid argument prevented both
`rmt_receive()` calls and caused repeated five-second watchdog retries.
The preceding high-level `ManagerError::driver_failure=7` did not
identify the low-level cause.

**Native implementation:** Read the RMT source clock using
`esp_clk_tree_src_get_freq_hz()` and clamp the desired 30,000 ns
hardware threshold below the 8-bit filter-register limit, as
ESPHome's receiver does. A bounded, allocation-free software filter
then coalesces sub-30 µs raw pulses before passing signed pulse data
to the native decoder. Preserve two non-DMA 96-symbol channels,
GDO2 GPIO6/14, 5 ms end-of-frame idle, and all radio GPIO/SPI/TX
configuration. Both initial receive arm and recovery re-arm share the
same validated threshold. Do not remove the source clock query:
the 1 MHz receive-symbol timebase **does not** define the hardware
glitch-filter counter's clock.

**Validation:** C++ host tests simulate the 80 MHz clock limit and
exercise software pulse filtering. The existing Stage 8 source contract
has also been corrected: it previously required the invalid 30,000 ns
hardware setting; it now enforces source-clock clamping and post-capture
filtering. GitHub's official ESP-IDF build is the next gate. The user's physical board has **not** run this new
fix yet. Only a bench test showing both 433 RX channels listening
**and receiving real pulses**, uninterrupted 868 RX, recovery and no
bootloop can establish hardware parity. Continue to keep v0.6.6 as
the fallback until those checks pass.

Additional unrelated warning: occasional `/rflink/api/status` 404
does not cause receiver initialization to fail; the existing native
API endpoint is `/api/status`.

## 433 MHz source-first failure diagnosis — Stage 33

**After PR #75:** The Stage 32 native Radio Gaga pre-SPI boot guard is already
merged into main. Stage 33 was rebased by merging that exact main commit into
this diagnosis branch; it deliberately preserves the boot guard in
`firmware/main/main.cpp`, where `prepare_radio_pins_before_spi()` runs
before network and shared SPI initialization. The only Stage 33 change to
that file selects the complete `OokPulseReceiver` providers for exact
CC1101 pre-RMT error reporting. The generated native source manifest and
Builder source ZIP must describe the combined tree, not either older PR
in isolation.

The real Radio Gaga v0.6.6 ESPHome stack is the behavioral reference for
**the fully native** ESP-IDF radio-port direction. Stage 33 does not change
the CC1101 modem profile, GPIO, SPI bitrate, 96-symbol RMT allocations or TX.
Instead it makes the first failing *pre-RMT* step observable before another
blind rewrite: `OokPulseReceiver::start()` reports stable error stage IDs,
the original `esp_err_t`, any offending register address, and the
expected/actual register readback.

Stable stages: **0** none; **1** RX mutex; **2** invalid profile;
**3** missing hardware; **4** CC1101 SIDLE; **5** frequency register write;
**6** modem register write; **7** modem register read;
**8** readback mismatch; **9** RMT channel/receiver start;
**10** CC1101 verified RX entry. A failure at stage 4–8 or 10 will
typically show `rx433xx_rmt_error_stage=0` even though the radio manager
reports `ManagerError::driver_failure=7`; that is expected and now
distinguishable.
Test interpretation: start stage **8** identifies an exact readback mismatch
(register/expected/observed), whereas start stage **9** directs attention to
the separate `rx433xx_rmt_error_stage/code` pair. Values are reset after a
confirmed successful startup, and repeated watchdog retries increment the
failure count without inventing packet reception. The native radio overview and identity-checked Builder
diagnosis Copy/Export include both the new CC1101 start stage and existing
RMT driver stage.

The working v0.6.6 YAML uses two independent 433 MHz OOK receivers, GDO2
GPIO6 and GPIO14 (30 μs filter, 5 ms idle, 96 RMT symbols non-DMA each).
The native v0.7 RF modem configuration remains an unverified partial
translation of ESPHome's CC1101 setup. Stage 33 deliberately **does not**
equate identical frequencies with full initialization/register/IRQ parity.
An actual build, flash and on-device register/RMT report are required
before implementing targeted register, RMT allocation or receiver recovery
changes. Keep v0.6.6 as the hardware baseline.

## Native CC1101 receive restoration — Stage 29 (development)

The v0.6.6 Radio Gaga **source archive** and the upstream ESPHome CC1101 driver were compared against the native Radioactive receive and transmit paths. The legacy adapter explicitly released UART, reset and reconfigured the radio, re-established packet receive mode, and checked the CC1101 RX MARCSTATE after transmitting. ESPHome also waits for the hardware state to settle and retries calibration if the PLL fails to lock.

This Stage 29 change makes **all three native receiver start/recovery paths** wait for a confirmed CC1101 IDLE (0x01), flush the RX FIFO only in IDLE, enter RX (0x0D), and check FSCAL1 PLL lock with a bounded retry. Native UART TX cleanup explicitly returns GDO0 to MCU input mode and logs the exact failing release step or register address. Recovery deliberately **does not send SRES during an active radio session**; the radio manager retains its fail-closed fault state if verification fails. The 868 MHz polling receiver's overflow/IDLE recovery now uses the same verified path.

**Status: source implemented, host regression/official ESP-IDF CI pending, NOT hardware-validated.** A real build-5 receiver-restore failure has not been reproduced or diagnosed from ESP32 logs. Record the frequency/radio, TX correlation ID (if any), previous RX/TX state, exact first `rflink.spi` / `rflink.uarttx` error, post-recovery MARCSTATE and receiver status during a controlled test. A passing state transition is **not** proof that RF packets are actually decoded; check reception after recovery. If this bounded approach still fails, design a *controlled* per-radio hard reset and full profile/GDO reinitialization under exclusive ownership, instead of silently resetting a live radio.

**Release gate:** Recheck the final PR commit after the automated source-manifest and Builder-ZIP regeneration. A green test for an earlier commit does not validate the final firmware source archive. Keep Stage 29 experimental until the official ESP-IDF build and bench RX/TX recovery tests have passed.

**Bench troubleshooting after a verified build:** On a separate test ESP32-S3, capture a USB serial trace beginning **before** the first receive start. Distinguish `RX restore IDLE wait failed`, `RX restore RX wait failed`, `RX PLL unlock`, `TX cleanup UART1 release failed`, `TX cleanup GDO0 ...`, and `TX restore register ... mismatch`. Record whether the issue occurs during initial boot, a 868 MHz FIFO overflow, an RMT receive restart, or an actual UART TX operation. Test that the previously listening radio resumes receiving real packets; do not label a CC1101 MARCSTATE transition as proof of radio reception.

## 433 MHz dual-RMT receiver configuration parity — Stage 30 (development)

A real Experimental build-5 device log shows `ManagerError::driver_failure` (numeric 7) for **both 433.42 and 433.92 MHz** at +5.396/+5.416 seconds, with repeated watchdog attempts every ~60 seconds. The error originates in `RadioManager::start_receive()` when the lower-level pulse RX driver returns failure; it is **not evidence of failed TX-to-RX restoration**. No 868 MHz receive failure appears in that log. Wi-Fi recovered before the 433 MHz failures, and the stored reset history shows a completed boot. The full device serial trace has not yet been captured.

Direct comparison with the supplied **v0.6.6 Radio Gaga source ZIP** (`rflink-universal.yaml`, `remote_receiver` blocks and early `RadioBootGuard`) found:

| Setting | Working v0.6.6 ESPHome | Native v0.7 before Stage 30 |
| --- | --- | --- |
| 433.42 MHz RX pin | GPIO6 (GDO2), input with pull-down | GPIO6 GDO2, RMT input without explicit pull-down |
| 433.92 MHz RX pin | GPIO14 (GDO2), input with pull-down | GPIO14 GDO2, RMT input without explicit pull-down |
| Non-DMA RMT memory per receiver | 96 symbols, explicitly shared across two RX channels | 64 symbols, no DMA |
| RX filter / idle | 30 µs / 5 ms | 30 µs / 5 ms |
| SPI rate | 200 kHz | 200 kHz |
| Modulation and RX filter | ASK/OOK, approximately 203 kHz | ASK/OOK, matching MDMCFG2/MDMCFG4 |
| GDO0 | Not used for reception; explicitly disabled as receiver output | IOCFG0=0x2E during RX |

Stage 30 aligns non-DMA RMT buffer allocation (96 symbols) and GDO2 input pull-down for each 433 MHz receiver. Importantly, every low-level RMT startup failure now retains a **stage** and raw ESP-IDF error code in RAM, exposed by `/api/status` as `rx43342_rmt_error_stage`, `rx43342_rmt_error_code` and their 43392 counterparts. The device's radio overview displays the same information. Stages: **1** queue, **2** channel allocation, **3** GPIO pull-down, **4** callbacks, **5** channel enable, **6** receive arm, **7** rearm.

**Hardware acceptance checklist for the next build:** After flashing, check the device Radio overview *before* sending anything; both 433 channels should show RX active, with no RMT error stage. Leave the device running for at least two watchdog cycles and verify no repeated `Receiver restore failed` events. Test actual 433 pulse reception on each channel. If either channel still fails, copy the `RMT fout` stage plus the numeric ESP-IDF error from the radio overview, or retrieve the corresponding fields from `/api/status` over the local network. Keep this report separate from the optional USB serial trace, which remains necessary for radio-register errors occurring before Wi-Fi connects.

This preserves the current fail-closed radio-manager behavior and does **not** add RF transmission, dynamically change board pinout, reset radios during normal RX/TX, or promise that parity alone fixes the hardware fault. It is a **development change**, requiring host regression, official ESP-IDF compile and real bench verification. If code 7 persists, capture the new stage and ESP-IDF error code; a separate high-level `ManagerError::driver_failure` is not enough to identify a failed underlying API.

## Builder settings navigation and locking (UI proposal)

The Builder's Advanced view now explains its existing safeguard: once a configured RFLink has been flashed or linked, pinout and embedded Wi-Fi configuration cannot be edited in place. Device-level **Firmware** remains the daily update workflow; **Defaults & diagnostics** only changes new-device defaults, while **Source & release history** is for developer-source comparison and manual recovery. This is a UI-only clarification on this feature branch: it does **not** implement in-place Wi-Fi or GPIO migration, automatically update firmware, or establish hardware validation.

## Builder v0.6.22 diagnostic recovery (development)

The Builder's device diagnosis now has a read-only USB serial recovery loop (up to 120 seconds after a port disappears), also reused by the direct-PC post-flash monitor. It uses only previously browser-approved ports, and accepts a re-enumerated VID/PID match only when one approved candidate is present. On Wi-Fi the Builder exposes the firmware's existing sanitized 12-entry NVS restart history and saved core-dump state, after rechecking the physical ESP32 identity. The main RFLink radio firmware, automatic USB enrollment and OTA paths are unchanged.

This is **code plus host tests only**, not a claim that Web Serial reconnect after an ESP32-S3 hardware watchdog or physical reset was observed. It does **not** persist full early-boot serial lines, decode a backtrace, add safe mode, or make Wi-Fi diagnostics available before the firmware can answer HTTP. ESP32 hardware verification and those firmware stages are separate follow-ups.

A trusted same-repository PR workflow also regenerates the native source manifest and a byte-for-byte deterministic Builder ZIP when firmware sources change.

## Mandatory v0.6 logging migration

The [native v0.7 logging and compact UI contract](LOGGING_AND_UI_V07.md) is a release gate. Stage 23 implemented the crash-report foundation. Stage 24 added the bounded signal/noise/system/web ring engine and live NVS retention controls. Stage 25 added structured TX lifecycle diagnostics and volatile CSV export. Stage 26 adds crash-build provenance and clearer corrupt/stale report states. Full RF payload capture, permanent non-crash event storage and complete v0.6 UI parity remain outstanding. The working v0.6.6 experience should be restored before calling v0.7 a functional replacement.

## Architectural contract

**RFLink**, rather than ESPHome, exclusively owns all CC1101 SPI and GPIO access, RMT/UART peripherals and radio profile state transitions.

- Three radios use a shared SPI bus and separate chip-select and GDO pins.
- The decoder specifies RF profile and TX/RX transport, not hardware pin manipulation.
- The radio manager tracks module presence independently of its active receive or transmit mode.
- Personal pinout and SPI speed overrides belong to the Builder's persistent local settings; GitHub contains only defaults.
- Source versions and binaries are managed through versioned GitHub Releases. Compiler success and hardware validation must be tracked separately.

## Documentation requirements before first use

The full compiler build has passed for prior native revisions. A [first experimental bench guide](EXPERIMENTAL_BENCH_V07.md) now documents a test-board-only procedure and **unverified** acceptance checklist. After first device use, write **hardware-tested** guides for initial USB installation, network setup, website OTA updates, recovery, radio diagnosis, MQTT setup and rollback. Do not represent the previous ESPHome v0.6 procedures as valid for v0.7.

## Shared 868 MHz reception contract

The current `itho_868_packet` identifier names the **common 868.30 MHz hardware RX path**, not an Itho-only receiver. `NativeDecoder` attempts Itho and RAMSES-II recognition on the same 63-byte frame. The RAMSES-II-specific RF profile is TX-only in the current native implementation; it must not replace the shared RX profile. After RAMSES TX the radio manager restores the **previous** receive profile. The regression contract and current overlap caveat are documented in [Shared 868 MHz RX](SHARED_868_RX.md). This behavior is not yet validated on real CC1101 hardware.

## Stage 22 TX readiness and failure phases

The `RadioManager::request_transmit` check now accepts an already-receiving radio as *eligible*, with **no hardware side effect**. The subsequent `transmit_encoded` call still performs a serialized stop-RX → encoder-selected transport → restore exact previous RX profile. A failure to pause RX is a distinct `rx_pause` stage; the driver is not invoked after that error. A rejected invalid payload clears any stale physical TX-stage value, leaving the precise cause in `ManagerError`. The existing numeric codes for other TX stages do not change.

These are native driver and test changes only. **There is no web/API pairing or send button yet**, no transmission initiated automatically, and no on-air proof. For detail see [Stage 22 transmit guardrails](TX_STAGE22.md).

## v0.6.6 device web UI migration inventory (planning only)

The source-backed [native UI parity and URL migration plan](NATIVE_UI_066_MIGRATION.md)
maps the five legacy device screens to native v0.7 API readiness.
The old ESPHome interface requests `/rflink/api/status`, while this firmware
implements `/api/status`. A 404 for the legacy path identifies an incoming
legacy client request, not an RF driver failure. The caller has not been
identified; old browser tabs or integrations remain possible.

**Implementation status:** analysis and offline URL source checks only.
No full device, learning, library or pairing UI has yet been migrated.
Existing real CC1101 probe/RMT start evidence is not proof of end-to-end
RF reception or on-air TX.

## Native web UI Stage 1 (pending validation)

The native ESP32 web interface now has a source-level first-stage migration
under `firmware/main/webui/`: standalone, offline dark/mobile UI with
Status, Logs, Diagnostics and settings backed by existing 0.7 API routes.
At `/`, configured boards load this new shell; `/advanced` retains the
original diagnostic/OTA recovery page and unconfigured boards still serve
the Wi-Fi setup form. Devices and Add device are explicitly unavailable
until native device storage, learn/pairing and authorized TX are implemented.

**Validation:** code integrated; offline tests and official ESP-IDF compile
must still pass. Not yet flashed, not tested for actual RF reception, and not
feature-complete with v0.6.6. The remaining legacy `/rflink/api/status` 404
origin is not identified; new native JS calls only `/api/...`.

The first UI build exposed an ESP-IDF embedded linker symbol mismatch; the implementation now generates an in-build C++ asset header using CMake `configure_file` rather than referencing linker-generated names. The source web assets remain separate and offline. Official IDF compilation is still the release gate.

## Experimental 12–15 USB boot-loop regression (November 10, 2026)

**Measured on ESP32-S3 N16R8, not yet resolved on hardware.** A browser-USB
flash of `0.7.0-exp.15` completed, but the application crashed immediately
after the persistent crash-history log, before early Wi-Fi diagnostics or
CC1101 initialization. Core 0 raised `LoadProhibited` with
`PC=0x4202423c` and `EXCVADDR=0x00060927`, repeatedly saving a flash
core dump. Build-15 symbolic decoding in GitHub Actions matched:

`app_main():main.cpp:255` → `esp_ota_get_state_partition()` →
`esp_ota_get_app_partition_count()` → `esp_partition_find_first()` →
`esp_partition_next():partition.c:337`.

The code path was introduced by PR #87 at Experimental 12. The exact invalid
partition-list pointer origin is **not yet proven**; a software-triggered
partition walk before networking is directly verified. This change defers the
pending-OTA status scan and `checking` report until *after* essential network,
diagnostic, and radio startup. OTA A/B validation, successful/failed health
reporting, and rollback decisions remain in place.

This is a **targeted boot-path mitigation**, not proof of a repaired partition
list. Before promotion, rebuild with official ESP-IDF, flash by USB on the
same board, capture serial boot through `app_ready`, verify normal Wi-Fi
discovery and all three receivers, then test an A/B OTA update and a deliberate
failed-health rollback. Also investigate the separate ROM bootloader
`SHA-256 comparison failed` warning seen during repeated reboot: the trace
shows the application loaded despite the warning, so it is not proven to
explain the `LoadProhibited` exception.


## Experimental 16: second boot-loop after PR #100 (November 10, 2026)

**Confirmed physical test:** The flash tool erased and wrote the ESP32-S3
successfully, and the device reported `0.7.0-exp.16-n16r8-b5e871b06` with
the PR #100 startup message. The radio boot guard reported
`CHIP_RDYn radios=1/1/1`; before Wi-Fi came up, the app crashed
repeatedly with `LoadProhibited`, `PC=0x42024292`,
`EXCVADDR=0x00060953`. A factory erase before the initial crash also
makes old persisted NVS contents an unlikely explanation.

GitHub Actions symbolized the **exp.16 release source** using the official
ESP-IDF v5.5.6 toolchain (the actual Builder-compiled board hash is
different, so function-level agreement is stronger evidence than an
exact binary/ELF identity comparison). The stack is:
`app_main()` → `crash_report_mark_boot_phase()` →
`nvs_set_blob()` → `esp_partition_write()` → `esp_flash_write()` →
`esp_partition_is_flash_region_writable()` →
`esp_partition_next()`. An iterator to the RAM partition list is invalid.
The first exp.12–15 crash happened at an earlier partition iterator walk;
PR #100 moved that call, but **did not establish the origin of the invalid
pointer**.

**Diagnostic mitigation under test, not hardware-proven:** Set
`CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192` rather than leaving ESP-IDF's
small default main-task stack. An overfull stack is plausible after the new
core dump, OTA health journal, log setup and repeated NVS operations, but
not yet proven. At three boundaries, emit `rflink.bootmem` logs with
minimum unused main stack, free internal heap and allocator-integrity status:
after crash history, after PSRAM log setup, and after radio GPIO guard just
before the suspect NVS phase write. A fourth log appears if that write returns.
This is intentionally observational: no NVS keys are erased, no SDK
partition safety check is bypassed, no OTA rollback is disabled, and radio
pin behavior is unchanged.

**Hardware acceptance required:** Flash on the same separate test board
and capture the complete USB trace, especially all `rflink.bootmem`
checkpoints. If the device still crashes, use the last checkpoint,
remaining stack margin and allocator-integrity status to isolate corruption
before proposing another fix. Then verify Wi-Fi, all three receivers,
boot-history persistence, OTA A/B validation and rollback. No Stable
promotion on host tests or ESP-IDF compile alone.


## Native read-only web UX, migration diagnostics and LED timing (November 10, 2026)

Experimental 18 successfully boots after the 8 KiB main-task stack change.
The user's hardware log shows three CC1101 probes, app_ready, Wi-Fi/DHCP
and device identity confirmation. Later requests to old ESPHome endpoints
`/rflink/api/status` and `/rflink/api/rx-log` returned HTTP 404. The
runtime source of native 0.7 and Home Assistant Builder uses root-relative
`/api/status`, `/api/logs` and other new paths; **the logs do not prove
which external tab/client made the obsolete requests**.

This change adds three narrow improvements, without modifying RF RX/TX:

- The **filtered in-RAM application console** at
  `GET /api/diagnostics/console?since=N` is read-only and no longer needs
  the firmware-update password. The Builder still verifies the board hash
  and physical ID before proxying its output. Raw core dumps, ROM text
  from before the app logger starts, and full USB serial remain outside
  this endpoint. Never forward this prototype's HTTP port to untrusted
  networks: its logs may still expose operational details.
- Local LED brightness/enable and log-retention forms no longer ask for a
  management password. Their POST handlers accept only JSON content type,
  enforce existing limits and reject changes during OTA. This is convenient
  on a **trusted LAN**, not user authentication or a network trust boundary;
  firmware OTA and MQTT credentials/remote configuration retain management
  key checks.
- An HTTP 404 callback records bounded, query-stripped path, referer and
  User-Agent for old `/rflink/` requests so the originating application
  can be identified in future logs. The native API deliberately does not
  implement old ESPHome paths. A test scans all shipped Builder/runtime
  JavaScript, HTML and Python for legacy API literals.

**Status LED, verified against uploaded v0.6.6 Radio Gaga source:** The
original release ZIP `RFLink_Universal_v0.6.6_RadioGaga_RELEASE_HASH_FIX_SOURCE (2)(1).zip`
was read from the active container. The implementation at
`rflink_universal/components/rflink_universal/status_led.h`, lines 117–122,
states exactly `phase=now%6000` and
`beat=(phase<130 || (phase>=235 && phase<365))`. When READY and
heartbeat is enabled, the green LED has **two 130-ms pulses every 6 seconds**
at the selected brightness, plus a continuous **8%-of-selected-brightness
green idle glow** between the pulses. Factory brightness is 20%. The
native READY pattern, initial default brightness and its source-contract
tests now reproduce this timing and behavior (integer WS2812 rounding
can differ from ESPHome's floating-point brightness scaling). Existing NVS
preferences still override defaults.

The source's `quiet` preference suppresses *only* the READY heartbeat.
Boot, Wi-Fi loss, missing radio, error and OTA keep showing; original
source priority begins with OTA, then Error. The native toggle now matches
that scope and ordering. Native v0.7's other status animations are not
claimed to be identical to every legacy v0.6.6 animation: the current
request was to match the **green ready heartbeat**. Normal RX operation,
safe OTA and CC1101 channel ownership are not changed.

The first PR check failed while compiling the new legacy 404 error handler
because ESP-IDF 5.5.6 compiles with `-Werror=format-truncation`; the
unbounded `snprintf(...,"%s",req->uri)` writes to a 96-byte array from a
possible 512-byte URI. The copy is now explicitly width-limited to 95
characters; old clients remain 404, with bounded sanitized context.

**Hardware acceptance still needed:** build/host checks cannot confirm
actual GPIO48 waveform, LED brightness, whether stale callers carry
revealing headers, or the security of an exposed network. Test the
functional UI, 404 diagnostic metadata and LED normal/disabled/alert
states on a controlled local test board before release.

## Experimental 868 DATA+CLOCK live receive → Radio log (PR pending)

**Root cause:** main/Experimental firmware selects the synchronous GDO DATA+CLOCK receiver, whereas only the inactive FIFO receiver was previously connected to `NativeDecoder`. `Cc1101Sync868BenchRx::collect_completed()` counted bit blocks and optionally retained an explicitly armed RAW capture, but published *no decoder event* to the normal Radio log. The web Diagnostics panel incorrectly displayed inactive FIFO packet counters even during sync mode.

**Implemented in source:** each immutable completed bit block is offered to an eight-entry, zero-wait FreeRTOS queue from the RX task (not ISR). A lower-priority worker uses **the existing, shared Itho/RAMSES-II replay codecs** with adjacent-block lookahead; queue sequence gaps, sampler discontinuities, receive epochs and explicit window boundaries are honored. Itho is logged only as *structural candidate, no full CRC proof*; RAMSES-II only after its native checksum accepts. Embedded RAMSES logical messages within Itho are not a second RF event. Inverted polarity remains labelled a hypothesis. Radio shows live raw-bit activity counters without periodic retained log rows; queue drops still produce warning rows. No raw bits, RF IDs or payloads enter ordinary logs. The worker never owns CC1101 SPI, GDO pins or OTA operations.

**Code audit:** the old FIFO RX and decoder remain deliberately necessary for RC/Stable and the 433/native codebase; do not delete them because Experimental uses sync. The separate Builder Ingress HTML/JS asset mirror is also deliberate and remains security-reviewed: HA must never execute arbitrary ESP32 JavaScript. The Itho/RAMSES algorithms are **shared** between manual replay and live processing, not copied. An outdated FIFO-only driver comment and stale FIFO status labels were corrected, as were the inactive FIFO ring visibility and dashboard counting units. No unrelated source files were removed based on speculative dead-code heuristics.

**CI/audit observation:** The shared native-live codec synthetic fixture compiled and ran successfully under the repository's 511-test host suite. The first broad suite exposed an *outdated test assertion* that the Experimental GDO sampler was never started; the test is corrected to explicitly check Experimental-sync versus RC/Stable-FIFO ownership. The official ESP-IDF 5.5.6 Experimental bench build passed on the previous source revision. Re-run all checks after the final source manifest generation before considering a merge. No physical RF tests have yet been performed.

**Hardware acceptance checklist:** (1) Keep the existing Experimental image as rollback reference and verify OTA A/B state; (2) press a known Orcon 868 control several times, note timestamps and correlate normal Radio candidate rows with a separately armed/frozen RAW capture; (3) verify no false protocol command is produced from background clock activity alone; (4) compare inverted/normal polarity, scan error and queue loss counters before and after a 30-second listening period; (5) verify 433.42 and 433.92 receptions and Wi-Fi remain usable while 868 decoding runs; (6) confirm receiver restoration following an authorized TX transition and reboot. No one has yet supplied this physical evidence.

**Limitations/validation:** Synthetic host tests verify frame boundaries, polarity, embedded duplicate suppression and losses; compile gates use official ESP-IDF. Those are not evidence that the hardware's ISR edge, RF sensitivity, bit polarity, RAMSES/Itho real packets, RX continuity or OTA restore work. RFLink OTA should be evaluated only on a test/Experimental board. Confirm with an actual known 868 device and compare live log with the manual RAW decoder, while watching parser queue drops and 433 reception; do not promote to Stable based only on CI.

## Native RFLink network discovery (development PR #216)

The ESP32-S3 Wi-Fi STA uses the deterministic DHCP hostname `rflink-<STA-MAC>`, exposed read-only in `/api/status`. The official Espressif mDNS component (pinned 1.13.1) advertises `_rflink._tcp.local` after the native HTTP API is available, **even without a Builder profile or MQTT**. Advertisement contains only the public hardware ID and status route. No credentials, RF payloads, OTA writes or CC1101 mode changes occur.

Builder v0.6.49 can receive these announcements via optional Zeroconf in the Home Assistant app, verify RFC1918 direct HTTP `/api/status`, and show unpaired native RFLinks. Previously linked devices use cached IP, optional OPNsense DNS suffix and exact physical-ID/profile verification before fallback to the bounded previous /24 scan. Do not claim security from public MAC alone: identity is a safety guard against casual mismatches, not cryptographic authentication. Device adoption remains explicit.

**Test state:** source implemented; host regression, official ESP-IDF and HA Builder CI are pending on PR #216. Not yet measured on the actual board, OPNsense/IoT VLAN or Home Assistant multicasting. mDNS may be unavailable across VLAN boundaries or bridged HA app networks; DNS registration under Kea/Unbound is dependent on OPNsense configuration. No firmware release or automatic firmware flash is authorized.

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


## Builder editable hardware profiles (source pending CI)

Managed installed devices can save new pinout, SPI and Wi-Fi build settings. Live identity and desired build hash are separate. Changed provisioning requires verified same-device USB installation, not OTA. Units are converted to integer Hz. No radio code or board defaults changed.
