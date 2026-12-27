# Measurements on Apple A18 Pro

macOS 27.2.1, ARM64, 8 GB, Clang and LLVM 19.1.7, Release, 27 December
2026. See [programs, checks and commands](../test/bench/README.md). The
firmware-independent programs run on a single owner. Both memory modes
passed all complete memory and guest-progress checks. K6 delivered 37,936
interrupts in each mode.

## Warm kernels

I/GI and C/GI are process instructions and cycles per guest instruction from
proc_pid_rusage. MIPS is millions of guest instructions per second. Time/C++
divides elapsed guest time by time in the independent Clang -O3 reference.
The medians use three measured runs following a warm-up. Prep includes
lowering, optimization and native code generation. Text is linked native
code size in bytes. Installation and validation are outside execution timing.
No CPU affinity or fixed clock was requested. Scheduler placement and other
work on this host can change the short elapsed times substantially.

| Kernel | Memory | Guest instructions | Base cycles | I/GI | C/GI | MIPS | Time/C++ | Prep (s) | Text | Install (µs) |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| K1 | direct | 87,032,577 | 154,403,583 | 1.675 | 0.275 | 7,740.1 | 4.21 | 0.0488 | 2,856 | 2.58 |
| K2 | direct | 35,390,209 | 47,448,831 | 2.390 | 0.476 | 4,658.9 | 0.78 | 0.0636 | 3,740 | 3.50 |
| K3 | direct | 15,356,417 | 19,549,695 | 2.447 | 0.369 | 6,105.5 | 0.69 | 0.0928 | 4,664 | 3.83 |
| K4 | direct | 14,680,065 | 28,311,551 | 7.296 | 0.748 | 2,675.6 | 2.53 | 0.0893 | 5,360 | 3.83 |
| K5 | direct | 10,488,321 | 18,876,927 | 1.404 | 0.206 | 9,456.0 | 7.88 | 0.0254 | 1,648 | 2.00 |
| K6 | direct | 87,108,449 | 155,389,919 | 7.131 | 1.302 | 1,742.4 | 20.10 | 0.0454 | 2,856 | 2.00 |
| K1 | exact | 87,032,577 | 154,403,583 | 1.723 | 0.316 | 7,300.5 | 3.40 | 0.1308 | 4,344 | 3.00 |
| K2 | exact | 35,390,209 | 47,448,831 | 4.993 | 0.520 | 3,626.3 | 0.76 | 0.1309 | 9,548 | 2.92 |
| K3 | exact | 15,356,417 | 19,549,695 | 5.260 | 0.545 | 3,568.6 | 0.77 | 0.1166 | 8,392 | 3.12 |
| K4 | exact | 14,680,065 | 28,311,551 | 9.144 | 0.914 | 2,337.9 | 2.95 | 0.1506 | 10,852 | 3.62 |
| K5 | exact | 10,488,321 | 18,876,927 | 2.223 | 0.265 | 6,920.7 | 8.66 | 0.0354 | 2,628 | 2.17 |
| K6 | exact | 87,108,449 | 155,389,919 | 6.764 | 1.344 | 1,542.3 | 20.64 | 0.0721 | 4,344 | 2.17 |

## Optimization record

Warm host instructions per guest instruction, direct memory. The programs
and checked totals stayed fixed. Intermediate stages were local measurements.

| Lowering | K1 | K2 | K3 | K4 | K5 | K6 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Block grants | 5.591 | 2.786 | 3.191 | 9.715 | 6.001 | 14.926 |
| Also admit counted turns | 4.360 | 2.802 | 3.065 | 9.719 | 4.403 | 14.228 |
| Defer overwritten NZCV and reduce bound exits | 1.669 | 2.372 | 2.433 | 9.521 | 1.404 | 6.953 |
| Also admit short static calls | 1.669 | 2.373 | 2.433 | 7.296 | 1.407 | 6.949 |
| Final build | 1.675 | 2.390 | 2.447 | 7.296 | 1.404 | 7.131 |

LLVM 19 could not remove a packed xPSR recurrence across the multiple
exits of the counted loop, even with an unconditional flag overwrite at its
end. Proving no NZCV reader on the admitted path allows [the loop
grant](../src/jit/loops.cpp) to compute the final SUBS flags once, including
at a deadline in the middle of a loop. K1 and K5 gained the most. Indirect
LR dispatch in a shared callee also obscured the continuation of known BL
edges. [Grouping the call](../src/jit/lower.cpp) with a proven straight-line
leaf improved K4. A short budget still enters the ordinary cold continuation.
K6 remains dominated by frequent owner returns and interrupt handling.

## Scattered calls

The [additional workload](../test/bench/README.md#scattered-calls) keeps the
same guest code at each stage. All runs retire 26,345,473 instructions in
64,880,639 base cycles. The baseline uses the original compiler from
17f3ff4 with the added test driver. Timings vary with host load. Use the
instruction counts for comparison.

| Lowering | Memory | I/GI | C/GI | MIPS | Prep (s) | Text |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Original unit boundaries | exact | 53.683 | 6.722 | 373.9 | 0.404 | 29,536 |
| Short call paths | exact | 17.402 | 1.985 | 1,344.8 | 0.479 | 37,836 |
| Also check whole transfer ranges | exact | 15.269 | 1.707 | 1,857.4 | 0.344 | 34,316 |
| Original unit boundaries | direct | 47.948 | 7.224 | 345.7 | 0.347 | 23,720 |
| Short call paths | direct | 13.255 | 1.515 | 2,445.1 | 0.268 | 26,764 |

The exact path uses 71.6% fewer host instructions at a text size increase
of 16.2%. Direct mode needs no extra transfer guard in this workload.
The direct instruction count fell 72.4% with 12.8% more text. This is a
specific trade-off for loops with small, scattered functions. A final change also
keeps short loops together across a normal unit boundary. A recheck found
15.271 and 13.283 I/GI on scattered calls with identical text sizes. All
common kernels also kept the original text sizes in both modes.
The original measurements above and the sibling controls below remain paired.

| Recheck, I/GI | K1 | K2 | K3 | K4 | K5 | K6 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Direct | 1.670 | 2.371 | 2.432 | 7.307 | 1.411 | 7.159 |
| Exact | 1.733 | 4.994 | 5.268 | 9.145 | 2.205 | 6.692 |

## Sibling controls

Warm I/GI for the common programs on this host. A guest instruction can do
different amounts of work. In particular, K2 uses 35,390,209 instructions
here versus 61,080,320 in armv5. The Q1.15 FIR and biquad hashes agree.
The table measures translation cost per instruction, not relative instrument
speed. Use the separate guest counts and numerical precision when comparing
algorithm throughput.

| Core and memory | K1 | K2 | K3 | K4 | K5 | K6 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| armv7 direct | 1.675 | 2.390 | 2.447 | 7.296 | 1.404 | 7.131 |
| armv5 direct | 2.852 | 2.458 | 2.190 | 8.689 | 2.214 | 7.032 |
| armv7 exact | 1.723 | 4.993 | 5.260 | 9.144 | 2.223 | 6.764 |
| armv5 exact | 6.032 | 4.959 | 4.187 | 10.612 | 6.809 | 9.998 |
| cpu12 | 16.758 | 14.577 | 11.623 | 27.535 | 10.670 | 27.070 |
| dsp56300 direct | 10.188 | 5.720 | – | – | – | 18.053 |

The controls used exported source trees with the same macOS process
counters added to their benchmark drivers. The original checkouts were left
untouched. Only the armv5 export also needed an object-format adjustment.
Its fault map associated Mach-O line rows by overlapping text addresses
instead of ELF section indices. No guest instructions or execution paths
were changed.

- [armv5 be05714](https://github.com/Weichwolf/armv5/tree/be057149d770c58d8eb08c0d4b2db1610ecc05c6)
  ran armv5_bench all off in each mode. K3 and K6 have lower direct cost
  per guest instruction in armv5. Exact K2 and K3 also favor armv5.
- [cpu12 5f909df](https://github.com/Weichwolf/cpu12/tree/5f909df4df6e07c5948b248183ae6653af613802)
  ran cpu12-kernels with its normal memory declarations, Q1.15.
- [dsp56300 73c9925](https://github.com/Weichwolf/dsp56300/tree/73c9925f6c1f27dde01297109bc7950b57955aff)
  ran dsp56300_kernel_bench direct with regions enabled and Q1.23.
  This driver covers K1 and K2 in continuous mode and K6 with interrupts.
  It retired 18,350,594, 16,253,442 and 18,360,072 instructions respectively.
  The other three kernels are absent from this driver. The DSP observes
  a different set of memory and instruction boundaries.

## External workload

[CoreMark 1.0](../test/bench/README.md#coremark), unmodified upstream
96a71e474305e2ba177bcc5427a46f5429582bc8 with this project's bare-metal
port, ran on the same core and host. Single context, 2,000 bytes, 200,000
iterations per run. Both runs passed the upstream correctness checks.
Preparation took 21.4237 s and produced 1,335,972 bytes of native text.

~~~text
CoreMark 1.0 : 6250 / Clang 19.1.7 -O3 -mcpu=cortex-m4 -mthumb -mfloat-abi=soft -ffreestanding -fno-jump-tables -fno-unwind-tables -falign-functions=2 / STACK
~~~

| Run | Timer (ms) | Printed seconds | Iterations/s | Seed CRC | List | Matrix | State | Final | Guest instructions |
| --- | ---: | ---: | ---: | --- | --- | --- | --- | --- | ---: |
| Performance | 32,633 | 32 | 6,250 | e9f5 | e714 | 1fd7 | 8e3a | 4983 | 64,667,591,612 |
| Validation | 29,271 | 29 | 6,896 | 18f2 | e3c1 | 0747 | 8d84 | 5b5d | 64,695,113,988 |

The earlier 17f3ff4 build used 1,387,156 text bytes, prepared in 13.6314 s
and measured 41,029 and 57,898 ms for the same guest instruction totals
and checksums. Host load differed between runs.

The score uses whole seconds as printed by the integer timer port. These
figures describe a virtual CPU on the specified host. The timer measures
elapsed host time and gives no physical Cortex-M4 clock rating.
