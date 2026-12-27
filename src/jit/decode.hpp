// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "image.hpp"

namespace armv7::detail {
enum class Op : std::uint8_t {
  invalid,
  nop,
  it,
  yield,
  wfi,
  wfe,
  sev,
  svc,
  bkpt,
  udf,
  cps,
  mrs,
  msr,
  clrex,
  barrier,
  branch,
  compare_branch,
  bx,
  table,
  logic_and,
  bic,
  logic_or,
  orn,
  eor,
  add,
  adc,
  sbc,
  sub,
  rsb,
  mov,
  mvn,
  movt,
  shift,
  extend,
  reverse,
  clz,
  extract,
  insert,
  divide,
  pack,
  multiply,
  long_multiply,
  parallel,
  select,
  saturate,
  qadd,
  load,
  store,
  multiple,
  pair,
  exclusive,
  fp_load,
  fp_move,
  fp_pair,
  fp_status,
  fp_data
};

constexpr unsigned pc = 15, lr = 14, sp = 13, discard = 16;

struct Instruction {
  std::uint32_t address, size = 2;
  Op op = Op::invalid;
  unsigned d = 0, n = 0, m = 0, a = 0;
  std::uint32_t imm = 0;
  unsigned shift = 0, amount = 0, kind = 0, width = 4;
  unsigned condition = 14, it = 0, next_it = 0, cycles = 1;
  bool immediate = false, set_flags = false, link = false, signed_value = false;
  bool reading = false, pre = true, up = true, writeback = false;
  bool aligned = false, rotate_carry = false;

  [[nodiscard]] std::uint32_t next() const { return address + size; }

  [[nodiscard]] bool writes_pc() const;
  [[nodiscard]] bool terminates() const;
};

struct Program {
  std::vector<Instruction> instructions;
  // Indices of basic blocks within this native unit.
  std::vector<std::size_t> starts;
};

void link_calls(std::span<Program> programs);
[[nodiscard]] std::vector<Program> decode(Image &image);
} // namespace armv7::detail
