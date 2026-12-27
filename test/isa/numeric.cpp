// SPDX-License-Identifier: GPL-3.0-only
#include "program.hpp"

#include <bit>
#include <iostream>

namespace {
using fixture::check;
using fixture::Machine;
using namespace armv7;

void dsp() {
  Machine m("dsp");
  m.install();
  Registers initial;
  constexpr auto x = 0x7fff8000U, y = 0xffff0002U;
  initial.r[0] = x;
  initial.r[1] = y;
  initial.r[2] = Machine::base;
  m.start(initial);
  check(m.cpu.run(500).execution == ExecutionState::stopped, "DSP termination");
  constexpr auto product = std::int64_t(x) * -65534;
  constexpr auto extended = std::uint64_t(product + 32768 + 65534);
  constexpr auto positive = std::uint64_t(x) * y;
  constexpr auto accumulated = positive + std::uint32_t(positive) + (positive >> 32);
  // Independent lane results for x = (32767,-32768) and y = (-1,2).
  constexpr std::array<std::uint32_t, 29> expected{0xffff0000,
                                                   0xfffe8001,
                                                   0xfffe8001,
                                                   0xffff8002,
                                                   0xffff8000,
                                                   std::uint32_t((product + 0x80000000LL) >> 32),
                                                   std::uint32_t((product >> 32) - 65536),
                                                   std::uint32_t(((-product) >> 32) - 65536),
                                                   258,
                                                   0x7efe8002,
                                                   0x7fff0002,
                                                   0x80007ffe,
                                                   0x000c0000,
                                                   0x80018001,
                                                   0xc00040ff,
                                                   0x7ffe8002,
                                                   0x00007ffe,
                                                   0x7ffe8000,
                                                   0x80007fff,
                                                   0x007fff80,
                                                   0x00ff0000,
                                                   0x80000000,
                                                   0x7fffffff,
                                                   0x80000000,
                                                   0x080c0000,
                                                   std::uint32_t(extended),
                                                   std::uint32_t(extended >> 32),
                                                   std::uint32_t(accumulated),
                                                   std::uint32_t(accumulated >> 32)};
  for (unsigned j = 0; j < expected.size(); ++j) {
    if (m.read(j * 4) != expected[j]) {
      std::cerr << "DSP result " << j << " got " << std::hex << m.read(j * 4) << " expected "
                << expected[j] << '\n';
      throw std::runtime_error("DSP result");
    }
  }
}

void shifts() {
  Machine m("shifts");
  m.install();
  for (auto word : {0U, 1U, 0x80000000U, 0x890abcdeU, 0x7fffffffU, 0xffffffffU}) {
    for (auto amount : {0U, 1U, 2U, 30U, 31U, 32U, 33U, 63U, 64U, 255U, 256U, 257U}) {
      for (auto carry : {0U, 1U}) {
        Registers r;
        const auto original = 0x10000000U | (carry << 29);
        r.xpsr |= original;
        r.r[12] = original;
        r.r[0] = word;
        r.r[1] = amount;
        m.start(r);
        check(m.cpu.run(100).execution == ExecutionState::stopped, "shift termination");
        auto actual = m.cpu.registers();
        for (unsigned kind = 0; kind < 5; ++kind) {
          auto value = word, c = carry;
          for (unsigned j = 0; j < (kind == 4 ? 1U : amount % 256); ++j) {
            const auto tail = value & 1;
            if (kind == 0) {
              c = value >> 31;
              value <<= 1;
              continue;
            }
            const auto fill = kind == 1 ? 0 : kind == 2 ? value >> 31 : kind == 3 ? tail : c;
            value = (value >> 1) | (fill << 31);
            c = tail;
          }
          const auto flags =
              (value & 0x80000000U) | (value ? 0 : 0x40000000U) | (c << 29) | 0x10000000U;
          check(actual.r[2 + 2 * kind] == value && actual.r[3 + 2 * kind] == flags,
                "register shift result and carry");
        }
      }
    }
  }
}

void memory() {
  Machine m("memory");
  m.install();
  Registers input;
  input.r[0] = Machine::base;
  input.r[1] = 0x80f112cd;
  m.start(input);
  check(m.cpu.run(100).execution == ExecutionState::stopped, "exclusive program");
  auto r = m.cpu.registers().r;
  check(r[0] == Machine::base + 16 && r[7] == 0x80f112cd && r[8] == 0xffffff80 &&
            r[9] == 0xffff80f1 && r[10] == 0xf112,
        "multiple and signed unaligned transfers");
  check(r[6] == 0xffffff80 && r[12] == 0 && r[11] == 1 && r[2] == 0xcd && r[3] == 1 &&
            r[4] == 0x12cd && r[5] == 0 && m.read(16) == 0x80f112cd,
        "exclusive monitor");
  CompileOptions options;
  options.trap_unaligned = true;
  m.install(options);
  m.start(input);
  auto fault = m.cpu.run(100);
  check(fault.fault.kind == Fault::Kind::usage && fault.progress.instructions == 0,
        "optional alignment trap");
}
}

void numeric() {
  dsp();
  shifts();
  memory();
}
