// SPDX-License-Identifier: GPL-3.0-only
#include "decode.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <set>
#include <sstream>

namespace armv7::detail {
namespace {
// Arm DDI 0403E.e A5. Register 15 has instruction-specific meanings, so
// distinguish suppressed writeback (discard) from actual PC writes here.
struct Encoding {
  unsigned first, second;
};

template <unsigned bits> std::uint32_t sign_extend(unsigned value) {
  const auto sign = 1U << (bits - 1);
  return (value ^ sign) - sign;
}

Op hint(unsigned value) {
  constexpr std::array hints{Op::nop, Op::yield, Op::wfe, Op::wfi, Op::sev};
  return value < hints.size() ? hints[value] : Op::nop;
}

Op narrow_alu(Instruction &i, unsigned h) {
  const auto group = (h >> 6) & 15;
  i.n = i.d;
  i.m = (h >> 3) & 7;
  i.set_flags = i.it == 0;
  constexpr std::array operations{Op::logic_and,
                                  Op::eor,
                                  Op::shift,
                                  Op::shift,
                                  Op::shift,
                                  Op::adc,
                                  Op::sbc,
                                  Op::shift,
                                  Op::logic_and,
                                  Op::rsb,
                                  Op::sub,
                                  Op::add,
                                  Op::logic_or,
                                  Op::multiply,
                                  Op::bic,
                                  Op::mvn};
  if (group == 8 || group == 10 || group == 11) {
    i.d = discard;
    i.set_flags = true;
  }
  if (group == 9) {
    i.n = i.m;
    i.immediate = true;
  }
  if (group == 13) { i.a = pc; }
  if (operations[group] == Op::shift) { i.shift = group == 7 ? 3 : group - 2; }
  return operations[group];
}

Op narrow_misc(Instruction &i, unsigned h) {
  if ((h & 0xff00) == 0xb000) {
    i.n = i.d = sp;
    i.immediate = true;
    i.imm = (h & 127) * 4;
    return (h & 128) ? Op::sub : Op::add;
  }
  if ((h & 0xf500) == 0xb100) {
    i.n = h & 7;
    i.kind = (h >> 11) & 1;
    i.imm = i.address + 4 + ((h >> 3 & 31) * 2) + ((h >> 9 & 1) * 64);
    return i.it ? Op::invalid : Op::compare_branch;
  }
  if ((h & 0xff00) == 0xb200) {
    constexpr std::array kinds{0U, 4U, 1U, 5U};
    i.kind = kinds[(h >> 6) & 3];
    i.n = pc;
    i.m = (h >> 3) & 7;
    return Op::extend;
  }
  if ((h & 0xf600) == 0xb400) {
    i.reading = (h & 0x800) != 0;
    i.n = sp;
    i.up = i.reading;
    i.writeback = true;
    i.imm = (h & 255) | ((h & 256) ? (1U << (i.reading ? pc : lr)) : 0);
    return i.imm ? Op::multiple : Op::invalid;
  }
  if ((h & 0xffe8) == 0xb660) {
    i.imm = h & 0x13;
    return !i.it && (h & 3) ? Op::cps : Op::invalid;
  }
  if ((h & 0xff00) == 0xba00) {
    i.m = (h >> 3) & 7;
    i.kind = (h >> 6) & 3;
    return i.kind == 2 ? Op::invalid : Op::reverse;
  }
  if ((h & 0xff00) == 0xbe00) {
    i.imm = h & 255;
    return Op::bkpt;
  }
  if ((h & 0xff00) != 0xbf00) { return Op::invalid; }
  if ((h & 15) == 0) { return hint((h >> 4) & 15); }
  i.next_it = h & 255;
  return i.it || (h & 0xf0) == 0xf0 || ((h & 0xf0) == 0xe0 && !std::has_single_bit(h & 15))
             ? Op::invalid
             : Op::it;
}

Op narrow(Instruction &i, unsigned h) {
  i.d = h & 7;
  i.n = (h >> 3) & 7;
  if (h < 0x1800) {
    i.m = i.n;
    i.shift = h >> 11;
    i.amount = (h >> 6) & 31;
    i.set_flags = !i.it;
    return Op::mov;
  }
  if (h < 0x2000) {
    i.m = i.imm = (h >> 6) & 7;
    i.immediate = (h & 0x400) != 0;
    i.set_flags = !i.it;
    return (h & 0x200) ? Op::sub : Op::add;
  }
  if (h < 0x4000) {
    const auto op = (h >> 11) & 3;
    i.n = (h >> 8) & 7;
    i.d = op == 1 ? discard : i.n;
    i.imm = h & 255;
    i.immediate = true;
    i.set_flags = !i.it || op == 1;
    return op == 0 ? Op::mov : op == 2 ? Op::add : Op::sub;
  }
  if (h < 0x4400) { return narrow_alu(i, h); }
  if (h < 0x4800) {
    i.n = i.d = (h & 7) | ((h >> 4) & 8);
    i.m = (h >> 3) & 15;
    switch ((h >> 8) & 3) {
      case 0: return i.n == pc && i.m == pc ? Op::invalid : Op::add;
      case 1:
        i.d = discard;
        i.set_flags = true;
        return i.m == pc || i.n == pc ? Op::invalid : Op::sub;
      case 2: return Op::mov;
      default: i.link = (h & 128) != 0; return (h & 7) || i.m == pc ? Op::invalid : Op::bx;
    }
  }
  if (h < 0x5000) {
    i.d = (h >> 8) & 7;
    i.n = pc;
    i.aligned = true;
    i.immediate = true;
    i.imm = (h & 255) * 4;
    return Op::load;
  }
  if (h < 0x6000) {
    constexpr std::array widths{4U, 2U, 1U, 1U, 4U, 2U, 1U, 2U};
    const auto op = (h >> 9) & 7;
    i.m = (h >> 6) & 7;
    i.width = widths[op];
    i.signed_value = op == 3 || op == 7;
    return op >= 3 ? Op::load : Op::store;
  }
  if (h < 0xa000) {
    i.immediate = true;
    i.width = h < 0x7000 ? 4 : h < 0x8000 ? 1 : h < 0x9000 ? 2 : 4;
    i.imm = ((h >> 6) & 31) * i.width;
    if (h >= 0x9000) {
      i.d = (h >> 8) & 7;
      i.n = sp;
      i.imm = (h & 255) * 4;
    }
    return (h & 0x800) ? Op::load : Op::store;
  }
  if (h < 0xb000) {
    i.n = (h & 0x800) ? sp : pc;
    i.aligned = true;
    i.d = (h >> 8) & 7;
    i.imm = (h & 255) * 4;
    i.immediate = true;
    return Op::add;
  }
  if (h < 0xc000) { return narrow_misc(i, h); }
  if (h < 0xd000) {
    i.n = (h >> 8) & 7;
    i.imm = h & 255;
    i.reading = (h & 0x800) != 0;
    i.writeback = !i.reading || !(i.imm & (1U << i.n));
    return i.imm ? Op::multiple : Op::invalid;
  }
  if (h < 0xe000) {
    const auto cond = (h >> 8) & 15;
    i.imm = h & 255;
    if (cond >= 14) { return cond == 15 ? Op::svc : Op::udf; }
    i.condition = cond;
    i.imm = i.address + 4 + sign_extend<9>(i.imm * 2);
    return i.it ? Op::invalid : Op::branch;
  }
  i.imm = i.address + 4 + sign_extend<12>((h & 2047) * 2);
  return Op::branch;
}

Op branch_or_system(Instruction &i, Encoding encoding) {
  const auto [h, l] = encoding;
  const unsigned sign = (h >> 10) & 1, j1 = (l >> 13) & 1, j2 = (l >> 11) & 1;
  const auto tail = (l & 2047) << 1;
  if (l & 0x1000) {
    const auto imm = (sign << 24) | ((j1 ^ sign ^ 1) << 23) | ((j2 ^ sign ^ 1) << 22) |
                     ((h & 1023) << 12) | tail;
    i.imm = i.address + 4 + sign_extend<25>(imm);
    i.link = (l & 0x4000) != 0;
    return Op::branch;
  }
  if (l & 0x4000) { return Op::invalid; }
  const auto cond = (h >> 6) & 15;
  if (cond < 14) {
    i.condition = cond;
    i.imm = i.address + 4 +
            sign_extend<21>((sign << 20) | (j2 << 19) | (j1 << 18) | ((h & 63) << 12) | tail);
    return i.it ? Op::invalid : Op::branch;
  }
  i.imm = l & 255;
  if (h == 0xf3ef && (l & 0xf000) == 0x8000 && i.d != pc) { return Op::mrs; }
  if ((h & 0xfff0) == 0xf380 && (l & 0xf300) == 0x8000 && i.n != pc) {
    i.kind = l >> 10 & 3;
    return i.kind ? Op::msr : Op::invalid;
  }
  if (h == 0xf3af && (l & 0xff00) == 0x8000) { return hint(i.imm); }
  if (h == 0xf3bf && (l & 0xff00) == 0x8f00) {
    if (l == 0x8f2f) { return Op::clrex; }
    if ((i.imm >> 4) >= 4 && (i.imm >> 4) <= 6) { return Op::barrier; }
  }
  return (h & 0xfff0) == 0xf7f0 && (l & 0xf000) == 0xa000 ? Op::udf : Op::invalid;
}

Op wide_alu(Instruction &i, Encoding encoding, bool immediate) {
  const auto [h, l] = encoding;
  constexpr std::array ops{Op::logic_and,
                           Op::bic,
                           Op::logic_or,
                           Op::orn,
                           Op::eor,
                           Op::invalid,
                           Op::pack,
                           Op::invalid,
                           Op::add,
                           Op::invalid,
                           Op::adc,
                           Op::sbc,
                           Op::invalid,
                           Op::sub,
                           Op::rsb,
                           Op::invalid};
  auto op = ops[(h >> 5) & 15];
  if (l & 0x8000) { return Op::invalid; }
  i.set_flags = (h & 16) != 0;
  if (i.d == pc) {
    if (!i.set_flags || (op != Op::logic_and && op != Op::eor && op != Op::add && op != Op::sub)) {
      return Op::invalid;
    }
    i.d = discard;
  }
  if (i.n == pc) {
    if (op == Op::logic_or) {
      op = Op::mov;
    } else if (op == Op::orn) {
      op = Op::mvn;
    } else {
      return Op::invalid;
    }
  }
  i.immediate = immediate;
  if (immediate) {
    if (op == Op::pack) { return Op::invalid; }
    const auto field = ((h & 0x400) << 1) | ((l & 0x7000) >> 4) | (l & 255);
    constexpr std::array repeat{1U, 0x10001U, 0x1000100U, 0x1010101U};
    if (field < 1024) {
      if (field > 255 && !(l & 255)) { return Op::invalid; }
      i.imm = (l & 255) * repeat[field >> 8];
    } else {
      i.rotate_carry = true;
      i.imm = std::rotr(128U | (field & 127), int(field >> 7));
    }
  } else {
    i.shift = (l >> 4) & 3;
    if (i.m == pc || (op == Op::pack && (i.set_flags || (i.shift & 1)))) { return Op::invalid; }
  }
  return op;
}

Op plain(Instruction &i, Encoding encoding) {
  const auto [h, l] = encoding;
  const auto kind = (h >> 4) & 31;
  i.immediate = true;
  i.imm = ((h & 0x400) << 1) | ((l & 0x7000) >> 4) | (l & 255);
  if (i.d == pc) { return Op::invalid; }
  switch (kind) {
    case 0:
    case 10: i.aligned = true; return kind ? Op::sub : Op::add;
    case 4:
    case 12: i.imm |= i.n << 12; return kind == 4 ? Op::mov : Op::movt;
    case 16:
    case 18:
    case 24:
    case 26:
      i.signed_value = kind < 24;
      i.shift = kind & 2;
      i.width = i.shift && !i.amount ? 16 : 32;
      i.imm = (l & 31) + unsigned(i.signed_value);
      if (i.width == 16) { i.shift = 0; }
      return i.imm <= i.width ? Op::saturate : Op::invalid;
    case 20:
    case 28:
      i.signed_value = kind == 20;
      i.width = (l & 31) + 1;
      return i.width + i.amount <= 32 ? Op::extract : Op::invalid;
    case 22:
      if ((l & 31) < i.amount) { return Op::invalid; }
      i.width = (l & 31) + 1 - i.amount;
      return Op::insert;
    default: return Op::invalid;
  }
}

Op registers(Instruction &i, Encoding encoding) {
  const auto [h, l] = encoding;
  if ((l >> 12) != 15 || i.d == pc || i.m == pc) { return Op::invalid; }
  const auto op = (h >> 4) & 15, sub = (l >> 4) & 15;
  i.kind = op;
  i.amount = sub;
  if (op < 8 && sub == 0) {
    i.shift = op >> 1;
    i.set_flags = (op & 1) != 0;
    return Op::shift;
  }
  if (op < 6 && (sub & 12) == 8) {
    i.amount = (sub & 3) * 8;
    return Op::extend;
  }
  if (op < 8) { return Op::invalid; }
  if (sub < 8) {
    if ((op & 3) == 3 || (sub & 3) == 3) { return Op::invalid; }
    i.kind = op & 7;
    i.signed_value = sub < 4;
    i.amount = sub & 3;
    return Op::parallel;
  }
  if (sub > 11) { return Op::invalid; }
  i.kind = sub & 3;
  if (op == 8) { return Op::qadd; }
  if (op == 9 && i.n == i.m) { return Op::reverse; }
  if (op == 10 && !i.kind) { return Op::select; }
  return op == 11 && !i.kind && i.n == i.m ? Op::clz : Op::invalid;
}

Op multiply(Instruction &i, Encoding encoding) {
  const auto [h, l] = encoding;
  i.kind = (h >> 4) & 7;
  i.amount = (l >> 4) & 15;
  i.a = l >> 12;
  if (i.n == pc || i.m == pc || i.d == pc) { return Op::invalid; }
  if (!(h & 128)) {
    if (i.amount > (i.kind == 1   ? 3U
                    : i.kind == 7 ? 0U
                                  : 1U) ||
        (i.a == pc && (i.kind == 6 || (i.kind == 0 && i.amount)))) {
      return Op::invalid;
    }
    return Op::multiply;
  }
  if ((i.kind == 1 || i.kind == 3) && i.amount == 15 && i.a == pc) {
    i.signed_value = i.kind == 1;
    i.cycles = 2;
    return Op::divide;
  }
  if (i.a == pc || i.a == i.d) { return Op::invalid; }
  if ((i.kind == 0 || i.kind == 2 || i.kind == 4 || i.kind == 6) && i.amount == 0) {
    return Op::long_multiply;
  }
  if (i.kind == 4 && i.amount >= 8 && i.amount <= 13) { return Op::long_multiply; }
  if (i.kind == 5 && (i.amount & 14) == 12) { return Op::long_multiply; }
  return i.kind == 6 && i.amount == 6 ? Op::long_multiply : Op::invalid;
}

Op single(Instruction &i, Encoding encoding) {
  const auto [h, l] = encoding;
  i.d = l >> 12;
  i.reading = (h & 16) != 0;
  i.signed_value = (h & 0x100) != 0;
  i.width = 1U << ((h >> 5) & 3);
  if (i.width == 8 || (i.signed_value && (!i.reading || i.width == 4)) ||
      (!i.reading && (i.n == pc || i.d == pc))) {
    return Op::invalid;
  }
  if (i.d == pc && i.width != 4) { return Op::nop; } // PLI/PLD
  if ((h & 128) || i.n == pc) {
    i.aligned = true;
    i.immediate = true;
    i.imm = l & 4095;
    i.up = (h & 128) != 0;
  } else if (l & 0x800) {
    i.immediate = true;
    i.imm = l & 255;
    i.pre = (l & 0x400) != 0;
    i.up = (l & 0x200) != 0;
    i.writeback = (l & 0x100) != 0;
    if ((!i.pre && !i.writeback) || (i.writeback && i.n == i.d)) { return Op::invalid; }
  } else {
    if ((l & 0xfc0) || i.m == pc) { return Op::invalid; }
    i.amount = (l >> 4) & 3;
  }
  return i.reading ? Op::load : Op::store;
}

Op block(Instruction &i, Encoding encoding) {
  const auto [h, l] = encoding;
  i.reading = (h & 16) != 0;
  i.writeback = (h & 32) != 0;
  i.pre = (h & 256) != 0;
  i.up = (h & 128) != 0;
  if (!(h & 64)) {
    i.imm = l;
    if (i.pre == i.up || std::popcount(l) < 2 || (l & 0x2000) || i.n == pc ||
        (i.writeback && (l & (1U << i.n))) || ((l & 0x8000) && (!i.reading || (l & 0x4000)))) {
      return Op::invalid;
    }
    return Op::multiple;
  }
  i.d = l >> 12;
  i.a = (l >> 8) & 15;
  i.imm = (l & 255) * 4;
  if (i.pre || i.writeback) {
    i.aligned = true;
    if (i.d == pc || i.a == pc || (i.n == pc && (!i.reading || i.writeback)) ||
        (i.writeback && (i.d == i.n || i.a == i.n)) || (i.reading && i.d == i.a)) {
      return Op::invalid;
    }
    return Op::pair;
  }
  if (i.up) {
    const auto op = (l >> 4) & 15;
    if (i.reading && (l & 0xffe0) == 0xf000) {
      i.width = 1 + (op & 1);
      return i.m == pc ? Op::invalid : Op::table;
    }
    if ((op & 14) != 4 || i.a != pc || (i.reading && i.m != pc)) { return Op::invalid; }
    i.width = 1 + (op & 1);
    i.a = i.m;
    i.imm = 0;
  }
  if (i.n == pc || i.d == pc || (i.reading ? i.a != pc : i.a == pc)) { return Op::invalid; }
  return Op::exclusive;
}

// D0..D15 alias pairs of S registers. Normalize all transfers to word indices.
Op floating(Instruction &i, Encoding encoding) {
  const auto [h, l] = encoding;
  if ((h & 0x1000) || (l & 0xe00) != 0xa00) { return Op::invalid; }
  const bool pair = (l & 256) != 0;
  i.reading = (h & 16) != 0;
  const auto sd = (l >> 12) * 2 + ((h >> 6) & 1);
  const auto sn = i.n * 2 + ((l >> 7) & 1);
  const auto sm = i.m * 2 + ((l >> 5) & 1);
  if ((h & 0xfe0) == 0xc40 && (l & 0xd0) == 0x10) {
    i.a = i.n;
    i.d = l >> 12;
    i.m = sm;
    return (pair && (sm & 1)) || sm == 31 || i.a == pc || i.d == pc ? Op::invalid : Op::fp_pair;
  }
  if (!(h & 512)) {
    if (pair && (sd & 1)) { return Op::invalid; }
    i.d = sd;
    i.pre = (h & 256) != 0;
    i.up = (h & 128) != 0;
    i.writeback = (h & 32) != 0;
    i.imm = (l & 255) * 4;
    if (i.pre && !i.writeback) {
      i.width = pair ? 2 : 1;
      i.aligned = true;
      if (i.n == pc && !i.reading) { return Op::invalid; }
    } else {
      if (i.pre == i.up || i.n == pc || (!i.up && !i.writeback)) { return Op::invalid; }
      i.width = l & 255;
      i.kind = 1;
      if (i.width == 0 || i.d + i.width > 32 || (pair && (i.width & 1))) { return Op::invalid; }
    }
    i.cycles = 1 + i.width;
    return Op::fp_load;
  }
  if ((h & 256) != 0) { return Op::invalid; }
  if (l & 16) {
    i.d = l >> 12;
    if ((h & 0xfef) == 0xee1 && (l & 0xfff) == 0xa10) {
      return !i.reading && i.d == pc ? Op::invalid : Op::fp_status;
    }
    if (i.d == pc) { return Op::invalid; }
    if (pair) {
      if ((h & 0xc0) || (l & 255) != 16) { return Op::invalid; }
      i.m = i.n * 2 + ((h >> 5) & 1);
    } else {
      if ((h & 0xe0) || (l & 127) != 16) { return Op::invalid; }
      i.m = sn;
    }
    return Op::fp_move;
  }
  if (pair) { return Op::invalid; }
  i.d = sd;
  i.n = sn;
  i.m = sm;
  i.kind = (h >> 4) & 11;
  i.amount = (l >> 6) & 3;
  i.a = h & 15;
  i.imm = ((h & 15) << 4) | (l & 15);
  switch (i.kind) {
    case 0:
    case 1:
    case 9:
    case 10: i.cycles = 3; break;
    case 2:
    case 3: break;
    case 8:
      if (l & 64) { return Op::invalid; }
      i.cycles = 14;
      break;
    case 11:
      if (!(l & 64)) {
        if (l & 160) { return Op::invalid; }
      } else if (i.a == 1 && (l & 128)) {
        i.cycles = 14;
      } else if (i.a == 6 || i.a == 7 || i.a == 9 || (i.a == 5 && i.m != 0) ||
                 ((i.a & 10) == 10 && i.m >= ((l & 128) ? 32U : 16U))) {
        return Op::invalid;
      }
      break;
    default: return Op::invalid;
  }
  return Op::fp_data;
}

Op wide(Instruction &i, Encoding encoding) {
  const auto [h, l] = encoding;
  i.size = 4;
  i.n = h & 15;
  i.d = (l >> 8) & 15;
  i.m = l & 15;
  if ((h & 0xfe00) == 0xe800) { return block(i, encoding); }
  if ((h & 0xfc00) == 0xec00 || (h & 0xfc00) == 0xfc00) { return floating(i, encoding); }
  if ((h & 0xfe00) == 0xf800) { return single(i, encoding); }
  if ((h & 0xff00) == 0xfa00) { return registers(i, encoding); }
  if ((h & 0xff00) == 0xfb00) { return multiply(i, encoding); }
  i.amount = ((l >> 10) & 28) | ((l >> 6) & 3);
  if ((h & 0xfe00) == 0xea00) { return wide_alu(i, encoding, false); }
  if (l & 0x8000) { return branch_or_system(i, encoding); }
  return (h & 512) ? plain(i, encoding) : wide_alu(i, encoding, true);
}

unsigned cycles(const Instruction &i) {
  switch (i.op) {
    case Op::load: return i.d == pc ? 4 : 2;
    case Op::store:
    case Op::exclusive:
    case Op::mrs:
    case Op::msr: return 2;
    case Op::branch:
    case Op::compare_branch:
    case Op::bx:
    case Op::pair:
    case Op::table: return 3;
    case Op::multiple: return 1 + unsigned(std::popcount(i.imm)) + (i.writes_pc() ? 2 : 0);
    default: return i.cycles;
  }
}

void read_span(const std::string &name,
               const Span &span,
               std::vector<Instruction> &code,
               unsigned &it) {
  auto half = [&](std::size_t p) {
    return std::to_integer<unsigned>(span.bytes[p]) |
           (std::to_integer<unsigned>(span.bytes[p + 1]) << 8);
  };
  for (std::size_t p = 0; p < span.bytes.size();) {
    Instruction i{.address = span.address + std::uint32_t(p), .it = it};
    if (it) { i.next_it = (it & 7) ? (it & 0xe0) | ((it << 1) & 31) : 0; }
    const auto h = half(p);
    if (h >= 0xe800 && span.bytes.size() - p < 4) {
      refuse(name, i.address, "truncated Thumb-2 instruction");
    }
    i.op = h < 0xe800 ? narrow(i, h) : wide(i, {h, half(p + 2)});
    if (i.op == Op::invalid || (it && i.next_it && i.writes_pc())) {
      std::ostringstream message;
      message << "unsupported or unpredictable Thumb instruction 0x" << std::hex << h;
      if (h >= 0xe800) { message << " 0x" << half(p + 2); }
      refuse(name, i.address, message.str());
    }
    i.cycles = cycles(i);
    code.push_back(i);
    it = i.next_it;
    p += i.size;
  }
}

} // namespace

bool Instruction::writes_pc() const {
  if (op == Op::multiple) { return reading && (imm & 0x8000); }
  if (op == Op::branch || op == Op::compare_branch || op == Op::bx || op == Op::table) {
    return true;
  }
  return d == pc && (op == Op::mov || op == Op::add || op == Op::load);
}

bool Instruction::terminates() const {
  return writes_pc() || op == Op::wfi || op == Op::wfe || op == Op::yield || op == Op::sev ||
         op == Op::svc || op == Op::bkpt || op == Op::udf || (op == Op::fp_status && !reading);
}

std::vector<Program> decode(Image &image) {
  std::vector<Program> programs;
  for (std::size_t id = 0; id < image.variants.size(); ++id) {
    const auto first = programs.size();
    const auto &variant = image.variants[id];
    std::vector<Instruction> code;
    unsigned it = 0;
    for (const auto &span : variant.spans) {
      if (it && span.address != code.back().next()) {
        refuse(image.identity, span.address, "gap inside IT block");
      }
      read_span(image.identity, span, code, it);
    }
    if (it) { refuse(image.identity, code.back().address, "truncated IT block"); }
    std::set<std::uint32_t> heads, functions;
    std::vector<bool> inside_loop(code.size());
    for (const auto &edge : image.transitions) {
      if (edge.source_variant == variant.id) { heads.insert(edge.address); }
    }
    for (auto entry : variant.entries) {
      const auto pos = std::ranges::lower_bound(code, entry, {}, &Instruction::address);
      if (pos == code.end() || pos->address != entry || pos->it) {
        refuse(image.identity, entry, "invalid Thumb entry");
      }
      heads.insert(entry);
    }
    for (const auto &i : code) {
      if (i.op == Op::branch || i.op == Op::compare_branch) {
        const auto target = std::ranges::lower_bound(code, i.imm, {}, &Instruction::address);
        if (target != code.end() && target->address == i.imm && target->it) {
          refuse(image.identity, i.address, "branch into an IT block");
        }
        // Defer a soft cut inside a compact loop. Otherwise the back
        // edge, its call sites and the matching returns may all land in
        // different units. A long chain of overlaps still hits the cap.
        if (i.op == Op::branch && !i.link && i.imm < i.address && i.address - i.imm <= 256 &&
            target != code.end() && target->address == i.imm) {
          auto first_inside = target - code.begin() + 1;
          auto last = &i - code.data() + 1;
          std::fill(inside_loop.begin() + first_inside, inside_loop.begin() + last, true);
        }
        heads.insert(i.imm);
        if (i.link) { functions.insert(i.imm); }
      }
      if (i.terminates()) { heads.insert(i.next()); }
    }
    for (std::size_t j = 0; j < code.size(); ++j) {
      const auto &i = code[j];
      image.floating |= i.op >= Op::fp_load;
      const bool gap = j == 0 || code[j - 1].next() != i.address;
      const bool head = gap || heads.contains(i.address);
      const auto length = j ? programs.back().instructions.size() : 0;
      const bool cut =
          (length >= 128 && (gap || functions.contains(i.address))) || (length >= 256 && head);
      if (j == 0 || (!i.it && ((cut && !inside_loop[j]) || length >= 384))) {
        programs.emplace_back();
        image.units.push_back({.variant = id, .pcs = {}, .predicates = {}});
      }
      auto &unit = image.units.back();
      auto &p = programs.back();
      if (head || p.instructions.empty()) { p.starts.push_back(p.instructions.size()); }
      p.instructions.push_back(i);
      unit.pcs.push_back(i.address);
      unit.predicates.push_back(static_cast<std::uint8_t>(i.it));
    }
    link_calls(std::span(programs).subspan(first));
  }
  return programs;
}
} // namespace armv7::detail
