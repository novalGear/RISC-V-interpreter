#include "machine/machine.hpp"

#include "cpu/cpu.hpp"
#include "executable/elf_loader.hpp"
#include "machine/memory.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace riscv::machine {
namespace {

constexpr std::uint64_t StackReserve = 1024U * 1024U;
constexpr std::uint64_t StackAlignment = 16;
constexpr std::uint32_t InstructionSize = 4;
constexpr std::size_t StackPointerRegister = 2;
constexpr std::size_t Argument0Register = 10;
constexpr std::size_t Argument1Register = 11;
constexpr std::size_t Argument2Register = 12;
constexpr std::size_t SystemCallRegister = 17;
constexpr std::uint32_t ReadSystemCall = 63;
constexpr std::uint32_t WriteSystemCall = 64;
constexpr std::uint32_t ExitSystemCall = 93;

struct InitialLayout {
  std::size_t MemorySize;
  std::uint32_t StackPointer;
  std::vector<std::byte> StackBytes;
};

std::unexpected<MachineCreateError> LayoutError (std::string_view Message)
{
  return std::unexpected (MachineCreateError{
    MachineCreateErrorCode::InvalidLayout,
    Message,
  });
}

bool AddFits (std::uint64_t Left, std::uint64_t Right) noexcept
{
  return Right <= std::numeric_limits<std::uint64_t>::max () - Left;
}

void Store32 (
  std::span<std::byte> Destination,
  std::size_t Offset,
  std::uint32_t Value
  )
{
  for (std::size_t Index = 0; Index < 4; ++Index) {
    Destination[Offset + Index] = std::byte ((Value >> (Index * 8)) & 0xffU);
  }
}

std::expected<InitialLayout, MachineCreateError> CalculateLayout (
  const executable::ExecutableImage &Image,
  std::span<const std::string_view> Arguments
  )
{
  constexpr std::uint64_t Rv32MaximumAddress =
    std::numeric_limits<std::uint32_t>::max ();
  std::uint64_t HighestSegmentEnd = 0;
  std::uint64_t PreviousSegmentEnd = 0;
  bool FirstSegment = true;

  for (const executable::LoadSegment &Segment : Image.segments ()) {
    std::uint64_t Address = Segment.virtual_address ();
    std::uint64_t MemorySize = Segment.memory_size ();

    if (Segment.file_bytes ().size () > MemorySize ||
        !AddFits (Address, MemorySize) || Address + MemorySize > Rv32MaximumAddress) {
      return LayoutError ("load segment does not fit machine memory");
    }
    if (!FirstSegment && Address < PreviousSegmentEnd) {
      return LayoutError ("load segments overlap in machine memory");
    }

    FirstSegment = false;
    PreviousSegmentEnd = Address + MemorySize;
    HighestSegmentEnd = std::max (HighestSegmentEnd, PreviousSegmentEnd);
  }

  if (FirstSegment) {
    return LayoutError ("executable image has no load segments");
  }
  if (Arguments.size () > std::numeric_limits<std::uint32_t>::max ()) {
    return LayoutError ("argument count does not fit RV32 argc");
  }

  std::uint64_t PointerBytes = (static_cast<std::uint64_t> (Arguments.size ()) + 2) * 4;
  std::uint64_t StringBytes = 0;
  for (std::string_view Argument : Arguments) {
    if (Argument.size () >= std::numeric_limits<std::uint32_t>::max () ||
        !AddFits (StringBytes, static_cast<std::uint64_t> (Argument.size ()) + 1)) {
      return LayoutError ("argument strings do not fit RV32 memory");
    }
    StringBytes += static_cast<std::uint64_t> (Argument.size ()) + 1;
  }

  if (!AddFits (HighestSegmentEnd, StackReserve + StackAlignment - 1)) {
    return LayoutError ("stack reservation overflows machine memory");
  }
  std::uint64_t StackPointer =
    (HighestSegmentEnd + StackReserve + StackAlignment - 1) & ~(StackAlignment - 1);
  if (!AddFits (PointerBytes, StringBytes) ||
      !AddFits (StackPointer, PointerBytes + StringBytes)) {
    return LayoutError ("initial stack overflows machine memory");
  }

  std::uint64_t MemorySize = StackPointer + PointerBytes + StringBytes;
  if (StackPointer > Rv32MaximumAddress || MemorySize > Rv32MaximumAddress ||
      MemorySize > std::numeric_limits<std::size_t>::max ()) {
    return LayoutError ("executable and stack do not fit RV32 host memory");
  }

  std::vector<std::byte> StackBytes (static_cast<std::size_t> (PointerBytes + StringBytes));
  Store32 (StackBytes, 0, static_cast<std::uint32_t> (Arguments.size ()));
  std::size_t StringOffset = static_cast<std::size_t> (PointerBytes);
  for (std::size_t Index = 0; Index < Arguments.size (); ++Index) {
    std::uint64_t StringAddress = StackPointer + StringOffset;
    Store32 (StackBytes, (Index + 1) * 4, static_cast<std::uint32_t> (StringAddress));
    std::string_view Argument = Arguments[Index];
    std::transform (
      Argument.begin (),
      Argument.end (),
      StackBytes.begin () + StringOffset,
      [] (char Byte) { return static_cast<std::byte> (Byte); }
      );
    StringOffset += Argument.size () + 1;
  }

  return InitialLayout{
    static_cast<std::size_t> (MemorySize),
    static_cast<std::uint32_t> (StackPointer),
    std::move (StackBytes),
  };
}

} // namespace

Machine::Machine (std::size_t MemorySize)
  : MemorySize_ (MemorySize),
    Memory_ (MemorySize),
    Cpu_ (Memory_)
{
}

std::expected<std::unique_ptr<Machine>, MachineCreateError> Machine::Create (
  const executable::ExecutableImage &Image,
  std::span<const std::string_view> Arguments
  )
{
  try {
    std::expected<InitialLayout, MachineCreateError> Layout =
      CalculateLayout (Image, Arguments);
    if (!Layout) {
      return std::unexpected (std::move (Layout.error ()));
    }

    std::unique_ptr<Machine> Result (new Machine (Layout->MemorySize));
    for (const executable::LoadSegment &Segment : Image.segments ()) {
      std::expected<void, MemoryFault> Written = Result->Memory_.WriteBytes (
        Segment.virtual_address (), Segment.file_bytes ()
        );
      if (!Written) {
        return LayoutError ("validated load segment could not be mapped");
      }

      std::size_t ZeroSize = Segment.memory_size () - Segment.file_bytes ().size ();
      std::uint64_t ZeroAddress =
        static_cast<std::uint64_t> (Segment.virtual_address ()) + Segment.file_bytes ().size ();
      std::expected<void, MemoryFault> Zeroed = Result->Memory_.FillBytes (
        static_cast<std::uint32_t> (ZeroAddress), ZeroSize
        );
      if (!Zeroed) {
        return LayoutError ("validated BSS could not be mapped");
      }
    }

    std::expected<void, MemoryFault> StackWritten = Result->Memory_.WriteBytes (
      Layout->StackPointer, Layout->StackBytes
      );
    if (!StackWritten) {
      return LayoutError ("validated initial stack could not be mapped");
    }

    Result->Cpu_.SetRegister (StackPointerRegister, Layout->StackPointer);
    Result->Cpu_.SetPc (Image.entry_point ());
    return Result;
  } catch (const std::bad_alloc &) {
    return std::unexpected (MachineCreateError{
      MachineCreateErrorCode::HostResourceFailure,
      "host allocation failed while creating machine",
    });
  } catch (const std::length_error &) {
    return std::unexpected (MachineCreateError{
      MachineCreateErrorCode::HostResourceFailure,
      "host allocation size is unsupported while creating machine",
    });
  }
}

std::expected<void, MachineRunError> Machine::HandleEnvironmentCall (HostIo &Io)
{
  std::uint32_t SystemCall = Cpu_.Register (SystemCallRegister);
  std::uint32_t Descriptor = Cpu_.Register (Argument0Register);
  std::uint32_t Address = Cpu_.Register (Argument1Register);
  std::uint32_t Requested = Cpu_.Register (Argument2Register);

  if (SystemCall != ReadSystemCall && SystemCall != WriteSystemCall) {
    return std::unexpected (UnknownSystemCallError{Cpu_.Pc (), SystemCall});
  }

  std::uint32_t ExpectedDescriptor = SystemCall == ReadSystemCall ? 0 : 1;
  if (Descriptor != ExpectedDescriptor) {
    return std::unexpected (BadFileDescriptorError{
      Cpu_.Pc (), SystemCall, Descriptor,
    });
  }

  if (Requested == 0) {
    Cpu_.SetRegister (Argument0Register, 0);
    Cpu_.SetPc (Cpu_.Pc () + InstructionSize);
    return {};
  }

  std::uint64_t BufferEnd = static_cast<std::uint64_t> (Address) + Requested;
  if (Address > MemorySize_ || BufferEnd > MemorySize_) {
    return std::unexpected (GuestMemoryError{
      Cpu_.Pc (), SystemCall, Descriptor, Requested,
      MemoryFault{MemoryFaultKind::AccessFault, Address},
    });
  }

  std::vector<std::byte> Buffer;
  try {
    Buffer.resize (Requested);
  } catch (const std::bad_alloc &) {
    return std::unexpected (HostResourceFailureError{
      Cpu_.Pc (), SystemCall, Descriptor, Requested,
      "host allocation failed for guest I/O buffer",
    });
  } catch (const std::length_error &) {
    return std::unexpected (HostResourceFailureError{
      Cpu_.Pc (), SystemCall, Descriptor, Requested,
      "host allocation size is unsupported for guest I/O buffer",
    });
  }
  std::expected<void, MemoryFault> GuestAccess = Memory_.ReadBytes (Address, Buffer);
  if (!GuestAccess) {
    return std::unexpected (GuestMemoryError{
      Cpu_.Pc (), SystemCall, Descriptor, Requested, GuestAccess.error (),
    });
  }

  std::expected<std::size_t, HostIoError> Transferred =
    SystemCall == ReadSystemCall ? Io.Read (Buffer) : Io.Write (Buffer);
  if (!Transferred) {
    return std::unexpected (HostIoFailureError{
      Cpu_.Pc (), SystemCall, Descriptor, Requested,
      std::move (Transferred.error ().Message),
    });
  }
  if (*Transferred > Requested) {
    return std::unexpected (InvalidHostByteCountError{
      Cpu_.Pc (), SystemCall, Descriptor, Requested, *Transferred,
    });
  }

  if (SystemCall == ReadSystemCall) {
    std::expected<void, MemoryFault> Written = Memory_.WriteBytes (
      Address, std::span<const std::byte> (Buffer).first (*Transferred)
      );
    if (!Written) {
      return std::unexpected (GuestMemoryError{
        Cpu_.Pc (), SystemCall, Descriptor, Requested, Written.error (),
      });
    }
  }

  Cpu_.SetRegister (Argument0Register, static_cast<std::uint32_t> (*Transferred));
  Cpu_.SetPc (Cpu_.Pc () + InstructionSize);
  return {};
}

std::expected<int, MachineRunError> Machine::Run (HostIo &Io)
{
  while (true) {
    std::expected<void, cpu::Trap> Step = Cpu_.Step ();
    if (Step) {
      continue;
    }

    if (Step.error ().Cause != cpu::TrapCause::EnvironmentCall) {
      return std::unexpected (CpuTrapError{Step.error ()});
    }

    if (Cpu_.Register (SystemCallRegister) == ExitSystemCall) {
      return static_cast<int> (Cpu_.Register (Argument0Register));
    }

    std::expected<void, MachineRunError> Handled = HandleEnvironmentCall (Io);
    if (!Handled) {
      return std::unexpected (std::move (Handled.error ()));
    }
  }
}

} // namespace riscv::machine
