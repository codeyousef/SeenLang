# Three-platform release procedure

The required v0.22.7-and-later release set is Linux x86-64, macOS arm64, and
Windows x64. A macOS x64 build is not implied by “macOS”; do not publish a
Homebrew formula that refers to an absent macOS x64 archive. Publishing is one
draft-to-public transaction, never three unrelated releases or a Linux-only
success followed by optional uploads.

## Source and containment

1. Work in an isolated clean checkout at the exact candidate commit. Run
   focused tests, full `scripts/run_ci_required.sh`, and clean-tree
   `scripts/prepare_release_toolchain_artifact.sh` before pushing. Every
   build-capable command runs serially through `run_with_project_artifacts.sh`
   and `run_in_hard_memory_scope.sh`, with numerical memory/swap/task read-back,
   a current-memory-derived cap no greater than 64 GiB, and a timeout. If this
   Linux scope is unavailable, stop; do not substitute an uncapped Mac build.
2. Push the exact tree to the authorized source branch. CI runs locally
   through `scripts/run_ci_required.sh` and `scripts/prepare_release_toolchain_artifact.sh`;
   GitHub Actions is reserved for CD (`.github/workflows/release.yml`) and
   optional manual diagnostic runs. Resolve the branch from the version-bound
   policy:

   ```bash
   VERSION=0.24.0
   SOURCE_BRANCH=$(python3 scripts/check_release_ci_run.py \
     --tag "v$VERSION" --source-branch)
   ```

   Only historical `v0.22.11` uses `release/0.22.11`, based on published
   `v0.22.10`. All other supported versions use `main`.
3. Build the exact-commit Linux x86-64 release toolchain (`SEEN_RELEASE_CPU_BASELINE=x86-64 scripts/prepare_release_toolchain_artifact.sh`) and both cross-host inputs from the clean final commit, using a locally
   copied, hash-recorded Apple SDK and the verified candidate compiler:

   ```bash
   SEEN_MACOS_SDKROOT=/absolute/ignored/MacOSX.sdk \
   SEEN_RELEASE_CROSS_BUILDER=/absolute/verified/seen \
   SEEN_GO=/absolute/pinned/go SEEN_JOBS=1 SEEN_OPT_JOBS=1 \
   scripts/build_three_platform_inputs.sh VERSION
   ```

   This invokes the ABI-transformed Windows compiler build, ZIP/NSIS packaging,
   and macOS arm64 compiler/package-client cross-build serially in one Linux
   hard scope. It creates a source-commit/hash manifest in the ignored input
   directory. Require the transformed Windows ABI contract, PE compiler
   `--version` and `seen-pkg` protocol under the bounded headless Wine fixture,
   and check Mac SDK hash, Mach-O format, linked libraries, archive layout,
   and source-commit provenance. The direct LLVM Windows target is not a
   substitute for the validated ABI transformer. If a hard-bounded native Mac
   smoke is unavailable, report that limitation explicitly; static Mach-O
   validation is not native execution evidence.

   Release version/protocol smoke is not a Metal aggregate-compile guard.
   Official Darwin Metal compilation remains blocked on trusted aggregate
   isolation; downloading the Metal developer-tools SDK on Windows requires an
   Apple Account. Neither release smoke nor a static SDK check resolves SDK
   adoption rights or buildability, and neither can waive the required platform
   certification.

## One tag and one release

1. Rebuild both cross-platform inputs **after the final source commit**. The
   Windows ZIP and macOS archive each carry `release-provenance.env` with the
   exact commit. Do not reuse an archive from a dirty/pre-commit tree.
2. After local CI and toolchain preparation succeed on the clean final commit,
   create and push one annotated `vVERSION` tag peeling to that SHA. Origin's
   selected source branch tip must equal the same commit; the local and remote
   annotated tag objects and peeled commits must agree. Tag push does not
   auto-publish.
3. Copy the macOS arm64 archive, Windows x64 ZIP, NSIS installer, and exact-commit
   Linux x86-64 toolchain archive (`seen-VERSION-linux-x86_64-toolchain.tar.gz`)
   to one ignored input directory (done automatically by
   `scripts/build_three_platform_inputs.sh`). Run
   `scripts/stage_release_platform_inputs.sh VERSION ABSOLUTE_INPUT_DIR`. It
   validates all four payloads, writes a manifest of names/sizes/SHA-256/source
   commit/tree, and creates an unpublished draft.
   A pre-existing release is a stop condition. Record the draft's numeric release
   ID and five asset IDs/digests; do not rely on tag-name lookup from an Actions
   runner token. Before spending the release tag attempt, dispatch
   `.github/workflows/release.yml` on the resolved `$SOURCE_BRANCH` with
   `probe_only=true`, the exact `version`, and `draft_release_id`. Require its
   read-only Windows runner-token
   access job to succeed; the signed-release job must be skipped.
   The probe makes no release changes, but its job needs `contents: write`:
   GitHub rejects read-scoped workflow tokens for unpublished draft access.

   ```bash
   gh workflow run release.yml --ref "$SOURCE_BRANCH" \
     -f version="$VERSION" -f draft_release_id=NUMERIC_ID -f probe_only=true
   ```

   Record the single probe run ID and inspect it after completion. A failed
   probe blocks tag dispatch; do not substitute a maintainer-token check.
   The workflow rejects probe dispatches on any other branch or tag. Non-probe
   dispatches must use the exact version tag; the branch exception does not
   authorize branch-based publication.
4. Dispatch `.github/workflows/release.yml` **on the tag ref**, with its exact
   `version` and numeric `draft_release_id` inputs and `probe_only=false`, once.

   ```bash
   gh workflow run release.yml --ref vVERSION \
     -f version=VERSION -f draft_release_id=NUMERIC_ID -f probe_only=false
   ```

   The required `windows-smoke` job downloads and hashes assets by validated
   numeric IDs on a real Windows x64 runner and executes the compiler and package
   client with short timeouts. Only then does the Linux release job verify the
   published tag policy, download and verify the staged exact-commit/exact-tree
   `x86-64` Linux toolchain and cross-platform inputs from the numeric draft, and
   build Linux release packages inside the hard scope. It signs the four Linux
   components/manifest and signs the combined `SHA256SUMS` covering all three
   platforms. Upload, re-download, and publication use the same validated
   numeric draft ID. After re-downloading and byte-comparing the complete draft
   asset set, it drops the staging-only Linux toolchain tarball and publishes
   the draft. A failed run leaves the release draft;
   never delete or clobber it without an explicit remediation decision.
5. When the workflow is reported complete, inspect it once. Download every
   published asset independently; verify the annotated tag object and peel,
   source commit/tree, three archives, asset SHA-256, `SHA256SUMS` signature,
   component bundles, compiler/package-client/manifest identity, CPU baseline,
   and extracted read-only installed-layout smoke. Do not claim release success
   because a tag or workflow run merely exists.
6. Only then install the audited Linux archive system-wide with `pkexec` if
   needed. Never use `sudo`. Compare installed files and version to the
   audited archive and record exact evidence in the owning Linear issue.

`docs/bootstrap.md` defines the Linux containment policy.
`releases/VERIFICATION.md` defines the consumer signature checks. Generated
archives, SDK copies, Wine prefixes, and evidence stay in ignored artifact
roots; no private release plan is committed.
