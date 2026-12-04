# Using the Project Rules in a New AI Conversation

The authoritative instructions for RFLink Universal are in the repository root: [AGENTS.md](../AGENTS.md). The current implementation facts and limits are in [docs/V0_7_STATUS.md](V0_7_STATUS.md). The approved development order and next checkpoint are in [docs/RX_LOGGING_ROADMAP.md](RX_LOGGING_ROADMAP.md).

## What loads automatically?

| Tool | What to expect |
| --- | --- |
| Codex working in this repository | Uses applicable `AGENTS.md` files as repository instructions |
| GitHub Copilot in repository context | Uses `.github/copilot-instructions.md` when that Copilot feature supports repository instructions |
| A normal ChatGPT conversation | **Does not automatically read GitHub files** just because the repository exists |
| A ChatGPT Project | Project instructions and attached/connected sources can be available across its chats |

## Recommended one-time setup for ChatGPT

Keep your RFLink work in a single ChatGPT Project (for example, **Eigen rfid board**). Put the following short instruction in the **Project instructions**:

> For every RFLink Universal development request, first read the current `AGENTS.md`, `docs/V0_7_STATUS.md` and `docs/RX_LOGGING_ROADMAP.md` from `juulius/rflink-universal` using the connected GitHub source, where available. Check the latest main commits and open PRs, and resume the next unfinished roadmap step. Follow their engineering, UX, security, versioning and documentation rules. All repository files, UI copy, code comments and documentation must be in English. Never claim a full ESP-IDF build, a hardware test or a stable release unless it actually occurred. If the repository cannot be read, say so instead of guessing.

This is an instruction to **check the current source**; it does not guarantee that every chat can access GitHub. If GitHub is not connected or the project context is unavailable, provide the rules file or reconnect the repository.

## Best practice for each new task

1. Read the latest repo instructions, status, approved roadmap and open PRs rather than relying on an outdated chat summary. Update the short current status and active milestone after a merge or new physical evidence; do not append another historical roadmap. Evaluate whether the change advances the next verified device outcome and whether existing code already provides it.
2. Check which firmware and Builder source is actually present in GitHub.
3. Make focused changes and update the corresponding documentation.
4. Report tests separately: source inspection, host tests, official ESP-IDF build and physical hardware validation.

Do not store private GitHub tokens, passwords or device identifiers in these instructions.


## Universal RX contract (owner decision, 2026-11-30)

Before any RF, logging, export or Analyzer work, read [UNIVERSAL_RX_CONTRACT.md](UNIVERSAL_RX_CONTRACT.md). Only hardware acquisition adapters may depend on the receive mechanism; all downstream consumers share the versioned model. Check field units, measurement method, availability and provenance rather than guessing from missing fields. Update the roadmap checkpoint and check open PR dependencies before changing code.
