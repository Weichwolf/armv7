// SPDX-License-Identifier: GPL-3.0-only
#include "lower.hpp"

#include <algorithm>
#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/MDBuilder.h>
#include <llvm/IR/Verifier.h>
#include <llvm/TargetParser/Host.h>
#include <set>

namespace armv7::detail {
Lowering::Lowering(const Image &image,
                   const Variant &variant,
                   const Program &program,
                   llvm::Module &module,
                   llvm::DIBuilder &debug,
                   const std::string &name,
                   llvm::Function *tail)
    : image_(image),
      variant_(variant),
      program_(program),
      module_(module),
      ir_(module.getContext()),
      tail_(tail) {
  auto *signature = llvm::FunctionType::get(ir_.getVoidTy(), {ir_.getPtrTy()}, false);
  fn_ = llvm::Function::Create(signature,
                               tail ? llvm::Function::ExternalLinkage
                                    : llvm::Function::InternalLinkage,
                               name,
                               module_);
  fn_->addFnAttr(llvm::Attribute::NoUnwind);
  fn_->addFnAttr(llvm::Attribute::StrictFP);
  if (!tail) {
    fn_->addFnAttr(llvm::Attribute::Cold);
    fn_->addFnAttr(llvm::Attribute::NoInline);
  } else {
    fn_->setPrefixData(wide(0));
  }
  rt_ = fn_->getArg(0);
  auto *file = debug.createFile("armv7-v" + std::to_string(variant.id), "");
  auto *scope = debug.createFunction(file,
                                     name,
                                     name,
                                     file,
                                     0,
                                     debug.createSubroutineType(debug.getOrCreateTypeArray({})),
                                     0,
                                     llvm::DINode::FlagZero,
                                     llvm::DISubprogram::SPFlagDefinition);
  fn_->setSubprogram(scope);
  ir_.setIsFPConstrained(true);
}

Block *Lowering::block(const char *name) {
  return Block::Create(module_.getContext(), name, fn_);
}

void Lowering::branch(Value *valid, Block *yes, Block *no) {
  ir_.CreateCondBr(
      valid, yes, no, llvm::MDBuilder(module_.getContext()).createBranchWeights(4096, 1));
}

Value *Lowering::field(std::size_t offset) {
  return ir_.CreateConstGEP1_64(ir_.getInt8Ty(), rt_, offset);
}

Value *Lowering::load(llvm::Type *type, std::size_t offset) {
  return ir_.CreateLoad(type, field(offset));
}

void Lowering::store(Value *value, std::size_t offset) {
  ir_.CreateStore(value, field(offset));
}

// Separate local scalar slots promote to SSA across the guest control-flow
// graph. Only architecturally touched fields enter the function.
Lowering::Local &Lowering::local(std::size_t offset) {
  const auto found = locals_.find(offset);
  if (found != locals_.end()) { return found->second; }
  llvm::IRBuilderBase::InsertPointGuard save(ir_);
  ir_.SetInsertPoint(entry_, entry_->begin());
  ir_.SetCurrentDebugLocation({});
  auto *type = (offset == instructions || offset == cycles) ? ir_.getInt64Ty() : ir_.getInt32Ty();
  auto *slot = ir_.CreateAlloca(type);
  ir_.CreateStore(load(type, offset), slot);
  return locals_.emplace(offset, Local{slot, false}).first->second;
}

Value *Lowering::get(std::size_t offset) {
  auto *slot = local(offset).slot;
  return ir_.CreateLoad(slot->getAllocatedType(), slot);
}

void Lowering::put(std::size_t offset, Value *value) {
  auto &item = local(offset);
  item.dirty = true;
  ir_.CreateStore(value, item.slot);
}

Value *Lowering::reg(unsigned index) {
  return get(regs_offset + offsetof(Registers, r) + index * sizeof(std::uint32_t));
}

void Lowering::write(unsigned index, Value *value) {
  if (index == discard) { return; }
  if (index == pc) {
    destination_ = value;
    return;
  }
  if (index == sp) { value = ir_.CreateAnd(value, word(~3U)); }
  put(regs_offset + offsetof(Registers, r) + index * sizeof(std::uint32_t), value);
}

Value *Lowering::fp(unsigned index) {
  return get(regs_offset + offsetof(Registers, s) + index * sizeof(std::uint32_t));
}

void Lowering::write_fp(unsigned index, Value *value) {
  put(regs_offset + offsetof(Registers, s) + index * sizeof(std::uint32_t), value);
}

Value *Lowering::bit(Value *value, unsigned position) {
  return ir_.CreateTrunc(ir_.CreateLShr(value, position), ir_.getInt1Ty());
}

Value *Lowering::flag(std::uint32_t mask) {
  return ir_.CreateIsNotNull(ir_.CreateAnd(get(xpsr), word(mask)));
}

void Lowering::flags(std::uint32_t mask, Value *bits) {
  put(xpsr, ir_.CreateOr(ir_.CreateAnd(get(xpsr), word(~mask)), ir_.CreateAnd(bits, word(mask))));
}

Value *Lowering::condition(unsigned cond) {
  Value *test = nullptr;
  switch (cond >> 1) {
    case 0: test = flag(z_bit); break;
    case 1: test = flag(c_bit); break;
    case 2: test = flag(n_bit); break;
    case 3: test = flag(v_bit); break;
    case 4: test = ir_.CreateAnd(flag(c_bit), ir_.CreateNot(flag(z_bit))); break;
    case 5: test = ir_.CreateICmpEQ(flag(n_bit), flag(v_bit)); break;
    case 6:
      test = ir_.CreateAnd(ir_.CreateICmpEQ(flag(n_bit), flag(v_bit)), ir_.CreateNot(flag(z_bit)));
      break;
    default: return ir_.getTrue();
  }
  return (cond & 1) ? ir_.CreateNot(test) : test;
}

void Lowering::retire(unsigned count, Value *cost) {
  put(instructions, ir_.CreateAdd(get(instructions), wide(count)));
  put(cycles, ir_.CreateAdd(get(cycles), cost));
}

void Lowering::leave(Signal signal, Value *next) {
  if (signal != Signal::dispatch) {
    store(ir_.getInt8(unsigned(signal)), offsetof(Runtime, signal));
  }
  store(next, regs_offset + offsetof(Registers, r) + pc * sizeof(std::uint32_t));
  ir_.CreateBr(finish_);
}

void Lowering::edge(std::uint32_t next) {
  for (const auto &edge : image_.transitions) {
    if (edge.source_variant == variant_.id && edge.address == next) {
      leave(Signal::dispatch, word(next));
      return;
    }
  }
  if (const auto found = heads_.find(next); found != heads_.end()) {
    ir_.CreateBr(found->second);
  } else {
    leave(Signal::dispatch, word(next));
  }
}

void Lowering::guard(Value *valid, const Instruction &i, Signal error) {
  auto *ready = block("valid"), *fault = block("fault");
  branch(valid, ready, fault);
  ir_.SetInsertPoint(fault);
  leave(error, word(i.address));
  ir_.SetInsertPoint(ready);
}

void Lowering::exchange(Value *address) {
  if (!tail_) {
    leave(Signal::exchange, address);
    return;
  }
  if (!indirect_) {
    indirect_ = block("indirect");
    target_ = llvm::IRBuilder<>(indirect_).CreatePHI(ir_.getInt32Ty(), 2);
  }
  target_->addIncoming(address, ir_.GetInsertBlock());
  ir_.CreateBr(indirect_);
}

void Lowering::dispatch_indirect() {
  if (!indirect_) { return; }
  ir_.SetInsertPoint(indirect_);
  auto *external = block("external");
  destinations_ = ir_.CreateSwitch(target_, external);
  for (const auto &[address, head] : heads_) {
    const auto instruction =
        std::ranges::lower_bound(program_.instructions, address, {}, &Instruction::address);
    if (instruction->it) { continue; }
    if (std::ranges::none_of(image_.transitions, [&](const CodeTransition &edge) {
          return edge.source_variant == variant_.id && edge.address == address;
        })) {
      destinations_->addCase(word(address | 1), head);
    }
  }
  ir_.SetInsertPoint(external);
  leave(Signal::exchange, target_);
}

void Lowering::admit(std::span<const Instruction> body) {
  std::uint64_t cost = 0;
  for (const auto &i : body) { cost += i.cycles; }
  auto *fits = ir_.CreateAnd(
      ir_.CreateICmpULE(ir_.CreateAdd(get(instructions), wide(body.size())), instruction_bound_),
      ir_.CreateICmpULE(ir_.CreateAdd(get(cycles), wide(cost)), cycle_bound_));
  auto *full = block("grant"), *short_grant = block("partial");
  branch(fits, full, short_grant);
  ir_.SetInsertPoint(short_grant);
  leave(Signal::bound, word(body.front().address));
  ir_.SetInsertPoint(full);
}

void Lowering::system(const Instruction &i) {
  constexpr auto control = regs_offset + offsetof(Registers, control);
  constexpr auto other = regs_offset + offsetof(Registers, other_sp);
  constexpr auto pri = regs_offset + offsetof(Registers, primask);
  constexpr auto base = regs_offset + offsetof(Registers, basepri);
  constexpr auto fault = regs_offset + offsetof(Registers, faultmask);
  if (i.op == Op::clrex) {
    put(offsetof(Runtime, exclusive_width), word(0));
    return;
  }
  if (i.op == Op::barrier) {
    ir_.CreateFence(llvm::AtomicOrdering::SequentiallyConsistent);
    return;
  }
  auto *handler = flag(0x1ff);
  auto *privileged = ir_.CreateOr(handler, ir_.CreateNot(bit(get(control), 0)));
  auto set = [&](std::size_t offset, Value *value) {
    put(offset, ir_.CreateSelect(privileged, value, get(offset)));
  };
  if (i.op == Op::cps) {
    if (i.imm & 2) { set(pri, word(i.imm >> 4)); }
    if (i.imm & 1) { set(fault, word(i.imm >> 4)); }
    return;
  }
  auto *psp = ir_.CreateAnd(ir_.CreateNot(handler), bit(get(control), 1));
  auto *value = reg(i.n);
  if (i.op == Op::mrs) {
    Value *result = nullptr;
    switch (i.imm) {
      case 0:
      case 1:
      case 2:
      case 3:
      case 5:
      case 6:
      case 7: {
        const auto mask = ((i.imm & 4) ? 0 : nzcv | q_bit | ge) | ((i.imm & 1) ? 0x1ff : 0);
        write(i.d, ir_.CreateAnd(get(xpsr), word(mask)));
        return;
      }
      case 8:
      case 9:
        result = ir_.CreateSelect(i.imm == 8 ? psp : ir_.CreateNot(psp), get(other), reg(sp));
        break;
      case 16: result = get(pri); break;
      case 17:
      case 18: result = get(base); break;
      case 19: result = get(fault); break;
      case 20:
        write(i.d, ir_.CreateSelect(handler, ir_.CreateAnd(get(control), word(~2U)), get(control)));
        return;
      default: refuse(image_.identity, i.address, "unsupported MRS selector");
    }
    write(i.d, ir_.CreateSelect(privileged, result, word(0)));
    return;
  }
  switch (i.imm) {
    case 0:
    case 1:
    case 2:
    case 3: flags(((i.kind & 2) ? nzcv | q_bit : 0) | ((i.kind & 1) ? ge : 0), value); break;
    case 8:
    case 9: {
      auto *active = i.imm == 8 ? ir_.CreateNot(psp) : psp;
      auto *aligned = ir_.CreateAnd(value, word(~3U));
      set(other, ir_.CreateSelect(active, get(other), aligned));
      write(sp, ir_.CreateSelect(ir_.CreateAnd(privileged, active), aligned, reg(sp)));
      break;
    }
    case 16: set(pri, ir_.CreateAnd(value, word(1))); break;
    case 17: set(base, ir_.CreateAnd(value, word(255))); break;
    case 18: {
      auto *next = ir_.CreateAnd(value, word(255));
      auto *more = ir_.CreateOr(ir_.CreateIsNull(get(base)), ir_.CreateICmpULT(next, get(base)));
      set(base, ir_.CreateSelect(ir_.CreateAnd(more, ir_.CreateIsNotNull(next)), next, get(base)));
      break;
    }
    case 19: set(fault, ir_.CreateAnd(value, word(1))); break;
    case 20: {
      auto *next = ir_.CreateAnd(value, ir_.CreateSelect(handler, word(5), word(7)));
      auto *swap = ir_.CreateAnd(privileged, ir_.CreateXor(psp, bit(next, 1)));
      auto *old = reg(sp);
      write(sp, ir_.CreateSelect(swap, get(other), old));
      put(other, ir_.CreateSelect(swap, old, get(other)));
      set(control, next);
      break;
    }
    default: refuse(image_.identity, i.address, "unsupported MSR selector");
  }
}

void Lowering::operation(const Instruction &i) {
  switch (i.op) {
    case Op::invalid: refuse(image_.identity, i.address, "invalid instruction");
    case Op::bx: destination_ = reg(i.m); [[fallthrough]];
    case Op::branch:
      if (i.link) { write(lr, word(i.next() | 1)); }
      break;
    case Op::nop:
    case Op::it:
    case Op::wfi:
    case Op::wfe:
    case Op::sev:
    case Op::yield:
    case Op::svc:
    case Op::compare_branch:
    case Op::udf:
    case Op::bkpt: break;
    case Op::cps:
    case Op::mrs:
    case Op::msr:
    case Op::clrex:
    case Op::barrier: system(i); break;
    case Op::load:
    case Op::store:
    case Op::multiple:
    case Op::pair:
    case Op::exclusive:
    case Op::table:
    case Op::fp_load: memory(i); break;
    case Op::fp_data:
    case Op::fp_status:
    case Op::fp_move:
    case Op::fp_pair: vfp(i); break;
    case Op::multiply:
    case Op::long_multiply:
    case Op::parallel:
    case Op::select:
    case Op::saturate:
    case Op::qadd: dsp(i); break;
    default: arithmetic(i); break;
  }
}

void Lowering::finish(const Instruction &i) {
  if (i.op == Op::bkpt || i.op == Op::udf) {
    leave(i.op == Op::bkpt ? Signal::breakpoint : Signal::usage, word(i.address));
    return;
  }
  if (i.op == Op::branch || i.op == Op::compare_branch) {
    Value *take = i.op == Op::branch
                      ? condition(i.condition)
                      : (i.kind ? ir_.CreateIsNotNull(reg(i.n)) : ir_.CreateIsNull(reg(i.n)));
    retire(1, ir_.CreateSelect(take, wide(i.cycles), wide(1)));
    if (i.condition == 14 && i.op == Op::branch) {
      edge(i.imm);
      return;
    }
    auto *taken = block("taken"), *fall = block("fall");
    ir_.CreateCondBr(take, taken, fall);
    ir_.SetInsertPoint(taken);
    edge(i.imm);
    ir_.SetInsertPoint(fall);
    edge(i.next());
    return;
  }
  retire(1, wide(i.cycles));
  if (yield_) {
    auto *resume = block("continue"), *pause = block("yield");
    branch(ir_.CreateNot(yield_), resume, pause);
    ir_.SetInsertPoint(pause);
    if (destination_) {
      // A device load into PC still has to exchange state or unstack an
      // exception before reporting the requested instruction boundary.
      auto *target = i.op == Op::table ? ir_.CreateOr(destination_, word(1)) : destination_;
      leave(Signal::exchange, target);
    } else {
      leave(Signal::yielded, word(i.next()));
    }
    ir_.SetInsertPoint(resume);
  }
  if (i.op == Op::bx) {
    exchange(destination_);
    return;
  }
  if (destination_) {
    const bool plain = i.op == Op::mov || i.op == Op::add || i.op == Op::table;
    exchange(plain ? ir_.CreateOr(destination_, word(1)) : destination_);
    return;
  }
  switch (i.op) {
    case Op::wfi: leave(Signal::stopped, word(i.next())); break;
    case Op::wfe: leave(Signal::wait_event, word(i.next())); break;
    case Op::sev: leave(Signal::send_event, word(i.next())); break;
    case Op::yield: leave(Signal::yielded, word(i.next())); break;
    case Op::svc: leave(Signal::svc, word(i.next())); break;
    default: break;
  }
}

void Lowering::execute(const Instruction &i) {
  ir_.SetCurrentDebugLocation(
      llvm::DILocation::get(module_.getContext(), i.address + 1, 0, fn_->getSubprogram()));
  yield_ = nullptr;
  destination_ = nullptr;
  Block *skip = nullptr;
  if (i.it) {
    auto *perform = block("then");
    skip = block("else");
    ir_.CreateCondBr(condition(i.it >> 4), perform, skip);
    ir_.SetInsertPoint(perform);
  }
  if (i.op >= Op::fp_load) {
    constexpr auto control = regs_offset + offsetof(Registers, control);
    put(control, ir_.CreateOr(get(control), word(4)));
  }
  operation(i);
  auto advance = [&] {
    if (i.it || i.next_it) {
      flags(it_mask, word(((i.next_it & 3) << 25) | ((i.next_it & 252) << 8)));
    }
  };
  advance();
  finish(i);
  if (skip) {
    auto *join = block("it.next");
    if (!ir_.GetInsertBlock()->getTerminator()) { ir_.CreateBr(join); }
    ir_.SetInsertPoint(skip);
    advance();
    retire(1, wide(1));
    ir_.CreateBr(join);
    ir_.SetInsertPoint(join);
  }
}

// A short straight-line BL/BX pair forms a single admission unit. An LLVM
// switch on a materialized guest LR loses the continuation across a shared
// callee, so express the static call edge together with its known return.
// The cold path still exposes every instruction, including both transfers.
std::span<const Instruction> Lowering::leaf(const Instruction &call) const {
  if (call.op != Op::branch || !call.link || call.it) { return {}; }
  const auto &code = program_.instructions;
  auto pos = std::ranges::lower_bound(code, call.imm, {}, &Instruction::address);
  if (pos == code.end() || pos->address != call.imm) { return {}; }
  const auto start = pos;
  for (; pos != code.end() && pos - start < 16; ++pos) {
    const auto &i = *pos;
    if ((pos != start && std::prev(pos)->next() != i.address) || i.it ||
        std::ranges::any_of(image_.transitions, [&](const auto &t) {
          return t.source_variant == variant_.id && t.address == i.address;
        })) {
      return {};
    }
    if (i.op == Op::bx && !i.link && i.m == lr) { return {start, pos + 1}; }
    if (i.terminates() || i.d == lr || (i.writeback && i.n == lr)) { return {}; }
    const bool arithmetic = i.op >= Op::logic_and && i.op <= Op::multiply;
    const bool transfer = i.op == Op::load || i.op == Op::store;
    if (!arithmetic && !transfer && i.op != Op::nop) { return {}; }
  }
  return {};
}

void Lowering::emit_call(std::span<const Instruction> caller, std::span<const Instruction> callee) {
  std::vector<Instruction> group(caller.begin(), caller.end());
  group.insert(group.end(), callee.begin(), callee.end());
  admit(group);
  for (const auto &i : caller.first(caller.size() - 1)) { execute(i); }
  const auto &call = caller.back();
  write(lr, word(call.next() | 1));
  retire(1, wide(call.cycles));
  for (const auto &i : callee.first(callee.size() - 1)) { execute(i); }
  retire(1, wide(callee.back().cycles));
  edge(call.next());
  ir_.SetCurrentDebugLocation({});
}

void Lowering::emit_block(std::span<const Instruction> body) {
  if (tail_) {
    const auto target = leaf(body.back());
    if (!target.empty()) {
      emit_call(body, target);
      return;
    }
  }
  if (tail_) {
    emit_loop(body);
    admit(body);
  }
  for (const auto &i : body) { execute(i); }
  if (!ir_.GetInsertBlock()->getTerminator()) { edge(body.back().next()); }
  ir_.SetCurrentDebugLocation({});
}

llvm::Function *Lowering::emit() {
  entry_ = block("entry");
  finish_ = block("save");
  ir_.SetInsertPoint(entry_);
  read_view_ = load(ir_.getPtrTy(), offsetof(Runtime, read));
  write_view_ = load(ir_.getPtrTy(), offsetof(Runtime, write));
  auto *start = reg(pc);
  auto *missing = block("other");
  auto *dispatch = ir_.CreateSwitch(start, missing);
  if (tail_) {
    ir_.SetInsertPoint(entry_->getTerminator());
    instruction_bound_ =
        load(ir_.getInt64Ty(), offsetof(Runtime, limit) + offsetof(Progress, instructions));
    cycle_bound_ =
        load(ir_.getInt64Ty(), offsetof(Runtime, limit) + offsetof(Progress, base_cycles));
    for (auto first : program_.starts) {
      auto address = program_.instructions[first].address;
      auto *head = block("head");
      heads_.emplace(address, head);
      dispatch->addCase(word(address), head);
    }
    for (std::size_t index = 0; index < program_.starts.size(); ++index) {
      const auto first = program_.starts[index];
      const auto last = index + 1 < program_.starts.size() ? program_.starts[index + 1]
                                                           : program_.instructions.size();
      ir_.SetInsertPoint(heads_.at(program_.instructions[first].address));
      emit_block(std::span(program_.instructions).subspan(first, last - first));
    }
    dispatch_indirect();
  } else {
    ir_.SetInsertPoint(entry_->getTerminator());
    instruction_bound_ =
        load(ir_.getInt64Ty(), offsetof(Runtime, limit) + offsetof(Progress, instructions));
    cycle_bound_ =
        load(ir_.getInt64Ty(), offsetof(Runtime, limit) + offsetof(Progress, base_cycles));
    for (std::size_t index = 0; index < program_.starts.size(); ++index) {
      const auto first = program_.starts[index];
      const auto last = index + 1 < program_.starts.size() ? program_.starts[index + 1]
                                                           : program_.instructions.size();
      auto *single = block("one");
      for (auto j = first; j < last; ++j) {
        const auto &i = program_.instructions[j];
        dispatch->addCase(word(i.address), single);
        ir_.SetInsertPoint(single);
        execute(i);
        if (ir_.GetInsertBlock()->getTerminator()) { continue; }
        if (j + 1 < last) {
          auto *room = ir_.CreateAnd(ir_.CreateICmpULT(get(instructions), instruction_bound_),
                                     ir_.CreateICmpULT(get(cycles), cycle_bound_));
          single = block("one");
          auto *stop = block("end");
          ir_.CreateCondBr(room, single, stop);
          ir_.SetInsertPoint(stop);
        }
        leave(Signal::dispatch, word(i.next()));
      }
    }
    ir_.SetCurrentDebugLocation({});
  }
  ir_.SetInsertPoint(missing);
  leave(tail_ ? Signal::bound : Signal::invalid, start);
  ir_.SetInsertPoint(finish_);
  for (const auto &[offset, item] : locals_) {
    if (item.dirty) { store(get(offset), offset); }
  }
  if (tail_) {
    auto *done = block("return"), *partial = block("tail");
    auto *short_grant = ir_.CreateICmpEQ(load(ir_.getInt8Ty(), offsetof(Runtime, signal)),
                                         ir_.getInt8(unsigned(Signal::bound)));
    auto *room = ir_.CreateAnd(ir_.CreateICmpULT(get(instructions), instruction_bound_),
                               ir_.CreateICmpULT(get(cycles), cycle_bound_));
    branch(ir_.CreateNot(ir_.CreateAnd(room, short_grant)), done, partial);
    ir_.SetInsertPoint(partial);
    store(ir_.getInt8(unsigned(Signal::dispatch)), offsetof(Runtime, signal));
    ir_.SetCurrentDebugLocation(
        llvm::DILocation::get(module_.getContext(), 0, 0, fn_->getSubprogram()));
    ir_.CreateCall(tail_, {rt_});
    ir_.CreateBr(done);
    ir_.SetInsertPoint(done);
  }
  ir_.CreateRetVoid();
  return fn_;
}

namespace {
void setup_module(llvm::Module &module, llvm::DIBuilder &debug) {
  module.setTargetTriple(llvm::sys::getDefaultTargetTriple());
  auto *file = debug.createFile("armv7", "");
  debug.createCompileUnit(llvm::dwarf::DW_LANG_C_plus_plus,
                          file,
                          "armv7",
                          true,
                          "",
                          0,
                          "",
                          llvm::DICompileUnit::LineTablesOnly);
  module.addModuleFlag(llvm::Module::Warning, "Debug Info Version", llvm::DEBUG_METADATA_VERSION);
  module.addModuleFlag(llvm::Module::Warning, "Dwarf Version", 4);
}

void encode_module(const Image &image,
                   llvm::Module &module,
                   llvm::DIBuilder &debug,
                   llvm::SmallVectorImpl<char> &bytes) {
  debug.finalize();
  std::string error;
  llvm::raw_string_ostream diagnostics(error);
  if (llvm::verifyModule(module, &diagnostics)) {
    refuse(image.identity, 0, "invalid generated LLVM IR: " + error);
  }
  llvm::raw_svector_ostream stream(bytes);
  llvm::WriteBitcodeToFile(module, stream);
}
} // namespace

namespace {
void emit_unit(const Image &image,
               std::size_t index,
               const Program &program,
               llvm::Module &module,
               llvm::DIBuilder &debug) {
  const auto &variant = image.variants[image.units[index].variant];
  const auto &name = image.exports[index];
  auto *tail = Lowering(image, variant, program, module, debug, name + "_tail", nullptr).emit();
  Lowering(image, variant, program, module, debug, name, tail).emit();
}

std::vector<Program> plan(Image &image) {
  auto programs = decode(image);
  for (const auto &unit : image.units) {
    image.exports.push_back("armv7_" + image.key + "_v" +
                            std::to_string(image.variants[unit.variant].id) + "_pc" +
                            std::to_string(unit.pcs.front()));
  }
  return programs;
}
}

void lower_llvm(Image &image) {
  auto programs = plan(image);
  llvm::LLVMContext context;
  llvm::Module module(image.identity, context);
  llvm::DIBuilder debug(module);
  setup_module(module, debug);
  for (std::size_t i = 0; i < programs.size(); ++i) {
    emit_unit(image, i, programs[i], module, debug);
  }
  llvm::SmallVector<char, 0> bytes;
  encode_module(image, module, debug, bytes);
  const auto view = std::as_bytes(std::span(bytes));
  image.bitcode.assign(view.begin(), view.end());
}

void lower_units(Image &image, const NativeBuilder &builder) {
  auto programs = plan(image);
  for (std::size_t i = 0; i < programs.size(); ++i) {
    const auto &name = image.exports[i];
    if (builder.reuse && builder.reuse(builder.owner, name)) { continue; }
    llvm::LLVMContext context;
    llvm::Module module(name, context);
    llvm::DIBuilder debug(module);
    setup_module(module, debug);
    emit_unit(image, i, programs[i], module, debug);
    llvm::SmallVector<char, 0> bytes;
    encode_module(image, module, debug, bytes);
    builder.emit(builder.owner, name, std::as_bytes(std::span(bytes)));
  }
}
} // namespace armv7::detail
