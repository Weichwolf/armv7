// SPDX-License-Identifier: GPL-3.0-only
#include "program.hpp"
#include "views.hpp"

#include <csignal>
#include <cstdlib>
#include <iostream>
#include <sys/ucontext.h>

namespace {
using namespace armv7;
using fixture::check;
using fixture::Machine;

void handle(int signal, siginfo_t *info, void *context) {
  auto *machine = static_cast<ucontext_t *>(context);
#if defined(__APPLE__) && defined(__aarch64__)
  const auto pc = machine->uc_mcontext->__ss.__pc;
  const bool write = (machine->uc_mcontext->__es.__esr & 64) != 0;
#elif defined(__linux__) && defined(__x86_64__)
  const auto pc = std::uintptr_t(machine->uc_mcontext.gregs[REG_RIP]);
  const bool write = (machine->uc_mcontext.gregs[REG_ERR] & 2) != 0;
#else
#error Unsupported host signal context
#endif
  sigset_t prior{};
  if (pthread_sigmask(SIG_SETMASK, &machine->uc_sigmask, &prior) == 0) {
    if (Core::host_fault(reinterpret_cast<std::uintptr_t>(info->si_addr), write, pc)) { return; }
    (void)pthread_sigmask(SIG_SETMASK, &prior, nullptr);
  }
  std::_Exit(128 + signal);
}

void direct() {
  Machine program("bus");
  fixture::Reservation view(program.code);
  std::array<Memory::Region, 2> storage{
      {{0, view.rom(), true, false, true}, {Machine::base, view.ram()}}};
  program.cpu.set_memory(Memory::complete(storage, view.views()));
  auto native = Core::compile(program.image,
                              {.memory_mode = CompileOptions::MemoryMode::direct, .callbacks = {}});
  (void)program.cpu.install(native, 7);
  Registers r;
  r.r[0] = Machine::base;
  r.r[2] = Machine::base + 4;
  program.start(r);
  check(program.cpu.run(10).execution == ExecutionState::stopped && view.ram()[4] == std::byte{3},
        "direct copy");
  r.r[2] = 0x300000;
  program.start(r);
  struct sigaction action{}, old_bus{}, old_segv{};
  action.sa_sigaction = handle;
  action.sa_flags = SA_SIGINFO;
  sigemptyset(&action.sa_mask);
  check(sigaction(SIGBUS, &action, &old_bus) == 0 && sigaction(SIGSEGV, &action, &old_segv) == 0,
        "signal setup");
  auto fault = program.cpu.run(10).fault;
  sigaction(SIGBUS, &old_bus, nullptr);
  sigaction(SIGSEGV, &old_segv, nullptr);
  check(fault.kind == Fault::Kind::memory && fault.writing && fault.address == 0x300000 &&
            fault.variant == 7,
        "direct fault details");
  check(fault.guest_pc == Machine::origin + 6, "direct store PC");
}
}

void lifecycle();

int main() {
  try {
    lifecycle();
    direct();
    std::cout << "Core checks passed\n";
  } catch (const std::exception &e) {
    std::cerr << e.what() << "\n";
    return 1;
  }
}
