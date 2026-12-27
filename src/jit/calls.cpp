// SPDX-License-Identifier: GPL-3.0-only
#include "decode.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace armv7::detail {
namespace {
using Block = std::span<const Instruction>;
using Blocks = std::map<std::uint32_t, Block>;

bool returns(const Instruction &last) {
  return (last.op == Op::bx && !last.link && last.m == 14) ||
         ((last.op == Op::multiple || last.op == Op::load) && last.n == 13 && last.writes_pc());
}

// Keep one short, forward path to a return. A taken conditional often
// jumps over the work on an empty queue. The other edge still points
// at its ordinary guest address. Limit both search and code growth.
struct Path {
  const Blocks &blocks;
  unsigned visits = 0;
  Blocks selected;

  bool find(Blocks::const_iterator found, std::size_t room) {
    if (++visits > 32) { return false; }
    if (found == blocks.end() || found->second.size() > room) { return false; }
    auto body = found->second;
    const auto &last = body.back();
    room -= body.size();
    const bool jump = !last.link && (last.op == Op::branch || last.op == Op::compare_branch);
    const bool falls = !last.terminates() || last.link || last.it ||
                       last.op == Op::compare_branch ||
                       (last.op == Op::branch && last.condition != 14);
    if (!returns(last) && !(jump && last.imm > last.address && find(blocks.find(last.imm), room)) &&
        !(falls && last.next() > last.address && find(blocks.find(last.next()), room))) {
      return false;
    }
    selected.emplace(found->first, body);
    return true;
  }
};

struct Calls {
  const Blocks &blocks;
  Blocks local;
  std::set<std::uint32_t> visited;
  std::size_t room = 192;

  void add(const Instruction &call, unsigned depth) {
    if (!room || !visited.insert(call.imm).second) { return; }
    Path path{.blocks = blocks, .selected = {}};
    if (!path.find(blocks.find(call.imm), std::min(room, std::size_t{48}))) { return; }
    for (auto [address, block] : path.selected) {
      if (local.emplace(address, block).second) { room -= block.size(); }
    }
    if (!depth) { return; }
    for (auto [address, block] : path.selected) {
      const auto &end = block.back();
      if (end.op == Op::branch && end.link) { add(end, depth - 1); }
    }
  }
};

void gather(const Program &program, Calls &calls) {
  const auto &code = program.instructions;
  for (const auto &end : code) {
    if (end.op != Op::branch || end.link || end.imm >= end.address || end.address - end.imm > 256) {
      continue;
    }
    auto first = std::ranges::lower_bound(code, end.imm, {}, &Instruction::address);
    if (first == code.end() || first->address != end.imm) { continue; }
    for (; first->address < end.address; ++first) {
      if (first->op == Op::branch && first->link) { calls.add(*first, 1); }
    }
  }
}
}

// The public PC table still assigns each address to exactly one unit.
// Only internal control flow can reach a copied block. Reuse the normal
// lowering, including guarded transfers, IT state and partial grants.
void link_calls(std::span<Program> programs) {
  Blocks blocks;
  for (const auto &program : programs) {
    auto code = std::span(program.instructions);
    for (std::size_t j = 0; j < program.starts.size(); ++j) {
      auto first = program.starts[j];
      auto end = j + 1 < program.starts.size() ? program.starts[j + 1] : code.size();
      blocks.emplace(code[first].address, code.subspan(first, end - first));
    }
  }
  // Keep the original storage alive through all lookups for this variant.
  std::map<std::size_t, Program> replacements;
  for (std::size_t j = 0; j < programs.size(); ++j) {
    auto &program = programs[j];
    Calls calls{.blocks = blocks, .local = {}, .visited = {}};
    for (auto start : program.starts) {
      auto key = program.instructions[start].address;
      calls.local.emplace(key, blocks.at(key));
    }
    gather(program, calls);
    if (calls.local.size() == program.starts.size()) { continue; }
    auto &out = replacements[j];
    for (const auto &[key, body] : calls.local) {
      out.starts.push_back(out.instructions.size());
      out.instructions.insert(out.instructions.end(), body.begin(), body.end());
    }
  }
  for (auto &[j, program] : replacements) { programs[j] = std::move(program); }
}
} // namespace armv7::detail
