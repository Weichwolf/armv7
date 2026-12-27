// SPDX-License-Identifier: GPL-3.0-only
#include "program.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iostream>
using fixture::check;
using fixture::Machine;

namespace {
armv7::Registers run(const std::string &name, armv7::Registers input = {}) {
  Machine m(name);
  m.install();
  m.start(input);
  auto initial = m.cpu.save();
  auto result = m.cpu.run(1000);
  if (result.execution != armv7::ExecutionState::stopped) {
    std::cerr << name << " failed at " << std::hex << m.cpu.registers().r[15] << " "
              << result.fault.reason << "\n";
    throw std::runtime_error("expected WFI");
  }
  auto state = m.cpu.state();
  auto final_memory = m.ram;
  std::ranges::fill(m.ram, std::byte{0});
  m.cpu.restore(initial);
  for (std::uint64_t j = 0; j < result.progress.instructions; ++j) {
    auto step = m.cpu.run(1);
    check(step.progress.instructions == 1, "step did not retire");
  }
  check(state == m.cpu.state() && m.ram == final_memory, "single-instruction state differs");
  return state.registers;
}

void tables() {
  Machine m("tables");
  constexpr auto start = Machine::origin;
  auto bytes = std::span(m.code);
  const std::array code{armv7::CodeSpan{start, bytes.first(4)},
                        armv7::CodeSpan{start + 6, bytes.subspan(6, 14)},
                        armv7::CodeSpan{start + 24, bytes.subspan(24)}};
  m.variant.spans = code;
  m.install();
  for (unsigned a : {0U, 1U}) {
    for (unsigned b : {0U, 1U}) {
      armv7::Registers r;
      r.r[0] = a;
      r.r[1] = b;
      m.start(r);
      check(m.cpu.run(12).execution == armv7::ExecutionState::stopped &&
                m.cpu.registers().r[2] == a && m.cpu.registers().r[3] == b,
            "byte and halfword jump tables");
    }
  }
}

void alu() {
  auto r = run("alu").r;
  check(r[0] == 0x7fffffff && r[1] == 0x80000000 && r[2] == 19, "overflow and IT");
  check(r[3] == 18 && r[4] == 0xffffffff, "carry and ASR beyond width");
  check(r[6] == 0x130fff && r[7] == 0xc8000000 && r[8] == 27, "bit manipulation");
  check(r[9] == 0x80000000 && r[10] == 0x7fffffff / 19, "defined divide overflow");
  check(r[11] == 0x55005500 && r[12] == 0x55555555, "modified immediates");
}

void signed_nan() {
  armv7::Registers input;
  input.s[1] = 0x7f812345;
  input.s[2] = input.s[5] = 0x3f800000;
  input.s[4] = 0x7fc03456;
  const auto r = run("signs", input);
  check(r.r[0] == 41 && r.r[14] == Machine::origin + 11, "BLX LR target and link");
  check(r.s[0] == 0xffc12345 && r.s[3] == 0xffc12345 && r.s[4] == 0xffc03456,
        "separate sign changes on multiply and accumulate");
  check(r.r[1] == 1, "signaling NaN must raise invalid");
}

void floating() {
  armv7::Registers input;
  input.r[0] = 0x07000000;
  input.r[1] = std::bit_cast<std::uint32_t>(65536.0F);
  const auto r = run("fpu", input);
  auto value = [&](unsigned j) { return std::bit_cast<float>(r.s[j]); };
  check(value(0) == 1.5F && value(1) == -2 && value(2) == -0.5F && value(3) == 5, "FP arithmetic");
  check(value(4) == std::sqrt(5.0F) && value(5) == -value(4), "sqrt");
  check(r.s[6] == 0xfffffffe && value(7) == -2, "FP conversion");
  check(r.r[3] == 23, "FP condition");
  check(r.s[9] == 0x3e007c00 && value(10) == 65536 && value(11) == 1.5F, "alternative half");
  check(std::isinf(value(12)) && (r.r[4] & 2) && (r.fpscr & 2), "FP exception status");
  for (unsigned j = 0; j < 12; ++j) { check(r.s[j] == r.s[j + 16], "D-register stack aliases"); }
}
}

void numeric();

int main() {
  try {
    numeric();
    alu();
    tables();
    floating();
    signed_nan();
    std::cout << "ISA programs passed\n";
  } catch (const std::exception &e) {
    std::cerr << e.what() << "\n";
    return 1;
  }
}
