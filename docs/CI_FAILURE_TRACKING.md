# Automatic build failure reporting

RFLink uses two separate GitHub Actions workflows:

1. **RFLink source checks** runs software tests and, when firmware source is present, compiles with the official ESP-IDF toolchain.
2. **RFLink CI failure tracker** observes completed source checks and updates GitHub Issues.

## What happens automatically?

- **Failed build:** a GitHub Issue is opened with the failed job, step, up to three filtered diagnostic lines when available, and a link to the complete GitHub Actions logs.
- **Further failure on the same PR or branch:** the existing Issue is updated rather than creating a duplicate.
- **Successful later build:** the open Issue for that PR or branch is closed with a link to the passing run.
- **Cancelled runs:** no issue is opened or closed.
- **Older results:** results from superseded commits or older completed checks for the same head are ignored, even when no issue existed at the time of the successful run.
- **Generated source assets:** the manifest and Builder bundle refresh may push a newer PR head and dispatch source checks without a PR reference. The tracker resolves this dispatch back to its PR, so a passing refreshed head closes the original issue. An already superseded manifest failure does not open a new issue. A current failure is still reported; actual manifest verification and required CI gates remain unchanged.
- **Closed PRs:** late failures cannot reopen issues for closed PRs. A successful current-head result can resolve an existing issue.

[See the automatically reported issues](https://github.com/juulius/rflink-universal/issues).

## Privacy and security

The tracker executes from the repository's trusted default branch using the GitHub Actions `workflow_run` event. It does **not** check out or run the code in an untrusted pull request. Its temporary token can read Actions metadata and write Issues, but cannot modify firmware source.

Only short, filtered error excerpts are placed in public Issues, not complete logs. Do not put secrets in compiler logs or source files; filters are a precaution, not a guarantee that every possible sensitive value can be recognized.

## No AI subscription or autonomous code changes required

The tracker uses GitHub Actions and `actions/github-script`, not a paid Copilot agent or OpenAI API. It **does not fix compiler errors itself**. A developer can inspect the created Issue, correct the development branch, and let CI run again. No automatic merge, firmware Release, USB flash or OTA installation occurs.

## If the tracker cannot create Issues

Check **Repository Settings → Actions → General → Workflow permissions**. The tracker explicitly requests `issues: write` for its GitHub token, and any additional organization-level restrictions may need review.

The actual GitHub Actions executions are the integration test of this automation. The current firmware's successful ESP-IDF compilation is separate from hardware validation.

## Build scope and duplicate checks

Documentation and agent-instruction-only changes do not require a native firmware build. Firmware, build-scope or main CI logic changes remain fail-closed and require the real build. The normal source check continues to run host regressions and manifest verification. The secondary legacy 868 workflow retains its name but no longer performs a duplicate full compile; actual FIFO build validation is consolidated in `native-idf-build`. The failure tracker logic and required check names are unchanged.
