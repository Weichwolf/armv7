# armv7

An independent C++23/LLVM 19 processor core for the little-endian ARMv7E-M
Cortex-M4F profile. It runs Thumb and Thumb-2, DSP instructions and FPv4-SP-D16.
The project name identifies the family. ARMv7-A/R, ARM state, NEON and a
board model are outside this profile.

A host declares executable intervals and supplies storage, I/O, time and
interrupt requests. The library prepares native code before execution. A
stopped owner can save and restore architectural state, replace mappings and
switch declared code variants. There is no run-time translator or interpreter.

[Scope](OBJECTIVE.md) · [Shared core contract](doc/core-contract.md) ·
[Embedding](doc/api.md) · [Implementation and coverage](doc/architecture.md) ·
[Benchmarks](test/bench/README.md) · [Results](doc/benchmarks.md)

## Build and test

Use CMake 3.25+, Ninja, Clang and the LLVM 19 development package with its
shared library and tools. On macOS use Homebrew's llvm@19. On Debian use
clang-19, llvm-19-dev, llvm-19-tools and lld-19. Put the LLVM 19 executables
first on PATH, for example with the first line below on Apple Silicon. On
Debian replace the first line with the path to /usr/lib/llvm-19/bin.

~~~sh
export PATH="/opt/homebrew/opt/llvm@19/bin:$PATH"
cmake --preset release -DLLVM_DIR="$(llvm-config --cmakedir)"
cmake --build --preset release
ctest --preset release
cmake --install build/release --prefix "$PWD/build/sdk"
~~~

CTest runs authored instruction programs, lifecycle checks and all six
common kernels in both memory modes. The [optional differential
test](doc/architecture.md#independent-checks) uses Python and Unicorn.
[CoreMark](test/bench/README.md#coremark) needs a separate unmodified checkout.
The library builds without either of them or any sibling project.

The installed target is **armv7::core**. Its only headers are
[core.hpp](include/armv7/core.hpp) and [memory.hpp](include/armv7/memory.hpp).
See [LICENSE](LICENSE) and [third-party notices](THIRD_PARTY.txt).
