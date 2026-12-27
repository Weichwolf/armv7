// SPDX-License-Identifier: GPL-3.0-only
#include "lower.hpp"

#include <llvm/IR/Intrinsics.h>

namespace armv7::detail {
Value *Lowering::shift(Value *input, unsigned kind, unsigned amount, Value **carry) {
  if (!amount) {
    if (kind == 0) { return input; }
    if (kind == 3) {
      if (carry) { *carry = bit(input, 0); }
      return ir_.CreateOr(ir_.CreateLShr(input, 1),
                          ir_.CreateSelect(flag(c_bit), word(n_bit), word(0)));
    }
    amount = 32;
  }
  if (carry) { *carry = bit(input, kind == 0 ? 32 - amount : amount - 1); }
  switch (kind) {
    case 0: return ir_.CreateShl(input, amount);
    case 1: return amount == 32 ? word(0) : ir_.CreateLShr(input, amount);
    case 2: return ir_.CreateAShr(input, std::min(amount, 31U));
    default:
      return ir_.CreateIntrinsic(
          llvm::Intrinsic::fshr, {ir_.getInt32Ty()}, {input, input, word(amount)});
  }
}

Value *Lowering::variable_shift(const Instruction &i, Value *input, Value *&carry) {
  auto *count = ir_.CreateAnd(reg(i.m), word(255));
  auto *zero = ir_.CreateIsNull(count);
  auto *small = ir_.CreateICmpULT(count, word(32));
  auto *low = ir_.CreateAnd(count, word(31));
  Value *result = nullptr, *last = nullptr;
  if (i.shift == 3) {
    result = ir_.CreateIntrinsic(llvm::Intrinsic::fshr, {ir_.getInt32Ty()}, {input, input, low});
    last = bit(result, 31);
  } else if (i.shift == 2) {
    result = ir_.CreateAShr(input, ir_.CreateSelect(small, low, word(31)));
    auto *index = ir_.CreateSelect(small, ir_.CreateSub(low, word(1)), word(31));
    last = bit(ir_.CreateLShr(input, ir_.CreateAnd(index, word(31))), 0);
  } else {
    auto *shifted = i.shift ? ir_.CreateLShr(input, low) : ir_.CreateShl(input, low);
    result = ir_.CreateSelect(small, shifted, word(0));
    auto *index = i.shift ? ir_.CreateSub(low, word(1)) : ir_.CreateNeg(low);
    auto *out = bit(ir_.CreateLShr(input, ir_.CreateAnd(index, word(31))), 0);
    last = ir_.CreateAnd(ir_.CreateICmpULE(count, word(32)), out);
  }
  carry = ir_.CreateSelect(zero, flag(c_bit), last);
  return result;
}

Value *Lowering::extend(Value *input, unsigned bits, bool sign) {
  if (bits == 32) { return input; }
  auto *low = ir_.CreateTrunc(input, ir_.getIntNTy(bits));
  return sign ? ir_.CreateSExt(low, ir_.getInt32Ty()) : ir_.CreateZExt(low, ir_.getInt32Ty());
}

void Lowering::nz(ShiftResult result) {
  const auto [value, carry] = result;
  auto *bits = ir_.CreateOr(ir_.CreateAnd(value, word(n_bit)),
                            ir_.CreateSelect(ir_.CreateIsNull(value), word(z_bit), word(0)));
  if (carry) { bits = ir_.CreateOr(bits, ir_.CreateSelect(carry, word(c_bit), word(0))); }
  flags(n_bit | z_bit | (carry ? c_bit : 0), bits);
}

Value *Lowering::sum(Value *left, Value *right, Value *carry, bool update) {
  if (!update) {
    auto *result = ir_.CreateAdd(left, right);
    return carry ? ir_.CreateAdd(result, ir_.CreateZExt(carry, ir_.getInt32Ty())) : result;
  }
  auto *full = ir_.CreateAdd(ir_.CreateZExt(left, ir_.getInt64Ty()),
                             ir_.CreateZExt(right, ir_.getInt64Ty()));
  if (carry) { full = ir_.CreateAdd(full, ir_.CreateZExt(carry, ir_.getInt64Ty())); }
  auto *result = ir_.CreateTrunc(full, ir_.getInt32Ty());
  auto *changed = ir_.CreateAnd(ir_.CreateXor(left, result), ir_.CreateXor(right, result));
  nz({result, bit(full, 32)});
  flags(v_bit, ir_.CreateLShr(changed, 3));
  return result;
}

void Lowering::arithmetic(const Instruction &i) {
  auto *left = i.n == pc ? word((i.address + 4) & (i.aligned ? ~3U : ~0U)) : reg(i.n);
  auto *right = i.immediate ? word(i.imm) : i.m == pc ? word(i.address + 4) : reg(i.m);
  Value *result = nullptr, *carry = nullptr;
  if (i.rotate_carry) { carry = ir_.getInt1((i.imm >> 31) != 0); }
  if (!i.immediate && (i.op <= Op::mvn || i.op == Op::pack)) {
    right = shift(right, i.shift, i.amount, i.set_flags ? &carry : nullptr);
  }
  switch (i.op) {
    case Op::add:
    case Op::adc:
    case Op::sub:
    case Op::sbc:
    case Op::rsb: {
      if (i.op == Op::rsb) { std::swap(left, right); }
      const bool minus = i.op == Op::sub || i.op == Op::sbc || i.op == Op::rsb;
      if (minus) { right = ir_.CreateNot(right); }
      auto *in = (i.op == Op::sbc || i.op == Op::adc) ? flag(c_bit)
                 : minus                              ? ir_.getTrue()
                                                      : nullptr;
      write(i.d, sum(left, right, in, i.set_flags));
      return;
    }
    case Op::logic_and: result = ir_.CreateAnd(left, right); break;
    case Op::logic_or: result = ir_.CreateOr(left, right); break;
    case Op::eor: result = ir_.CreateXor(left, right); break;
    case Op::bic: result = ir_.CreateAnd(left, ir_.CreateNot(right)); break;
    case Op::orn: result = ir_.CreateOr(left, ir_.CreateNot(right)); break;
    case Op::mov: result = right; break;
    case Op::mvn: result = ir_.CreateNot(right); break;
    case Op::movt:
      result = ir_.CreateOr(ir_.CreateAnd(reg(i.d), word(65535)), word(i.imm << 16));
      break;
    case Op::shift: result = variable_shift(i, left, carry); break;
    case Op::divide: {
      auto *zero = ir_.CreateIsNull(right);
      if (image_.options.trap_divide_by_zero) { guard(ir_.CreateNot(zero), i, Signal::usage); }
      auto *divisor = ir_.CreateSelect(zero, word(1), right);
      if (i.signed_value) {
        // Widen before division so INT_MIN / -1 wraps instead of producing LLVM poison.
        auto *div = ir_.CreateSDiv(ir_.CreateSExt(left, ir_.getInt64Ty()),
                                   ir_.CreateSExt(divisor, ir_.getInt64Ty()));
        result = ir_.CreateTrunc(div, ir_.getInt32Ty());
      } else {
        result = ir_.CreateUDiv(left, divisor);
      }
      result = ir_.CreateSelect(zero, word(0), result);
      break;
    }
    case Op::extend: {
      if (i.amount) { right = shift(right, 3, i.amount); }
      const bool sign = (i.kind & 1) == 0;
      if ((i.kind & 6) == 2) {
        result = word(0);
        for (unsigned offset : {0U, 16U}) {
          auto *value = extend(ir_.CreateLShr(right, offset), 8, sign);
          if (i.n != pc) { value = ir_.CreateAdd(value, ir_.CreateLShr(left, offset)); }
          result = ir_.CreateOr(result, ir_.CreateShl(ir_.CreateAnd(value, word(65535)), offset));
        }
      } else {
        result = extend(right, i.kind < 2 ? 16 : 8, sign);
        if (i.n != pc) { result = ir_.CreateAdd(result, left); }
      }
      break;
    }
    case Op::reverse: {
      result =
          ir_.CreateIntrinsic(i.kind == 2 ? llvm::Intrinsic::bitreverse : llvm::Intrinsic::bswap,
                              {ir_.getInt32Ty()},
                              {right});
      if (i.kind == 1) { result = shift(result, 3, 16); }
      if (i.kind == 3) { result = ir_.CreateAShr(result, 16); }
      break;
    }
    case Op::clz:
      result =
          ir_.CreateIntrinsic(llvm::Intrinsic::ctlz, {ir_.getInt32Ty()}, {right, ir_.getFalse()});
      break;
    case Op::extract:
      result = extend(ir_.CreateLShr(left, i.amount), i.width, i.signed_value);
      break;
    case Op::insert: {
      const auto mask = (~0U >> (32 - i.width)) << i.amount;
      auto *new_bits = i.n == pc ? word(0) : ir_.CreateShl(left, i.amount);
      result =
          ir_.CreateOr(ir_.CreateAnd(reg(i.d), word(~mask)), ir_.CreateAnd(new_bits, word(mask)));
      break;
    }
    case Op::pack: {
      const auto mask = i.shift ? 0xffff0000U : 0xffffU;
      result = ir_.CreateOr(ir_.CreateAnd(left, word(mask)), ir_.CreateAnd(right, word(~mask)));
      break;
    }
    default: refuse(image_.identity, i.address, "unknown arithmetic operation");
  }
  write(i.d, result);
  if (i.set_flags) { nz({result, carry}); }
}
} // namespace armv7::detail
