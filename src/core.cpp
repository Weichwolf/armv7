// SPDX-License-Identifier: GPL-3.0-only
#include "armv7/core.hpp"

#include "escape.hpp"
#include "floating.hpp"
#include "identity.hpp"
#include "jit/image.hpp"
#include "runtime.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <unistd.h>
#include <utility>

namespace armv7 {
struct SemanticImage::Impl : detail::Image {};

SemanticImage::SemanticImage(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {}

std::span<const std::byte> SemanticImage::bitcode() const {
  return impl_->bitcode;
}

std::span<const std::byte> SemanticImage::artifact() const {
  return impl_->artifact;
}

std::span<const std::string> SemanticImage::exports() const {
  return impl_->exports;
}

std::string_view SemanticImage::identity() const {
  return impl_->identity;
}

struct NativeImage::Impl : detail::Native {};

NativeImage::NativeImage(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {}

const PreparationReport &NativeImage::report() const {
  return impl_->report;
}

namespace {
using detail::Runtime;
using detail::Signal;
constexpr unsigned sp = 13, lr = 14, pc = 15;
constexpr auto space = std::uint64_t{1} << 32, unlimited = ~std::uint64_t{0};
constexpr std::uint32_t thumb = 1U << 24, exception_mask = 511;
static_assert(std::endian::native == std::endian::little);

bool covers(const Memory::Region &region, std::uint32_t address, std::size_t length) {
  return address >= region.address && region.bytes.size() >= length &&
         address - region.address <= region.bytes.size() - length;
}

void check_views(Memory::Views views) {
  const auto page = std::size_t(sysconf(_SC_PAGESIZE));
  for (const auto &view : {views.read, views.write}) {
    if (view.data.size() != space || !view.data.data() || view.mirrored_tail.size() != page ||
        reinterpret_cast<std::uintptr_t>(view.data.data()) % page ||
        view.mirrored_tail.data() != view.data.data() + space) {
      throw std::invalid_argument(
          "armv7: a complete view needs 4 GiB and a contiguous mirrored tail");
    }
  }
}

struct History {
  std::array<int, 258> priorities{};
  unsigned depth = 0;
  std::uint32_t vector_base = 0;
  bool external = true;
};
}

Memory Memory::complete(std::span<const Region> regions, Views views) {
  check_views(views);
  return {.regions = regions, .views = views};
}

struct Snapshot::Impl {
  State state;
  History history;
};

Snapshot::Snapshot(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {}

struct Core::Impl {
  Runtime rt;
  State status;
  History history;
  Io io;
  std::vector<Memory::Region> regions;
  std::vector<std::byte *> bases;
  Memory::Views views;
  detail::Escape escape;
  bool running = false, poisoned = false, direct = false;
  std::shared_ptr<const detail::Native> binding;
  const detail::Variant *variant = nullptr;
  std::string identity = "armv7";

  struct Site {
    detail::Entry fn = nullptr;
    std::uint8_t it = 0;
  };

  struct Page {
    std::uint32_t address;
    std::vector<Site> sites;
  };

  std::vector<Page> pages;
  const Page *recent = nullptr;

  Impl(Memory memory, Io handlers) : io(handlers) {
    rt.owner = this;
    rt.access = access;
    rt.fp_status = detail::fp_status;
    rt.convert = detail::fp_convert;
    set_memory(memory);
  }

  void stopped() const {
    if (running || poisoned) { throw std::logic_error("armv7: running or terminal owner"); }
  }

  void set_memory(Memory memory) {
    stopped();
    binding.reset();
    variant = nullptr;
    recent = nullptr;
    rt.regions = nullptr;
    if (!memory.views.read.data.empty() || !memory.views.write.data.empty()) {
      check_views(memory.views);
    }
    views = memory.views;
    regions.assign(memory.regions.begin(), memory.regions.end());
    std::ranges::sort(regions, {}, &Memory::Region::address);
    std::uint64_t end = 0;
    for (const auto &region : regions) {
      if (region.bytes.empty() || region.address < end ||
          region.bytes.size() > space - region.address ||
          (region.executable && (!region.readable || region.writable))) {
        detail::refuse(identity, region.address, "invalid memory loan");
      }
      end = region.address + region.bytes.size();
    }
  }

  const Memory::Region *find(std::uint32_t address, std::size_t size) const noexcept {
    for (const auto &region : regions) {
      if (covers(region, address, size)) { return &region; }
    }
    return nullptr;
  }

  bool memory(std::uint32_t address,
              unsigned width,
              std::uint32_t &data,
              bool write,
              Runtime::Read read_fn = nullptr,
              Runtime::Write write_fn = nullptr) noexcept {
    const auto *region = find(address, width);
    if (region) {
      if (write ? !region->writable : !region->readable) { return false; }
      auto *pointer = region->bytes.data() + (address - region->address);
      if (write) {
        std::memcpy(pointer, &data, width);
      } else {
        data = 0;
        std::memcpy(&data, pointer, width);
      }
      return true;
    }
    // A device may use floating point. Preserve guest exceptions and keep
    // its rounding controls out of the callback and vice versa.
    const detail::Escape::Suspend suspension;
    if (rt.environment) { rt.environment->resume_host(); }
    bool success = false;
    if (write) {
      auto fn = write_fn ? write_fn : io.write;
      success = fn && fn(io.owner, address, width, data);
    } else {
      auto fn = read_fn ? read_fn : io.read;
      success = fn && fn(io.owner, address, width, data);
    }
    if (rt.environment) { rt.environment->apply(); }
    return success;
  }

  static std::uint64_t access(Runtime *runtime,
                              std::uint32_t address,
                              detail::Transfer transfer,
                              std::uint32_t data,
                              Runtime::Read read_fn,
                              Runtime::Write write_fn) noexcept {
    auto &owner = *static_cast<Impl *>(runtime->owner);
    const auto operation = unsigned(transfer);
    const bool write = (operation & 8) != 0;
    const unsigned width = operation & 7;
    const auto mask = ~0U >> (32U - width * 8);
    data &= mask;
    if (!owner.memory(address, width, data, write, read_fn, write_fn)) {
      const auto *where = owner.find(address, width);
      runtime->signal = write && where && where->executable ? Signal::changed : Signal::memory;
      runtime->address = address;
      runtime->writing = write;
      return std::uint64_t{2} << 32;
    }
    return (std::uint64_t{runtime->yielding} << 32) | (data & mask);
  }

  void fail(Fault::Kind kind, std::uint32_t address, std::string reason, bool writing = false) {
    status.execution = ExecutionState::fault;
    status.fault = {.kind = kind,
                    .address = address,
                    .guest_pc = rt.regs.r[pc],
                    .writing = writing,
                    .identity = identity,
                    .reason = std::move(reason),
                    .variant = variant ? variant->id : 0};
  }

  void validate_code(const detail::Variant &image) const {
    for (const auto &span : image.spans) {
      const auto *region = find(span.address, span.bytes.size());
      if (!region || !region->executable) {
        detail::refuse(identity, span.address, "missing executable storage");
      }
      auto bytes = region->bytes.subspan(span.address - region->address, span.bytes.size());
      if (!std::ranges::equal(bytes, span.bytes)) {
        detail::refuse(identity, span.address, "changed code bytes");
      }
      for (const auto &alias : regions) {
        if (!alias.writable) { continue; }
        auto a = reinterpret_cast<std::uintptr_t>(alias.bytes.data());
        auto b = reinterpret_cast<std::uintptr_t>(bytes.data());
        if (a < b + bytes.size() && b < a + alias.bytes.size()) {
          detail::refuse(identity, span.address, "writable code alias");
        }
      }
    }
  }

  void setup(const detail::Variant &image) {
    validate_code(image);
    bases.clear();
    for (const auto &layout : image.layout) {
      const auto *r = find(layout.address, layout.size);
      if (layout.device) {
        for (const auto &region : regions) {
          if (region.address < layout.address + layout.size &&
              layout.address < region.address + region.bytes.size()) {
            detail::refuse(identity, layout.address, "device window overlaps borrowed storage");
          }
        }
        bases.push_back(nullptr);
      } else {
        if (!r || layout.readable != r->readable || layout.writable != r->writable ||
            layout.executable != r->executable) {
          detail::refuse(identity, layout.address, "fixed layout differs from storage");
        }
        bases.push_back(r->bytes.data() + (layout.address - r->address));
      }
    }
    if (direct) { check_views(views); }
    rt.regions = bases.data();
    rt.read = views.read.data.data();
    rt.write = views.write.data.data();
  }

  void install(std::shared_ptr<const detail::Native> native, std::uint32_t id) {
    stopped();
    binding.reset();
    variant = nullptr;
    recent = nullptr;
    const auto &image = *native->image;
    identity = image.identity;
    const auto pos = std::ranges::find(image.variants, id, &detail::Variant::id);
    if (pos == image.variants.end()) { detail::refuse(identity, rt.regs.r[pc], "unknown variant"); }
    direct = image.options.memory_mode == CompileOptions::MemoryMode::direct;
    setup(*pos);
    pages.clear();
    const auto v = std::size_t(pos - image.variants.begin());
    for (std::size_t j = 0; j < image.units.size(); ++j) {
      const auto &unit = image.units[j];
      if (unit.variant != v) { continue; }
      for (std::size_t k = 0; k < unit.pcs.size(); ++k) {
        auto address = unit.pcs[k];
        if (pages.empty() ||
            std::uint64_t(address) > pages.back().address + pages.back().sites.size() * 2 + 4096) {
          pages.push_back({address, {}});
        }
        auto &page = pages.back();
        const auto slot = (address - page.address) / 2;
        if (slot < page.sites.size()) {
          detail::refuse(identity, address, "unordered native instruction map");
        }
        page.sites.resize(slot + 1);
        page.sites[slot] = {native->entries[j], unit.predicates[k]};
      }
    }
    variant = &*pos;
    binding = std::move(native);
  }

  Site site(std::uint32_t address) {
    if ((address & 1) != 0) { return {}; }
    if (!recent || (address - recent->address) / 2 >= recent->sites.size()) {
      const auto pos = std::ranges::upper_bound(pages, address, {}, &Page::address);
      if (pos == pages.begin()) { return {}; }
      recent = &*std::prev(pos);
      if ((address - recent->address) / 2 >= recent->sites.size()) { return {}; }
    }
    return recent->sites[(address - recent->address) / 2];
  }

  State inspect() const {
    auto state = status;
    state.registers = rt.regs;
    state.progress = rt.progress;
    state.exclusive_address = rt.exclusive_address;
    state.exclusive_width = rt.exclusive_width;
    return state;
  }

  bool transfer() {
    if (status.transition_pending) {
      if (variant->id != status.transition.destination_variant) {
        status.execution = ExecutionState::transfer;
        return true;
      }
      status.transition_pending = false;
      status.transition = {};
      status.execution = ExecutionState::ready;
      history.external = true;
    }
    if (!binding->transitions.empty() && !history.external) {
      const auto edges = binding->transitions_at(variant->id, rt.regs.r[pc]);
      if (!edges.empty()) {
        status.transition_pending = true;
        status.transition = edges.front();
        status.execution = ExecutionState::transfer;
        return true;
      }
    }
    return false;
  }

  bool word(std::uint32_t address, std::uint32_t &data, bool writing) {
    if (!(address & 3) && memory(address, 4, data, writing)) { return true; }
    fail(Fault::Kind::memory, address, "exception or vector access refused", writing);
    return false;
  }

  bool ready(InterruptRequest req) const {
    if (status.execution == ExecutionState::fault || status.transition_pending || !binding ||
        req.number < 2 || req.number > 511 || history.depth >= history.priorities.size()) {
      return false;
    }
    if (req.number == 2) { return status.priority > -2; }
    if (rt.regs.faultmask) { return false; }
    if (req.number == 3) { return status.priority > -1; }
    return !rt.regs.primask && req.priority >= 0 && req.priority < status.priority &&
           (!rt.regs.basepri || unsigned(req.priority) < rt.regs.basepri);
  }

  void interrupt(InterruptRequest req) {
    auto &r = rt.regs;
    const auto vector_base = req.vector_base ? req.vector_base : history.vector_base;
    auto vector = vector_base + req.number * 4;
    const auto &vectors = binding->image->vectors;
    if (!vectors.empty() && std::ranges::find(vectors, vector) == vectors.end()) {
      fail(Fault::Kind::unprepared, vector, "undeclared exception vector");
      return;
    }
    std::uint32_t address = 0;
    if (!word(vector, address, false)) { return; }
    if (!(address & 1) || !site(address & ~1U).fn) {
      fail(Fault::Kind::unprepared, address, "exception handler is not a prepared Thumb entry");
      return;
    }
    const bool handler = (r.xpsr & exception_mask) != 0, process = !handler && (r.control & 2);
    const bool floating = (r.control & 4) != 0;
    const auto stack = (r.r[sp] - (floating ? 104 : 32)) & ~7U;
    std::array frame{r.r[0],
                     r.r[1],
                     r.r[2],
                     r.r[3],
                     r.r[12],
                     r.r[lr],
                     r.r[pc],
                     (r.xpsr & ~512U) | ((r.r[sp] & 4) << 7)};
    for (unsigned j = 0; j < 8; ++j) {
      if (!word(stack + j * 4, frame[j], true)) { return; }
    }
    if (floating) {
      for (unsigned j = 0; j < 16; ++j) {
        if (!word(stack + 32 + j * 4, r.s[j], true)) { return; }
      }
      if (!word(stack + 96, r.fpscr, true)) { return; }
    }
    r.r[sp] = stack;
    if (process) { std::swap(r.r[sp], r.other_sp); }
    r.r[lr] = (handler ? 0xfffffff1U : process ? 0xfffffffdU : 0xfffffff9U) ^ (floating ? 16U : 0);
    r.r[pc] = address & ~1U;
    r.xpsr = (r.xpsr & ~(exception_mask | 0x0600fc00U)) | thumb | req.number;
    r.control &= ~6U;
    history.priorities[history.depth++] = status.priority;
    status.priority = req.number == 2 ? -2 : req.number == 3 ? -1 : req.priority;
    rt.progress.base_cycles += floating ? 30 : 12;
    rt.exclusive_width = 0;
    status.execution = ExecutionState::ready;
    history.external = false;
  }

  void exception_return(std::uint32_t code) {
    if (!history.depth || (code & 0xffffffe0) != 0xffffffe0 ||
        ((code & 15) != 1 && (code & 15) != 9 && (code & 15) != 13)) {
      fail(Fault::Kind::usage, code, "invalid EXC_RETURN");
      return;
    }
    auto &r = rt.regs;
    const bool process = (code & 4) != 0, floating = (code & 16) == 0;
    const auto stack = process ? r.other_sp : r.r[sp];
    std::array<std::uint32_t, 8> frame{};
    for (unsigned j = 0; j < 8; ++j) {
      if (!word(stack + j * 4, frame[j], false)) { return; }
    }
    if (!(frame[7] & thumb) || ((frame[7] & exception_mask) == 0) != bool(code & 8)) {
      fail(Fault::Kind::usage, code, "inconsistent exception frame");
      return;
    }
    if (floating) {
      for (unsigned j = 0; j < 16; ++j) {
        if (!word(stack + 32 + j * 4, r.s[j], false)) { return; }
      }
      if (!word(stack + 96, r.fpscr, false)) { return; }
    }
    if (process) { std::swap(r.r[sp], r.other_sp); }
    r.r[sp] = (stack + (floating ? 104 : 32)) | ((frame[7] >> 7) & 4);
    std::copy_n(frame.begin(), 4, r.r.begin());
    r.r[12] = frame[4];
    r.r[lr] = frame[5];
    r.r[pc] = frame[6] & ~1U;
    if ((r.xpsr & exception_mask) != 2) { r.faultmask = 0; }
    r.xpsr = frame[7] & ~512U;
    r.control = (r.control & 1) | (process ? 2 : 0) | (floating ? 4 : 0);
    status.priority = history.priorities[--history.depth];
    rt.progress.base_cycles += floating ? 28 : 10;
    rt.exclusive_width = 0;
  }

  void host_failure(Progress before) {
    const auto fault = escape.fault();
    const auto &sites = binding->fault_sites;
    auto pos = std::ranges::upper_bound(sites, fault.native_pc, {}, &detail::FaultSite::address);
    if (pos != sites.begin()) {
      const auto &s = *std::prev(pos);
      if (fault.native_pc - s.address < s.size) { rt.regs.r[pc] = s.guest_pc; }
    }
    fail(Fault::Kind::memory, fault.address, "host protection fault in direct view", fault.writing);
    poisoned = true;
    rt.progress = before;
  }

  void handle() {
    auto &address = rt.regs.r[pc];
    switch (rt.signal) {
      case Signal::dispatch:
      case Signal::bound: break;
      case Signal::exchange:
        if ((rt.regs.xpsr & exception_mask) && (address >> 28) == 15) {
          if (rt.environment) { rt.environment->sync(); }
          exception_return(address);
          if (rt.environment) { rt.environment->apply(); }
        } else if (address & 1) {
          address &= ~1U;
        } else {
          fail(Fault::Kind::usage, address, "branch requires Thumb state");
        }
        if (rt.yielding && status.execution == ExecutionState::ready) {
          status.execution = ExecutionState::yielded;
        }
        break;
      case Signal::stopped: status.execution = ExecutionState::stopped; break;
      case Signal::wait_event:
        if (status.event) {
          status.event = false;
        } else {
          status.execution = ExecutionState::stopped;
        }
        break;
      case Signal::send_event: status.event = true; break;
      case Signal::yielded: status.execution = ExecutionState::yielded; break;
      case Signal::svc:
        if (ready({11, 0, 0})) {
          if (rt.environment) { rt.environment->sync(); }
          interrupt({11, 0, 0});
        } else {
          fail(Fault::Kind::usage, address, "SVCall cannot preempt current execution");
        }
        break;
      case Signal::changed:
        fail(Fault::Kind::changed_code, rt.address, "write to executable storage", true);
        break;
      case Signal::memory:
        fail(Fault::Kind::memory, rt.address, "bus access refused", rt.writing);
        break;
      case Signal::usage:
        fail(Fault::Kind::usage, address, "undefined instruction, alignment or division trap");
        break;
      case Signal::breakpoint: fail(Fault::Kind::breakpoint, address, "breakpoint"); break;
      default: fail(Fault::Kind::unprepared, address, "missing prepared instruction"); break;
    }
  }

  void execute(Progress before) {
    if (status.execution == ExecutionState::yielded) { status.execution = ExecutionState::ready; }
    if (status.execution == ExecutionState::fault || status.execution == ExecutionState::stopped) {
      return;
    }
    if (!binding) {
      fail(Fault::Kind::unprepared, rt.regs.r[pc], "no installed image");
      return;
    }
    if (transfer()) { return; }
    detail::Floating environment(rt, binding->image->floating);
    if (direct) {
      // One protected interval for the owner run. Only a fault inside
      // linked native text can escape. Synchronous I/O suspends the guard.
      auto invoke = [](Runtime *runtime) { static_cast<Impl *>(runtime->owner)->dispatch(); };
      if (!escape.invoke(
              invoke, rt, binding->text_ranges, space + views.read.mirrored_tail.size())) {
        host_failure(before);
      }
    } else {
      dispatch();
    }
  }

  void dispatch() {
    while (rt.progress.instructions < rt.limit.instructions &&
           rt.progress.base_cycles < rt.limit.base_cycles) {
      auto address = rt.regs.r[pc];
      if (history.external) {
        if (std::ranges::find(variant->entries, address) == variant->entries.end()) {
          fail(Fault::Kind::unprepared, address, "not a declared external entry");
          break;
        }
        history.external = false;
      }
      const auto location = site(address);
      if (!location.fn) {
        fail(Fault::Kind::unprepared, address, "undeclared instruction address");
        break;
      }
      const auto status_bits = rt.regs.xpsr;
      if (!(status_bits & thumb) ||
          (((status_bits >> 25) & 3) | ((status_bits >> 8) & 252)) != location.it) {
        fail(Fault::Kind::usage, address, "invalid Thumb or IT state");
        break;
      }
      rt.signal = Signal::dispatch;
      rt.yielding = 0;
      location.fn(&rt);
      handle();
      if (status.execution != ExecutionState::ready || transfer()) { break; }
    }
  }

  RunResult run(Progress limit) {
    stopped();

    struct Running {
      bool &active;

      explicit Running(bool &flag) : active(flag) { active = true; }

      ~Running() { active = false; }
    } executing(running);

    const auto before = rt.progress;
    rt.limit = limit;
    execute(before);
    return {status.execution,
            {rt.progress.instructions - before.instructions,
             rt.progress.base_cycles - before.base_cycles},
            status.fault};
  }
};

Core::Core(Memory memory, Io io) : impl_(std::make_unique<Impl>(memory, io)) {}

Core::~Core() = default;

bool Core::host_fault(std::uintptr_t address, bool writing, std::uintptr_t native_pc) noexcept {
  return detail::Escape::host_fault(address, writing, native_pc);
}

std::string_view Core::compiler_identity() noexcept {
  return detail::compiler_identity;
}

SemanticImage Core::lower(const CodeImage &image, const CompileOptions &options) {
  auto result = std::make_shared<SemanticImage::Impl>();
  static_cast<detail::Image &>(*result) = detail::describe(image, options);
  detail::lower_llvm(*result);
  detail::pack(*result, image);
  return SemanticImage(std::move(result));
}

SemanticImage Core::load(const CodeImage &image,
                         const CompileOptions &options,
                         std::span<const std::byte> artifact) {
  auto result = std::make_shared<SemanticImage::Impl>();
  static_cast<detail::Image &>(*result) = detail::unpack(image, options, artifact);
  return SemanticImage(std::move(result));
}

NativeImage Core::bind(const SemanticImage &image, const NativeSymbols &symbols) {
  auto result = std::make_shared<NativeImage::Impl>();
  static_cast<detail::Native &>(*result) = detail::native_bind(image.impl_, symbols);
  return NativeImage(std::move(result));
}

NativeImage Core::compile(const CodeImage &image, const CompileOptions &options) {
  const auto start = std::chrono::steady_clock::now();
  auto semantic = lower(image, options);
  auto result = std::make_shared<NativeImage::Impl>();
  try {
    static_cast<detail::Native &>(*result) = detail::native_compile(semantic.impl_);
  } catch (const std::runtime_error &error) { detail::refuse(image.identity, 0, error.what()); }
  result->report.seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  return NativeImage(std::move(result));
}

NativeImage
Core::compile(const CodeImage &image, const CompileOptions &options, const NativeBuilder &builder) {
  if (builder.emit == nullptr || builder.finish == nullptr) {
    detail::refuse(image.identity, 0, "incomplete native builder");
  }
  const auto start = std::chrono::steady_clock::now();
  auto lowered = std::make_shared<detail::Image>(detail::describe(image, options));
  detail::lower_units(*lowered, builder);
  const auto symbols = builder.finish(builder.owner, lowered->exports);
  auto result = std::make_shared<NativeImage::Impl>();
  static_cast<detail::Native &>(*result) = detail::native_bind(std::move(lowered), symbols);
  result->report.seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  return NativeImage(std::move(result));
}

PreparationReport Core::install(const NativeImage &image, std::uint32_t variant) {
  impl_->install(image.impl_, variant);
  return image.report();
}

Registers Core::registers() const {
  return impl_->rt.regs;
}

void Core::set_registers(const Registers &registers) {
  impl_->stopped();
  impl_->rt.regs = registers;
  impl_->history.external = true;
  impl_->rt.exclusive_width = 0;
  impl_->status.execution = ExecutionState::ready;
  impl_->status.fault = {};
  impl_->status.transition_pending = false;
  impl_->status.transition = {};
}

State Core::state() const {
  return impl_->inspect();
}

Snapshot Core::save() const {
  impl_->stopped();
  return Snapshot(std::make_shared<Snapshot::Impl>(Snapshot::Impl{state(), impl_->history}));
}

void Core::restore(const Snapshot &snapshot) {
  impl_->stopped();
  impl_->status = snapshot.impl_->state;
  impl_->history = snapshot.impl_->history;
  auto &rt = impl_->rt;
  rt.regs = impl_->status.registers;
  rt.progress = impl_->status.progress;
  rt.exclusive_address = impl_->status.exclusive_address;
  rt.exclusive_width = impl_->status.exclusive_width;
}

void Core::set_memory(Memory memory) {
  impl_->set_memory(memory);
}

RunResult Core::run(std::uint64_t budget) {
  const auto base = impl_->rt.progress.instructions;
  return impl_->run({base + std::min(budget, unlimited - base), unlimited});
}

RunResult Core::run_until(std::uint64_t deadline) {
  return impl_->run({unlimited, deadline});
}

void Core::request_yield() {
  impl_->rt.yielding = 1;
}

bool Core::interrupt_ready(InterruptRequest request) const {
  return impl_->ready(request);
}

void Core::interrupt(InterruptRequest request) {
  impl_->stopped();
  if (!impl_->ready(request)) {
    throw std::logic_error("armv7: exception is masked, invalid or not ready");
  }
  impl_->interrupt(request);
}

void Core::reset(std::uint32_t vector) {
  impl_->stopped();
  impl_->status = {};
  impl_->history = {};
  impl_->history.vector_base = vector;
  auto &rt = impl_->rt;
  rt.regs = {};
  rt.progress = {};
  rt.exclusive_width = rt.exclusive_address = 0;
  if (!impl_->word(vector, rt.regs.r[sp], false) ||
      !impl_->word(vector + 4, rt.regs.r[pc], false)) {
    return;
  }
  rt.regs.r[sp] &= ~3U;
  rt.regs.r[lr] = ~0U;
  if (!(rt.regs.r[pc] & 1)) {
    impl_->fail(Fault::Kind::usage, rt.regs.r[pc], "reset requires Thumb state");
    return;
  }
  rt.regs.r[pc] &= ~1U;
}

void Core::resume_from_stop() {
  impl_->stopped();
  if (impl_->status.execution == ExecutionState::stopped) {
    impl_->status.execution = ExecutionState::ready;
  }
}
} // namespace armv7
