# Common benchmarks

All six workloads run through the installed interface. The sources are small
Thumb-2 programs assembled by LLVM 19. [Definitions and complete Q1.15
hashes](../../doc/core-contract.md#8-common-benchmarks) are shared across cores.
[Host results and controls](../../doc/benchmarks.md) give the measurements
for this implementation.

~~~sh
build/release/armv7_bench all exact
build/release/armv7_bench all direct
build/release/armv7_bench K6 direct
~~~

Select all or K1 through K6. Whole programs end with a retired WFI. Direct
is the benchmark default. Exact is the library default. The two modes use
the same text, input, output checks and progress totals.

| Work | Program and independent comparison |
| --- | --- |
| K1 | [64-tap FIR](fir.s), 256 × 1,024 samples with continuous history, MLA, convergent Q1.15 rounding and SSAT. Compare all 262,144 samples and the shared hash. |
| K2 | [Four transposed DFII stages](biquad.s). Quantize each output and both delays. Compare all samples, eight state words and both hashes. |
| K3 | [256-point complex FFT](fft.s), 512 transforms. RBIT builds the permutation, SMUSD and SMUADX form the packed complex products. The host computes the reference with scalar arithmetic. Compare the complete final transform. |
| K4 | [Table dispatch](control.s), 1,048,576 transitions through eight indirect Thumb calls, nested BL and saved LR. Check state, accumulator, last handler, stack, table and remaining RAM. |
| K5 | [Block copy and checksum](copy.s), 512 passes over 4,096 32-bit words, post-indexed transfers and a wrapping sum. Check copied words, counters and checksum. |
| K6 | K1 with an absolute deadline every 256 base cycles and an interrupt every 4,096. Check output, all 37,936 deliveries, priority and the final 32-byte hardware frame calculated from the deadline, input and taps. |

The [driver](main.cpp) checks the full RAM image and fixed instruction and
cycle totals after each run. The C++ [reference](reference.cpp) is compiled
with Clang -O3. Both paths run once to warm up and three more times to
measure. The driver takes the median by elapsed time separately for each
path. The host instruction and cycle samples refer to that median guest run.
The native/Clang column divides guest wall time by the reference time. Setup,
installation, restoration and correctness checks are outside those timings.
K6 includes the owner scheduler and interrupt work.

macOS uses proc_pid_rusage counters for the process. Linux uses a grouped
perf_event_open measurement with kernel and hypervisor time excluded and
multiplexing accounted for. Report unavailable counters separately. Use an
idle host and repeat before interpreting a timing difference. A short
workload can move between performance and efficiency cores.

## Scattered calls

The additional [calls program](calls.s) has its own selector. It leaves the
definitions of K1 through K6 and the selection by "all" unchanged.

~~~sh
build/release/armv7_bench calls exact
build/release/armv7_bench calls direct
~~~

Run 1,048,576 iterations with four out-of-line checks, including a nested
call, an early exit and transfers of five stack words. Nonexecuted padding
separates the functions. A scalar host recurrence independently calculates
the final count and checksum. Check the written word, remaining iterations,
stack pointer, instruction and cycle totals. For the first nine iterations
of a shorter run, replay **every** intermediate instruction and cycle grant
from the same snapshot. Compare to single steps, including the stack, data
word and all registers. The core suite also exercises a yield and a bus
fault inside a distant callee.

## CoreMark

The optional port compiles an unmodified external
[EEMBC CoreMark 1.0](https://github.com/eembc/coremark) checkout. Keep the
checkout out of Git. The port implements I/O, runtime seed acquisition,
a millisecond timer and startup. It also needs ld.lld on PATH. These commands
assume the normal Release configuration is in place.

~~~sh
git clone https://github.com/eembc/coremark.git build/local/coremark
git -C build/local/coremark checkout 96a71e474305e2ba177bcc5427a46f5429582bc8
cmake --preset release -DARMV7_COREMARK_ROOT="$PWD/build/local/coremark"
cmake --build --preset release --target armv7_coremark
build/release/armv7_coremark 200000
~~~

The [guest build](coremark/build.sh) separates read-only data from function
extents. [The runner](coremark/run.cpp) lends complete views, initializes RAM
for each run and exposes time and seeds through the bus. Report results only
when both seed sets validate, the data size is 2,000 bytes and both timed
runs last at least ten seconds. Use more iterations if necessary. The timer
comes from the host monotonic clock. The upstream integer-seconds port
truncates elapsed milliseconds for its printed score. Retain the actual tick
counts as well. The run rules and acceptable-use terms accompany the upstream
checkout. No third-party benchmark source is shipped here.
