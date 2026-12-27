# Architecture and coverage

The reference is the [Armv7-M Architecture Reference Manual, DDI
0403E.e](https://documentation-service.arm.com/static/606dc36485368c4c2b1bf62f?lang=en).
The [manifest](reference-manifest.json) records the edition and digest.
The implementation targets little-endian ARMv7E-M with single-precision FP.
The memory and interrupt interfaces follow the [family contract](core-contract.md).

## Data flow

1. Preparation checks the image, memory declarations and transitions, then
   copies the declarations before returning any owning handle. The key covers
   the code bytes, inputs, options, LLVM version, target and source identity.
2. The [decoder](../src/jit/decode.cpp) consumes Thumb halfwords in increasing
   address order. It records IT state at every instruction. It distinguishes
   a discarded arithmetic result from an actual PC write. Gaps terminate
   fall-through units and cannot split an IT block. Misaligned entries, a
   split wide instruction and an entry into an IT block are errors.
3. The [lowering](../src/jit/lower.cpp) forms basic blocks, natural loops and
   independently compilable units, normally splitting near calls and gaps
   after 128 instructions, other heads after 256, or after 384 instructions
   outside IT. A short backwards branch can defer either of the first
   two boundaries through the end of its loop. These are compilation
   boundaries. No run length enters the image. Each touched architectural register has a local slot promoted to
   SSA. Direct edges share values. A local indirect-target switch handles
   returns and table branches. Cross-unit edges dispatch through the owner's
   prepared address map.
4. A block takes its ordinary path if both bounds admit its full worst-case
   cost. A separate cold function in the same module implements partial
   blocks and instruction continuations. Both lower the same operations.
   A conditional instruction that fails its condition consumes one slot.
   An I/O yield retires the complete issuing instruction, including a PC
   exchange, before returning to the owner.
5. A [counted-loop grant](../src/jit/loops.cpp) proves the induction step,
   integral trip count, absence of flag readers, bounds and all accessed
   RAM intervals before admitting several turns. The final decrement still
   produces the visible flags. A shorter remaining budget uses the ordinary
   block or partial path. A short statically known leaf with intact LR can
   share the caller's grant. The [measurements](benchmarks.md) cover these
   changes and the original paths.
6. [Short service calls](../src/jit/calls.cpp) can share a unit with their
   caller even if the code is scattered. For a backwards branch covering
   up to 256 bytes, follow direct calls in the loop and one additional call
   level. Keep one forward path to a return, with at most 32 block visits
   and 48 instructions per search and 192 additional instructions per unit.
   These limits bound preparation. They make no claim about run-time branch
   direction. Other paths still dispatch to the original target. Copies
   use the same instruction lowering, IT state, transition checks, return
   target validation, partial blocks and bus protocol. The installation
   table retains a single canonical owner of each PC.
7. [Multiple transfers](../src/jit/memory.cpp) can check a complete aligned
   RAM interval before touching the first word. A failed range check takes
   the ordinary per-word instruction path. A yield completes the instruction.
   A fault on the second word retains the completed first access and prevents
   final writeback. Tests cover a split between RAM and I/O in each direction.
8. The native backend materializes every export before installation. The
   standard builder uses LLVM ORC. Consumer builders receive self-contained
   modules. The owner binds spans, verifies executable bytes and resolves
   valid halfword addresses into a sparse page table. One linked image can
   serve multiple isolated owners.

## Operation groups

| Group | Implemented behavior | Example evidence |
| --- | --- | --- |
| Thumb-1 and Thumb-2 integer | Immediate expansion, ADD/ADC/SUB/SBC/RSB, tests, comparisons, bitwise operations, MOVW/T, shifts with low-byte register amounts, RRX, rotate, bitfield insertion and extraction, CLZ, extend, byte reverse, RBIT | alu.s, shifts.s, numeric.cpp |
| Control | PC reads and alignment, conditional branches, CBZ/CBNZ, IT masks, B/BL/BX/BLX, table branches and load-to-PC exchange | tables.s, signs.s, vector.s, control.s |
| Memory | Literal, immediate, indexed and shifted offsets, pre/post indexing, byte, halfword, word, signed loads, pairs, multiple transfer, PUSH/POP, LDREX/STREX B/H/word and CLREX | memory.s, bus.s, load_pc.s |
| DSP | Saturation, sticky Q, GE and SEL, signed and unsigned parallel arithmetic including halving and exchange, packing, multiply, long and dual products, high-word and rounding forms, absolute differences and integer divide | dsp.s, fft.s, differential.py |
| System | MRS/MSR, MSP/PSP, CONTROL, APSR subsets, IPSR, PRIMASK, FAULTMASK, BASEPRI/MAX, CPS, SVC, exceptions, event latch, sleeps, YIELD, barriers, prefetch and hints | vector.s, system.s, events.s |
| FPv4-SP-D16 | S0–S31 and alias pairs D0–D15, arithmetic, non-fused and fused multiply/accumulate, sign operations, compare, sqrt, integer, fixed-point and IEEE or alternate half conversions, memory transfers, FPSCR | fpu.s, signs.s, fp_bus.s, differential.py |

Integer shifts and saturation avoid out-of-range LLVM operations. Signed
divide widens INT_MIN before dividing by -1. Floating calculations use
constrained operations and dynamic rounding. Product negation in non-fused
multiply-add is observable for NaN signs, so it uses an LLVM arithmetic fence.
Conversion helpers explicitly handle saturating integer conversion and half
format selection. Guest floating state is active only during execution.
Synchronous I/O sees the caller's environment.

## Base cycles

These nominal costs specify a reproducible scheduler interface. They exclude
flash wait states, cache timing, speculative fetch and bus contention.

| Instruction or event | Base cycles |
| --- | ---: |
| Ordinary integer, ALU PC write, hint, barrier, simple FP, skipped predicate | 1 |
| Ordinary load/store, exclusive transfer, MRS/MSR, integer divide | 2 |
| Taken branch, table branch, pair transfer, FP multiply-accumulate | 3 |
| Untaken conditional branch | 1 |
| Single load to PC | 4 |
| Multiple register transfer | 1 + word count + 2 when loading PC |
| FP load/store | 1 + word count |
| FP divide and square root | 14 |
| Exception entry, return | 12, 10 |
| Extended FP frame entry, return | 30, 28 |

The integer divider uses a fixed nominal cost. No data-dependent hardware
latency is inferred. Interrupt entry clears the exclusive reservation.
Exception return restores the stacked xPSR including IT state, stack
alignment and, for extended frames, S0–S15 and FPSCR.

## Independent checks

The standard suite assembles its own sources with llvm-mc. Some tests compare
long grants and run(1) from identical snapshots. Numeric cases also check
explicit, independently calculated results. For more coverage install
Unicorn 2.1.4 in a separate Python environment and run the following commands
with the LLVM tools on PATH.

~~~sh
cmake --build --preset release --target armv7_differential
python3 test/isa/differential.py build/release/armv7_differential --cases 1024 --seed 88
python3 test/isa/differential.py build/release/armv7_differential --cases 1024 --seed 82
~~~

The two runs exercised 391,168 cases across 191 forms on macOS ARM64. They
agreed on all compared integer registers, xPSR, S registers and FPSCR.
They include boundary operands, infinities, signed zeros, signaling and quiet
NaNs, rounding and alternative half modes. Unicorn is primed with one FP
instruction so that its first-use reset precedes the test FPSCR write. The
comparison is an additional software oracle. It cannot qualify silicon.

## Limits and open questions

- The delivered profile has one owner, a little-endian bus and the optional
  FPU available. There is no MPU, CPACR permission model, external exclusive
  monitor, debug monitor, trace unit, cache simulation or big-endian profile.
  Unprivileged memory instructions share the owner's storage permissions.
- The consumer supplies exception sources, vector relocation and priorities.
  SVC uses priority zero. FP stacking is eager, without lazy state preservation
  or FPDSCR reset arbitration. No tail chaining or late-arrival optimization
  is modeled. BKPT, UDF, configured usage traps and refused accesses stop
  with diagnostics. Configurable fault-vector escalation, stacking failures
  with lockup and debug routing remain open. The guest cannot resume a
  fatal host protection fault.
- The coverage table identifies tested families. Exhaustive classification
  of reserved and architecturally unpredictable encodings remains open.
  There is no emulated coprocessor outside FPv4-SP-D16, no double-precision
  arithmetic, and no ARM-state execution.
- The tested host is macOS ARM64. Linux x86-64 has a counter and signal
  adapter and an MXCSR environment. Independent qualification of that host,
  especially default NaN, payload selection and subnormal exception behavior,
  remains open. macOS Intel and Linux ARM64 signal contexts have no test
  adapter here.
