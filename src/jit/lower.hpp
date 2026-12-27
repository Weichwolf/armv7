// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "decode.hpp"
#include "runtime.hpp"

#include <llvm/IR/DIBuilder.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>
#include <map>
#include <optional>

namespace armv7::detail {
using Value = llvm::Value;
using Block = llvm::BasicBlock;
constexpr std::uint32_t n_bit = 1U << 31, z_bit = 1U << 30, c_bit = 1U << 29, v_bit = 1U << 28,
                        q_bit = 1U << 27;
constexpr std::uint32_t nzcv = 0xf0000000, ge = 0xf0000, it_mask = 0x0600fc00;
constexpr std::size_t regs_offset = offsetof(Runtime, regs);
constexpr std::size_t xpsr = regs_offset + offsetof(Registers, xpsr);
constexpr std::size_t instructions = offsetof(Runtime, progress) + offsetof(Progress, instructions);
constexpr std::size_t cycles = offsetof(Runtime, progress) + offsetof(Progress, base_cycles);

class Lowering {
public:
  Lowering(const Image &image,
           const Variant &variant,
           const Program &program,
           llvm::Module &module,
           llvm::DIBuilder &debug,
           const std::string &name,
           llvm::Function *tail);
  llvm::Function *emit();

private:
  const Image &image_;
  const Variant &variant_;
  const Program &program_;
  llvm::Module &module_;
  llvm::IRBuilder<> ir_;
  llvm::Function *fn_, *tail_;
  Block *entry_ = nullptr, *finish_ = nullptr, *indirect_ = nullptr;
  llvm::SwitchInst *destinations_ = nullptr;
  llvm::PHINode *target_ = nullptr;
  Value *rt_ = nullptr, *instruction_bound_ = nullptr, *cycle_bound_ = nullptr;
  Value *read_view_ = nullptr, *write_view_ = nullptr;
  Value *yield_ = nullptr, *destination_ = nullptr;
  std::map<std::uint32_t, Block *> heads_;
  std::optional<std::size_t> granted_ram_;

  struct Local {
    llvm::AllocaInst *slot;
    bool dirty;
  };

  std::map<std::size_t, Local> locals_;

  llvm::ConstantInt *word(std::uint32_t value) { return ir_.getInt32(value); }

  llvm::ConstantInt *wide(std::uint64_t value) { return ir_.getInt64(value); }

  Block *block(const char *name);
  void branch(Value *valid, Block *yes, Block *no);
  Value *field(std::size_t offset);
  Value *load(llvm::Type *type, std::size_t offset);
  void store(Value *value, std::size_t offset);
  Local &local(std::size_t offset);
  Value *get(std::size_t offset);
  void put(std::size_t offset, Value *value);
  Value *reg(unsigned index);
  void write(unsigned index, Value *value);
  Value *fp(unsigned index);
  void write_fp(unsigned index, Value *value);
  Value *bit(Value *value, unsigned position);
  Value *flag(std::uint32_t mask);
  Value *condition(unsigned cond);
  void flags(std::uint32_t mask, Value *bits);
  void retire(unsigned count, Value *cost);
  void leave(Signal signal, Value *next);
  void edge(std::uint32_t next);
  void exchange(Value *address);
  void guard(Value *valid, const Instruction &i, Signal error);
  void admit(std::span<const Instruction> body);
  void execute(const Instruction &i);
  void operation(const Instruction &i);
  void system(const Instruction &i);
  void finish(const Instruction &i);
  void dispatch_indirect();
  void emit_block(std::span<const Instruction> body);
  std::span<const Instruction> leaf(const Instruction &call) const;
  void emit_call(std::span<const Instruction> caller, std::span<const Instruction> callee);
  void emit_loop(std::span<const Instruction> body);

  Value *shift(Value *input, unsigned kind, unsigned amount, Value **carry = nullptr);
  Value *variable_shift(const Instruction &i, Value *input, Value *&carry);
  Value *extend(Value *input, unsigned bits, bool sign);
  void arithmetic(const Instruction &i);

  struct ShiftResult {
    Value *value;
    Value *carry = nullptr;
  };

  void nz(ShiftResult result);
  Value *sum(Value *left, Value *right, Value *carry, bool update);
  Value *saturate(Value *input, unsigned bits, bool sign, bool sticky);
  Value *sticky(Value *input);
  void dsp(const Instruction &i);
  void multiply(const Instruction &i);
  void parallel(const Instruction &i);

  Value *access(const Instruction &i, Value *address, unsigned width, Value *value = nullptr);
  Value *bus(const Instruction &i, Value *address, unsigned width, Value *value);
  Value *mapped(Value *base, Value *offset, unsigned width, Value *value, bool direct);
  void memory(const Instruction &i);
  void vfp(const Instruction &i);
  void floating_data(const Instruction &i);
  Value *fp_status(Value *value, FpAction op);
};
} // namespace armv7::detail
