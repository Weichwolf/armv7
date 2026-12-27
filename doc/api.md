# Embedding armv7

## Link

Configure the host with C++23, the installed SDK on CMAKE_PREFIX_PATH and
the same LLVM 19 package on LLVM_DIR.

~~~cmake
find_package(armv7 CONFIG REQUIRED)
target_link_libraries(my_machine PRIVATE armv7::core)
~~~

Adding this checkout through add_subdirectory exposes the same target.
ARMV7_BUILD_TESTING defaults to off for that case.

## Declare and install

For a single contiguous, instruction-only interval with entry at its start,
a minimal owner looks like this. The caller lends a populated executable
array and writable RAM. Both arrays must stay alive while the owner uses them.

~~~cpp
#include <armv7/core.hpp>

armv7::State execute(std::span<std::byte> text, std::span<std::byte> ram) {
  using namespace armv7;
  constexpr std::uint32_t entry = 0x1000;
  const std::array regions{
      Memory::Region{entry, text, true, false, true},
      Memory::Region{0x20000000, ram}};
  const CodeSpan span{entry, text};
  const CodeVariant variant{0, {&span, 1}, {&entry, 1}};
  const CodeImage image{"example", {&variant, 1}, {}, {}, {}};
  const auto program = Core::compile(image);
  Core cpu({regions});
  (void)cpu.install(program, 0);
  Registers start;
  start.r[13] = 0x20000000 + std::uint32_t(ram.size());
  start.r[15] = entry;
  cpu.set_registers(start);
  (void)cpu.run(1000);
  return cpu.state();
}
~~~

Code spans are even, sorted and disjoint. Separate literals, tables and
resource bytes from instructions. Entries are **even** external starting
addresses. Internal branches and continuations can reach any prepared
instruction boundary with the correct IT state. A reset vector or BX target
is a Thumb pointer and carries bit zero. R15 in Registers is the even PC.
Each reset consumes the initial SP and Thumb pointer from the supplied
vector table. R13 tracks the active stack, other_sp the inactive stack.
A nonempty interrupt_vectors list restricts the addresses of vector words.

Declare fixed, sorted RegionLayout intervals per variant to let native code
address storage directly. Installation checks the loan and code for the
chosen variant and leaves progress unchanged. Storage changes require
set_memory followed by install. A declared CodeTransition stops before its
target. Install its destination on the stopped owner and call run again.
Snapshots include the pending handoff. Bindings and memory are consumer state.

## Prepare and cache

- Core::lower produces unoptimized bitcode and exports. Core::load takes the
  same declarations, options and the bytes from SemanticImage::artifact.
  Compiler identity, input digest and artifact integrity are checked before
  the saved binding metadata can be used. Cache only trusted local code.
- For consumer-controlled optimization, link any declared callback symbols,
  optimize, compile, resolve every exported name, then call Core::bind with
  NativeSymbols. Keep executable storage alive through its shared lifetime.
  The report describes the prepared code. The core owns all entry ABI details.
- Core::compile without a builder lowers, optimizes, materializes and binds
  in one call. The NativeBuilder overload exposes independently compilable
  LLVM modules. Its emit callback may copy bitcode into a bounded worker
  queue. The name identifies the input, unit and compiler. The consumer
  also keys objects by target, CPU, features and pipeline. Return true from
  reuse only for a previously checked unit. Finish joins workers and supplies
  symbols for **all** exports in the same order-independent binding.
- Preparation takes no owner instance. One native image can be installed on
  multiple owners. There is no disk access or compilation in run.

## Memory, callbacks and faults

Exact mode uses checked region intervals. Other addresses go to the
synchronous Io endpoints. Width is in bytes, little-endian values are
right-justified. False reports a fault. A CallbackBinding names an external
IR function with the corresponding Io prototype. The owner pointer belongs
to the consumer. At an access the PC and cumulative progress identify the
issuing instruction. Other register values may still be live in native code.
Request a yield to inspect a complete instruction boundary. Avoid re-entry,
allocation and blocking in a real-time endpoint.

Direct mode uses Memory::complete. Supply coherent read and write views of
the entire 32-bit address space, with page protection for all holes, a
protected write view for ROM and the mirrored tail specified in the
[contract](core-contract.md#6-memory-and-io). Device intervals are explicit.
The embedding process must restore the interrupted signal mask before
calling Core::host_fault with the fault address, access direction and native PC.
The static adapter declines unrelated faults. Forward those to the previous
handler. A claimed fault terminates that owner. Only the diagnostic and
progress at the last completed return are usable. Custom bindings in this
mode must also supply immutable native text ranges and line mappings.
See [the signal test](../test/core/main.cpp) and [reservations](../test/views.hpp).

## Owner execution

run takes an instruction budget. run_until takes an **absolute** nominal
base-cycle deadline. The instruction reaching the deadline finishes.
RunResult reports deltas. State and Snapshot hold cumulative progress.
Handle execution states explicitly.

| Result | Owner action |
| --- | --- |
| ready | Advance the scheduler or issue the next grant. |
| yielded | Service the request and continue with another grant. |
| stopped | Deliver an eligible exception or call resume_from_stop. |
| transfer | Bind the declared target variant before continuing. |
| fault | Inspect kind, identity, variant, guest PC, address and direction. |

InterruptRequest.number is the architectural exception number, including
the 16 system slots. Smaller priority values are more urgent. Pass the
current vector base when it differs from reset. interrupt_ready tests
eligibility. interrupt performs stacking, priority changes and vector
entry on the stopped owner. The consumer selects, latches and acknowledges
peripheral sources. save and restore cover hidden exception nesting and
the local exclusive monitor. Pair them with the consumer's memory and
device checkpoints. A single thread owns all execution and state mutation.
