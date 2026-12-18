# seen/safetensors

A bounded, allocation-accounted reader for the safetensors format: strict
header parsing under explicit limits (`SafeTensorPolicy`), tensor metadata, and
memory-mapped tensor windows, plus sharded-checkpoint index files whose shard
names must be plain ASCII.

The package requests the `file` and `unsafe` capabilities.
