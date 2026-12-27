// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

namespace armv7 {

// One byte-addressed, little-endian bus. The owner lends storage until
// set_memory or destruction. Change executable bytes only between bindings.
struct Memory {
  struct Region {
    std::uint32_t address;
    std::span<std::byte> bytes;
    bool readable = true, writable = true, executable = false;
  };

  struct View {
    std::span<std::byte> data, mirrored_tail;
  };

  struct Views {
    View read, write;
  };

  std::span<const Region> regions{};
  Views views{};
  std::uint64_t generation = 0;

  // 4 GiB reservations plus one page mirroring address zero. The owner
  // protects holes and read-only pages and supplies coherent aliases.
  [[nodiscard]] static Memory complete(std::span<const Region> regions, Views views);
};

// Values have guest integer significance. Width is in bytes. False refuses
// the access. Callbacks execute synchronously, may request a yield and must
// neither throw nor re-enter the processor.
struct Io {
  void *owner = nullptr;
  bool (*read)(void *, std::uint32_t, unsigned, std::uint32_t &) noexcept = nullptr;
  bool (*write)(void *, std::uint32_t, unsigned, std::uint32_t) noexcept = nullptr;
};
} // namespace armv7
