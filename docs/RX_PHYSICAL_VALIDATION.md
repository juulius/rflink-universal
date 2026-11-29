# Physical RX validation — controlled A/B protocol

**Goal:** establish repeatable reception of known transmitters before adding
protocol decoders. Status: source instrumentation proposed; host/ESP-IDF
and physical hardware validation are separate gates. Never infer reception
rate from background traffic or an absence of queue errors.

## First controlled test (no RF setting changes)

1. Keep the original rollback image and board profile. Record exact firmware
   tag, source hash, GPIOs, antenna arrangement and test position. Do not
   change SPI, antennas, registers or gain between runs.
2. Save a full diagnostic CSV before changing firmware. Use the same
   test location and operate each known transmitter ten times with at least
   five seconds between trials, recording exact local times and UTC offset.
   Do not operate the doorbell and ventilation remote together. RFLink remains
   receive-only: use the actual remote/doorbell, not RFLink transmission.
3. Export the full CSV immediately after each group. Preserve the original
   files privately. Compare RMT callback deltas, rearm success/failure counts,
   maximum and mean successful callback-to-return time, raw pulse counts,
   saturation, filtered counts and event/RAW retention. Treat missing RAW
   details separately from missing RF reception.
4. Repeat on the previous native build and, when a safe rollback path and
   matching hardware are available, the known-working v0.6.6 ESPHome
   reference. Compare only equivalent measurements; older firmware lacks
   new counters. Record observed matches / deliberately transmitted trials,
   not the number of repeated frames. No signal/device claim without evidence.
5. For 868 MHz also use the existing direct private-LAN frozen bit capture
   panel: arm immediately before operating a remote, freeze and export.
   Its ~13-second capacity is not enough for an entire ten-trial test.
   Capture a separate short window for each deliberate operation, or use
   the ordinary automatic carrier-window export for all ten. Count native
   checksum-valid matches, partial UART/Manchester evidence and missing
   windows separately. Do not merge independent captures.

## Source-audited differences (not yet measured on the board)

| Layer | Reference / historical | Current native candidate |
|---|---|---|
| 433 transport | GDO2 asynchronous OOK; two non-DMA 96-symbol RMT channels, 30 us filter, 5 ms idle, 8 KiB ESPHome buffer | Same channel allocation and idle; clamped hardware filter plus 30 us software filter; 512-symbol host target and three owned slots |
| 868 transport | Historical RAMSES SPI lab uses FIFO, MDMCFG4=0x5A, MDMCFG3=0x83 | Experimental uses GDO0 DATA/GDO2 CLOCK, MDMCFG4=0x8A, MDMCFG3=0x83, MDMCFG2=0x00, PKTCTRL0=0x10 |
| 868 bandwidth | 325 kHz for 26 MHz crystal (historical RAMSES lab) | 203.125 kHz for 26 MHz crystal (Itho-derived synchronous candidate) |
| Sampling | Historical UART/FIFO alternatives | Rising-edge GPIO ISR reads data, then timestamps; a missed physical edge before ISR entry is not counted by queue drops |

The register comparison is not a claim that the historical SPI lab settings
are the exact configuration used for every previously successful message.
See the archived YAML and RAMSES SPI lab, current `rflink_rf_profiles.cpp`,
`rflink_sync_868_bench_rx.cpp`, and `rflink_sync_gdo_sampler.cpp`.
The 868 rate is nominal, not measured hardware timing.

## Next experiments: one variable at a time

- **868 RF bandwidth:** after baseline, propose an Experimental-only build
  changing MDMCFG4 from 0x8A to 0x5A (same data-rate exponent). Hold deviation,
  AGC, frequency, polarity, sample edge and all other settings constant.
  Confirm actual register readback and compare ten repeat trials; revert if worse.
- **868 sampling:** use an independent logic analyzer on DATA/CLOCK and compare
  exact bits and clock counts with ESP capture; rising edge is not proven on
  this PCB. A hardware pulse counter or peripheral-based sampler is a separate
  design change. Do not infer physical missed edges solely from software counters.
- **433 timing:** use RMT timing observations and, if possible, external GDO2
  traces to measure interrupt latency, first accepted edge and idle boundaries.
  Only then propose one change to idle, filter or buffer size. No inactivity-based
  auto-restart without an independent indication of failure.

## Acceptance and limitations

Report each trial as detected, not detected, ambiguous or missing evidence.
A validated frame requires the existing decoder integrity checks; a repeatable
raw signal is not a decoded device. A/B results must include all trials,
not only successful ones. Hardware validation requires actual board data.
Do not promote or rely on Experimental firmware for essential functions.
No new transmit path or automatic profile switching in this increment.
