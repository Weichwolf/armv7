// SPDX-License-Identifier: GPL-3.0-only
#include "lower.hpp"

#include <algorithm>
#include <bit>

namespace armv7::detail {
Value *Lowering::mapped(Value *base, Value *offset, unsigned width, Value *value, bool direct) {
  auto *address = ir_.CreateGEP(ir_.getInt8Ty(), base, ir_.CreateZExt(offset, ir_.getInt64Ty()));
  auto *type = ir_.getIntNTy(width * 8);
  if (value) {
    ir_.CreateAlignedStore(ir_.CreateTruncOrBitCast(value, type), address, llvm::Align(1), direct);
    return word(0);
  }
  return ir_.CreateZExtOrBitCast(ir_.CreateAlignedLoad(type, address, llvm::Align(1), direct),
                                 ir_.getInt32Ty());
}

Value *Lowering::bus(const Instruction &i, Value *address, unsigned width, Value *value) {
  auto *ptr = ir_.getPtrTy();
  Value *callback = llvm::ConstantPointerNull::get(ptr);
  const auto role = value ? CallbackBinding::Role::write : CallbackBinding::Role::read;
  for (const auto &binding : image_.options.callbacks) {
    if (binding.role != role) { continue; }
    auto *signature =
        llvm::FunctionType::get(ir_.getInt1Ty(),
                                {ptr,
                                 ir_.getInt32Ty(),
                                 ir_.getInt32Ty(),
                                 value ? static_cast<llvm::Type *>(ir_.getInt32Ty()) : ptr},
                                false);
    callback = module_.getOrInsertFunction(binding.symbol, signature).getCallee();
  }
  auto *null = llvm::ConstantPointerNull::get(ptr);
  auto *fn = load(ptr, offsetof(Runtime, access));
  store(word(i.address), regs_offset + offsetof(Registers, r) + pc * sizeof(std::uint32_t));
  store(get(instructions), instructions);
  store(get(cycles), cycles);
  auto *integer = ir_.getInt32Ty();
  auto *type =
      llvm::FunctionType::get(ir_.getInt64Ty(), {ptr, integer, integer, integer, ptr, ptr}, false);
  auto *result = ir_.CreateCall(type,
                                fn,
                                {rt_,
                                 address,
                                 word(width | (value ? 8 : 0)),
                                 value ? value : word(0),
                                 value ? null : callback,
                                 value ? callback : null});
  guard(ir_.CreateNot(bit(result, 33)), i, Signal::dispatch);
  return result;
}

Value *Lowering::access(const Instruction &i, Value *address, unsigned width, Value *value) {
  const bool direct = image_.options.memory_mode == CompileOptions::MemoryMode::direct;
  if (width > 1 &&
      (image_.options.trap_unaligned || i.op == Op::multiple || i.op == Op::pair ||
       i.op == Op::exclusive || i.op == Op::fp_load || (i.op == Op::load && i.d == pc))) {
    guard(ir_.CreateIsNull(ir_.CreateAnd(address, word(width - 1))), i, Signal::usage);
  }
  Value *result = nullptr;
  auto fast = [&] { return mapped(value ? write_view_ : read_view_, address, width, value, true); };
  if (granted_ram_) {
    if (direct) { return fast(); }
    const auto j = *granted_ram_;
    auto *regions = load(ir_.getPtrTy(), offsetof(Runtime, regions));
    auto *base = ir_.CreateLoad(ir_.getPtrTy(), ir_.CreateConstGEP1_64(ir_.getPtrTy(), regions, j));
    return mapped(
        base, ir_.CreateSub(address, word(variant_.layout[j].address)), width, value, false);
  }
  if (direct) {
    Value *device = nullptr;
    for (const auto &region : variant_.layout) {
      if (!region.device) { continue; }
      auto *hit = ir_.CreateICmpULE(ir_.CreateSub(address, word(region.address)),
                                    word(std::uint32_t(region.size - 1)));
      device = device ? ir_.CreateOr(device, hit) : hit;
    }
    if (!device) { return fast(); }
    auto *ram = block("view"), *slow = block("device"), *join = block("access");
    branch(ir_.CreateNot(device), ram, slow);
    ir_.SetInsertPoint(ram);
    auto *quick = ir_.CreateZExt(fast(), ir_.getInt64Ty());
    ir_.CreateBr(join);
    ir_.SetInsertPoint(slow);
    auto *reply = bus(i, address, width, value);
    auto *after = ir_.GetInsertBlock();
    ir_.CreateBr(join);
    ir_.SetInsertPoint(join);
    auto *phi = ir_.CreatePHI(ir_.getInt64Ty(), 2);
    phi->addIncoming(quick, ram);
    phi->addIncoming(reply, after);
    result = phi;
  } else {
    auto *join = block("access");
    auto *phi = llvm::IRBuilder<>(join).CreatePHI(ir_.getInt64Ty(), 3);
    // Put writable RAM first. Constant addresses fold at preparation.
    for (bool writable : {true, false}) {
      for (std::size_t j = 0; j < variant_.layout.size(); ++j) {
        const auto &region = variant_.layout[j];
        if (region.device || region.writable != writable || region.size < width ||
            (value ? !region.writable : !region.readable)) {
          continue;
        }
        auto *offset = ir_.CreateSub(address, word(region.address));
        auto *hit = ir_.CreateICmpULE(offset, word(std::uint32_t(region.size - width)));
        auto *local = block("memory"), *next = block("next");
        branch(hit, local, next);
        ir_.SetInsertPoint(local);
        auto *regions = load(ir_.getPtrTy(), offsetof(Runtime, regions));
        auto *base =
            ir_.CreateLoad(ir_.getPtrTy(), ir_.CreateConstGEP1_64(ir_.getPtrTy(), regions, j));
        auto *quick = mapped(base, offset, width, value, false);
        phi->addIncoming(ir_.CreateZExt(quick, ir_.getInt64Ty()), local);
        ir_.CreateBr(join);
        ir_.SetInsertPoint(next);
      }
    }
    auto *reply = bus(i, address, width, value);
    phi->addIncoming(reply, ir_.GetInsertBlock());
    ir_.CreateBr(join);
    ir_.SetInsertPoint(join);
    result = phi;
  }
  auto *requested = bit(result, 32);
  yield_ = yield_ ? ir_.CreateOr(yield_, requested) : requested;
  return ir_.CreateTrunc(result, ir_.getInt32Ty());
}

void Lowering::memory(const Instruction &i) {
  auto *base = i.n == pc ? word((i.address + 4) & (i.aligned ? ~3U : ~0U)) : reg(i.n);
  if (i.op == Op::table) {
    auto *offset = ir_.CreateMul(reg(i.m), word(i.width));
    auto *item = access(i, ir_.CreateAdd(base, offset), i.width);
    write(pc, ir_.CreateAdd(word(i.address + 4), ir_.CreateShl(item, 1)));
    return;
  }
  if (i.op == Op::multiple || (i.op == Op::fp_load && i.kind)) {
    const bool floating = i.op == Op::fp_load;
    const auto count = floating ? i.width : unsigned(std::popcount(i.imm));
    auto *next = ir_.CreateAdd(base, word((i.up ? count : 0 - count) * 4));
    auto *start = i.up ? base : next;
    // Prove the whole transfer fits before changing a register or a
    // memory word. Fall back to the per-word tail for a split range,
    // a device, ROM or an unaligned address. That path also preserves
    // the prefix of a transfer that faults on a later word.
    const bool checked = image_.options.memory_mode == CompileOptions::MemoryMode::exact ||
                         std::ranges::any_of(variant_.layout, &RegionLayout::device);
    if (tail_ && count > 1 && checked) {
      const auto extent = std::uint64_t{count} * 4;
      const auto ram = std::ranges::find_if(variant_.layout, [&](const auto &region) {
        return !region.device && region.readable && region.writable && region.size >= extent;
      });
      if (ram != variant_.layout.end()) {
        auto *offset = ir_.CreateSub(start, word(ram->address));
        auto *fits = ir_.CreateICmpULE(offset, word(std::uint32_t(ram->size - extent)));
        auto *aligned = ir_.CreateIsNull(ir_.CreateAnd(start, word(3)));
        guard(ir_.CreateAnd(fits, aligned), i, Signal::bound);
        granted_ram_ = std::size_t(ram - variant_.layout.begin());
      }
    }
    unsigned k = 0;
    for (unsigned j = 0; j < (floating ? count : 16U); ++j) {
      if (!floating && !(i.imm & (1U << j))) { continue; }
      auto *address = ir_.CreateAdd(start, word(4 * k++));
      if (i.reading) {
        auto *v = access(i, address, 4);
        if (floating) {
          write_fp(i.d + j, v);
        } else {
          write(j, v);
        }
      } else {
        access(i, address, 4, floating ? fp(i.d + j) : reg(j));
      }
    }
    granted_ram_.reset();
    if (i.writeback) { write(i.n, next); }
    return;
  }
  if (i.op == Op::exclusive) {
    constexpr auto reserved = offsetof(Runtime, exclusive_address),
                   size = offsetof(Runtime, exclusive_width);
    auto *address = ir_.CreateAdd(base, word(i.imm));
    if (i.reading) {
      write(i.d, access(i, address, i.width));
      put(reserved, address);
      put(size, word(i.width));
    } else {
      auto *match = ir_.CreateAnd(ir_.CreateICmpEQ(get(reserved), address),
                                  ir_.CreateICmpEQ(get(size), word(i.width)));
      auto *attempt = block("strex"), *failed = ir_.GetInsertBlock(),
           *done = block("exclusive.end");
      ir_.CreateCondBr(match, attempt, done);
      ir_.SetInsertPoint(attempt);
      access(i, address, i.width, reg(i.d));
      auto *successful = ir_.GetInsertBlock();
      ir_.CreateBr(done);
      ir_.SetInsertPoint(done);
      if (yield_) {
        auto *pending = ir_.CreatePHI(ir_.getInt1Ty(), 2);
        pending->addIncoming(ir_.getFalse(), failed);
        pending->addIncoming(yield_, successful);
        yield_ = pending;
      }
      write(i.a, ir_.CreateSelect(match, word(0), word(1)));
      put(size, word(0));
    }
    return;
  }
  auto *offset = i.immediate || i.op == Op::pair || i.op == Op::fp_load
                     ? word(i.imm)
                     : ir_.CreateShl(reg(i.m), i.amount);
  auto *next = i.up ? ir_.CreateAdd(base, offset) : ir_.CreateSub(base, offset);
  auto *address = i.pre ? next : base;
  if (i.op == Op::pair || i.op == Op::fp_load) {
    const bool floating = i.op == Op::fp_load;
    for (unsigned k = 0; k < (floating ? i.width : 2); ++k) {
      auto *part = ir_.CreateAdd(address, word(k * 4));
      const auto index = k ? i.a : i.d;
      if (i.reading) {
        auto *v = access(i, part, 4);
        if (floating) {
          write_fp(i.d + k, v);
        } else {
          write(index, v);
        }
      } else {
        access(i, part, 4, floating ? fp(i.d + k) : reg(index));
      }
    }
  } else if (i.op == Op::load) {
    auto *v = access(i, address, i.width);
    write(i.d, i.signed_value ? extend(v, i.width * 8, true) : v);
  } else {
    access(i, address, i.width, reg(i.d));
  }
  if (i.writeback) { write(i.n, next); }
}
} // namespace armv7::detail
