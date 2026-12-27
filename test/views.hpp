// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "program.hpp"

#include <cstdio>
#include <sys/mman.h>
#include <unistd.h>

namespace fixture {
// Sparse, real aliases at the two ends of the bus. Only the borrowed data
// area and a small program mapping have access permissions.
class Reservation {
  static constexpr std::size_t space = std::size_t{1} << 32;
  const std::size_t page_ = std::size_t(sysconf(_SC_PAGESIZE));
  std::byte *base_;

public:
  explicit Reservation(std::span<const std::byte> code, std::uint32_t start = Machine::origin) {
    base_ = static_cast<std::byte *>(
        mmap(nullptr, space + page_, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0));
    check(base_ != MAP_FAILED, "reserve full bus");
    check(page_ <= Machine::base && code.size() <= Machine::base - start,
          "reservation page geometry");
    auto *file = std::tmpfile();
    check(file && ftruncate(fileno(file), Machine::base) == 0, "create shared program storage");
    check(mmap(base_,
               Machine::base,
               PROT_READ | PROT_WRITE,
               MAP_SHARED | MAP_FIXED,
               fileno(file),
               0) == base_,
          "map code");
    check(mmap(base_ + space, page_, PROT_READ, MAP_SHARED | MAP_FIXED, fileno(file), 0) ==
              base_ + space,
          "mirror first page");
    std::fclose(file);
    std::memcpy(base_ + start, code.data(), code.size());
    check(mprotect(base_, Machine::base, PROT_READ) == 0, "protect code");
    check(mprotect(base_ + Machine::base, ram().size(), PROT_READ | PROT_WRITE) == 0, "enable RAM");
  }

  ~Reservation() { munmap(base_, space + page_); }

  Reservation(const Reservation &) = delete;
  Reservation &operator=(const Reservation &) = delete;

  [[nodiscard]] std::span<std::byte> ram() const { return {base_ + Machine::base, 0x240000}; }

  [[nodiscard]] std::span<std::byte> rom() const { return {base_, Machine::base}; }

  [[nodiscard]] armv7::Memory::Views views() const {
    armv7::Memory::View v{{base_, space}, {base_ + space, page_}};
    return {v, v};
  }
};
}
