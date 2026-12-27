// SPDX-License-Identifier: GPL-3.0-only
#include "views.hpp"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>

namespace {
using fixture::check;
using namespace armv7;

struct Port {
  using Clock = std::chrono::steady_clock;
  Clock::time_point epoch = Clock::now();
  unsigned iterations = 0, seed = 0;
  std::array<char, 4096> log{};
  unsigned used = 0;

  static bool
  read(void *owner, std::uint32_t address, unsigned width, std::uint32_t &value) noexcept {
    auto &port = *static_cast<Port *>(owner);
    if (width != 4 || address % width) { return false; }
    switch (address) {
      case 0x40000000:
        value = std::uint32_t(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - port.epoch)
                .count());
        break;
      case 0x40000004: value = port.seed; break;
      case 0x40000008: value = port.iterations; break;
      default: return false;
    }
    return true;
  }

  static bool
  write(void *owner, std::uint32_t address, unsigned width, std::uint32_t value) noexcept {
    auto &port = *static_cast<Port *>(owner);
    if (width != sizeof(value) || address != 0x4000000c || port.used >= port.log.size()) {
      return false;
    }
    if (value > 255) { return false; }
    port.log[port.used++] = char(value);
    return true;
  }
};

void run(unsigned iterations) {
  auto code = fixture::program("text");
  auto data = fixture::program("data");
  fixture::Reservation storage(code, 0);
  std::vector<CodeSpan> spans;
  std::vector<std::uint32_t> entries;
  std::ifstream functions(FIXTURE_PATH "functions");
  unsigned address = 0, size = 0;
  while (functions >> std::hex >> address >> size) {
    check(address <= code.size() && size <= code.size() - address, "ELF function range");
    spans.push_back({address, storage.rom().subspan(address, size)});
    entries.push_back(address);
  }
  const std::array regions{Memory::Region{0, storage.rom(), true, false, true},
                           Memory::Region{0x4000, storage.ram()}};
  const std::array layout{RegionLayout{0, storage.rom().size(), true, false, true},
                          RegionLayout{0x4000, storage.ram().size(), true, true},
                          RegionLayout{0x40000000, 16, true, true, false, true}};
  const CodeVariant variant{0, spans, entries};
  const VariantLayout fixed{0, layout};
  const CodeImage image{"freestanding benchmark", {&variant, 1}, {&fixed, 1}, {}, {}};
  auto native =
      Core::compile(image, {.memory_mode = CompileOptions::MemoryMode::direct, .callbacks = {}});
  std::cout << "Prepared in " << native.report().seconds << " s, " << native.report().native_bytes
            << " bytes" << '\n'
            << std::flush;
  for (unsigned seed : {0U, 0x3415U}) {
    std::ranges::fill(storage.ram(), std::byte{0});
    std::ranges::copy(data, storage.ram().begin());
    Port port{.iterations = iterations, .seed = seed};
    Core cpu(Memory::complete(regions, storage.views()), {&port, &Port::read, &Port::write});
    (void)cpu.install(native, 0);
    Registers r;
    r.r[13] = 0x240000;
    cpu.set_registers(r);
    auto result = cpu.run(2000000ULL * (iterations + 1));
    const std::string_view log(port.log.data(), port.used);
    std::cout << log << std::dec << "Guest instructions: " << result.progress.instructions << '\n'
              << std::flush;
    if (result.execution != ExecutionState::stopped) {
      std::cerr << result.fault.reason << " PC=0x" << std::hex << cpu.registers().r[15]
                << " address=0x" << result.fault.address << std::dec << '\n';
      throw std::runtime_error("benchmark terminated early");
    }
    check(log.contains("Correct operation validated"),
          "validation failed or run below ten seconds");
  }
}
}

int main(int argc, char **argv) {
  try {
    run(argc > 1 ? unsigned(std::stoul(argv[1])) : 200000);
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
