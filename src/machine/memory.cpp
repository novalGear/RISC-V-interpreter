#include "machine/memory.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>

namespace riscv::machine {
namespace {

std::expected<std::size_t, MemoryFault> CheckedRange (
  std::size_t Size,
  std::uint32_t Address,
  std::size_t Width
  ) noexcept
{
  constexpr std::uint64_t GuestAddressSpaceSize =
    std::uint64_t{std::numeric_limits<std::uint32_t>::max ()} + 1;
  std::size_t Offset = Address;

  if (Width > GuestAddressSpaceSize - Address ||
      Offset > Size || Size - Offset < Width) {
    return std::unexpected (MemoryFault{MemoryFaultKind::AccessFault, Address});
  }

  return Offset;
}

std::expected<std::size_t, MemoryFault> CheckedOffset (
  std::size_t Size,
  std::uint32_t Address,
  std::size_t Width
  ) noexcept
{
  if ((Address & (Width - 1)) != 0) {
    return std::unexpected (MemoryFault{MemoryFaultKind::Misaligned, Address});
  }
  return CheckedRange (Size, Address, Width);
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

std::expected<void, MemoryFault> Memory::ReadBytes (
  std::uint32_t Address,
  std::span<std::byte> Destination
  ) const noexcept
{
  std::expected<std::size_t, MemoryFault> Offset =
    CheckedRange (Bytes_.size (), Address, Destination.size ());

  if (!Offset) {
    return std::unexpected (Offset.error ());
  }

  std::copy_n (Bytes_.begin () + *Offset, Destination.size (), Destination.begin ());
  return {};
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

std::expected<void, MemoryFault> Memory::WriteBytes (
  std::uint32_t Address,
  std::span<const std::byte> Source
  ) noexcept
{
  std::expected<std::size_t, MemoryFault> Offset =
    CheckedRange (Bytes_.size (), Address, Source.size ());

  if (!Offset) {
    return std::unexpected (Offset.error ());
  }

  std::copy (Source.begin (), Source.end (), Bytes_.begin () + *Offset);
  return {};
}

std::expected<void, MemoryFault> Memory::FillBytes (
  std::uint32_t Address,
  std::size_t Size,
  std::byte Value
  ) noexcept
{
  std::expected<std::size_t, MemoryFault> Offset =
    CheckedRange (Bytes_.size (), Address, Size);

  if (!Offset) {
    return std::unexpected (Offset.error ());
  }

  std::fill_n (Bytes_.begin () + *Offset, Size, Value);
  return {};
}

} // namespace riscv::machine
