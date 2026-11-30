# Current 433 MHz A/B regression isolation

Experimental bench logs showed one RMT completion on each 433 MHz
radio after boot, with successful rearm return codes but no subsequent
completion. Earlier fixed-slot firmware had captured activity on both
radios. These observations do not prove which change caused the issue.

Restore the pre-#250 three-slot RMT receive implementation from
`0ae8957995b9410caadcc3aaf274e5658123aebb` as the only active 433
receive backend. Keep the same 512 symbols per receive target, 96 hardware
symbols, filtering, profiles, RAW observer, rearm timing counters and
decoder interface. The host receive storage is now 6144 bytes per radio,
not the 16 KiB variable arena. The status/CSV marks
`fixed_slots_ab_baseline`; old dynamic-only occupancy fields are absent,
not fabricated zeroes. Keep the dynamic arena source in Git history;
the unused header remains during regression isolation, not a second
active receiver. Do not change the 868 streaming worker or RF settings
in this experiment. The normal CSV/RAW export is unchanged.

Validation: keep the same board, SPI speed and 868 transport, operate a
known 433 transmitter repeatedly, compare callback/forwarded/dropped
counts and inspect actual RAW captures. If callbacks remain stalled,
measure GDO2 edges independently (PCNT or logic analyzer) before
changing the RMT scheduling or RF profile. A successful host callback
fixture is not evidence of physical edge capture.

## RX buffering and streaming FIFO experiments

The first increment changes only the 433 MHz RMT buffering. It does not
change CC1101 registers, RMT resolution, 96-symbol hardware memory,
30 us filter, 5 ms idle, 512-symbol individual capture limit or TX.
No board wiring change. Keep the previous firmware for A/B testing.

## Architecture decision: one active receive path per radio

The target is RMT pulse capture on both 433 MHz radios and continuous
FIFO streaming on 868 MHz. Keep common framing, diagnostics and decoders;
transport differences are internal to RadioManager. Do not maintain older
RX transports as alternate runtime options or automatic fallbacks. Preserve
their exact source and firmware in immutable Git commits and releases
(including the archived v0.6.6 reference). The pre-arena native baseline is
commit `0ae8957995b9410caadcc3aaf274e5658123aebb`. Preserve existing release
rebuild/rollback capability and historical CSV/RAW replay compatibility.

Retirement is a separate explicit gate: implement and validate the replacement,
then remove superseded transport-specific live code, compile flags, routes,
and obsolete tests/documentation from the current firmware; do not remove
shared codecs, TX support, recovery/OTA or offline replay. Keep the active
synchronous Experimental receiver and fixed FIFO RC/Stable policy intact
until the streaming replacement has passed the corresponding physical and
release gates. No automatic promotion or flashing. This decision supersedes
the previous long-term synchronous DATA+CLOCK target; its measurement results
remain useful. Streaming FIFO is not yet implemented or proven.

## 433 MHz dynamic arena (implemented in source)

Each radio has 16 KiB of internal symbol memory and 128 descriptors.
The active RMT driver always owns a contiguous 512-symbol (2 KiB)
reservation. Completed short captures consume only their measured symbols.
The next reservation may wrap, leaving temporary padding. No pulse copy
or allocation is performed in the ISR. A single metadata spinlock
protects publication and release; the worker copies the pinned oldest
capture to existing scratch before releasing it. The ISR never overwrites
a published descriptor. If no space or descriptor is available, the
newest completion is dropped and the active reservation reused. A zero
or out-of-range completion is also rejected and counted in queue_drops.
The old capture length and truncation behavior are unchanged.
Stopping a radio discards its queued captures with a separate counter.

Full status and CSV expose per-radio rmt_ring_capacity_bytes,
rmt_ring_pending, rmt_ring_used_bytes, rmt_ring_peak_bytes,
rmt_ring_peak_pending and rmt_ring_discarded_on_stop. Used bytes include
the active reservation and wrap padding, not just retained evidence.
Peaks and losses are cumulative since boot. No new PSRAM log arena.

Compared with the old 6 KiB symbol arrays, this adds 10 KiB symbol memory
and 1 KiB descriptor metadata per radio, plus small counters. Verify
internal RAM and task stack headroom on the real ESP32-S3, including
Wi-Fi and OTA. Host simulations are not evidence of physical reception.

ESPHome reference: v2026.9.0 remote_receiver_rmt.cpp and __init__.py.
The former 8 KiB shared variable-length arena and default receive_symbols=192
are separate constraints. This is an independent implementation, not
copied ESPHome code.

## 868 MHz first streaming increment (source, not active)

The bounded FIFO pump and native candidate adapter are implemented in
`rflink_fifo_stream.hpp` and `rflink_fifo_stream_rx.cpp`. They are not instantiated by boot, nor connected to the web or decoder yet. This
separates deterministic byte transport validation from live scheduling.
The adapter configures infinite length, no sync, CRC/whitening/Manchester
disabled, GDO0 threshold output, and uses the existing SPI owner and
verified RX entry. The pump reads two matching RXBYTES values within
104 us (nominal 38.4 kbit/s), caps retries at eight and bursts at two
per service, and leaves one hardware byte behind. A slow or unstable
status pair is counted and does not authorize a read. Post-read overflow
or status faults discard the suspect burst and stop the pump; the manager
will own recovery in the next increment. A 16 KiB ring and 32 variable
epoch runs preserve older bytes and drop newest on exhaustion. No
protocol interpretation, RF proof or active firmware change. The
104 us limit is a measured-service requirement; at default 200 kHz SPI
or under bus contention it may be unattainable. Measure before enabling.
The 16-byte threshold output is configured; its interrupt is not yet wired. See the worker increment below. A host fixture tests synthetic
fragmentation, wrap, gaps, status races and faults.

## Dedicated FIFO worker and manager lease (source, not active)

The candidate now has an ordinary RadioManager profile, `stream_868_rx`,
and explicit fail-closed start/stop dispatch. A boot-lifetime native
adapter starts a dedicated FreeRTOS task (priority 6, 4 KiB stack) once,
woken by an ESP timer task notification every 1 ms while receiving.
The worker blocks between notifications; a timer callback does no SPI,
logging or decoding. Coalesced wakes and worst service/poll gaps are
counted. Timer notifications are not a real-time guarantee. A GPIO
threshold interrupt is not wired yet and may be added only if measured
service needs it. A mutex serializes lifecycle, SPI service, short pops
and counter snapshots. On stop the pump is disabled before IDLE;
pending wakeups cannot perform SPI. A failed pump stays stopped until
explicit manager recovery. The new profile has no new TX preset; existing
TX must restore the exact prior streaming profile after handover.

The worker and manager route are compiled, but the boot transport does
not offer them yet. Host tests cover routing, exclusive ownership,
TX restoration and failure without fallback. No active firmware switch,
new selector, log payload, physical timing proof or stable release.

## Remaining 868 MHz integration design

Implement a separate experimental continuous FIFO transport under the
existing RadioManager. Keep the current synchronous and fixed FIFO
receivers temporarily during validation, then retire their live paths as described above. Do not time-share automatically.
Use one candidate 868.30 MHz 2-FSK profile, nominal 38.4 ksymbols/s,
packet format FIFO, infinite length, CRC/whitening/Manchester and
hardware sync disabled. Exact register readback and on-air behavior
must be verified; no claim that all RF profiles are compatible.

Use GDO FIFO threshold wakeup and bounded periodic polling; never do SPI
in an ISR. Read stable RXBYTES status with bounded retries; leave at least
one byte in the FIFO while active, as recommended by TI for its
read/write race. Do not drain the final byte merely because RSSI falls.
If ending a recording explicitly, stop RX before deciding how to handle
the remaining tail, and mark any unverified tail or interruption.
A threshold near 16 bytes is a starting hypothesis, not a proven
deadline. At 38.4 kbit/s continuous data fill 64 bytes in about 13 ms.
Measure worst-case service latency, shared SPI arbitration, overflow,
stable-status retry failures and stream discontinuities.

Use a 16 KiB bounded stream ring with byte order, absolute offsets,
receiver epochs and explicit gaps on overflow, reset, TX or queue loss.
No joining across a gap. Byte boundaries are not protocol boundaries.
Decoders inspect bit offsets and keep partial framing state across chunks;
test split headers, split payloads, multiple frames per chunk and noise.
No automatic learning or transmission from unvalidated frames.
Initially retain bounded carrier-associated RAW evidence in the existing
log pipeline, not continuous unbounded console data. Test with real
Orcon/Itho and compare against synchronous/UART references before adoption.

Primary reference: TI CC1101 datasheet, sections 15 and 20:
https://www.ti.com/lit/ds/symlink/cc1101.pdf

## Validation gates

- Host runtime: short bursts exceed previous two pending captures, byte
  and descriptor exhaustion preserve old data, wrap and restart work,
  incomplete captures stay out of the decoder, and callback failures
  propagate. Source/ESP-IDF CI must pass.
- Board: repeat known doorbell tests, compare drops and queue peaks,
  raw pulse consistency, RX rearm maximum, internal heap, Wi-Fi/OTA.
- Streaming FIFO: separate implementation and board validation required.
  Do not change both reception methods in the same A/B comparison.


## Experimental activation increment (source pending CI)

Main/Experimental selects `RFLINK_ENABLE_STREAM_868` at CMake configure time. A stale enabled sync flag or wrong stream flag is rejected. Existing RC/Stable tags retain fixed packet FIFO. No runtime selector. The manager owns lifecycle/recovery and the existing worker consumes up to eight chunks per pass without retaining or interpreting bytes. `bytes_popped` means intentionally drained for diagnostics, not recognized messages. Status and full CSV include `rx868_stream_mode` and the `rx868_stream` object; the Logviewer and Diagnostics display it and hide obsolete sync recording controls for streaming firmware. Raw evidence integration is a separate next increment. Validate actual service timing, Wi-Fi/OTA and internal RAM before deployment. Historical sync code remains in source during the transition for regression tests; not enabled in new release builds.


## Carrier-associated streaming RAW increment

IOCFG2=0x0E maps the existing GDO2 wire to carrier sense (TI datasheet Table 41), input-only on the ESP32. No extra SPI or interrupt for this observation. The pump samples the GPIO near successful bursts; run descriptors split on sample-state changes and retain epoch/offset. This is approximate association, not on-air timestamps or proof of a signal boundary. The ordinary worker retains at most 64 previous bytes and up to 384 total contiguous bytes, once per rising sampled-carrier run, including incomplete windows on discontinuity/stop. Sustained high does not flood the log. The existing 500-record 868 RAW history and isolated 256 KiB details arena are reused. Full CSV and per-capture JSON use a separate fifo_stream_hex format. Offline replay accepts it without passing it to legacy codecs. No cross-window stitching yet. Board verification is required; no claim of full RF retention or exact carrier timing.
