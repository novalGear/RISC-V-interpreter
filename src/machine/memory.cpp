#include "machine/memory.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>

namespace riscv::machine {
namespace {

std::expected<std::size_t, MemoryFault> CheckedOffset (
  std::size_t Size,
  std::uint32_t Address,
  std::size_t Width
  ) noexcept
{
  std::size_t Offset = Address;

  if ((Address & (Width - 1)) != 0) {
    return std::unexpected (MemoryFault{MemoryFaultKind::Misaligned, Address});
  }
  if (Offset > Size || Size - Offset < Width) {
    return std::unexpected (MemoryFault{MemoryFaultKind::AccessFault, Address});
  }

  return Offset;
}

} // namespace

Memory::Memory (std::size_t Size)
  : Bytes_ (Size)
{
}

std::expected<std::byte, MemoryFault> Memory::Read8 (std::uint32_t Address) const noexcept
{
  std::expected<std::size_t, MemoryFault> Offset = CheckedOffset (Bytes_.size (), Address, 1);

  if (!Offset) {
    return std::unexpected (Offset.error ());
  }

  return Bytes_[*Offset];
}

std::expected<std::uint16_t, MemoryFault> Memory::Read16 (
  std::uint32_t Address
  ) const noexcept
{
  constexpr std::size_t Width = 2;
  std::expected<std::size_t, MemoryFault> Offset = CheckedOffset (Bytes_.size (), Address, Width);
  std::uint16_t Value = 0;

  if (!Offset) {
    return std::unexpected (Offset.error ());
  }

  for (std::size_t Index = 0; Index < Width; ++Index) {
    Value |= std::to_integer<std::uint16_t> (Bytes_[*Offset + Index]) << (Index * 8);
  }

  return Value;
}

std::expected<std::uint32_t, MemoryFault> Memory::Read32 (
  std::uint32_t Address
  ) const noexcept
{
  constexpr std::size_t Width = 4;
  std::expected<std::size_t, MemoryFault> Offset = CheckedOffset (Bytes_.size (), Address, Width);
  std::uint32_t Value = 0;

  if (!Offset) {
    return std::unexpected (Offset.error ());
  }

  for (std::size_t Index = 0; Index < Width; ++Index) {
    Value |= std::to_integer<std::uint32_t> (Bytes_[*Offset + Index]) << (Index * 8);
  }

  return Value;
}

std::expected<void, MemoryFault> Memory::Write8 (
  std::uint32_t Address,
  std::uint8_t Value
  ) noexcept
{
  std::expected<std::size_t, MemoryFault> Offset = CheckedOffset (Bytes_.size (), Address, 1);

  if (!Offset) {
    return std::unexpected (Offset.error ());
  }

  Bytes_[*Offset] = std::byte{Value};
  return {};
}

std::expected<void, MemoryFault> Memory::Write16 (
  std::uint32_t Address,
  std::uint16_t Value
  ) noexcept
{
  constexpr std::size_t Width = 2;
  std::expected<std::size_t, MemoryFault> Offset = CheckedOffset (Bytes_.size (), Address, Width);

  if (!Offset) {
    return std::unexpected (Offset.error ());
  }

  for (std::size_t Index = 0; Index < Width; ++Index) {
    Bytes_[*Offset + Index] = std::byte ((Value >> (Index * 8)) & 0xffU);
  }

  return {};
}

std::expected<void, MemoryFault> Memory::Write32 (
  std::uint32_t Address,
  std::uint32_t Value
  ) noexcept
{
  constexpr std::size_t Width = 4;
  std::expected<std::size_t, MemoryFault> Offset = CheckedOffset (Bytes_.size (), Address, Width);

  if (!Offset) {
    return std::unexpected (Offset.error ());
  }

  for (std::size_t Index = 0; Index < Width; ++Index) {
    Bytes_[*Offset + Index] = std::byte ((Value >> (Index * 8)) & 0xffU);
  }

  return {};
}

} // namespace riscv::machine
