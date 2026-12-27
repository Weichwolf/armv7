// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "runtime.hpp"

#include <cfenv>

namespace armv7::detail {
// The owner borrows the host FP environment only while the guest is running.
class Floating {
public:
  Floating(Runtime &runtime, bool enabled);
  ~Floating();
  Floating(const Floating &) = delete;
  Floating &operator=(const Floating &) = delete;
  void sync() const noexcept;
  void resume_host() const noexcept;
  void apply() const noexcept;

private:
  Runtime &rt_;
  bool enabled_;
  std::fenv_t saved_{};
};

std::uint32_t fp_convert(Runtime *rt, std::uint32_t value, Conversion conversion) noexcept;
std::uint32_t fp_status(Runtime *rt, std::uint32_t value, FpAction operation) noexcept;
} // namespace armv7::detail
