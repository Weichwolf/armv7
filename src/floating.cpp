// SPDX-License-Identifier: GPL-3.0-only
#include "floating.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <limits>
#if defined(__x86_64__)
#include <xmmintrin.h>
#endif

#pragma STDC FENV_ACCESS ON

namespace armv7::detail {
namespace {
constexpr std::uint32_t invalid = 1, overflow = 4, underflow = 8, inexact = 16;
constexpr std::uint32_t flush = 1U << 24, default_nan = 1U << 25, alternative = 1U << 26;

void apply_status(unsigned status) noexcept {
#if defined(__aarch64__)
  __builtin_arm_wsr64("fpcr", status & 0x07c00000);
  __builtin_arm_wsr64("fpsr", 0);
#elif defined(__x86_64__)
  constexpr std::array mode{0U, 2U, 1U, 3U};
  _mm_setcsr(0x1f80 | (mode[(status >> 22) & 3] << 13) | ((status & flush) ? 0x8040 : 0));
#else
#error Unsupported host floating-point environment
#endif
}

unsigned exceptions() noexcept {
#if defined(__aarch64__)
  return unsigned(__builtin_arm_rsr64("fpsr")) & 0x9f;
#elif defined(__x86_64__)
  const auto f = _mm_getcsr();
  return (f & 1) | ((f & 2) << 6) | ((f & 60) >> 1);
#endif
}

std::uint32_t from_half(std::uint32_t value, std::uint32_t &status) {
  const auto sign = (value & 0x8000) << 16;
  const auto exponent = (value >> 10) & 31;
  auto mantissa = (value & 1023) << 13;
  if (exponent == 31 && !(status & alternative)) {
    if (!mantissa) { return sign | 0x7f800000; }
    if (!(mantissa & 0x400000)) { status |= invalid; }
    return (status & default_nan) ? 0x7fc00000 : sign | 0x7fc00000 | mantissa;
  }
  if (exponent) { return sign | ((exponent + 112) << 23) | mantissa; }
  if (!mantissa) { return sign; }
  const auto shift = unsigned(std::countl_zero(mantissa)) - 8;
  return sign | ((113 - shift) << 23) | ((mantissa << shift) & 0x7fffff);
}

std::uint32_t to_half(std::uint32_t value, std::uint32_t &status) {
  const auto sign = (value >> 16) & 0x8000;
  const int exponent = int((value >> 23) & 255);
  const auto fraction = value & 0x7fffff;
  const bool alt = (status & alternative) != 0;
  if (exponent == 255) {
    if (alt) {
      status |= invalid;
      return sign | (fraction ? 0 : 0x7fff);
    }
    if (!fraction) { return sign | 0x7c00; }
    if (!(fraction & 0x400000)) { status |= invalid; }
    return (status & default_nan) ? 0x7e00 : sign | 0x7e00 | (fraction >> 13);
  }
  if (!exponent && (status & flush)) {
    if (fraction) { status |= 0x80; }
    return sign;
  }
  if (!exponent && !fraction) { return sign; }
  const auto rounding = (status >> 22) & 3;
  const bool outward = (rounding == 1 && !sign) || (rounding == 2 && sign);
  auto mantissa = fraction | (exponent ? 0x800000 : 0);
  const auto shift = 13U + unsigned(std::max(113 - exponent, 0));
  auto bits = shift >= 32 ? 0 : mantissa >> shift;
  const auto rest = shift >= 32 ? mantissa : mantissa & ((1U << shift) - 1);
  if (rest) {
    const auto half = shift >= 32 ? ~0U : 1U << (shift - 1);
    if (outward || (rounding == 0 && (rest > half || (rest == half && (bits & 1))))) { ++bits; }
  }
  bits += unsigned(std::max(exponent - 113, 0)) << 10;
  if (bits >= (alt ? 0x8000U : 0x7c00U)) {
    if (alt) {
      status |= invalid;
      return sign | 0x7fff;
    }
    status |= overflow | inexact;
    return sign | ((!rounding || outward) ? 0x7c00 : 0x7bff);
  }
  if (rest) {
    status |= inexact;
    if (exponent < 113) { status |= underflow; }
  }
  return sign | bits;
}
} // namespace

Floating::Floating(Runtime &runtime, bool enabled) : rt_(runtime), enabled_(enabled) {
  if (!enabled_) { return; }
  rt_.environment = this;
  std::fegetenv(&saved_);
  apply();
}

Floating::~Floating() {
  if (enabled_) {
    resume_host();
    rt_.environment = nullptr;
  }
}

void Floating::resume_host() const noexcept {
  sync();
  std::fesetenv(&saved_);
}

void Floating::apply() const noexcept {
  if (enabled_) { apply_status(rt_.regs.fpscr); }
}

void Floating::sync() const noexcept {
  if (enabled_) { rt_.regs.fpscr |= exceptions(); }
}

std::uint32_t fp_status(Runtime *rt, std::uint32_t value, FpAction operation) noexcept {
  if (operation == FpAction::write) {
    rt->regs.fpscr = value & 0xf7c0009f;
    apply_status(rt->regs.fpscr);
  } else {
    rt->regs.fpscr |= exceptions();
    if (operation == FpAction::flags) {
      rt->regs.fpscr = (rt->regs.fpscr & 0x0fffffff) | (value & 0xf0000000);
    }
  }
  return rt->regs.fpscr;
}

std::uint32_t fp_convert(Runtime *rt, std::uint32_t value, Conversion conversion) noexcept {
  auto &status = rt->regs.fpscr;
  const auto mode = unsigned(conversion);
  if (conversion == Conversion::from_half) { return from_half(value, status); }
  if (conversion == Conversion::to_half) { return to_half(value, status); }
  // Integer and fixed-point destinations use a defined saturating conversion
  // even where the C++ cast or LLVM fptosi would be out of range.
  const bool sign = (mode & unsigned(Conversion::sign)) != 0,
             truncate = (mode & unsigned(Conversion::truncate)) != 0;
  const unsigned bits = mode & unsigned(Conversion::narrow) ? 16 : 32,
                 places = mode / unsigned(Conversion::fractional_bit);
  const auto operand = std::bit_cast<float>(value);
  if (std::isnan(operand)) {
    status |= invalid;
    return 0;
  }
  const auto scale = std::uint64_t{1} << places;
  const double scaled = double(operand) * double(scale);
  const auto integer = truncate ? std::trunc(scaled) : std::nearbyint(scaled);
  const auto limit = std::int64_t{1} << (bits - unsigned(sign));
  const auto low = sign ? -limit : 0;
  if (integer < double(low)) {
    status |= invalid;
    return std::uint32_t(low);
  }
  if (integer >= double(limit)) {
    status |= invalid;
    return std::uint32_t(limit - 1);
  }
  if (integer != scaled) { status |= inexact; }
  return static_cast<std::uint32_t>(static_cast<std::int64_t>(integer));
}
} // namespace armv7::detail
