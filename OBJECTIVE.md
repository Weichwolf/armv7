# Objective

Provide a reusable, fast M-profile processor for independent virtual machines.
Follow the shared [core contract](doc/core-contract.md) with exactly two
installed headers, static preparation, immutable code, consumer-owned memory,
exact instruction boundaries, interrupt entry and return, and complete
processor checkpoints. Every instruction program must work through that
interface. Emit LLVM IR. Keep clocks, devices, machine-specific knowledge,
persistent caches and thread scheduling in the consumer.

The first target is little-endian ARMv7E-M with the Cortex-M4 DSP extension
and FPv4-SP-D16. Preserve integer flag dependencies, split IT state, paired
register aliases, floating-point status and the distinction between instruction
retirement and elapsed base cycles. Identify unsupported behavior and keep
coverage evidence independent of any consumer.

Measure the same K1–K6 algorithms as the cpu12, dsp56300 and armv5 cores.
Check their complete output and report preparation, code size, host cost and
warm throughput from the public API. Record the workload and host for each
claim. See [coverage and limits](doc/architecture.md) for current boundaries.
