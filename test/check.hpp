// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <stdexcept>
#include <string>
#include <string_view>

namespace fixture {
inline void check(bool result, std::string_view why) {
  if (!result) { throw std::runtime_error(std::string(why)); }
}
} // namespace fixture
