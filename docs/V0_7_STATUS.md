# RFLink Universal v0.7 — current implementation status

Updated 2026-12-04. This page describes what is present and what is verified; the [active roadmap](RX_LOGGING_ROADMAP.md) is the sole work order. The full chronological implementation history and old stage-specific details remain at [the immutable pre-cleanup revision](https://github.com/juulius/rflink-universal/blob/f09ecf15eb61f55586144e4633392502c4a7a835/docs/V0_7_STATUS.md). Historical headings such as “CI pending” are not current status.

## Optional maintainer build notification

A separate opt-in [private build hub notification](PRIVATE_BUILD_NOTIFICATION.md) can wake a trusted external development build service after successful owner-merged main source checks. It does not alter RFLink release/firmware behavior. Credential configuration and live end-to-end verification are pending.

## Current source baseline

- Last firmware PR at review: [#290](https://github.com/juulius/rflink-universal/pull/290), merged at `f09ecf15eb61f55586144e4633392502c4a7a835`. All four final PR-head workflows succeeded: native source checks, 868 bench compile, generated firmware source refresh and Builder app image validation. The #290 physical board test is not yet demonstrated; this is not confirmation of a published or installed release.
- [#289](https://github.com/juulius/rflink-universal/pull/289) introduced common nominal RSSI; [#287](https://github.com/juulius/rflink-universal/pull/287) introduced universal capture CSV/JSON and Builder Analyzer support. The earlier capture contract, metadata and retention migration is integrated for retained OOK and streaming FIFO captures.
- Main/Experimental selects continuous 868 FIFO, RC/Stable selects fixed packet FIFO. Historic sync mode is not selected by release policy. Both 433 radios use OOK/RMT fixed slots in the measured build.
- The standalone native ESP-IDF firmware, Builder, Logviewer, full CSV, OTA and local/Ingress management are implemented. Their release-wide parity, load, recovery and security acceptance are not all established.

## Shared web UI maintenance

The [generated Ingress UI contract](WEB_UI_SOURCE.md) makes the native web UI the canonical source, retaining only explicit transport adapters and the local-only historical bench exclusion. The initial generated assets are byte-identical; PR #300 merged with green source checks. Builder 0.6.72 packages the current UI and introduces a PR version-increase gate for changed generated assets; release and browser/board acceptance remain separate. The existing Ingress CSV transport is unchanged.

## Experimental live RAMSES-II increment

The build 94 owner diagnostic review found ten checksum-valid RAMSES-II telegrams in nine retained FIFO windows using an independent implementation of the existing codec rules. This change routes bounded contiguous windows into the native codec via the shared capture input, including multiple telegrams per window; no cross-gap stitching or fixed-packet assumption. Original RAW retention remains unchanged and recognized events are separate metadata records. The existing command/mode result is reused; no device identity or TX is asserted. The new path requires host, official ESP-IDF and controlled physical validation before acceptance. The offline Analyzer remains observation-only for these windows.

## Functional status

| Capability | Current evidence / limit |
| --- | --- |
| Hardware and standalone firmware | Three radios listening on build 87, long passive board run; reception sensitivity and labeled actions still need testing |
| Retained capture and quality | Common validation and retained evidence/export observed; temporary compatibility sinks remain; RSSI nominal, not calibrated; association incomplete |
| Radio health | Existing transport counters and common health types; full canonical live health output and parity remain incomplete |
| Offline Analyzer | Timing hypotheses, 433 repeats/families, bounded rtl_433 comparison, FIFO overlap and shifted pattern checks; not proof of device identity |
| Protocol decoding | Native built-in codecs and user interpreter exist; current Experimental streaming FIFO windows are observation-only in replay, not decoded Itho/RAMSES packets; zero recognized messages in the measured board run |
| User library | Native library/codebook, boot-time NVS load and decoder installation exist; complete user-facing learning/device CRUD and persistent runtime update workflow not established |
| Device UI | Devices and Add device are explicit placeholders in current native HTML; no usable end-to-end control |
| TX and MQTT | Native TX transports/manager and MQTT service foundations exist; authorized, board-verified user-facing control/discovery not established |

## Board evidence — build 87, reviewed 2026-12-04

The private full diagnostics export covers 137307.748 s (38 h 8 min), boot-local scope. It still runs build 87, not the #290 replacement. Only aggregate observations are recorded here.

| Metric | Observed |
| --- | --- |
| Validated retained dispatches / saves | 2745 / 2745 (320 / 503 / 1922 by radio) |
| Legacy fallback / storage refusal | 0 / 0 |
| RAW details available in export | 320 / 503 / 500; 1422 older FIFO details evicted |
| Captures with associated RSSI | 68 / 47 / 270 (385 of 1323 retained details) |
| Recognized messages | 0 / 0 / 0 |
| SPI errors / ready timeouts | 0 / 0 |
| RMT queue drops / saturation / rearm failures | 0 / 0 / 0 on both radios |
| FIFO bytes read / overflows / gaps / queue drops | 658711980 / 1 / 3 / 0 |
| Maximum FIFO poll gap / service time | 28811 / 2546 us |
| Internal heap minimum / free PSRAM | 23576 / 5645288 bytes |
| RSSI read attempts failed | 737451 of 5532929 / 3184904 of 5464239 / 0 of 4318702 |

The older short build 87 export had 0/25 associated samples; the longer run establishes nonzero association on all three radios, not a fully broken association pipeline. Opportunistic read failures are not equivalent to transport failures. No independently labeled actions or sensitivity measurement; a clean retained export does not prove complete on-air reception. No new unexpected reset in this boot; older crash history is from a different firmware image. The 72 h target and the #290 board comparison remain open. No private payload, identifier, or exact action time is published.

## Doorbell protocol increment — merged, board validation pending

Build 88 private export provides a time-correlated 433.92 MHz burst with ten consistent 32-bit PWM candidates; independent device identity is not proven. Implement native RX-only Byron SX (legacy v0.6.6 protocol) and Doorbell32 timing decoders in the existing worker. Exact frame lengths, polarity and timing are required; a short same-code repeat is reported separately from a single match. The synthetic RMT idle tail is not measured RF guard timing. Both remain protocol candidates (not verified messages or saved devices), use the existing RAW retention and universal export, and never publish private codes in ordinary logs. No TX, new transport, filter or buffer change. Synthetic tests cover both formats and rejection. Merged in #293 with all four CI workflows passing; board validation pending.

## Common decoder input increment — merged, board validation pending

Native decoder dispatch now consumes `RxCapture`; previous pulse/packet driver entry methods are isolated in a reusable compatibility adapter with bounded metadata staging and no RAW copy. Native decoder descriptors and user recipes use `DecoderInputConfig`; the two old user runtime matching paths are removed. Live streaming FIFO windows reach the same boundary independently of log retention and report no compatible decoder until validated framing is implemented. Existing fixed-packet codecs, pulse filters, user VM/NVS layout and log counters are preserved. Decoder input counters expose actual dispatch, streaming windows and unsupported input categories (not all individual codec misses). Integrated into main by #295 with all four CI workflows passing. The common user-facing catalog/editor remains pending; no hardware claim. The new metadata object is capped at 4 KiB and requires target memory/stack and reception validation.

## Common decoder result increment — merged, board validation pending

Native codecs and the user VM now return the existing `DecodeResult` with explicit verdict and integrity. One synchronous trusted internal result callback and one redacted legacy event projection replace separate packet/pulse outcome emission. RAMSES and weather checksums, structural Itho, user recipe acceptance and timing-only doorbell candidates are distinct. A RAMSES/Itho collision retains established precedence and a collision flag; timing-only candidates have no established identity or action. No payloads, identifiers or measurements added to unauthenticated diagnostics. No new persistent format, storage, receiver or TX behavior. Streaming windows remain unsupported until framing. The common catalog/editor and device integration are separate next work; physical acceptance remains pending.

## Decoder catalog — merged, board validation pending

The new Decoders page reads one on-demand, versioned catalog from the existing status API in local and Ingress views. Native descriptors and the existing immutable boot user library supply the same input fields; custom names/IDs and RF data are not exposed. Configured, installed, compatible and receiver-listening states are separate. Fixed-packet recipes are explicitly not ready on Experimental continuous FIFO. This is a real read-only overview, not a new storage model or working editor. Editing, device enrollment and hardware validation remain open. PR #296 is merged with all final workflows green.

## Custom decoder management — merged, board validation pending

The existing Decoders page now offers explicit authorized load, create/replace RX-only drafts from labelled example lines, rename, enable/disable and delete of unreferenced disabled recipes. Writes use the existing generation-checked A/B NVS backend and replay validation. The active boot library remains immutable: successful saves apply after a manual restart, not during reception. Fixed-packet recipes cannot be newly enabled on the Experimental streaming profile. Public catalog remains redacted; the explicit management response lists saved names and settings without programs or raw examples. Built-in settings, automatic capture wizard, arbitrary VM editing and live apply are not implemented. #297 is merged with four green workflows. Board validation remains open.

## Logviewer learning examples — source pending CI

Select retained eligible events from Logs, assign an action label, and reuse the existing decoder editor/codebook/NVS save. For complete consolidated 433 captures, the read-only capture API reconstructs filtered decoder input using the live 30 us filter and 5 ms synthetic idle tail; the recorded decoder count must agree. Fixed 63-byte packet evidence is supported; stream windows, incomplete captures, ambiguous events and missing detail are refused. Browser-only selection is limited to 12 examples, 8192 characters, one boot/radio/format, and a one-second minimum gap between selected events (not proof of independent actions). No new RX buffer or automatic save. Users still need independent known presses and explicit authenticated validation/save, then restart. #298 merged with four green workflows. Hardware and full enrollment remain pending.

## Decoder result columns — source pending CI

Local and generated Ingress Logs show Decoder and Result from the existing redacted event codes. The display separates checksum, structural and recipe acceptance from timing candidates, ambiguous and unknown evidence; no private recipe identifiers or device claims. The result filter applies to the loaded page and does not change paging, retention or full CSV. Builder 0.6.73 is prepared; hardware/browser validation is pending.

## Next gate

Do not restart the architecture. Test the #290 firmware with labeled transmissions and the existing Analyzer, then finish the first RX-only device slice. Deferred retirement and release targets are in the [active roadmap](RX_LOGGING_ROADMAP.md). v0.6.6 remains a reference, not a runtime dependency. No new firmware build or physical test is claimed by this documentation cleanup.
