// SPDX-License-Identifier: GPL-3.0-only
#include "program.hpp"

#include <algorithm>
#include <cfenv>
#include <future>

namespace {
using namespace armv7;
using fixture::check;
using fixture::Machine;
constexpr auto base = Machine::base, origin = Machine::origin;
constexpr std::uint64_t variant_id = 7;

template <class F> void rejects(F test, std::string_view message) {
  try {
    test();
  } catch (const std::runtime_error &error) {
    auto what = std::string_view(error.what());
    check(what.contains("authored") && what.contains("0x"), "diagnostic identity");
    return;
  }
  throw std::runtime_error(std::string(message));
}

void artifacts() {
  Machine m("bus");
  auto second = std::async(std::launch::async, [&] { return Core::lower(m.image); });
  auto ir = Core::lower(m.image);
  check(ir.identity() == m.image.identity && !ir.exports().empty(),
        "semantic identity and exports");
  auto concurrent = second.get();
  check(std::ranges::equal(ir.artifact(), concurrent.artifact()),
        "deterministic concurrent lowering");
  auto loaded = Core::load(m.image, {}, ir.artifact());
  check(std::ranges::equal(ir.bitcode(), loaded.bitcode()) &&
            std::ranges::equal(ir.exports(), loaded.exports()),
        "artifact roundtrip");
  rejects([&] { (void)Core::bind(ir, {}); }, "absent native symbols");
  auto changed = std::vector<std::byte>(ir.artifact().begin(), ir.artifact().end());
  changed.back() ^= std::byte{1};
  rejects([&] { (void)Core::load(m.image, {}, changed); }, "corrupt artifact");
  CompileOptions options;
  options.trap_unaligned = true;
  rejects([&] { (void)Core::load(m.image, options, ir.artifact()); }, "stale options");
  const auto native = Core::compile(m.image);
  m.code[0] ^= std::byte{1};
  rejects([&] { (void)Core::load(m.image, {}, ir.artifact()); }, "changed code cache hit");
  rejects([&] { (void)m.cpu.install(native, variant_id); }, "changed code install");
  m.code[0] ^= std::byte{1};
  m.regions[1].writable = false;
  m.cpu.set_memory({m.regions});
  rejects([&] { (void)m.cpu.install(native, variant_id); }, "wrong permissions install");
  m.regions[1].writable = true;
  m.cpu.set_memory({m.regions});
  m.start();
  auto before = m.cpu.state();
  (void)m.cpu.install(native, variant_id);
  check(before == m.cpu.state(), "install must preserve state");
  m.cpu.set_memory({m.regions});
  check(m.cpu.run(1).fault.kind == Fault::Kind::unprepared, "rebind revokes code");
  m.span.bytes = std::span(m.code).first(1);
  rejects([&] { (void)Core::lower(m.image); }, "truncated instruction");
  m.code[0] = std::byte{0};
  m.code[1] = std::byte{0xf8};
  m.span.bytes = std::span(m.code).first(2);
  rejects([&] { (void)Core::lower(m.image); }, "truncated long instruction");
  m.code[0] = std::byte{0xff};
  m.code[1] = std::byte{0xff};
  m.span.bytes = m.code;
  rejects([&] { (void)Core::lower(m.image); }, "unavailable coprocessor");
}

void bounds() {
  Machine m("bounds");
  m.install();
  for (unsigned j = 0; j < 32; ++j) {
    const auto value = j * 0x9e3779b9U;
    std::memcpy(m.ram.data() + sizeof(value) * j, &value, 4);
  }
  const auto original = m.ram;
  Registers initial;
  initial.r[0] = 128;
  initial.r[1] = base + 124;
  initial.r[2] = base + 128;
  m.start(initial);
  auto start = m.cpu.save();
  for (auto count : {0U, 1U, 4U, 5U, 6U, 17U, 33U, 91U, 159U, 160U, 161U, 162U, 163U}) {
    m.cpu.restore(start);
    std::ranges::copy(original, m.ram.begin());
    auto result = m.cpu.run(count);
    auto fast = m.cpu.state();
    auto memory = m.ram;
    check(result.progress.instructions == count, "partial loop instruction count");
    m.cpu.restore(start);
    std::ranges::copy(original, m.ram.begin());
    for (unsigned j = 0; j < count; ++j) { (void)m.cpu.run(1); }
    check(m.cpu.state() == fast && m.ram == memory, "partial loop state");
    if (count == 163) {
      check(fast.registers.r[7] == 53 && fast.execution == ExecutionState::stopped,
            "predicated post-loop");
      for (unsigned j = 0; j < 32; ++j) {
        check(m.read(128 + 4 * j) == m.read(124 - 4 * j), "copy stride");
      }
    }
  }
  for (auto deadline : {0U, 1U, 2U, 3U, 8U, 9U, 10U, 135U, 141U, 285U, 288U}) {
    m.cpu.restore(start);
    std::ranges::copy(original, m.ram.begin());
    auto elapsed = m.cpu.run_until(deadline);
    auto fast = m.cpu.state();
    const auto memory = m.ram;
    check(elapsed.progress.base_cycles >= deadline && elapsed.progress.base_cycles < deadline + 3,
          "deadline crossing");
    m.cpu.restore(start);
    std::ranges::copy(original, m.ram.begin());
    while (m.cpu.state().progress.base_cycles < deadline) { (void)m.cpu.run(1); }
    check(m.cpu.state() == fast && m.ram == memory, "deadline instruction state");
  }
}

struct Device {
  Core *cpu = nullptr;
  unsigned reads = 0, writes = 0;
  std::uint32_t data = 0;
  bool refuse = false;

  static bool read(void *p, std::uint32_t address, unsigned width, std::uint32_t &value) noexcept {
    auto &device = *static_cast<Device *>(p);
    ++device.reads;
    if (device.refuse || address != 0x50000000 || width != 4 ||
        device.cpu->registers().r[15] != origin + 2 ||
        device.cpu->state().progress.instructions != 1) {
      return false;
    }
    value = 39;
    device.cpu->request_yield();
    return true;
  }

  static bool write(void *p, std::uint32_t address, unsigned width, std::uint32_t value) noexcept {
    auto &device = *static_cast<Device *>(p);
    ++device.writes;
    device.data = value;
    return address == 0x50000004 && width == sizeof(value);
  }
};

void io() {
  Device device;
  Machine m("bus", {&device, &Device::read, &Device::write});
  device.cpu = &m.cpu;
  m.install();
  Registers r;
  r.r[0] = 0x50000000;
  r.r[2] = r.r[0] + 4;
  m.start(r);
  auto start = m.cpu.save();
  auto result = m.cpu.run(10);
  check(result.execution == ExecutionState::yielded && result.progress == Progress{2, 3} &&
            m.cpu.registers().r[1] == 39 && !device.writes,
        "synchronous yield");
  check(m.cpu.run(8).execution == ExecutionState::stopped && device.data == 42 &&
            device.writes == 1,
        "continued write");
  m.cpu.restore(start);
  device.refuse = true;
  auto failure = m.cpu.run(10);
  check(failure.fault.address == 0x50000000 && failure.fault.guest_pc == origin + 2 &&
            failure.progress.instructions == 1,
        "refused read");
  auto failed = m.cpu.save();
  m.cpu.restore(start);
  m.cpu.restore(failed);
  check(m.cpu.run(9).fault == failure.fault && device.reads == 2, "latched fault restoration");
  r.r[0] = base;
  r.r[2] = origin;
  m.cpu.restore(start);
  m.start(r);
  check(m.cpu.run(10).fault.kind == Fault::Kind::changed_code &&
            m.cpu.registers().r[15] == origin + 6,
        "executable write refusal");
}

void floating_io() {
  const auto read = [](void *, std::uint32_t, unsigned, std::uint32_t &value) noexcept {
    value = std::fegetround() == FE_TONEAREST;
    std::feraiseexcept(FE_INVALID);
    std::fesetround(FE_DOWNWARD);
    return true;
  };
  Machine m("fp_bus", {nullptr, read, nullptr});
  m.install();
  Registers input;
  input.r[0] = 0x50000000;
  input.r[2] = 1 << 22; // toward +infinity
  input.s[0] = 0x3f800000;
  input.s[4] = 0x3fa00000;
  m.start(input);
  std::fenv_t host{};
  std::fegetenv(&host);
  std::feclearexcept(FE_ALL_EXCEPT);
  std::fesetround(FE_TONEAREST);
  const auto result = m.cpu.run(10);
  const auto flags = std::fetestexcept(FE_ALL_EXCEPT), mode = std::fegetround();
  std::fesetenv(&host);
  const auto r = m.cpu.registers();
  check(result.execution == ExecutionState::stopped && r.r[1] == 1, "device rounding mode");
  check(r.s[3] == 2 && r.r[3] == 0x400012, "guest rounding and cumulative exceptions");
  check(!flags && mode == FE_TONEAREST, "host floating environment");
}

void vectors() {
  Machine m("vector");
  const std::array exceptions{base + 64, base + 68};
  m.image.interrupt_vectors = exceptions;
  auto put = [&](unsigned offset, std::uint32_t value) {
    std::memcpy(m.ram.data() + offset, &value, 4);
  };
  constexpr std::uint32_t stack = base + 0xfffc;
  put(0, stack);
  put(4, origin + 1);
  put(64, origin + 17);
  put(68, origin + 17);
  m.install();
  m.cpu.reset(base);
  InterruptRequest irq{16, 64, base}, urgent{17, 32, base};
  check(m.cpu.registers().r[13] == stack && m.cpu.interrupt_ready(irq), "vector reset");
  (void)m.cpu.run(1);
  check(!m.cpu.interrupt_ready(irq), "CPSID I");
  (void)m.cpu.run(3);
  auto interrupted = m.cpu.state();
  check(m.cpu.interrupt_ready(irq) && (interrupted.registers.xpsr & 0xfc00) == 0x800,
        "interrupt in IT block");
  m.cpu.interrupt(irq);
  auto entry = m.cpu.state();
  check(entry.registers.r[13] == stack - 36 && entry.registers.r[14] == 0xfffffff9 &&
            (entry.registers.xpsr & 511) == 16 &&
            entry.progress.base_cycles == interrupted.progress.base_cycles + 12,
        "aligned exception frame");
  check(!m.cpu.interrupt_ready(irq) && m.cpu.interrupt_ready(urgent), "priority nesting");
  auto saved = m.cpu.save();
  m.cpu.interrupt(urgent);
  (void)m.cpu.run(3);
  check(m.cpu.state().priority == 64 && m.cpu.registers().r[4] == 1, "return to outer handler");
  m.cpu.restore(saved);
  (void)m.cpu.run(3);
  auto returned = m.cpu.registers();
  check(returned.r[0] == 0 && returned.r[4] == 1 && returned.r[13] == stack &&
            returned.r[15] == origin + 8 && returned.xpsr == interrupted.registers.xpsr,
        "restore interrupt frame and IT continuation");
  check(m.cpu.run(30).execution == ExecutionState::stopped && m.cpu.registers().r[1] == 42,
        "resume after IT");
  m.cpu.resume_from_stop();
  check(m.cpu.run(30).execution == ExecutionState::stopped && m.cpu.registers().r[1] == 43,
        "wake without entry");

  auto regs = Registers{};
  regs.r[15] = origin;
  regs.r[13] = stack - 4;
  regs.other_sp = stack - 1024;
  regs.control = 6;
  regs.s[3] = 0x3f800000;
  regs.fpscr = 0x07000010;
  regs.basepri = 64;
  m.cpu.set_registers(regs);
  check(!m.cpu.interrupt_ready(irq) && m.cpu.interrupt_ready(urgent), "BASEPRI threshold");
  m.cpu.interrupt(urgent);
  check(m.cpu.registers().r[14] == 0xffffffed && m.cpu.registers().r[13] == regs.other_sp &&
            m.cpu.registers().other_sp == regs.r[13] - 104,
        "process FP frame and MSP");
  put(regs.r[13] - 104 - base + 32 + 12, 0x40000000);
  (void)m.cpu.run(3);
  auto restored = m.cpu.registers();
  check(restored.s[3] == 0x40000000 && restored.control == 6 && restored.fpscr == regs.fpscr &&
            restored.other_sp == regs.other_sp && restored.r[13] == regs.r[13],
        "extended frame restoration");

  Machine events("events");
  events.install();
  events.start();
  check(events.cpu.run(20).progress.instructions == 3 &&
            events.cpu.state().execution == ExecutionState::stopped,
        "event consumed once");
  events.cpu.resume_from_stop();
  check(events.cpu.run(20).execution == ExecutionState::yielded &&
            events.cpu.run(20).execution == ExecutionState::stopped,
        "yield and sleep");
}

void system_registers() {
  Machine m("system");
  const auto handler = origin + std::uint32_t(m.code.size()) - 12;
  const std::uint32_t vector = handler | 1;
  std::memcpy(m.ram.data() + 44, &vector, 4);
  std::uint32_t sp = base + 0x10000, start = origin + 1;
  std::memcpy(m.ram.data(), &sp, 4);
  std::memcpy(m.ram.data() + 4, &start, 4);
  m.install();
  m.cpu.reset(base);
  auto r = m.cpu.registers();
  r.r[1] = base + 0x8000;
  m.cpu.set_registers(r);
  check(m.cpu.run(100).execution == ExecutionState::stopped, "SVC return");
  r = m.cpu.registers();
  check(r.r[0] == sp && r.r[3] == r.r[1] && r.r[4] == sp, "stack selection");
  check(r.r[5] == 64 && r.r[6] == 32 && r.basepri == 32, "BASEPRI_MAX");
  check(!r.primask && !r.r[7] && r.control == 3, "unprivileged masks");
  check(r.r[8] == 11 && r.r[9] == 1 && r.r[10] == 0xfffffffd, "SVC handler");
}

void traps() {
  Machine m("traps");
  Registers input;
  input.r[0] = base + 1;
  input.r[1] = 123;
  m.ram[1] = std::byte{77};
  m.install();
  m.start(input);
  check(m.cpu.run(3).execution == ExecutionState::stopped && !m.cpu.registers().r[3] &&
            m.cpu.registers().r[4] == 77,
        "unaligned load and default division by zero");
  m.install({.callbacks = {}, .trap_divide_by_zero = true});
  m.start(input);
  auto fault = m.cpu.run(3);
  check(fault.fault.kind == Fault::Kind::usage && fault.fault.guest_pc == origin &&
            !fault.progress.instructions,
        "divide trap boundary");
  m.install({.callbacks = {}, .trap_unaligned = true});
  m.start(input);
  fault = m.cpu.run(3);
  check(fault.fault.kind == Fault::Kind::usage && fault.fault.guest_pc == origin + 4 &&
            fault.progress.instructions == 1,
        "unaligned trap boundary");
}

void remote() {
  constexpr auto endpoint = 0x50000000U;

  struct Port {
    Core *cpu = nullptr;
    unsigned count = 0;

    static bool
    read(void *owner, std::uint32_t address, unsigned width, std::uint32_t &value) noexcept {
      auto &port = *static_cast<Port *>(owner);
      if (address != endpoint || width != 4 || ++port.count == 3) { return false; }
      value = port.count == 1 ? 0 : 27;
      port.cpu->request_yield();
      return true;
    }
  } port;

  Machine m("remote", {&port, Port::read, nullptr});
  port.cpu = &m.cpu;
  m.install();
  Registers start;
  start.r[0] = endpoint;
  start.r[4] = 3;
  m.start(start);
  const auto entry = origin + std::uint32_t(m.code.size()) - 8;
  for (unsigned turn = 0; turn < 2; ++turn) {
    auto result = m.cpu.run(500);
    auto r = m.cpu.registers().r;
    check(result.execution == ExecutionState::yielded && r[15] == entry + 2 &&
              r[14] == origin + 254 * 2 + 5 && r[4] == 3 - turn && r[2] == 27 * turn && !r[3] &&
              port.count == turn + 1,
          "yield within remote callee");
  }
  auto fault = m.cpu.run(100).fault;
  auto r = m.cpu.registers().r;
  check(fault.kind == Fault::Kind::memory && fault.guest_pc == entry && fault.address == endpoint &&
            r[3] == 27 && r[4] == 1 && port.count == 3,
        "remote callee fault and both return paths");
}

void transfers() {
  constexpr auto edge = base + 0x10000;

  struct Port {
    Core *cpu = nullptr;
    unsigned reads = 0, writes = 0;
    std::uint32_t value = 0;
    bool refuse = false;

    static bool
    read(void *owner, std::uint32_t address, unsigned width, std::uint32_t &data) noexcept {
      auto &p = *static_cast<Port *>(owner);
      ++p.reads;
      data = p.value + 1;
      return address == edge && width == 4 && !p.refuse;
    }

    static bool
    write(void *owner, std::uint32_t address, unsigned width, std::uint32_t data) noexcept {
      auto &p = *static_cast<Port *>(owner);
      ++p.writes;
      if (address != edge || width != sizeof(data) || p.refuse) { return false; }
      p.value = data;
      p.cpu->request_yield();
      return true;
    }
  } port;

  Machine m("transfers", {&port, Port::read, Port::write});
  port.cpu = &m.cpu;
  m.install();
  Registers r;
  r.r[0] = r.r[1] = edge - 4;
  r.r[2] = 7;
  r.r[3] = 19;
  m.start(r);
  auto start = m.cpu.save();
  auto stopped = m.cpu.run(20);
  check(stopped.execution == ExecutionState::yielded && stopped.progress == Progress{1, 3} &&
            port.writes == 1 && !port.reads && port.value == 19 && m.read(0xfffc) == 7 &&
            m.cpu.registers().r[0] == edge + 4,
        "split multiple store yields once after writeback");
  auto resume = m.cpu.save();
  auto result = m.cpu.run(20);
  auto &cpu = m.cpu;
  check(result.execution == ExecutionState::stopped && port.reads == 1 &&
            cpu.registers().r[1] == edge + 4 && cpu.registers().r[4] == 7 &&
            cpu.registers().r[5] == 20,
        "split multiple load");
  port.refuse = true;
  cpu.restore(resume);
  auto fault = cpu.run(20).fault;
  check(fault.guest_pc == origin + 2 && !fault.writing && fault.address == edge &&
            cpu.registers().r[4] == 7 && cpu.registers().r[5] == 0 &&
            cpu.registers().r[1] == edge - 4,
        "fault on second load leaves first register and suppresses writeback");
  cpu.restore(start);
  std::ranges::fill(m.ram, std::byte{});
  fault = cpu.run(20).fault;
  check(fault.guest_pc == origin && fault.writing && fault.address == edge &&
            cpu.registers().r[0] == edge - 4 && m.read(0xfffc) == 7 && port.writes == 2,
        "fault on second store leaves first word and suppresses writeback");
  cpu.restore(start);
  r.r[0] = base + 2;
  m.start(r);
  check(cpu.run(20).fault.kind == Fault::Kind::usage && m.read(0) == 0 && port.writes == 2,
        "unaligned multiple store");
}

void load_pc() {
  struct Source {
    Core *cpu = nullptr;
    std::uint32_t target = origin + 5;
  } source;

  auto read = [](void *owner, std::uint32_t, unsigned, std::uint32_t &value) noexcept {
    const auto &s = *static_cast<Source *>(owner);
    value = s.target;
    s.cpu->request_yield();
    return true;
  };
  Machine m("load_pc", {&source, read, nullptr});
  source.cpu = &m.cpu;
  m.install();
  m.start();
  check(m.cpu.run(3).execution == ExecutionState::yielded && m.cpu.registers().r[15] == origin + 4,
        "yield after load into PC");
  check(m.cpu.run(2).execution == ExecutionState::stopped && m.cpu.registers().r[2] == 1,
        "resume target");
  --source.target;
  m.start();
  check(m.cpu.run(3).fault.kind == Fault::Kind::usage, "invalid Thumb target precedes yield");
}

void transitions() {
  Machine m("first");
  auto alternate = fixture::program("second");
  CodeSpan other{origin, alternate};
  std::array dest{origin + 2};
  std::array variants{m.variant, CodeVariant{8, {&other, 1}, dest}};
  CodeTransition edge{7, 8, origin + 2};
  CodeImage image{"authored", variants, {}, {&edge, 1}, {}};
  auto native = Core::compile(image);
  (void)m.cpu.install(native, 7);
  m.start();
  auto start = m.cpu.save();
  check(m.cpu.run(10).execution == ExecutionState::transfer && m.cpu.registers().r[0] == 3,
        "variant handoff");
  auto pending = m.cpu.save();
  m.cpu.restore(start);
  check(!m.cpu.state().transition_pending, "restore clears handoff");
  m.cpu.restore(pending);
  check(m.cpu.state().transition == edge && m.cpu.run(1).execution == ExecutionState::transfer,
        "restore pending handoff");
  m.regions[0].bytes = alternate;
  m.cpu.set_memory({m.regions});
  (void)m.cpu.install(native, 8);
  check(m.cpu.run(10).execution == ExecutionState::stopped && m.cpu.registers().r[0] == 5,
        "destination preserves state");
}
}

void lifecycle() {
  artifacts();
  bounds();
  io();
  floating_io();
  vectors();
  system_registers();
  traps();
  load_pc();
  transfers();
  remote();
  transitions();
}
