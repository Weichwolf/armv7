// SPDX-License-Identifier: GPL-3.0-only
#include "fft.hpp"
#include "program.hpp"
#include "reference.hpp"
#include "views.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/SHA256.h>
#include <system_error>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/resource.h>
#include <unistd.h>
#elif defined(__linux__)
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace {

struct Measurement {
  double seconds = 0, instructions = 0, cycles = 0;
};

class Counters {
#if defined(__linux__)
  struct Values {
    std::uint64_t count, enabled, running;
    std::array<std::uint64_t, 2> values;
  };

  int instructions_ = -1, cycles_ = -1;
  std::uint64_t enabled_before_ = 0, running_before_ = 0;

  [[nodiscard]] Values read_values() const {
    Values values{};
    if (read(instructions_, &values, sizeof(values)) != sizeof(values) || values.count != 2) {
      throw std::runtime_error("counter group read failed");
    }
    return values;
  }
#endif
public:
  Counters(const Counters &) = delete;
  Counters &operator=(const Counters &) = delete;
#if defined(__linux__)
  Counters() {
    perf_event_attr event{};
    event.size = sizeof(event);
    event.type = PERF_TYPE_HARDWARE;
    event.config = PERF_COUNT_HW_INSTRUCTIONS;
    event.disabled = 1;
    event.exclude_kernel = 1;
    event.exclude_hv = 1;
    event.read_format =
        PERF_FORMAT_GROUP | PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
    instructions_ = int(syscall(SYS_perf_event_open, &event, 0, -1, -1, PERF_FLAG_FD_CLOEXEC));
    if (instructions_ < 0) {
      throw std::system_error(errno, std::generic_category(), "user hardware counters refused");
    }
    event.config = PERF_COUNT_HW_CPU_CYCLES;
    cycles_ = int(syscall(SYS_perf_event_open, &event, 0, -1, instructions_, PERF_FLAG_FD_CLOEXEC));
    if (cycles_ < 0) {
      close(instructions_);
      throw std::runtime_error("user cycle counter refused");
    }
  }

  ~Counters() {
    close(cycles_);
    close(instructions_);
  }

  void begin() {
    if (ioctl(instructions_, PERF_EVENT_IOC_RESET, PERF_IOC_FLAG_GROUP) != 0) {
      throw std::runtime_error("counter reset failed");
    }
    const auto before = read_values();
    enabled_before_ = before.enabled;
    running_before_ = before.running;
    if (ioctl(instructions_, PERF_EVENT_IOC_ENABLE, PERF_IOC_FLAG_GROUP) != 0) {
      throw std::runtime_error("counter enable failed");
    }
  }

  [[nodiscard]] Measurement end(double seconds) const {
    if (ioctl(instructions_, PERF_EVENT_IOC_DISABLE, PERF_IOC_FLAG_GROUP) != 0) {
      throw std::runtime_error("counter disable failed");
    }
    const auto values = read_values();
    const auto enabled = values.enabled - enabled_before_;
    const auto running = values.running - running_before_;
    if (running == 0) { throw std::runtime_error("hardware counters did not run"); }
    const auto scale = double(enabled) / double(running);
    return {.seconds = seconds,
            .instructions = double(values.values[0]) * scale,
            .cycles = double(values.values[1]) * scale};
  }
#elif defined(__APPLE__)
private:
  rusage_info_v4 before_{};

  static rusage_info_v4 sample() {
    rusage_info_v4 value{};
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t *>(&value)) != 0) {
      throw std::runtime_error("process counters not available");
    }
    return value;
  }

public:
  Counters() = default;

  void begin() { before_ = sample(); }

  [[nodiscard]] Measurement end(double seconds) const {
    const auto after = sample();
    return {seconds,
            double(after.ri_instructions - before_.ri_instructions),
            double(after.ri_cycles - before_.ri_cycles)};
  }
#else
  Counters() = default;

  void begin() {}

  [[nodiscard]] Measurement end(double seconds) const { return {.seconds = seconds}; }
#endif
};

template <class Work> Measurement measure(Counters &counters, Work work) {
  counters.begin();
  const auto start = std::chrono::steady_clock::now();
  work();
  const auto seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  return counters.end(seconds);
}

using namespace armv7;
using fixture::check;
using fixture::Machine;
using Mode = CompileOptions::MemoryMode;
constexpr std::uint32_t samples = 256 * 1024, origin = Machine::origin, base = Machine::base;
constexpr std::uint32_t coeff = 0x110000, states = 0x111000, output = 0x120000, stack = 0x230000,
                        vectors = 0x220000;
constexpr std::array<std::int32_t, 20> filter{8192, 4096,  2048, -16384, 4096,   16384, -8192,
                                              4096, 8192,  4096, 4096,   8192,   4096,  -24576,
                                              8192, 16384, 8192, 4096,   -16384, 8192};
constexpr std::array<std::int32_t, 8> initial{
    32767, -32768, -32768, 32767, 24576, -16384, -24576, 16384};

std::string hash(std::span<const std::int32_t> words) {
  return llvm::toHex(llvm::SHA256::hash({reinterpret_cast<const std::uint8_t *>(words.data()),
                                         words.size_bytes()}),
                     true);
}

template <class T> void put(std::span<std::byte> ram, std::uint32_t address, const T &buffer) {
  auto source = std::as_bytes(std::span(buffer));
  check(address >= base && address - base + source.size() <= ram.size(), "test storage");
  std::ranges::copy(source, ram.begin() + (address - base));
}

struct Case {
  unsigned kernel;
  Counters counters;
  std::vector<std::byte> code;
  fixture::Reservation view;
  std::array<Memory::Region, 2> regions;
  std::array<RegionLayout, 2> layout;
  Core cpu;
  Registers start;
  std::vector<std::uint32_t> entries{origin};
  std::vector<std::byte> storage, expected;
  std::vector<std::int32_t> input, answer;
  std::array<std::int32_t, 64> taps{};
  std::array<std::uint32_t, 256> spectrum{}, transform{};
  std::array<std::uint32_t, 4096> source{}, copy{};
  benchmark::Control control{};
  benchmark::BiquadState section{};
  std::uint32_t checksum = 0, events = 0;
  Progress progress{};
  PreparationReport prepared;
  double install_time = 0;
  Snapshot snapshot;

  explicit Case(unsigned k)
      : kernel(k),
        code(fixture::program(std::array{"fir", "biquad", "fft", "control", "copy", "fir"}[k - 1])),
        view(code),
        regions{{{0, view.rom(), true, false, true}, {base, view.ram()}}},
        layout{{{0, base, true, false, true}, {base, view.ram().size(), true, true}}},
        cpu(Memory::complete(regions, view.views())),
        storage(view.ram().size()),
        snapshot(cpu.save()) {
    auto &r = start.r;
    r[15] = origin;
    r[13] = stack;
    if (k == 1 || k == 2 || k == 6) {
      input.resize(samples + (k == 2 ? 0 : 63));
      answer.resize(samples);
      std::uint32_t seed = 0x243f6a88;
      for (unsigned j = 0; j < samples; ++j) {
        seed = seed * 1664525 + 1013904223;
        input[j + (k == 2 ? 0 : 63)] = j % 97 == 0   ? 32767
                                       : j % 97 == 1 ? -32768
                                                     : (std::int32_t(seed >> 16) - 32768) / 2;
      }
      put(storage, base, input);
      r[12] = 16383;
      if (k == 2) {
        put(storage, coeff, filter);
        put(storage, states, initial);
        r[0] = base;
        r[1] = output;
        r[3] = 256;
        r[8] = coeff;
        r[9] = states;
      } else {
        for (unsigned j = 0; j < 64; ++j) { taps[j] = (int(j * 17 % 31) - 15) * 32; }
        put(storage, coeff, taps);
        r[8] = base + 63 * 4;
        r[9] = coeff;
        r[10] = output;
        r[11] = 256;
        auto irq = origin + std::uint32_t(code.size()) - 4;
        entries.push_back(irq);
        put(storage, vectors + 64, std::array{irq | 1});
      }
    } else if (k == 3) {
      for (unsigned j = 0; j < 256; ++j) {
        const auto re = ((j * 97 + 13) & 4095) - 2048, im = ((j * 53 + 7) & 4095) - 2048;
        spectrum[j] = (re & 65535) | (im << 16);
      }
      put(storage, base, spectrum);
      put(storage, 0x6000, benchmark::fft_twiddles);
      r[12] = 512;
    } else if (k == 4) {
      r[0] = 3;
      r[1] = 0x2468ace0;
      r[2] = 1048576;
      r[8] = base;
      for (unsigned j = 0; j < 8; ++j) {
        entries.push_back(origin + 20 + 20 * j);
        put(storage, base + 4 * j, std::array{entries.back() | 1});
      }
    } else {
      r[7] = 512;
      r[8] = base;
      r[9] = 0x8000;
      for (unsigned j = 0; j < 4096; ++j) {
        source[j] = (j * 0x9e3779b9) ^ std::rotl(j + 0x1234567, int(j % 32));
      }
      put(storage, base, source);
    }
    oracle();
    expected = storage;
    switch (k) {
      case 1:
      case 6:
        check(hash(answer) == "01e342abb432c2b44339220d04d3376c55ec4ae30cb71ca783c7db9d3639c81b",
              "FIR reference");
        put(expected, output, answer);
        if (k == 6) { last_frame(); }
        break;
      case 2:
        check(hash(answer) == "b598303fc1e7736b8ee0bc5175afe8baf38d6d9ef81f833f79724ab5a0a785ba",
              "biquad reference");
        check(hash(section.delays) ==
                  "c013f34a4563d1948b54c15f1d7ebc48337af2792c24968c43f1a98e1e063c35",
              "state reference");
        put(expected, output, answer);
        put(expected, states, section.delays);
        break;
      case 3: put(expected, 0x8000, transform); break;
      case 4: put(expected, stack - 4, std::array{origin + 7}); break;
      case 5: put(expected, 0x8000, copy); break;
      default: throw std::logic_error("kernel number");
    }
  }

  void last_frame() {
    // IRQ 37,936 arrives at 155,385,856. Subtract 26 cycles for each
    // preceding exception (12 entry, 4 handler, 10 return). At 603,139
    // cycles per block and 589 per sample the request comes just after
    // the tenth input load in sample 1017 of the last block.
    constexpr auto deadline = 37936U * 4096;
    constexpr auto position = deadline - 37935U * 26;
    static_assert(position == 255 * 603139 + 1 + 1017 * 589 + 4 + 9 * 9 + 2);
    constexpr auto index = (255 * 1024 + 1017 + 63);
    std::uint32_t accumulator = 0;
    for (unsigned tap = 0; tap < 9; ++tap) {
      accumulator += std::uint32_t(input[index - tap] * taps[tap]);
    }
    put(expected,
        stack - 32,
        std::array{base + 4 * (index - 10),
                   coeff + 4 * 9,
                   64U - 9,
                   accumulator,
                   16383U,
                   0U,
                   origin + 0x10,
                   0x21000000U});
  }

  void oracle() {
    switch (kernel) {
      case 1:
      case 6: benchmark::fir(input, taps, answer); break;
      case 2: section = benchmark::biquad(input, filter, answer); break;
      case 3:
        (void)benchmark::fft(spectrum.data(), benchmark::fft_twiddles, transform.data(), 512);
        break;
      case 4: control = benchmark::control(1048576, {3, 0x2468ace0, 0}); break;
      case 5: checksum = benchmark::copy(source.data(), copy.data(), {4096, 512}); break;
      default: throw std::logic_error("kernel number");
    }
  }

  void compile(Mode mode) {
    CodeSpan span{origin, code};
    CodeVariant variant{0, {&span, 1}, entries};
    VariantLayout fixed{0, layout};
    const std::array vector{vectors + 64};
    CodeImage image{"common kernels", {&variant, 1}, {&fixed, 1}, {}, vector};
    auto native = Core::compile(image, {.memory_mode = mode, .callbacks = {}});
    auto then = std::chrono::steady_clock::now();
    prepared = cpu.install(native, 0);
    install_time = std::chrono::duration<double>(std::chrono::steady_clock::now() - then).count();
    cpu.set_registers(start);
    snapshot = cpu.save();
  }

  void execute() {
    if (kernel != 6) {
      (void)cpu.run(200000000);
      return;
    }
    events = 0;
    for (std::uint64_t deadline = 256; deadline < 300000000; deadline += 256) {
      auto result = cpu.run_until(deadline);
      if (result.execution != ExecutionState::ready) { return; }
      if (deadline % 4096 == 0) {
        cpu.interrupt({16, 128, vectors});
        ++events;
      }
    }
  }

  void verify() {
    const auto final = cpu.state();
    if (final.execution != ExecutionState::stopped) {
      std::cerr << "K" << kernel << " pc " << std::hex << final.registers.r[15] << " data "
                << final.fault.address << " " << final.fault.reason << "\n";
      throw std::runtime_error("guest did not finish");
    }
    const auto &r = final.registers.r;
    constexpr std::array totals{Progress{87032577, 154403583},
                                Progress{35390209, 47448831},
                                Progress{15356417, 19549695},
                                Progress{14680065, 28311551},
                                Progress{10488321, 18876927},
                                Progress{87108449, 155389919}};
    check(final.progress == totals[kernel - 1] && r[13] == stack, "work, cycles and stack");
    if (progress.instructions) { check(progress == final.progress, "progress changed on repeat"); }
    progress = final.progress;
    if (kernel == 4) {
      check(r[0] == control.state && r[1] == control.accumulator && !r[2] &&
                r[4] == entries[control.last_handler + 1] + 1,
            "control result");
    }
    if (kernel == 5) { check(r[3] == checksum && !r[2] && !r[7], "copy checksum"); }
    if (kernel == 6) {
      check(r[6] == events && events == progress.base_cycles / 4096 && final.priority == 256,
            "event delivery");
    }
    auto difference = std::ranges::mismatch(view.ram(), expected);
    if (difference.in2 != expected.end()) {
      std::cerr << "K" << kernel << " mismatch at 0x" << std::hex
                << base + std::distance(expected.begin(), difference.in2) << " got "
                << std::to_integer<unsigned>(*difference.in1) << " expected "
                << std::to_integer<unsigned>(*difference.in2) << "\n";
      throw std::runtime_error("kernel RAM");
    }
  }

  void measure_all(Mode mode) {
    compile(mode);
    std::array<Measurement, 3> runs{}, refs{};
    for (unsigned j = 0; j < 4; ++j) {
      cpu.restore(snapshot);
      std::ranges::copy(storage, view.ram().begin());
      const auto guest = measure(counters, [&] { execute(); });
      const auto ref = measure(counters, [&] { oracle(); });
      verify();
      if (j) {
        runs[j - 1] = guest;
        refs[j - 1] = ref;
      }
    }
    std::ranges::sort(runs, {}, &Measurement::seconds);
    std::ranges::sort(refs, {}, &Measurement::seconds);
    const auto &run = runs[1];
    const auto count = double(progress.instructions);
    std::cout << "K" << kernel << ',' << (mode == Mode::direct ? "direct" : "exact") << ','
              << progress.instructions << ',' << progress.base_cycles << ',' << events << ','
              << run.instructions / count << ',' << run.cycles / count << ',' << count / run.seconds
              << ',' << run.seconds / refs[1].seconds << ',' << prepared.seconds << ','
              << prepared.native_bytes << ',' << install_time << '\n'
              << std::flush;
  }
};

void calls(Mode mode) {
  auto code = fixture::program("calls");
  fixture::Reservation view(code);
  const std::array regions{Memory::Region{0, view.rom(), true, false, true},
                           Memory::Region{base, view.ram()}};
  const std::array layout{RegionLayout{0, view.rom().size(), true, false, true},
                          RegionLayout{base, view.ram().size(), true, true}};
  CodeSpan span{origin, code};
  CodeVariant variant{0, {&span, 1}, {&origin, 1}};
  VariantLayout fixed{0, layout};
  CodeImage image{"scattered calls", {&variant, 1}, {&fixed, 1}, {}, {}};
  Core cpu(Memory::complete(regions, view.views()));
  auto native = Core::compile(image, {.memory_mode = mode, .callbacks = {}});
  auto begin = std::chrono::steady_clock::now();
  auto report = cpu.install(native, 0);
  double install = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
  Registers regs;
  regs.r[4] = base;
  regs.r[13] = stack;
  regs.r[15] = origin;
  auto start = [&](unsigned count) {
    std::ranges::fill(view.ram(), std::byte{});
    regs.r[2] = count;
    cpu.set_registers(regs);
    return cpu.state().progress;
  };
  // Compare every intermediate grant across both branches and nested calls.
  auto before = start(9);
  auto saved = cpu.save();
  while (cpu.run(1).execution == ExecutionState::ready) {
    auto single = cpu.state();
    check(single.progress.instructions < 300, "short call budget");
    auto ram = std::vector<std::byte>(view.ram().begin(), view.ram().begin() + 4);
    auto sp = view.ram().subspan(stack - base - 20, 20);
    ram.insert(ram.end(), sp.begin(), sp.end());
    for (bool timed : {false, true}) {
      cpu.restore(saved);
      std::ranges::fill(view.ram().first(4), std::byte{});
      std::ranges::fill(sp, std::byte{});
      auto grant = timed ? cpu.run_until(single.progress.base_cycles)
                         : cpu.run(single.progress.instructions - before.instructions);
      auto current = cpu.state();
      check(grant.execution == ExecutionState::ready && single.registers == current.registers &&
                single.progress == current.progress &&
                std::ranges::equal(view.ram().first(4), std::span(ram).first(4)) &&
                std::ranges::equal(sp, std::span(ram).last(20)),
            "call continuation");
    }
  }
  check(cpu.state().execution == ExecutionState::stopped, "short calls");
  constexpr unsigned turns = 1048576;
  cpu.restore(saved);
  start(turns);
  saved = cpu.save();
  std::uint32_t mix = 0, work = 0;
  Counters counters;
  std::array<Measurement, 3> runs{}, refs{};
  Progress progress{};
  for (unsigned j = 0; j < 4; ++j) {
    cpu.restore(saved);
    std::ranges::fill(view.ram(), std::byte{});
    auto run = measure(counters, [&] { (void)cpu.run(100000000); });
    auto ref = measure(counters, [&] {
      work = mix = 0;
      for (std::uint32_t k = 0; k < turns; ++k) {
        work += 3 * ((k & 7) == 0) + (k & 1);
        mix = std::rotr(mix ^ k, 13) + work;
      }
    });
    const auto result = cpu.state();
    const auto &r = result.registers.r;
    std::uint32_t stored{};
    std::memcpy(&stored, view.ram().data(), 4);
    check(result.execution == ExecutionState::stopped && r[0] == mix && r[1] == work && r[2] == 0 &&
              r[3] == turns && stored == turns && r[4] == base && r[13] == stack,
          "scattered calls");
    progress = result.progress;
    check(progress == Progress{26345473, 64880639}, "scattered call totals");
    if (j) {
      runs[j - 1] = run;
      refs[j - 1] = ref;
    }
  }
  std::ranges::sort(runs, {}, &Measurement::seconds);
  std::ranges::sort(refs, {}, &Measurement::seconds);
  auto &run = runs[1];
  const double count = double(progress.instructions);
  std::cout << "calls," << (mode == Mode::direct ? "direct" : "exact") << ','
            << progress.instructions << ',' << progress.base_cycles << ",0,"
            << run.instructions / count << ',' << run.cycles / count << ',' << count / run.seconds
            << ',' << run.seconds / refs[1].seconds << ',' << report.seconds << ','
            << report.native_bytes << ',' << install << '\n';
}
}

int main(int argc, char **argv) {
  try {
    const std::string_view which = argc > 1 ? argv[1] : "all", mode = argc > 2 ? argv[2] : "direct";
    check(argc <= 3 && (mode == "exact" || mode == "direct") &&
              (which == "all" || which == "calls" ||
               (which.size() == 2 && which[0] == 'K' && which[1] >= '1' && which[1] <= '6')),
          "usage: armv7_bench [all|K1..K6|calls] [exact|direct]");
    std::cout << std::setprecision(9)
              << "kernel,mode,guest_instructions,guest_cycles,interrupts,host_instructions_per_"
                 "guest,host_cycles_per_guest,guest_per_second,native_over_clang_O3_seconds,"
                 "preparation_seconds,native_text_bytes,install_seconds\n";
    if (which == "calls") {
      calls(mode == "direct" ? Mode::direct : Mode::exact);
      return 0;
    }
    for (unsigned k = 1; k <= 6; ++k) {
      if (which == "all" || which[1] == '0' + int(k)) {
        Case(k).measure_all(mode == "direct" ? Mode::direct : Mode::exact);
      }
    }
  } catch (const std::exception &e) {
    std::cerr << e.what() << "\n";
    return 1;
  }
}
