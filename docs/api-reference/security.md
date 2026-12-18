# Security

Package: `seen/enclave` (`packages/seen_enclave`; import `seen_enclave.enclave`).
It requests the `ffi` and `unsafe` capabilities; the compiler links the TEE
runtime when a program declares the `__seen_tee_*` entry points or uses
`@enclave`, `@seal(...)` or `@attestation(...)`.

Security modules expose enclave/TEE-oriented data structures and attestation
helpers.

Notable types include `TEEType`, `TEEStatus`, `AttestationType`,
`SealPolicy`, `EnclaveHandle`, `AttestationReport`, `SealedData`, and `TEE`.

Convenience helpers include `getTEEType`, `isTEEAvailable`,
`isTEEHardwareBacked`, `sealData`, `unsealData`, `getLocalAttestation`, and
`getRemoteAttestation`.
