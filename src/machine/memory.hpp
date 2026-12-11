#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

namespace riscv::machine {

enum class MemoryFaultKind {
  Misaligned,
  AccessFault,
};

struct MemoryFault {
  MemoryFaultKind Kind;
  std::uint32_t Address;
};

class Memory {
public:
  explicit Memory (std::size_t Size);

  [[nodiscard]]
  std::expected<std::byte, MemoryFault> Read8 (std::uint32_t Address) const noexcept;

  [[nodiscard]]
  std::expected<std::uint16_t, MemoryFault> Read16 (std::uint32_t Address) const noexcept;

  [[nodiscard]]
  std::expected<std::uint32_t, MemoryFault> Read32 (std::uint32_t Address) const noexcept;

  [[nodiscard]]
  std::expected<void, MemoryFault> ReadBytes (
    std::uint32_t Address,
    std::span<std::byte> Destination
    ) const noexcept;

  [[nodiscard]]
  std::expected<void, MemoryFault> Write8 (
    std::uint32_t Address,
    std::uint8_t Value
    ) noexcept;

  [[nodiscard]]
  std::expected<void, MemoryFault> Write16 (
    std::uint32_t Address,
    std::uint16_t Value
    ) noexcept;

  [[nodiscard]]
  std::expected<void, MemoryFault> Write32 (
    std::uint32_t Address,
    std::uint32_t Value
    ) noexcept;

  [[nodiscard]]
  std::expected<void, MemoryFault> WriteBytes (
    std::uint32_t Address,
    std::span<const std::byte> Source
    ) noexcept;

  [[nodiscard]]
  std::expected<void, MemoryFault> FillBytes (
    std::uint32_t Address,
    std::size_t Size,
    std::byte Value = std::byte{0}
    ) noexcept;

private:
  std::vector<std::byte> Bytes_;
};

} // namespace riscv::machine
