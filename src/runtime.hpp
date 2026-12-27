// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "armv7/core.hpp"

#include <type_traits>

namespace armv7::detail {
struct Image;

enum class Signal : std::uint8_t {
  dispatch,
  exchange,
  bound,
  yielded,
  stopped,
  wait_event,
  send_event,
  svc,
  memory,
  changed,
  invalid,
  usage,
  breakpoint
};

enum class Transfer : std::uint32_t {};
enum class FpAction : std::uint8_t { read, write, flags };
enum class Conversion : std::uint16_t {
  from_half,
  to_half,
  integer,
  sign = 4,
  truncate = 8,
  narrow = 16,
  fractional_bit = 256
};

class Floating;

struct Runtime {
  Registers regs;
  Progress progress, limit;
  std::byte *read = nullptr, *write = nullptr;
  std::byte **regions = nullptr;
  void *owner = nullptr;
  Floating *environment = nullptr;
  std::uint32_t exclusive_address = 0, exclusive_width = 0;
  Signal signal = Signal::dispatch;
  std::uint32_t address = 0, yielding = 0;
  bool writing = false;
  using Read = decltype(Io::read);
  using Write = decltype(Io::write);
  // Cold access callback. Bits 32..33 report yield or access refusal.
  using Access =
      std::uint64_t (*)(Runtime *, std::uint32_t, Transfer, std::uint32_t, Read, Write) noexcept;
  Access access = nullptr;
  using FpConvert = std::uint32_t (*)(Runtime *, std::uint32_t, Conversion) noexcept;
  FpConvert convert = nullptr;
  using FpStatus = std::uint32_t (*)(Runtime *, std::uint32_t, FpAction) noexcept;
  FpStatus fp_status = nullptr;
};

static_assert(std::is_standard_layout_v<Runtime>);
using Entry = void (*)(Runtime *);

using TextRange = NativeSymbols::TextRange;
using FaultSite = NativeSymbols::Site;

struct Native {
  std::shared_ptr<const Image> image;
  std::vector<Entry> entries;
  std::vector<CodeTransition> transitions;
  std::vector<FaultSite> fault_sites;
  std::vector<TextRange> text_ranges;
  PreparationReport report;
  std::shared_ptr<const void> lifetime;

  [[nodiscard]] std::span<const CodeTransition> transitions_at(std::uint32_t variant,
                                                               std::uint32_t address) const;
};

[[nodiscard]] Native native_bind(std::shared_ptr<const Image> image, const NativeSymbols &symbols);
[[nodiscard]] Native native_compile(std::shared_ptr<const Image> image);
} // namespace armv7::detail
