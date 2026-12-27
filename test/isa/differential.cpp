// SPDX-License-Identifier: GPL-3.0-only
#include "armv7/core.hpp"
#include "check.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {
using namespace armv7;
using fixture::check;

void differential(const std::filesystem::path &path) {
  std::vector<std::byte> code(std::filesystem::file_size(path));
  std::ifstream input(path, std::ios::binary);
  input.read(reinterpret_cast<char *>(code.data()), std::streamsize(code.size()));
  check(input.good() && !code.empty() && code.size() <= 4096 && !(code.size() % 8), "program");
  const std::array regions{Memory::Region{0x1000, code, true, false, true}};
  Core cpu({regions});
  std::vector<std::uint32_t> entries;
  for (unsigned offset = 0; offset < code.size(); offset += 8) {
    entries.push_back(0x1000 + offset);
  }
  const CodeSpan span{0x1000, code};
  const CodeVariant variant{0, {&span, 1}, entries};
  const CodeImage image{"differential", {&variant, 1}, {}, {}, {}};
  auto native = Core::compile(image);
  (void)cpu.install(native, 0);
  // stdin and stdout are little-endian words, with the case index only on input.
  std::array<std::uint32_t, 10> args{};
  while (std::cin.read(reinterpret_cast<char *>(args.data()), sizeof args)) {
    Registers r;
    r.r[15] = entries.at(args[0]);
    r.control = 4;
    std::copy_n(args.begin() + 1, 4, r.r.begin());
    r.xpsr = args[5];
    std::copy_n(args.begin() + 6, 3, r.s.begin());
    r.fpscr = args[9];
    cpu.set_registers(r);
    auto result = cpu.run(1);
    check(result.execution == ExecutionState::ready && result.progress.instructions == 1,
          "single-step failed");
    r = cpu.registers();
    const std::array words{r.r[0], r.r[1], r.r[2], r.r[3], r.xpsr, r.s[0], r.s[1], r.s[2], r.fpscr};
    std::cout.write(reinterpret_cast<const char *>(words.data()), sizeof words);
  }
  check(std::cin.eof() && std::cin.gcount() == 0 && std::cout.good(), "truncated word stream");
}
}

int main(int argc, char **argv) {
  try {
    fixture::check(argc == 2, "expected the path to the assembled programs");
    differential(argv[1]);
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
