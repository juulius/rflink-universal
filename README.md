# RFLink Universal

A do-it-yourself, **universal RF gateway** built around an ESP32-S3 and three CC1101 radio modules (433.42 MHz, 433.92 MHz and 868.30 MHz).

**New here?** Start with the [beginner-friendly guide](docs/GETTING_STARTED.md). You do not need programming or electronics experience to understand how the finished system is intended to work.

> **Development status:** v0.7.0 *Radioactive* is in Experimental board testing, not ready for general use. Native reception, logging and export have been exercised on a board. Known-device recognition, control and release acceptance remain open. See [current status](docs/V0_7_STATUS.md) and the [active roadmap](docs/RX_LOGGING_ROADMAP.md).

**868 MHz hardware testing:** New main/Experimental builds select continuous FIFO streaming. RC/Stable keeps fixed packet FIFO until physical validation. The current streaming increment reports transport health and retains bounded carrier-associated RAW windows without interpreting them. Old synchronous captures can still be replayed offline; the old live receiver is not selected. Keep a rollback/USB recovery image. See [RX buffering and streaming](docs/RX_BUFFERING_AND_FIFO_STREAM.md).

**Firmware release workflow:** Native firmware PRs validated and merged into `main` will automatically create the next immutable Experimental release after green CI; RC and Stable require explicit promotion PRs, with real hardware test evidence for Stable. See [release management](releases/RELEASE_MANAGEMENT.md). No version is published merely by opening a PR.

## What will RFLink do?

RFLink is designed to learn, recognize and control compatible wireless devices using its own web interface. The same universal radio manager handles RX (receiving) and TX (transmitting); protocol profiles provide the specific instructions for individual device types.

The finished Home Assistant Builder is intended to let you upload or update source code without replacing files one by one, compile a selected GitHub Release, and install via USB or local Wi-Fi (OTA). Home Assistant is for building and integration; RFLink must keep operating by itself.

These are **project goals**, not a claim that every function already works.

## Find your way

- [Getting started — simple explanation](docs/GETTING_STARTED.md)
- [Documentation index](docs/README.md)
- [Current implementation and validation status](docs/V0_7_STATUS.md)
- [Active development roadmap](docs/RX_LOGGING_ROADMAP.md)
- [PCB design, BOM and manufacturing files — planned](hardware/README.md)
- [Project rules for developers and AI agents](AGENTS.md)
- [Protecting main and reviewing pull requests](docs/BRANCH_PROTECTION.md)
- [Using the rules in future AI chats](docs/AI_WORKFLOW.md)
- [Import the Builder and firmware source in one ZIP upload](docs/SOURCE_IMPORT.md)
- [Public publication and security checklist](docs/PUBLICATION_CHECKLIST.md)

## Repository organization

- `firmware/` — native ESP-IDF firmware development source, imported in PR #1.
- `rflink_builder/` — Home Assistant Builder development source.
- `docs/` — current v0.7 documentation, organized for beginners and advanced users.
- `hardware/` — placeholders for verified KiCad files, BOM and manufacturing outputs.
- `.github/` — GitHub automation and repository instructions.

**Test installations:** Use a separate test board, check the exact Experimental release and retain a recovery image. Do not overwrite a known-working v0.6.6 device.

## Key architectural choices

- Native **ESP-IDF**, with **no ESPHome runtime** in the RFLink firmware.
- One protocol-independent CC1101 RX/TX driver for all three radio modules.
- The radio manager exclusively owns SPI, GDO, UART, RMT, profile changes and RX recovery.
- Default pinout and default SPI speed are versioned in GitHub; personal overrides and secrets stay in local Builder storage.
- GitHub Releases track firmware versions separately from Builder updates.
- A build is not called hardware-tested unless it was actually tested on the target board.

## History and publication

The older ESPHome-based v0.6.6 *Radio Gaga* firmware is a technical comparison reference. Obsolete v0.6 user instructions will **not** be added to the current v0.7 documentation.

Project licensing and third-party decoder provenance require review before publishing all migrated source code. Public visibility does not itself grant reuse rights.
