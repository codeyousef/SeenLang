# seen/enclave

Trusted execution environment helpers: TEE detection (Intel SGX, AMD SEV),
sealing and unsealing data under a policy, and local attestation. Without TEE
hardware every operation fails unless the stub is enabled explicitly with
`SEEN_TEE_ALLOW_STUB=1`.

The compiler links the TEE runtime when a program declares the `__seen_tee_*`
entry points or uses `@enclave`, `@seal(...)` or `@attestation(...)`.
Requests `ffi` and `unsafe`.
