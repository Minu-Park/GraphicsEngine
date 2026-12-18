# GraphicsEngine Project Memory

Consult only applicable standing owner decisions. The current explicit owner instruction takes precedence over a saved default. Route contracts through [docs/INDEX.md](docs/INDEX.md#source-of-truth).

## Standing decisions

- **Review mode.** Automatic review is the default, with the current-head verdict and disposition contract in [review](docs/workflow/review.md#4-review-loop). Manual review requires explicit owner selection. For repository approval, the verified owner may review an exact head, including their own PR, under the linked review and validation contracts; no second account is required. Bot installation and exact-head GE integration must be verified; do not assume a consumer's bot is connected.
- **Interrupted delegation.** Resume the same delegate when its context remains usable; otherwise follow the [delegation contract](docs/workflow/delegation.md#delegation-contract).

## Maintaining memory

Record only explicit durable owner decisions with scope and source links. Keep provider/model choices that are session-specific, machine availability, current task state and validation evidence in the owning task or issue. Do not store credentials, personal details or local paths. Publish later memory-only changes independently with authorization; this file's initial creation is part of the routing migration.
