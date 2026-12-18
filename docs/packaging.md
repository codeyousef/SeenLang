# Seen Packaging

Seen 0.23.0 development retains the version-coupled package client published in
0.22.11 for declaring dependencies in `Seen.toml`, resolving complete dependency
graphs, enforcing `Seen.lock`, and installing verified source packages. The
compiler prepares those dependencies before `compile`, `check`, and `run` and
rejects a package client from a different Seen release. Version 0.23.0 is
unreleased.

The official development registry origin is:

```toml
[registries]
default = "https://seen.dev.yousef.codes/packages"
```

That service exposes public signed TUF metadata and catalog reads. Seen embeds
its official development root and digest, so no manual trust flags are needed
for this origin. The production registry is not deployed and has no embedded
root, while custom HTTPS origins require a complete root of trust distributed
out of band.

## Package Manifest

Packages use the same `Seen.toml` format as applications:

```toml
manifest-version = 1

[project]
name = "math_core"
version = "0.1.0"
language = "en"

[package]
identity = "alice/mathx"
visibility = "public"
include = ["src/**/*.seen", "README.md", "LICENSE"]
assets = []
capabilities = []

[dependencies]

[native.dependencies]
```

The canonical reusable-package layout is `seen-package-layout-v1`: a root
`Seen.toml` and `Seen.lock`, public `src/mod.seen` entry, and explicit `tests/`,
`examples/`, `README.md`, and `LICENSE` paths. The release compatibility
module validates this independent identity so tooling cannot silently
substitute another tree convention. `tests/fixtures/external_package/` is the
compiling source-only reference layout. The separate local-alias consumer at
`tests/fixtures/pkg-layout-001/external-consumer/` stays outside both the
package root and its published archive bytes.

`project.name` is the package's local module root. `package.identity` is its
canonical `owner/name` registry identity. They are intentionally independent.
Consumer dependency keys are a third value: local aliases/import roots that do
not change registry identity.

```seen
import math_core.value.{answer}
```

## Consumer Setup

```toml
manifest-version = 1

[project]
name = "demo"
version = "0.1.0"

[registries]
default = "https://seen.dev.yousef.codes/packages"

[dependencies]
calc = { package = "alice/mathx", version = "^1.2.0", allow = ["file"] }
web = { package = "seen/web", version = "~2.4", allow = ["network"] }

[package-grants]
"alice/mathx" = ["file"]
"seen/web" = ["network"]
```

Source imports use the alias:

```seen
import calc.value.{answer}
```

The supported registry requirement forms are exact SemVer, caret (`^2.1.0`),
tilde (`~1.4`), and a bounded comparator conjunction
(`>=1.2.3 <2.0.0`). The resolver intersects every incoming requirement for one
canonical `(registry origin, package identity)` key and chooses the highest
eligible version using deterministic graph and backtracking order. Stable,
prerelease, yanked, quarantined, cycle, diamond, and build-metadata behavior is
defined by the executable v1 contract.

### Composite Builds

Packages that are developed together form a composite build, like Gradle's
`includeBuild`. A `Seen.settings.toml` at the top of the tree lists the
package checkouts it includes:

```toml
include-builds = ["packages/*"]
```

Each package's manifest names only registry coordinates:

```toml
[dependencies]
seen_compute = { package = "seen/compute", version = "^0.1.0", allow = ["unsafe"] }
```

The package client looks for the nearest `Seen.settings.toml` at or above
the project. When an included checkout's `[package].identity` matches a
registry dependency, the dependency builds from that checkout (an immutable
local view, as a `path` dependency does), with no hosted download and no lock
entry. This holds for the included packages' own registry dependencies too.
The checkout's `[project].version` must satisfy the requirement; otherwise
the fetch fails rather than falling back to the registry. Two checkouts that
provide one identity are an error, and `include-builds` entries must stay
inside the settings directory.

Outside the tree, the same manifest resolves `seen/compute ^0.1.0` from the
registry, so `seen pkg pack` publishes it unchanged. A `path` key beside
`package` and `version` is rejected, and a plain `{ path = ".." }` dependency
cannot be packed.

## Lockfiles and Resolution Modes

`seen pkg fetch` resolves the normal graph, reuses a valid locked candidate when
possible, verifies all required metadata and archives, and atomically writes
`Seen.lock` version 2. `seen pkg update` ignores lock preference and selects the
newest eligible graph.

The lock records:

- the exact `Seen.toml` digest and root dependency edges
- every reachable transitive package node
- canonical origins, identities, requirements, and exact resolved versions
- exact archive digests, signed target paths, and metadata versions
- transitive dependency edges, package capability requests, and root grants

Equivalent graphs serialize identically. An incomplete, stale, non-canonical,
or manually inconsistent lock is rejected. Commit `Seen.lock` with the project.
Do not confuse it with `seen_std/Seen.modules.lock`, which records standard
library module/ABI hashes.

Aliases may select the same package identity and version from distinct canonical
registry origins. Those are distinct lock nodes with independent archive
digests. Normal, locked, and frozen resolution bind each alias to its exact
origin-qualified node; a node from another origin is never a substitute.

Resolution modes apply to `seen pkg fetch` and to the automatic fetch performed
by `seen compile`, `seen check`, and `seen run`:

| Mode | Behavior |
|------|----------|
| normal | Prefer a valid lock, resolve when needed, fetch verified state, and update the lock atomically. |
| `--locked` | Require the existing lock to match `Seen.toml`; permit only its exact signed metadata/blobs; never rewrite it. |
| `--offline` | Make no network requests; use only unexpired, previously verified metadata and verified blobs; a complete lock may be written. |
| `--frozen` | Apply both `--locked` and `--offline`. |

`update` cannot be combined with `--locked` or `--frozen`.

## Capability Consent

Packages declare requested capabilities in `[package].capabilities`. Every
dependency edge declares `allow`, and the root project grants capabilities by
canonical identity under `[package-grants]`. Grants must cover direct and
transitive packages. If a package adds a capability, resolution stops with
`capability_consent_required` before download, build, or lock write until the
root project explicitly grants it.

The canonical vocabulary is `file`, `network`, `process`, `environment`,
`dynamic-load`, `ffi`, `unsafe`, `native-link`, and `macro`. Capability consent
is an auditable policy signal, not an operating-system sandbox. FFI, unsafe
operations, native linking, and similar facilities can escape language-level
enforcement.

## Trust, Download, and Installation

Registry metadata uses threshold-verified TUF roles with canonical JSON and
Ed25519 signatures. The client binds an archive to its origin, canonical
identity, exact version, signed target path, byte length, and SHA-256 digest;
rejects rollback, expired or inconsistent metadata; and never follows an
origin to another registry.

Hosted identities are exact lowercase ASCII `owner/name` values. Aliases use a
portable ASCII import-root grammar. The client rejects lookalike Unicode,
case-folded, decoded, normalized, redirected, or otherwise repaired identities
instead of guessing which package the project meant.

Downloads are HTTPS-only, bounded, streamed into staging files, verified, and
atomically promoted. Source archives are preflighted and extracted in two
passes with limits on compressed and expanded size, entry count, individual
files, path depth/length, compression ratio, and validation time. Absolute or
ambiguous paths, links, device entries, native binaries, lifecycle scripts,
duplicate entries, manifest mismatches, and archives that change between passes
are rejected.

Hosted registries accept source packages, not prebuilt artifacts: object files,
static/shared libraries, bitcode, and recognized binary payloads are forbidden.
Their signed manifests may depend only on other hosted registry packages.
Local prebuilt artifact dependencies use the separate v2 artifact/interface
contract; they retain their advertised native symbols and verified object bytes.
Do not infer a hosted archive identity for an object produced before that archive
exists, or treat a local prebuilt artifact as a hosted source package.

The initial archive limits are 25 MiB compressed, 100 MiB expanded, 4,096
entries, 10 MiB per file, 240 bytes per path, 16 path segments, a 100:1
expansion ratio, and 30 seconds of validation time. Limit and validation failures
reject closed.

Verified package content is stored immutably by digest. Projects receive local,
read-only copies under `.seen/views/` and an authoritative
`.seen/package-map.tsv` only after the complete graph succeeds. Views are not
hard links into the shared cache. A failed resolution does not expose a partial
package graph or replace the prior lock. Commit `Seen.lock`, but do not commit
the generated `.seen/` directory.

### Internal compiler/client map contract

The current source compiler and package client use an internal, version-coupled
`seen-package-map-v2` format, separate from `Seen.lock` v2. The file begins with
the exact LF-terminated header `schema\tseen-package-map-v2\n` (the escapes here
denote literal tab and newline bytes). Each following LF-terminated row has
exactly four tab-separated fields:

```text
requester_root<TAB>alias<TAB>dependency_source_root<TAB>module_prefix<LF>
```

The roots are canonical absolute paths: the requester is either the project
root or a read-only project view, and the dependency source root is a read-only
directory below `.seen/views/`. For a hosted dependency, `module_prefix` is
`hosted/<origin_sha256>/<owner>/<name>/<version>/<archive_sha256>`, where
`origin_sha256` is the lowercase SHA-256 of the canonical registry-origin URL
bytes. It binds the source root
`.seen/views/<owner>/<name>/<version>/<origin_sha256>/<archive_sha256>/source`.
For a local source dependency the fourth field is explicitly empty, leaving a
trailing tab before the newline; its source root is
`.seen/views/local/<source_root_sha256>/<tree_sha256>/source`. Consumer aliases
do not form part of hosted module provenance.

Hosted source free functions use module-owned native symbols derived from this
verified provenance and the logical source-module path. Lexical imports and
function addresses bind to the defining module, including private helper calls;
an alias does not change native ownership. Explicit foreign declarations and
native exports keep their declared ABI rather than receiving an inferred alias.
Module-alias calls and function values preserve that qualification through
lowering; a parameter or local binding can still shadow the alias. Async return
metadata, `@init` registration and `@intrinsic` wrapper definitions use the same
resolved native owner as direct calls and function addresses.

This is a clean cutover, not a backwards-compatible extension of the old
headerless three-field map. During bootstrap, pair an older compiler that reads
three fields with its preserved older helper, and pair the current-source
compiler with a separately built v2 helper. The existing release-version
handshake alone does not distinguish these in-development map revisions.
Do not overwrite the older helper or reuse generated maps across the pairs.
These source-level contracts do not establish successful bootstrap or native
link validation of a new compiler/helper pair.

## Package Commands

The package command group is:

```bash
seen pkg add|remove|fetch|update|tree|audit [options]
seen pkg pack [project-dir-or-manifest] [output]
seen pkg publish [project-dir-or-manifest] [options]
seen pkg prebuild [project-dir-or-manifest] [output-dir]
```

`add` and `remove` edit project dependencies, `fetch` installs the resolved
graph, `update` performs fresh selection, `tree` prints the locked graph,
`audit` validates lock graph/capability bindings and lists package digests, and
`pack` creates a source archive. `publish` is restricted to controlled internal
publisher credentials, requires source
forge/repository/install/ref/commit/license bindings, and returns a quarantined,
unavailable release. The public delay begins only after source verification and
the first scan pass. `--source-forge` (or `SEEN_SOURCE_FORGE`) accepts exactly
`github` or `gitlab` and defaults to `github`. Unix token files must be
private regular files outside the selected package content; Windows publishers
use `SEEN_REGISTRY_TOKEN` from a trusted process environment. `prebuild` remains
the separate local native-artifact workflow described below.

The CLI also reserves `login`, `logout`, `whoami`, `yank`, and `report` for the
hosted workflow. Those operations and private-package access remain inactive;
they fail closed instead of weakening registry authentication or trust.

## Prebuilt Package Artifacts

Local builds can also consume a prebuilt package artifact instead of compiling
the package implementation modules again. Build the package once:

```bash
seen pkg prebuild ./path/to/package ./dist/mathx-0.1.0.seenpkg
```

The artifact directory contains:

```text
mathx-0.1.0.seenpkg/
├── Seen.pkg.toml
├── interface.index.tsv
├── objects.tsv
├── objects/
│   └── module_0.o
└── src/
    └── ...
```

Downstream projects reference it from `Seen.toml`:

```toml
[dependencies]
mathx = { artifact = "../dist/mathx-0.1.0.seenpkg" }
```

The compiler loads declarations from `interface.index.tsv` or the artifact
interface sources, links the objects from `objects.tsv`, and skips code
generation for modules provided by that artifact. `seen pkg prebuild` emits PIC
objects through the same `--object-manifest` path used by external link
workflows, so the artifact can be linked into executables or shared-library
builds.

`interface.index.tsv` is a declaration index. It records the package version,
module paths, imports, and public/package-visible declarations so downstream
projects can resolve package-root imports without compiling implementation
modules.

For artifact dependencies, declaration discovery and code generation are
separate on purpose. During the declaration pass, the compiler queues the
artifact's interface modules so local code can resolve package functions,
methods, fields, and aggregate return types. During object emission, those same
artifact modules are treated as already provided and are not compiled again; the
objects listed in `objects.tsv` are linked instead. This split is important for
helpers that return `String`, classes, arrays, or other aggregate values,
because the consumer must see the real signature even though the implementation
came from the artifact.

An outer prebuild retains transitive dependency objects and copies their
validated interface modules verbatim under `src/__prebuilt/<alias>/...`, with
those modules included in its declaration index and digest. Existing interface
paths and symlink redirection are rejected rather than overwritten. The source
column in `objects.tsv` is a canonical relative provenance label, not an
interface-source fallback: it is never rebased against the caller's working
directory and need not identify a copied interface file.

## Hosted Registry Environments

Development is deployed at `https://seen.dev.yousef.codes/packages`, serving
public signed TUF metadata and catalog reads. Its official root is embedded in
the package client. Production later promotes the same host-neutral contract to
`https://seen.yousef.codes/packages` by changing environment configuration,
delegated signing identities, and routing—not by rewriting package or schema
identities. Production is not deployed and has no embedded root.

Controlled internal publishing is active in development. Submissions complete
as quarantined and unavailable; immutable-source verification and a successful
first isolated scan begin the exact 72-hour public delay. Activation requires a
fresh source proof, a second successful scan, and exact-digest promotion. Hosted
account operations and private-package access remain inactive; authenticated
report, appeal, yank, and emergency-security endpoints are available on the
service, but the matching CLI commands are still inactive.

## Current Limits

- The development registry and embedded official root are active; production
  remains absent and fails closed without an embedded root.
- Submitted releases remain quarantined or delayed, unavailable, and invisible
  to catalog, resolution, and downloads until every review gate passes.
- Hosted login/account flows and private packages remain inactive; publishing
  and enforcement mutations require controlled role-specific credentials.
- Hosted URLs must use canonical HTTPS origins; plain HTTP, origin changes, and
  unsigned fallback metadata are rejected.
- Prebuilt package artifacts are local path dependencies; registry publication
  is source-only.
- Artifact interface modules are declaration-only from the consumer's point of
  view; implementation objects come from `objects.tsv`.

## Release Artifact Builds

Release package scripts are designed to use an already-built compiler binary and
should be run under an explicit memory guard during release verification.

- `scripts/build_release.sh` stages the Linux tarball and, on hosts with the
  required tools, builds DEB, RPM, and AppImage artifacts.
- Release staging builds and installs the matching `seen-pkg` binary beside
  `seen`; its hash participates in package-artifact cache identities. Linux
  archives/packages and Windows ZIP/MSI/NSIS installers require the helper
  instead of producing a partial compiler-only installation.
- Linux release staging reuses hashed stdlib/runtime/language/docs/toolchain
  payloads from `target/seen-build/package-payloads/` when the payload hash
  matches, then builds independent package formats with bounded
  `SEEN_PACKAGE_JOBS`.
- Linux release artifacts are also cached under
  `target/seen-build/package-artifacts/linux/` by version, compiler hash,
  payload hash, package scripts, package-tool availability, CPU baseline, and
  verification mode. A manifest-verified cache hit restores the tarball and
  optional package outputs without rebuilding them.
- `scripts/build_windows_installer.sh <version> --force-compile --zip-only`
  rebuilds `target-windows/seen.exe` from Linux cross-compilation tools, writes
  its reuse manifest, and stages the Windows ZIP.
- `scripts/build_windows_installer.sh <version> --skip-compile --nsis` builds
  the Windows ZIP and the NSIS setup executable from an existing, manifest-valid
  `target-windows/seen.exe`.
- Windows `target-windows/seen.exe` reuse is manifest-gated. The companion
  `target-windows/seen.exe.manifest.env` must match the package version, binary
  hash, payload hash, and toolchain hash before ZIP/installer staging proceeds.
- Windows cross-builds use compiler-owned `--emit-module-ir-dir` output plus
  `target-windows/ir-cache/`, `target-windows/object-cache/`, and
  `target-windows/runtime-cache/` instead of clearing `.seen_cache` or the
  compiler-owned `<SEEN_ARTIFACT_ROOT>/seen_ir_cache/`. Windows ZIP outputs are cached under
  `target-windows/package-artifacts/` with the same manifest-gated reuse model.
- `installer/linux/build-appimage.sh` prefers an installed `appimagetool`, can
  use `SEEN_APPIMAGE_RUNTIME_FILE` for offline builds, defaults to `xz`
  compression for broad runtime compatibility, and validates with
  extract-and-run when FUSE is not available.
- `installer/linux/build-rpm.sh` keeps RPM temporary and database files inside
  the build tree so package creation does not depend on writable system RPM
  state.
- `installer/linux/build-deb.sh` writes package control metadata after staging
  files so `Installed-Size` reflects the actual payload.

`scripts/build_and_upload_release.sh` refuses to upload artifacts unless a
recent full verification stamp exists under `target/seen-build/`, written by
`scripts/safe_rebuild.sh --tier full`. The stamp binds the exact clean Git tree,
compiler binary, and package-client binary; changing or committing release
inputs after the rebuild invalidates it. The upload script keeps reusable
artifacts for other versions in `dist/`, but removes every output for the
requested version before rebuilding so a failed optional builder cannot upload
stale bytes. Cross-host macOS archives must be supplied from a separate
directory through `SEEN_RELEASE_MACOS_INPUT_DIR`; implicit macOS files already
in `dist/` are discarded. Set `SEEN_RELEASE_CLEAN_DIST=1` for an explicit clean
release staging directory.

Release publication is create-only. Before building, the uploader requires an
existing annotated local tag, the identical annotated tag object on `origin`,
and both the peeled tag and current `origin/main` to equal the release commit.
The checked `origin`, workflow repository, and release mutation target must all
identify `codeyousef/SeenLang`.
The tag-triggered workflow is the only tag publisher; the uploader never
creates or pushes tags. An existing GitHub release, an existing asset set, an
ambiguous absence check, or a concurrent create causes the upload to fail
closed. Release creation also requires the already-published tag at mutation
time; ordinary release runs never create tags or overwrite existing assets.

For three-platform releases, use
[the staged release procedure](releasing-three-platforms.md). The release
workflow is dispatched once on the certified annotated tag after macOS arm64
and Windows x64 inputs have been staged in an unpublished draft. It refuses
missing, stale, or wrong-commit platform inputs. The draft is published only
after Linux packaging/signing and a byte-for-byte re-download of the complete
asset set. The combined `SHA256SUMS` is signed and covers all three platforms;
the four Linux components retain their individual signed manifest. The old
single-platform uploader mode remains for fixture compatibility, not the
production release workflow.

Keyless signatures use the exact anchored and regex-escaped certificate
identity for `.github/workflows/release.yml` at the version tag being released,
plus the GitHub Actions OIDC issuer. Broad identity overrides are rejected by
both signing and verification.

The public upload entrypoint also fails closed unless its complete build,
verification, signing, and upload process tree is inside a read-back-verified
aggregate memory/task cgroup with swap disabled. Direct invocation re-enters
through `scripts/run_release_upload.sh`; compiler, optimizer, and optional
package workers remain serial, and `SEEN_NO_FORK=1` forces internal package
prebuild compilation onto the no-fork path. Linux archives carry the validated
canonical `compatibility-manifest.json` beside `bin/seen`, which is the only
installed location the compiler accepts before launching its version-coupled
package client. Packaged `check`, `compile`, and `pkg prebuild` smoke failures
retain their project-local diagnostic logs and fail the release before signing.

## Related

- [Project Configuration](project-config.md)
- [CLI Reference](cli-reference.md)
