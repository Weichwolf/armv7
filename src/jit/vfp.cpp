// SPDX-License-Identifier: GPL-3.0-only
#include "lower.hpp"

#include <bit>
#include <llvm/IR/Intrinsics.h>

namespace armv7::detail {
Value *Lowering::fp_status(Value *value, FpAction op) {
  auto *ptr = ir_.getPtrTy();
  auto *type =
      llvm::FunctionType::get(ir_.getInt32Ty(), {ptr, ir_.getInt32Ty(), ir_.getInt8Ty()}, false);
  auto *call = ir_.CreateCall(
      type, load(ptr, offsetof(Runtime, fp_status)), {rt_, value, ir_.getInt8(unsigned(op))});
  call->addParamAttr(2, llvm::Attribute::ZExt);
  return call;
}

void Lowering::vfp(const Instruction &i) {
  if (i.op == Op::fp_data) {
    floating_data(i);
    return;
  }
  if (i.op == Op::fp_status) {
    if (i.reading) {
      auto *value = fp_status(word(0), FpAction::read);
      if (i.d == pc) {
        flags(nzcv, value);
      } else {
        write(i.d, value);
      }
    } else {
      fp_status(reg(i.d), FpAction::write);
    }
    return;
  }
  if (i.reading) {
    write(i.d, fp(i.m));
    if (i.op == Op::fp_pair) { write(i.a, fp(i.m + 1)); }
  } else {
    write_fp(i.m, reg(i.d));
    if (i.op == Op::fp_pair) { write_fp(i.m + 1, reg(i.a)); }
  }
}

void Lowering::floating_data(const Instruction &i) {
  auto *type = ir_.getFloatTy();
  auto f = [&](unsigned index) { return ir_.CreateBitCast(fp(index), type); };
  auto save = [&](Value *result) { write_fp(i.d, ir_.CreateBitCast(result, ir_.getInt32Ty())); };
  auto convert = [&](Value *operand, unsigned mode) {
    auto *ptr = ir_.getPtrTy();
    auto *sig =
        llvm::FunctionType::get(ir_.getInt32Ty(), {ptr, ir_.getInt32Ty(), ir_.getInt16Ty()}, false);
    auto *call = ir_.CreateCall(
        sig, load(ptr, offsetof(Runtime, convert)), {rt_, operand, ir_.getInt16(mode)});
    call->addParamAttr(2, llvm::Attribute::ZExt);
    return call;
  };
  const bool subtract = (i.amount & 1) != 0, top = (i.amount & 2) != 0;
  // Preserve the explicit product/addend sign change on NaN inputs. A
  // subtraction can give the same finite result with a different NaN sign.
  auto negated = [&](Value *input) {
    return ir_.CreateIntrinsic(llvm::Intrinsic::arithmetic_fence, {type}, {ir_.CreateFNeg(input)});
  };
  if (i.kind != 11) {
    auto *x = f(i.n), *y = f(i.m);
    switch (i.kind) {
      case 0:
      case 1: {
        auto *product = ir_.CreateFMul(x, y);
        if (subtract) { product = negated(product); }
        auto *acc = i.kind == 1 ? negated(f(i.d)) : f(i.d);
        save(ir_.CreateFAdd(acc, product));
        break;
      }
      case 2: {
        auto *product = ir_.CreateFMul(x, y);
        save(subtract ? ir_.CreateFNeg(product) : product);
        break;
      }
      case 3: save(subtract ? ir_.CreateFSub(x, y) : ir_.CreateFAdd(x, y)); break;
      case 8: save(ir_.CreateFDiv(x, y)); break;
      case 9:
      case 10: {
        auto *acc = i.kind == 9 ? negated(f(i.d)) : f(i.d);
        auto *fma = llvm::Intrinsic::getDeclaration(
            &module_, llvm::Intrinsic::experimental_constrained_fma, {type});
        save(ir_.CreateConstrainedFPCall(fma, {subtract ? ir_.CreateFNeg(x) : x, y, acc}));
        break;
      }
      default: refuse(image_.identity, i.address, "unknown FP opcode");
    }
    return;
  }
  if (!subtract) {
    const auto bits =
        ((i.imm & 128) << 24) | ((i.imm & 64) ? 0x3e000000 : 0x40000000) | ((i.imm & 63) << 19);
    write_fp(i.d, word(bits));
    return;
  }
  switch (i.a) {
    case 0: write_fp(i.d, top ? ir_.CreateAnd(fp(i.m), word(~n_bit)) : fp(i.m)); break;
    case 1:
      if (top) {
        auto *sqrt = llvm::Intrinsic::getDeclaration(
            &module_, llvm::Intrinsic::experimental_constrained_sqrt, {type});
        save(ir_.CreateConstrainedFPCall(sqrt, {f(i.m)}));
      } else {
        write_fp(i.d, ir_.CreateXor(fp(i.m), word(n_bit)));
      }
      break;
    case 2: write_fp(i.d, convert(ir_.CreateLShr(fp(i.m), top ? 16 : 0), 0)); break;
    case 3: {
      Value *half = convert(fp(i.m), 1);
      if (top) { half = ir_.CreateShl(half, 16); }
      write_fp(i.d, ir_.CreateOr(ir_.CreateAnd(fp(i.d), word(top ? 65535 : 0xffff0000)), half));
      break;
    }
    case 4:
    case 5: {
      auto *x = f(i.d);
      auto *y = i.a == 4 ? f(i.m) : llvm::ConstantFP::get(type, 0.0);
      auto *less = top ? ir_.CreateFCmpS(llvm::CmpInst::FCMP_OLT, x, y) : ir_.CreateFCmpOLT(x, y);
      auto *ordered = ir_.CreateSelect(ir_.CreateFCmpOEQ(x, y),
                                       word(z_bit | c_bit),
                                       ir_.CreateSelect(less, word(n_bit), word(c_bit)));
      fp_status(ir_.CreateSelect(ir_.CreateFCmpUNO(x, y), word(c_bit | v_bit), ordered),
                FpAction::flags);
      break;
    }
    case 8: save(top ? ir_.CreateSIToFP(fp(i.m), type) : ir_.CreateUIToFP(fp(i.m), type)); break;
    case 12:
    case 13: write_fp(i.d, convert(fp(i.m), 2 | (top ? 8 : 0) | (i.a == 13 ? 4 : 0))); break;
    case 10:
    case 11:
    case 14:
    case 15: {
      const bool sign = (i.a & 1) == 0;
      const auto bits = top ? 32U : 16U;
      const auto places = bits - i.m;
      if (i.a >= 14) {
        write_fp(i.d, convert(fp(i.d), 10 | (sign ? 4 : 0) | (top ? 0 : 16) | (places << 8)));
      } else {
        auto *fixed = extend(fp(i.d), bits, sign);
        auto *number = sign ? ir_.CreateSIToFP(fixed, type) : ir_.CreateUIToFP(fixed, type);
        save(ir_.CreateFMul(number, llvm::ConstantFP::get(type, 1.0 / double(1ULL << places))));
      }
      break;
    }
    default: refuse(image_.identity, i.address, "unknown FP conversion");
  }
}
} // namespace armv7::detail
