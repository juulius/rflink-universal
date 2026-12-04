# RFLink Universal v0.7 — Documentation

**First time using RFLink?** Read [Getting Started](GETTING_STARTED.md). It explains the project, what the Builder is for, and what users will eventually be able to do, without assuming technical knowledge.

## For everyone

- [Active development roadmap](RX_LOGGING_ROADMAP.md)
- [Universal RX evidence and diagnostics contract](UNIVERSAL_RX_CONTRACT.md)

- [Getting started and common terms](GETTING_STARTED.md)
- [Current development and test status](V0_7_STATUS.md)
- [First Experimental test on a separate ESP32-S3 board](EXPERIMENTAL_BENCH_V07.md)
- [PCB design, components and manufacturing status](../hardware/README.md)

## For contributors and advanced users

- [Project standards and AI agent instructions](../AGENTS.md)
- [Protecting main and reviewing pull requests](BRANCH_PROTECTION.md)
- [Automatic CI failure reporting](CI_FAILURE_TRACKING.md)
- [Use the same project rules in a new AI chat](AI_WORKFLOW.md)
- [Publication, privacy and licensing checklist](PUBLICATION_CHECKLIST.md)

## How we write documentation

1. Start with **what you will do**, **why it matters** and **what you should see**. Put detailed technical explanations in an Advanced section.
2. Use plain English; define abbreviations the first time they appear.
3. Write short, numbered steps and include real screenshots only after confirming they match the current interface.
4. Distinguish **planned**, **implemented**, **host-tested**, **built with official ESP-IDF** and **hardware-tested**.
5. Document **v0.7 only**. Do not copy obsolete v0.6 ESPHome YAML, old web UI menus or installation steps.
6. Keep interface and firmware version names consistent, and update affected guides when functionality changes.
7. Explain errors and recovery steps clearly. Do not claim a feature is available before it works.

Experimental board tests have exercised native reception and export. See the current status for remaining hardware and release gates; do not treat historical development notes as current instructions.

- [Native v0.7 logging and compact UI acceptance contract](LOGGING_AND_UI_V07.md)
- [Migration plan for the full v0.6.6 device UI and native API routes](NATIVE_UI_066_MIGRATION.md)
