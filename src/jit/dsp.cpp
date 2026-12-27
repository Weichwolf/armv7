// SPDX-License-Identifier: GPL-3.0-only
#include "lower.hpp"

namespace armv7::detail {
Value *Lowering::sticky(Value *input) {
  auto *result = ir_.CreateTrunc(input, ir_.getInt32Ty());
  auto *overflow = ir_.CreateICmpNE(input, ir_.CreateSExt(result, ir_.getInt64Ty()));
  put(xpsr, ir_.CreateOr(get(xpsr), ir_.CreateSelect(overflow, word(q_bit), word(0))));
  return result;
}

Value *Lowering::saturate(Value *input, unsigned bits, bool sign, bool set_q) {
  auto *type = input->getType();
  const auto limit = std::uint64_t{1} << (bits - unsigned(sign));
  auto *min = llvm::ConstantInt::get(type, sign ? 0 - limit : 0);
  auto *max = llvm::ConstantInt::get(type, limit - 1);
  auto *low = ir_.CreateIntrinsic(llvm::Intrinsic::smax, {type}, {input, min});
  auto *result = ir_.CreateIntrinsic(llvm::Intrinsic::smin, {type}, {low, max});
  if (set_q) {
    auto *clipped = ir_.CreateICmpNE(result, input);
    put(xpsr, ir_.CreateOr(get(xpsr), ir_.CreateSelect(clipped, word(q_bit), word(0))));
  }
  return ir_.CreateTruncOrBitCast(result, ir_.getInt32Ty());
}

void Lowering::multiply(const Instruction &i) {
  auto *left = reg(i.n), *right = reg(i.m);
  auto sx = [&](Value *value) { return ir_.CreateSExt(value, ir_.getInt64Ty()); };
  auto zx = [&](Value *value) { return ir_.CreateZExt(value, ir_.getInt64Ty()); };
  auto half = [&](Value *value, bool high) {
    return high ? ir_.CreateAShr(value, 16) : extend(value, 16, true);
  };
  auto dual = [&](bool subtract) {
    auto *low = sx(ir_.CreateMul(half(left, false), half(right, (i.amount & 1) != 0)));
    auto *high = sx(ir_.CreateMul(half(left, true), half(right, (i.amount & 1) == 0)));
    return subtract ? ir_.CreateSub(low, high) : ir_.CreateAdd(low, high);
  };
  if (i.op == Op::long_multiply) {
    Value *product = nullptr;
    if (i.amount >= 12) {
      product = dual(i.kind == 5);
    } else if (i.amount >= 8) {
      product = sx(ir_.CreateMul(half(left, i.amount & 2), half(right, i.amount & 1)));
    } else if (i.kind == 0 || i.kind == 4) {
      product = ir_.CreateMul(sx(left), sx(right));
    } else {
      product = ir_.CreateMul(zx(left), zx(right));
    }
    if (i.kind >= 4) {
      auto *high = zx(reg(i.d));
      if (i.amount != 6) { high = ir_.CreateShl(high, 32); }
      product = ir_.CreateAdd(product, ir_.CreateAdd(high, zx(reg(i.a))));
    }
    write(i.a, ir_.CreateTrunc(product, ir_.getInt32Ty()));
    write(i.d, ir_.CreateTrunc(ir_.CreateLShr(product, 32), ir_.getInt32Ty()));
    return;
  }

  auto *acc = i.a == pc ? word(0) : reg(i.a);
  Value *result = nullptr;
  switch (i.kind) {
    case 0: {
      auto *product = ir_.CreateMul(left, right);
      result = i.amount ? ir_.CreateSub(acc, product) : ir_.CreateAdd(acc, product);
      break;
    }
    case 1:
    case 2:
    case 3:
    case 4: {
      Value *product = nullptr;
      if (i.kind == 1) {
        product = sx(ir_.CreateMul(half(left, i.amount & 2), half(right, i.amount & 1)));
      } else if (i.kind == 3) {
        product = ir_.CreateAShr(ir_.CreateMul(sx(left), sx(half(right, i.amount & 1))), 16);
      } else {
        product = dual(i.kind == 4);
      }
      result = sticky(ir_.CreateAdd(sx(acc), product));
      break;
    }
    case 5:
    case 6: {
      auto *product = ir_.CreateMul(sx(left), sx(right));
      auto *base = ir_.CreateShl(zx(acc), 32);
      auto *full = i.kind == 6 ? ir_.CreateSub(base, product) : ir_.CreateAdd(base, product);
      if (i.amount) { full = ir_.CreateAdd(full, wide(1ULL << 31)); }
      result = ir_.CreateTrunc(ir_.CreateLShr(full, 32), ir_.getInt32Ty());
      break;
    }
    case 7: {
      result = acc;
      for (unsigned k = 0; k < 32; k += 8) {
        auto *x = extend(ir_.CreateLShr(left, k), 8, false);
        auto *y = extend(ir_.CreateLShr(right, k), 8, false);
        result = ir_.CreateAdd(result,
                               ir_.CreateIntrinsic(llvm::Intrinsic::abs,
                                                   {ir_.getInt32Ty()},
                                                   {ir_.CreateSub(x, y), ir_.getFalse()}));
      }
      break;
    }
    default: refuse(image_.identity, i.address, "unknown multiply operation");
  }
  write(i.d, result);
  if (i.set_flags) { nz({result}); }
}

void Lowering::parallel(const Instruction &i) {
  const auto width = (i.kind & 3) == 0 ? 8U : 16U;
  const bool swap = (i.kind & 3) == 2;
  auto *left = reg(i.n), *right = reg(i.m);
  Value *result = word(0), *ge_bits = word(0);
  for (unsigned k = 0; k < 32; k += width) {
    auto *x = extend(ir_.CreateLShr(left, k), width, i.signed_value);
    auto *y = extend(ir_.CreateLShr(right, swap ? 16 - k : k), width, i.signed_value);
    const bool subtract = (i.kind >= 4) != (swap && k == 0);
    auto *value = subtract ? ir_.CreateSub(x, y) : ir_.CreateAdd(x, y);
    if (i.amount == 0) {
      auto *set = i.signed_value || subtract ? ir_.CreateICmpSGE(value, word(0))
                                             : ir_.CreateICmpUGE(value, word(1U << width));
      const auto mask = (width == 8 ? 1U : 3U) << (16 + k / 8);
      ge_bits = ir_.CreateOr(ge_bits, ir_.CreateSelect(set, word(mask), word(0)));
    } else if (i.amount == 1) {
      value = saturate(value, width, i.signed_value, false);
    } else {
      value = ir_.CreateAShr(value, 1);
    }
    result = ir_.CreateOr(result, ir_.CreateShl(extend(value, width, false), k));
  }
  if (!i.amount) { flags(ge, ge_bits); }
  write(i.d, result);
}

void Lowering::dsp(const Instruction &i) {
  if (i.op == Op::multiply || i.op == Op::long_multiply) {
    multiply(i);
    return;
  }
  if (i.op == Op::parallel) {
    parallel(i);
    return;
  }
  if (i.op == Op::select) {
    Value *result = word(0);
    for (unsigned k = 0; k < 4; ++k) {
      auto *which = ir_.CreateSelect(flag(1U << (16 + k)), reg(i.n), reg(i.m));
      result = ir_.CreateOr(result, ir_.CreateAnd(which, word(255U << (8 * k))));
    }
    write(i.d, result);
    return;
  }
  if (i.op == Op::saturate) {
    auto *value = shift(reg(i.n), i.shift, i.amount);
    if (i.width == 16) {
      auto *lo = saturate(extend(value, 16, true), i.imm, i.signed_value, true);
      auto *hi = saturate(ir_.CreateAShr(value, 16), i.imm, i.signed_value, true);
      write(i.d, ir_.CreateOr(extend(lo, 16, false), ir_.CreateShl(hi, 16)));
    } else {
      write(i.d, saturate(value, i.imm, i.signed_value, true));
    }
    return;
  }
  // QDADD/QDSUB saturate the doubled operand before the second operation.
  auto *lhs = ir_.CreateSExt(reg(i.m), ir_.getInt64Ty());
  auto *rhs = ir_.CreateSExt(reg(i.n), ir_.getInt64Ty());
  if (i.kind & 1) {
    rhs = ir_.CreateSExt(saturate(ir_.CreateShl(rhs, 1), 32, true, true), ir_.getInt64Ty());
  }
  write(i.d,
        saturate(i.kind & 2 ? ir_.CreateSub(lhs, rhs) : ir_.CreateAdd(lhs, rhs), 32, true, true));
}
} // namespace armv7::detail
