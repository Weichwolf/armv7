// SPDX-License-Identifier: GPL-3.0-only
#include "lower.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <optional>

namespace armv7::detail {
namespace {
struct Induction {
  int advance = 0, low = 0, high = 0;
  bool used = false, assigned = false;
};

// A grant may span many dynamic turns. Prove that each changing address
// is a fixed displacement from a single induction register, including all
// pre/post updates, and that no body operation can change the trip count.
bool analyze(std::span<const Instruction> body,
             unsigned counter,
             std::array<Induction, 16> &inputs,
             bool check_addresses) {
  for (const auto &i : body) {
    if (i.it || i.writes_pc() || i.op == Op::adc || i.op == Op::sbc ||
        (i.shift == 3 && i.amount == 0 && i.op != Op::shift)) {
      return false;
    }
    const bool memory = i.op == Op::load || i.op == Op::store;
    const bool simple = i.op >= Op::logic_and && i.op <= Op::multiply && i.op != Op::divide;
    if (!memory && !simple && i.op != Op::saturate && i.op != Op::nop) { return false; }
    if (i.op != Op::store && i.op != Op::nop && i.d != discard) {
      if (i.d == counter || i.d >= pc) { return false; }
      inputs[i.d].assigned = true;
    }
    if (!memory) { continue; }
    if (i.writeback && i.n == counter) { return false; }
    if (!check_addresses) { continue; }
    if (!i.immediate || i.n >= sp) { return false; }
    auto &range = inputs[i.n];
    const auto offset = i.up ? int(i.imm) : -int(i.imm);
    const auto start = range.advance + (i.pre ? offset : 0);
    range.low = range.used ? std::min(range.low, start) : start;
    range.high = range.used ? std::max(range.high, start + int(i.width)) : start + int(i.width);
    range.used = true;
    if (i.writeback) { range.advance += offset; }
  }
  return std::ranges::none_of(inputs, [](const auto &r) { return r.used && r.assigned; });
}
}

void Lowering::emit_loop(std::span<const Instruction> body) {
  if (body.size() < 3 || image_.options.trap_unaligned) { return; }
  const auto &branch_op = body.back();
  const auto &decrement = body[body.size() - 2];
  if (branch_op.op != Op::branch || branch_op.link || branch_op.condition != 1 || branch_op.it ||
      branch_op.imm != body.front().address || decrement.op != Op::sub || !decrement.set_flags ||
      decrement.it || decrement.d != decrement.n || decrement.d >= sp || !decrement.immediate ||
      !decrement.imm) {
    return;
  }
  const bool check = image_.options.memory_mode == CompileOptions::MemoryMode::exact ||
                     std::ranges::any_of(variant_.layout, &RegionLayout::device);
  const auto ram = std::ranges::find_if(variant_.layout, [](const auto &region) {
    return !region.device && region.readable && region.writable;
  });
  if (check && ram == variant_.layout.end()) { return; }
  std::array<Induction, 16> inputs{};
  if (!analyze(body.first(body.size() - 2), decrement.d, inputs, check)) { return; }
  if (check && inputs[decrement.d].used) { return; }

  std::uint64_t cost = 0;
  for (const auto &i : body) { cost += i.cycles; }
  auto *count = ir_.CreateZExt(reg(decrement.d), ir_.getInt64Ty());
  auto *step = wide(decrement.imm);
  auto *iterations = ir_.CreateUDiv(count, step);
  auto *by_cycles = ir_.CreateUDiv(ir_.CreateSub(cycle_bound_, get(cycles)), wide(cost));
  auto *by_work =
      ir_.CreateUDiv(ir_.CreateSub(instruction_bound_, get(instructions)), wide(body.size()));
  auto min = [&](Value *a, Value *b) {
    return ir_.CreateIntrinsic(llvm::Intrinsic::umin, {ir_.getInt64Ty()}, {a, b});
  };
  auto *turns = min(iterations, min(by_work, by_cycles));
  auto *valid =
      ir_.CreateAnd(ir_.CreateIsNull(ir_.CreateURem(count, step)), ir_.CreateIsNotNull(turns));
  if (check) {
    for (unsigned j = 0; j < inputs.size(); ++j) {
      const auto &range = inputs[j];
      if (!range.used) { continue; }
      auto *base = ir_.CreateZExt(reg(j), ir_.getInt64Ty());
      auto *delta =
          ir_.CreateMul(ir_.CreateSub(turns, wide(1)), wide(std::uint64_t(range.advance)));
      auto *low = ir_.CreateAdd(base, wide(std::uint64_t(range.low)));
      auto *high = ir_.CreateAdd(base, wide(std::uint64_t(range.high)));
      if (range.advance < 0) {
        low = ir_.CreateAdd(low, delta);
      } else {
        high = ir_.CreateAdd(high, delta);
      }
      valid = ir_.CreateAnd(valid, ir_.CreateICmpSGE(low, wide(ram->address)));
      valid = ir_.CreateAnd(valid, ir_.CreateICmpSLE(high, wide(ram->address + ram->size)));
    }
  }
  auto *regular = block("ordinary"), *loop = block("turns"), *done = block("account");
  auto *start = ir_.GetInsertBlock();
  branch(valid, loop, regular);
  ir_.SetInsertPoint(loop);
  auto *remaining = ir_.CreatePHI(ir_.getInt64Ty(), 2);
  remaining->addIncoming(turns, start);
  if (check) { granted_ram_ = std::size_t(ram - variant_.layout.begin()); }
  for (const auto &i : body.first(body.size() - 1)) {
    ir_.SetCurrentDebugLocation(
        llvm::DILocation::get(module_.getContext(), i.address + 1, 0, fn_->getSubprogram()));
    // No instruction in the admitted body reads NZCV. LLVM 19 otherwise
    // keeps the packed status word loop-carried even across a full overwrite.
    auto data = i;
    data.set_flags = false;
    operation(data);
  }
  granted_ram_.reset();
  ir_.SetCurrentDebugLocation({});
  auto *left = ir_.CreateSub(remaining, wide(1));
  remaining->addIncoming(left, ir_.GetInsertBlock());
  ir_.CreateCondBr(ir_.CreateIsNotNull(left), loop, done);
  ir_.SetInsertPoint(done);
  // Only the final SUBS flags are visible, including on a partial grant.
  auto *prior = ir_.CreateAdd(reg(decrement.d), word(decrement.imm));
  (void)sum(prior, word(~decrement.imm), ir_.getTrue(), true);
  auto *complete = ir_.CreateICmpEQ(turns, iterations);
  auto *elapsed =
      ir_.CreateSub(ir_.CreateMul(turns, wide(cost)), ir_.CreateSelect(complete, wide(2), wide(0)));
  put(instructions, ir_.CreateAdd(get(instructions), ir_.CreateMul(turns, wide(body.size()))));
  put(cycles, ir_.CreateAdd(get(cycles), elapsed));
  auto *after = block("completed");
  ir_.CreateCondBr(complete, after, regular);
  ir_.SetInsertPoint(after);
  edge(branch_op.next());
  ir_.SetInsertPoint(regular);
}
} // namespace armv7::detail
