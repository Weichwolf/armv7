// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "armv7/core.hpp"
#include "check.hpp"

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fixture {
inline std::vector<std::byte> program(const std::string &name) {
  auto path = FIXTURE_PATH + name + ".bin";
  std::vector<std::byte> code(std::filesystem::file_size(path));
  std::ifstream input(path, std::ios::binary);
  input.read(reinterpret_cast<char *>(code.data()), std::streamsize(code.size()));
  check(input.good(), "guest program read");
  return code;
}

struct Machine {
  static constexpr std::uint32_t origin = 0x1000, base = 0x4000;
  std::vector<std::byte> code, ram;
  std::array<armv7::Memory::Region, 2> regions;
  std::array<armv7::RegionLayout, 2> layout;
  armv7::CodeSpan span;
  std::vector<std::uint32_t> entries;
  armv7::CodeVariant variant;
  armv7::VariantLayout fixed;
  armv7::CodeImage image;
  armv7::Core cpu;

  explicit Machine(const std::string &name,
                   armv7::Io io = {},
                   std::vector<std::uint32_t> starts = {origin})
      : code(program(name)),
        ram(0x10000),
        regions{{{origin, code, true, false, true}, {base, ram}}},
        layout{{{origin, code.size(), true, false, true}, {base, ram.size(), true, true}}},
        span{origin, code},
        entries(std::move(starts)),
        variant{7, {&span, 1}, entries},
        fixed{7, layout},
        image{"authored", {&variant, 1}, {&fixed, 1}, {}, {}},
        cpu({regions}, io) {}

  void install(const armv7::CompileOptions &options = {}) {
    auto native = armv7::Core::compile(image, options);
    (void)cpu.install(native, 7);
  }

  void start(armv7::Registers registers = {}) {
    registers.r[15] = origin;
    registers.r[13] = base + std::uint32_t(ram.size());
    cpu.set_registers(registers);
  }

  std::uint32_t read(unsigned offset) const {
    std::uint32_t data = 0;
    std::memcpy(&data, ram.data() + offset, 4);
    return data;
  }
};
} // namespace fixture
