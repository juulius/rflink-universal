# Optional private build hub notification

This is an opt-in maintainer integration for a separate, trusted development build service. Ordinary RFLink users do not need it. Existing source checks, release versioning, hosted builds and firmware installation are unchanged.

The notification workflow runs on GitHub-hosted infrastructure after successful main-push RFLink source checks. It independently checks the exact current main commit and an unambiguous owner-authored, owner-merged pull request from this same repository. It does not check out code or consume artifacts from the preceding workflow. It sends a wake-only workflow dispatch to a separately configured private repository. The receiver must independently authorize source and build requests; notification success is not a build or publication result. Direct pushes, forks, failed checks and stale source commits do not qualify. If the private service is unavailable, its independent polling fallback still applies.

## Maintainer setup

1. Ensure the private receiver's dispatch-wake.yml workflow supports main workflow_dispatch and is enabled. Its runner must be registered only to that private repository.
2. Create a separate fine-grained personal access token limited to that private repository, with Actions read/write and mandatory Metadata read. Do not grant Contents write, administration, secrets or access to other repositories. Actions write permits more than one particular workflow, so treat this as a sensitive credential; choose an appropriate expiry and rotate/revoke it independently.
3. In this public repository's Settings > Environments create buildhub-dispatch. Set Deployment branches and tags to Selected branches and tags, allowing exactly the main branch (not tags). Do not use a repository-wide dispatch secret. Protect and review main and workflow changes; never approve untrusted workflow code. Restrict access to all trusted workflows that can use this environment.
4. In that environment create two secrets: BUILDHUB_DISPATCH_TOKEN (the new token) and BUILDHUB_REPOSITORY (the private destination in owner/repository form). Never commit or log them. Set repository Actions variable BUILDHUB_DISPATCH_ENABLED to true only after the environment is secured.
5. Merge a trusted PR and verify the source-check workflow, the notification run and receiver-side build/publication evidence independently. The integration does not trigger a firmware release, does not move PR validation locally, and is not required for normal development. To disable, set the variable to false and revoke/remove the token.

No credentials have been provisioned by this change. Live end-to-end testing is pending.
