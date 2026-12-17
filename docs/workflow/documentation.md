# Documentation maintenance

- Keep the root AGENTS.md compact and stable; the single [index](../INDEX.md#source-of-truth) owns task routing. Each rule has one owning contract. Link rather than copy it.
- Organize by responsibility: architecture, feature contracts, workflow, and operations. Read applicable sections only; reuse reads until scope or content changes. Create new documents with owner approval, not for arbitrary file length.
- Source and tests establish current behavior. Reconcile drift with the owner contract; never silently change semantics during a documentation move. Use neutral consumer terminology; product-specific acceptance belongs to its consumer.
- Record changing task status and dated evidence in the owning issue/PR or history. Release notes remain user-visible change history.
- Preserve incoming links/anchors during migration with navigation-only pointers; update consumer references in the consumer's own repository once the new paths are available. Do not modify source solely to avoid an old navigation path if the pointer suffices.
- For documentation-only changes, verify every changed route, local Markdown link and heading anchor and run `git diff --check`. Native build/hardware evidence is required only when behavior or an applicable acceptance contract changes. Never claim test execution that did not occur.
