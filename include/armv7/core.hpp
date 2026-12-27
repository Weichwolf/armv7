// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "armv7/memory.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace armv7 {

struct Registers {
  // R13 is the active stack pointer. R15 is the even next instruction
  // address. The T bit and split IT fields live in xPSR.
  std::array<std::uint32_t, 16> r{};
  std::uint32_t xpsr = 0x01000000;
  std::uint32_t other_sp = 0, control = 0, primask = 0, basepri = 0, faultmask = 0;
  std::array<std::uint32_t, 32> s{}; // FPv4-SP-D16 register bits, Dn = S(2n+1):S(2n)
  std::uint32_t fpscr = 0;
  bool operator==(const Registers &) const = default;
};

struct Progress {
  std::uint64_t instructions = 0, base_cycles = 0;
  bool operator==(const Progress &) const = default;
};

enum class ExecutionState : std::uint8_t { ready, stopped, yielded, transfer, fault };

struct Fault {
  enum class Kind : std::uint8_t {
    none,
    unprepared,
    changed_code,
    memory,
    unsupported,
    usage,
    breakpoint
  };
  Kind kind = Kind::none;
  std::uint32_t address = 0;
  std::uint32_t guest_pc = 0;
  bool writing = false;
  std::string identity, reason;
  std::uint64_t variant = 0;
  bool operator==(const Fault &) const = default;
};

struct CodeTransition {
  std::uint32_t source_variant = 0, destination_variant = 0, address = 0;
  bool operator==(const CodeTransition &) const = default;
};

struct State {
  Registers registers;
  Progress progress;
  ExecutionState execution = ExecutionState::ready;
  Fault fault;
  bool transition_pending = false;
  CodeTransition transition;
  std::uint32_t exclusive_address = 0, exclusive_width = 0;
  bool event = false;
  // Thread priority is 256, HardFault is -1 and NMI is -2.
  int priority = 256;
  bool operator==(const State &) const = default;
};

struct RunResult {
  ExecutionState execution = ExecutionState::ready;
  Progress progress; // Completed work in this call; State holds cumulative work.
  Fault fault;
};

struct CodeSpan {
  std::uint32_t address;
  std::span<const std::byte> bytes;
};

struct CodeVariant {
  std::uint32_t id;
  std::span<const CodeSpan> spans;
  std::span<const std::uint32_t> entries;
};

struct RegionLayout {
  std::uint32_t address;
  std::uint64_t size;
  bool readable = true, writable = false, executable = false;
  // Device windows route through Io in both memory modes.
  bool device = false;
};

struct VariantLayout {
  std::uint32_t variant = 0;
  std::span<const RegionLayout> regions;
};

struct CodeImage {
  std::string_view identity;
  std::span<const CodeVariant> variants;
  std::span<const VariantLayout> layouts;
  std::span<const CodeTransition> transitions;
  std::span<const std::uint32_t> interrupt_vectors;
};

struct InterruptRequest {
  std::uint32_t number = 16;
  int priority = 128;
  std::uint32_t vector_base = 0;
};

struct CallbackBinding {
  enum class Role : std::uint8_t { read, write };
  Role role;
  std::string symbol;
};

struct CompileOptions {
  enum class MemoryMode : std::uint8_t { exact, direct };
  MemoryMode memory_mode = MemoryMode::exact;
  std::vector<CallbackBinding> callbacks;
  bool trap_unaligned = false, trap_divide_by_zero = false;
};

struct PreparationReport {
  std::string identity;
  double seconds = 0;
  std::uint64_t native_bytes = 0;
};

// Opaque immutable values own their data. No consumer storage or Core pointer is
// retained by preparation. No native entry ABI is exposed here.
class SemanticImage {
public:
  [[nodiscard]] std::span<const std::byte> bitcode() const;
  [[nodiscard]] std::span<const std::byte> artifact() const;
  [[nodiscard]] std::span<const std::string> exports() const;
  [[nodiscard]] std::string_view identity() const;

private:
  struct Impl;
  std::shared_ptr<const Impl> impl_;
  explicit SemanticImage(std::shared_ptr<const Impl> impl);
  friend class Core;
};

struct NativeSymbols {
  struct Symbol {
    std::string name;
    std::uintptr_t address = 0;
  };

  struct TextRange {
    std::uintptr_t address = 0;
    std::uint64_t size = 0;
  };

  struct Site {
    std::uintptr_t address = 0;
    std::uint64_t size = 0, variant = 0;
    std::uint32_t guest_pc = 0;
  };

  struct FaultMap {
    std::span<const TextRange> text_ranges;
    std::span<const Site> sites;
  };

  std::span<const Symbol> symbols;
  // Keeps consumer-owned code alive for the lifetime of every installed image.
  std::shared_ptr<const void> lifetime;
  PreparationReport report;
  FaultMap fault_map{};
};

// Consumer-owned native preparation. The bitcode and name passed to emit are
// valid only for that call. Finish supplies the complete native binding after
// all units were emitted, with storage valid until compile returns.
struct NativeBuilder {
  void *owner = nullptr;
  void (*emit)(void *owner, std::string_view name, std::span<const std::byte> bitcode) = nullptr;
  NativeSymbols (*finish)(void *owner, std::span<const std::string> exports) = nullptr;
  // A true result supplies an already validated unit under the given export
  // name. The consumer also keys its objects by the native target and pipeline.
  bool (*reuse)(void *owner, std::string_view name) = nullptr;
};

class NativeImage {
public:
  [[nodiscard]] const PreparationReport &report() const;

private:
  struct Impl;
  std::shared_ptr<const Impl> impl_;
  explicit NativeImage(std::shared_ptr<const Impl> impl);
  friend class Core;
};

class Snapshot {
private:
  struct Impl;
  std::shared_ptr<const Impl> impl_;
  explicit Snapshot(std::shared_ptr<const Impl> impl);
  friend class Core;
};

// One owner thread; mutators run while stopped, except request_yield from a
// synchronous callback. Preparation is static and independent of any instance.
class Core {
public:
  explicit Core(Memory memory = {}, Io io = {});
  ~Core();
  Core(const Core &) = delete;
  Core &operator=(const Core &) = delete;
  Core(Core &&) = delete;
  Core &operator=(Core &&) = delete;

  [[nodiscard]] static std::string_view compiler_identity() noexcept;
  // Called by the consumer's synchronous signal handler. Returns false outside
  // eligible native accesses; a claimed fatal fault escapes the active entry.
  // The interrupted thread's signal mask must be in effect before this call.
  // After a claimed fault only diagnostics are defined; discard this instance.
  [[nodiscard]] static bool
  host_fault(std::uintptr_t address, bool writing, std::uintptr_t native_pc) noexcept;
  [[nodiscard]] static SemanticImage lower(const CodeImage &image,
                                           const CompileOptions &options = {});
  [[nodiscard]] static SemanticImage
  load(const CodeImage &image, const CompileOptions &options, std::span<const std::byte> artifact);
  [[nodiscard]] static NativeImage bind(const SemanticImage &image, const NativeSymbols &symbols);
  [[nodiscard]] static NativeImage compile(const CodeImage &image,
                                           const CompileOptions &options = {});
  [[nodiscard]] static NativeImage
  compile(const CodeImage &image, const CompileOptions &options, const NativeBuilder &builder);
  [[nodiscard]] PreparationReport install(const NativeImage &image, std::uint32_t variant);

  [[nodiscard]] Registers registers() const;
  void set_registers(const Registers &registers);
  [[nodiscard]] State state() const;
  [[nodiscard]] Snapshot save() const;
  void restore(const Snapshot &snapshot);
  void set_memory(Memory memory);
  [[nodiscard]] RunResult run(std::uint64_t instruction_budget);
  [[nodiscard]] RunResult run_until(std::uint64_t base_cycle_deadline);
  void request_yield();
  [[nodiscard]] bool interrupt_ready(InterruptRequest request) const;
  void interrupt(InterruptRequest request);
  void reset(std::uint32_t vector = 0);
  void resume_from_stop();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace armv7
