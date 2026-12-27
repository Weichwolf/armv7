// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "armv7/core.hpp"

namespace armv7::detail {
struct Span {
  std::uint32_t address;
  std::vector<std::byte> bytes;
};

struct Variant {
  std::uint32_t id;
  std::vector<Span> spans;
  std::vector<std::uint32_t> entries;
  std::vector<RegionLayout> layout;
};

struct Unit {
  std::size_t variant;
  std::vector<std::uint32_t> pcs;
  std::vector<std::uint8_t> predicates;
};

struct Image {
  std::string identity, key;
  CompileOptions options;
  bool floating = false;
  std::vector<Variant> variants;
  std::vector<Unit> units;
  std::vector<CodeTransition> transitions;
  std::vector<std::uint32_t> vectors;
  std::vector<std::byte> bitcode, artifact;
  std::vector<std::string> exports;
};

[[noreturn]] void refuse(std::string_view identity, std::uint32_t address, std::string_view reason);
[[nodiscard]] Image describe(const CodeImage &input, const CompileOptions &options);
void lower_llvm(Image &image);
void lower_units(Image &image, const NativeBuilder &builder);
void pack(Image &image, const CodeImage &input);
[[nodiscard]] Image
unpack(const CodeImage &input, const CompileOptions &options, std::span<const std::byte> artifact);
} // namespace armv7::detail
