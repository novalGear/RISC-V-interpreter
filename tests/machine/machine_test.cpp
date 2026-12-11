#include "executable/elf_loader.hpp"
#include "machine/machine.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {

using riscv::executable::LoadElf;
using riscv::machine::HostIo;
using riscv::machine::HostIoError;
using riscv::machine::Machine;

constexpr std::size_t ElfHeaderSize = 52;
constexpr std::size_t ProgramHeaderSize = 32;
constexpr std::size_t SegmentOffset = 0x100;
constexpr std::uint32_t SegmentAddress = 0x1000;

void Put16 (
  std::vector<std::byte> &Bytes,
  std::size_t Offset,
  std::uint16_t Value
  )
{
  Bytes[Offset] = static_cast<std::byte> (Value);
  Bytes[Offset + 1] = static_cast<std::byte> (Value >> 8);
}

void Put32 (
  std::vector<std::byte> &Bytes,
  std::size_t Offset,
  std::uint32_t Value
  )
{
  for (std::size_t Index = 0; Index < 4; ++Index) {
    Bytes[Offset + Index] = static_cast<std::byte> (Value >> (Index * 8));
  }
}

constexpr std::uint32_t EncodeI (
  std::uint32_t Immediate,
  std::uint32_t Rs1,
  std::uint32_t Funct3,
  std::uint32_t Rd,
  std::uint32_t Opcode = 0x13U
  )
{
  return ((Immediate & 0xfffU) << 20) | (Rs1 << 15) | (Funct3 << 12) |
         (Rd << 7) | Opcode;
}

constexpr std::uint32_t EncodeR (
  std::uint32_t Funct7,
  std::uint32_t Rs2,
  std::uint32_t Rs1,
  std::uint32_t Funct3,
  std::uint32_t Rd
  )
{
  return (Funct7 << 25) | (Rs2 << 20) | (Rs1 << 15) | (Funct3 << 12) |
         (Rd << 7) | 0x33U;
}

constexpr std::uint32_t Addi (
  std::uint32_t Rd,
  std::uint32_t Rs1,
  std::int32_t Immediate
  )
{
  return EncodeI (static_cast<std::uint32_t> (Immediate), Rs1, 0, Rd);
}

constexpr std::uint32_t Load (
  std::uint32_t Rd,
  std::uint32_t Rs1,
  std::uint32_t Offset,
  std::uint32_t Funct3
  )
{
  return EncodeI (Offset, Rs1, Funct3, Rd, 0x03U);
}

constexpr std::uint32_t Lui (std::uint32_t Rd, std::uint32_t Immediate)
{
  return (Immediate << 12) | (Rd << 7) | 0x37U;
}

constexpr std::uint32_t Or (
  std::uint32_t Rd,
  std::uint32_t Rs1,
  std::uint32_t Rs2
  )
{
  return EncodeR (0, Rs2, Rs1, 6, Rd);
}

constexpr std::uint32_t Ecall = 0x00000073U;

std::vector<std::byte> Words (std::span<const std::uint32_t> Instructions)
{
  std::vector<std::byte> Bytes (Instructions.size () * 4);
  for (std::size_t Index = 0; Index < Instructions.size (); ++Index) {
    Put32 (Bytes, Index * 4, Instructions[Index]);
  }
  return Bytes;
}

std::vector<std::byte> MakeElf (
  std::span<const std::byte> FileBytes,
  std::uint32_t MemorySize = 0
  )
{
  if (MemorySize == 0) {
    MemorySize = static_cast<std::uint32_t> (FileBytes.size ());
  }

  std::vector<std::byte> Bytes (SegmentOffset + FileBytes.size ());
  Bytes[0] = std::byte{0x7f};
  Bytes[1] = std::byte{'E'};
  Bytes[2] = std::byte{'L'};
  Bytes[3] = std::byte{'F'};
  Bytes[4] = std::byte{1};
  Bytes[5] = std::byte{1};
  Bytes[6] = std::byte{1};

  Put16 (Bytes, 16, 2);
  Put16 (Bytes, 18, 243);
  Put32 (Bytes, 20, 1);
  Put32 (Bytes, 24, SegmentAddress);
  Put32 (Bytes, 28, ElfHeaderSize);
  Put16 (Bytes, 40, ElfHeaderSize);
  Put16 (Bytes, 42, ProgramHeaderSize);
  Put16 (Bytes, 44, 1);
  Put16 (Bytes, 46, 40);

  Put32 (Bytes, ElfHeaderSize, 1);
  Put32 (Bytes, ElfHeaderSize + 4, SegmentOffset);
  Put32 (Bytes, ElfHeaderSize + 8, SegmentAddress);
  Put32 (Bytes, ElfHeaderSize + 12, SegmentAddress);
  Put32 (Bytes, ElfHeaderSize + 16, static_cast<std::uint32_t> (FileBytes.size ()));
  Put32 (Bytes, ElfHeaderSize + 20, MemorySize);
  Put32 (Bytes, ElfHeaderSize + 24, 7);
  Put32 (Bytes, ElfHeaderSize + 28, 0x100);
  std::copy (FileBytes.begin (), FileBytes.end (), Bytes.begin () + SegmentOffset);
  return Bytes;
}

class TemporaryElf {
public:
  explicit TemporaryElf (std::span<const std::byte> Bytes)
    : Path_ (std::filesystem::temp_directory_path () /
             ("riscv-machine-test-" + std::to_string (NextId_++) + ".elf"))
  {
    std::ofstream Output (Path_, std::ios::binary | std::ios::trunc);
    Output.write (
      reinterpret_cast<const char *> (Bytes.data ()),
      static_cast<std::streamsize> (Bytes.size ())
      );
    Output.close ();
    if (!Output) {
      throw std::runtime_error ("failed to write temporary ELF fixture");
    }
  }

  ~TemporaryElf ()
  {
    std::error_code Ignored;
    std::filesystem::remove (Path_, Ignored);
  }

  const std::filesystem::path &Path () const noexcept
  {
    return Path_;
  }

private:
  inline static std::size_t NextId_ = 0;
  std::filesystem::path Path_;
};

class TestIo : public HostIo {
public:
  std::expected<std::size_t, HostIoError> Read (std::span<std::byte> Bytes) override
  {
    ++ReadCalls;
    if (FailRead) {
      return std::unexpected (HostIoError{"read failed"});
    }
    if (OverCountRead) {
      return Bytes.size () + 1;
    }

    std::size_t Count = std::min (
      {Bytes.size (), Input.size () - InputOffset, MaximumRead}
      );
    std::copy_n (Input.begin () + static_cast<std::ptrdiff_t> (InputOffset), Count, Bytes.begin ());
    InputOffset += Count;
    return Count;
  }

  std::expected<std::size_t, HostIoError> Write (std::span<const std::byte> Bytes) override
  {
    ++WriteCalls;
    if (FailWrite) {
      return std::unexpected (HostIoError{"write failed"});
    }
    if (OverCountWrite) {
      return Bytes.size () + 1;
    }

    std::size_t Count = std::min (Bytes.size (), MaximumWrite);
    Output.insert (Output.end (), Bytes.begin (), Bytes.begin () + Count);
    return Count;
  }

  std::vector<std::byte> Input;
  std::vector<std::byte> Output;
  std::size_t InputOffset = 0;
  std::size_t ReadCalls = 0;
  std::size_t WriteCalls = 0;
  bool FailRead = false;
  bool FailWrite = false;
  bool OverCountRead = false;
  bool OverCountWrite = false;
  std::size_t MaximumRead = std::numeric_limits<std::size_t>::max ();
  std::size_t MaximumWrite = std::numeric_limits<std::size_t>::max ();
};

bool Expect (bool Condition, std::string_view Description)
{
  if (!Condition) {
    std::cerr << "FAILED: " << Description << '\n';
  }
  return Condition;
}

std::expected<int, riscv::machine::MachineRunError> RunProgram (
  std::span<const std::byte> Segment,
  std::uint32_t MemorySize,
  std::span<const std::string_view> Arguments,
  TestIo &Io
  )
{
  TemporaryElf File (MakeElf (Segment, MemorySize));
  auto Image = LoadElf (File.Path ());
  if (!Image) {
    std::cerr << "FAILED: fixture ELF did not load: " << Image.error ().message << '\n';
    std::terminate ();
  }

  auto Created = Machine::Create (*Image, Arguments);
  if (!Created) {
    std::cerr << "FAILED: machine creation: " << Created.error ().Message << '\n';
    std::terminate ();
  }
  return (*Created)->Run (Io);
}

bool TestStartupArguments ()
{
  const std::vector<std::uint32_t> Program{
    Load (5, 2, 0, 2),
    Addi (5, 5, -2),
    Load (6, 2, 4, 2),
    Load (7, 6, 0, 4),
    Addi (7, 7, -'p'),
    Or (5, 5, 7),
    Load (7, 6, 4, 4),
    Or (5, 5, 7),
    Load (6, 2, 8, 2),
    Load (7, 6, 0, 4),
    Addi (7, 7, -'x'),
    Or (5, 5, 7),
    Load (7, 6, 2, 4),
    Or (5, 5, 7),
    Load (7, 2, 12, 2),
    Or (5, 5, 7),
    EncodeI (15, 2, 7, 7),
    Or (5, 5, 7),
    EncodeR (0, 5, 0, 3, 10),
    Addi (17, 0, 93),
    Ecall,
  };
  const std::vector<std::byte> Segment = Words (Program);
  const std::string_view Arguments[]{"prog", "xy"};
  TestIo Io;
  auto Result = RunProgram (Segment, Segment.size (), Arguments, Io);
  return Expect (Result && *Result == 0, "guest observes aligned argc/argv/string stack layout");
}

bool TestImageAndBssMapping ()
{
  const std::vector<std::uint32_t> Program{
    Lui (5, 1),
    Addi (5, 5, 0x100),
    Load (6, 5, 0, 4),
    Load (7, 5, 1, 4),
    EncodeR (0, 7, 6, 0, 10),
    Addi (10, 10, -42),
    Addi (17, 0, 93),
    Ecall,
  };
  std::vector<std::byte> Segment = Words (Program);
  Segment.resize (0x101);
  Segment[0x100] = std::byte{42};
  const std::string_view Arguments[]{"image"};
  TestIo Io;
  auto Result = RunProgram (Segment, 0x102, Arguments, Io);
  return Expect (Result && *Result == 0, "guest reads file bytes and zero-filled BSS");
}

bool TestExitStatus ()
{
  const std::uint32_t Program[]{Addi (10, 0, 37), Addi (17, 0, 93), Ecall};
  std::vector<std::byte> Segment = Words (Program);
  const std::string_view Arguments[]{"exit"};
  TestIo Io;
  auto Result = RunProgram (Segment, Segment.size (), Arguments, Io);
  return Expect (Result && *Result == 37, "exit returns guest status");
}

bool TestWriteContinuesAfterEcall ()
{
  const std::vector<std::uint32_t> Program{
    Addi (10, 0, 1),
    Lui (11, 1),
    Addi (11, 11, 0x100),
    Addi (12, 0, 2),
    Addi (17, 0, 64),
    Ecall,
    Addi (10, 0, 7),
    Addi (17, 0, 93),
    Ecall,
  };
  std::vector<std::byte> Segment = Words (Program);
  Segment.resize (0x102);
  Segment[0x100] = std::byte{'o'};
  Segment[0x101] = std::byte{'k'};
  const std::string_view Arguments[]{"write"};
  TestIo Io;
  auto Result = RunProgram (Segment, Segment.size (), Arguments, Io);
  const std::vector<std::byte> Expected{std::byte{'o'}, std::byte{'k'}};
  return Expect (Result && *Result == 7, "execution continues after write") &&
         Expect (Io.Output == Expected, "write copies guest bytes to host") &&
         Expect (Io.WriteCalls == 1, "write ECALL advances exactly once");
}

bool TestReadWriteEcho ()
{
  const std::vector<std::uint32_t> Program{
    Addi (10, 0, 0),
    Lui (11, 1),
    Addi (11, 11, 0x100),
    Addi (12, 0, 3),
    Addi (17, 0, 63),
    Ecall,
    Addi (12, 10, 0),
    Addi (10, 0, 1),
    Addi (17, 0, 64),
    Ecall,
    Addi (10, 0, 0),
    Addi (17, 0, 93),
    Ecall,
  };
  std::vector<std::byte> Segment = Words (Program);
  Segment.resize (0x100);
  const std::string_view Arguments[]{"echo"};
  TestIo Io;
  Io.Input = {std::byte{'a'}, std::byte{'b'}, std::byte{'c'}};
  auto Result = RunProgram (Segment, 0x103, Arguments, Io);
  return Expect (Result && *Result == 0, "echo exits successfully") &&
         Expect (Io.Output == Io.Input, "read bytes can be written back") &&
         Expect (Io.ReadCalls == 1 && Io.WriteCalls == 1, "echo performs one host read and write");
}

bool TestInvalidReadBufferPrecedesHostIo ()
{
  const std::uint32_t Program[]{
    Addi (10, 0, 0),
    Lui (11, 0x200),
    Addi (12, 0, 1),
    Addi (17, 0, 63),
    Ecall,
  };
  std::vector<std::byte> Segment = Words (Program);
  const std::string_view Arguments[]{"bad-buffer"};
  TestIo Io;
  auto Result = RunProgram (Segment, Segment.size (), Arguments, Io);
  if (!Expect (!Result, "invalid read buffer returns an error")) {
    return false;
  }
  const auto *Error = std::get_if<riscv::machine::GuestMemoryError> (&Result.error ());
  return Expect (Error != nullptr, "invalid read buffer is a guest-memory error") &&
         Expect (Error != nullptr && Error->Pc == SegmentAddress + 16 &&
                   Error->SystemCall == 63 && Error->Descriptor == 0 &&
                   Error->Requested == 1 && Error->Fault.Address == 0x200000,
                 "guest-memory error retains syscall, PC, and fault context") &&
         Expect (Io.ReadCalls == 0, "invalid read buffer is rejected before host input");
}

bool TestBadDescriptor ()
{
  const std::uint32_t Program[]{
    Addi (10, 0, 2),
    Addi (11, 0, 0),
    Addi (12, 0, 0),
    Addi (17, 0, 64),
    Ecall,
  };
  std::vector<std::byte> Segment = Words (Program);
  const std::string_view Arguments[]{"bad-fd"};
  TestIo Io;
  auto Result = RunProgram (Segment, Segment.size (), Arguments, Io);
  if (!Expect (!Result, "bad descriptor returns an error")) {
    return false;
  }
  const auto *Error = std::get_if<riscv::machine::BadFileDescriptorError> (&Result.error ());
  return Expect (Error != nullptr && Error->Pc == SegmentAddress + 16 &&
                   Error->SystemCall == 64 && Error->Descriptor == 2,
                 "bad descriptor error retains syscall and PC context") &&
         Expect (Io.WriteCalls == 0, "bad descriptor does not call host output");
}

bool TestUnknownSystemCall ()
{
  const std::uint32_t Program[]{Addi (17, 0, 12), Ecall};
  std::vector<std::byte> Segment = Words (Program);
  const std::string_view Arguments[]{"unknown"};
  TestIo Io;
  auto Result = RunProgram (Segment, Segment.size (), Arguments, Io);
  if (!Expect (!Result, "unknown syscall returns an error")) {
    return false;
  }
  const auto *Error = std::get_if<riscv::machine::UnknownSystemCallError> (&Result.error ());
  return Expect (Error != nullptr && Error->Pc == SegmentAddress + 4 &&
                   Error->SystemCall == 12,
                 "unknown syscall error retains syscall number and PC");
}

bool TestCpuTrapPropagation ()
{
  const std::uint32_t Program[]{0xffffffffU};
  std::vector<std::byte> Segment = Words (Program);
  const std::string_view Arguments[]{"trap"};
  TestIo Io;
  auto Result = RunProgram (Segment, Segment.size (), Arguments, Io);
  if (!Expect (!Result, "CPU trap returns an error")) {
    return false;
  }
  const auto *Error = std::get_if<riscv::machine::CpuTrapError> (&Result.error ());
  return Expect (Error != nullptr && Error->Trap.Pc == SegmentAddress &&
                   Error->Trap.Cause == riscv::cpu::TrapCause::IllegalInstruction,
                 "CPU trap retains concrete cause and PC");
}

bool TestFailedWriteCanBeRetried ()
{
  const std::vector<std::uint32_t> Program{
    Addi (10, 0, 1),
    Lui (11, 1),
    Addi (11, 11, 0x100),
    Addi (12, 0, 1),
    Addi (17, 0, 64),
    Ecall,
    Addi (10, 0, 9),
    Addi (17, 0, 93),
    Ecall,
  };
  std::vector<std::byte> Segment = Words (Program);
  Segment.resize (0x101);
  Segment[0x100] = std::byte{'r'};
  TemporaryElf File (MakeElf (Segment, Segment.size ()));
  auto Image = LoadElf (File.Path ());
  if (!Expect (Image.has_value (), "retry fixture ELF loads")) {
    return false;
  }
  const std::string_view Arguments[]{"retry"};
  TestIo Io;
  Io.FailWrite = true;
  auto Created = Machine::Create (*Image, Arguments);
  if (!Expect (Created.has_value (), "retry machine is created")) {
    return false;
  }
  auto First = (*Created)->Run (Io);
  bool Passed = Expect (!First, "host write failure returns an error");
  const auto *Error = First ? nullptr :
    std::get_if<riscv::machine::HostIoFailureError> (&First.error ());
  Passed = Expect (Error != nullptr && Error->SystemCall == 64 &&
                     Error->Descriptor == 1 && Error->Requested == 1 &&
                     Error->Message == "write failed",
                   "host write failure retains request context") && Passed;

  Io.FailWrite = false;
  auto Second = (*Created)->Run (Io);
  Passed = Expect (Second && *Second == 9, "failed ECALL can be retried") && Passed;
  Passed = Expect (
    Io.Output == std::vector<std::byte>{std::byte{'r'}},
    "retry writes the original guest buffer"
    ) && Passed;
  return Passed;
}

bool TestZeroLengthIoSkipsAddressAndAdapter ()
{
  const std::uint32_t Program[]{
    Addi (10, 0, 1),
    Lui (11, 0x200),
    Addi (12, 0, 0),
    Addi (17, 0, 64),
    Ecall,
    Addi (10, 0, 0),
    Addi (17, 0, 93),
    Ecall,
  };
  std::vector<std::byte> Segment = Words (Program);
  const std::string_view Arguments[]{"zero"};
  TestIo Io;
  auto Result = RunProgram (Segment, Segment.size (), Arguments, Io);
  return Expect (Result && *Result == 0, "zero-length write ignores invalid address") &&
         Expect (Io.WriteCalls == 0, "zero-length write skips host adapter");
}

bool TestHostOverCountIsRejected ()
{
  const std::vector<std::uint32_t> Program{
    Addi (10, 0, 0),
    Lui (11, 1),
    Addi (11, 11, 0x100),
    Addi (12, 0, 1),
    Addi (17, 0, 63),
    Ecall,
  };
  std::vector<std::byte> Segment = Words (Program);
  Segment.resize (0x100);
  const std::string_view Arguments[]{"over-count"};
  TestIo Io;
  Io.OverCountRead = true;
  auto Result = RunProgram (Segment, 0x101, Arguments, Io);
  if (!Expect (!Result, "host over-count returns an error")) {
    return false;
  }
  const auto *Error = std::get_if<riscv::machine::InvalidHostByteCountError> (
    &Result.error ()
    );
  return Expect (Error != nullptr && Error->Pc == SegmentAddress + 20 &&
                   Error->SystemCall == 63 && Error->Descriptor == 0 &&
                   Error->Requested == 1 && Error->Returned == 2,
                 "host over-count error retains requested and returned counts");
}

bool TestShortWriteCommitsProgress ()
{
  const std::vector<std::uint32_t> Program{
    Addi (10, 0, 1),
    Lui (11, 1),
    Addi (11, 11, 0x100),
    Addi (12, 0, 2),
    Addi (17, 0, 64),
    Ecall,
    Addi (10, 0, 0),
    Addi (17, 0, 93),
    Ecall,
  };
  std::vector<std::byte> Segment = Words (Program);
  Segment.resize (0x102);
  Segment[0x100] = std::byte{'a'};
  Segment[0x101] = std::byte{'b'};
  const std::string_view Arguments[]{"short-write"};
  TestIo Io;
  Io.MaximumWrite = 1;
  auto Result = RunProgram (Segment, Segment.size (), Arguments, Io);
  return Expect (Result && *Result == 0, "short write is committed as syscall success") &&
         Expect (Io.Output == std::vector<std::byte>{std::byte{'a'}},
                 "short write commits only transferred prefix") &&
         Expect (Io.WriteCalls == 1, "short write ECALL is not retried");
}

bool TestShortReadCommitsPrefix ()
{
  const std::vector<std::uint32_t> Program{
    Addi (10, 0, 0),
    Lui (11, 1),
    Addi (11, 11, 0x100),
    Addi (12, 0, 4),
    Addi (17, 0, 63),
    Ecall,
    Addi (5, 10, 0),
    Addi (10, 0, 1),
    Addi (12, 0, 4),
    Addi (17, 0, 64),
    Ecall,
    Addi (10, 5, 0),
    Addi (17, 0, 93),
    Ecall,
  };
  std::vector<std::byte> Segment = Words (Program);
  Segment.resize (0x104);
  Segment[0x100] = std::byte{'w'};
  Segment[0x101] = std::byte{'x'};
  Segment[0x102] = std::byte{'y'};
  Segment[0x103] = std::byte{'z'};
  const std::string_view Arguments[]{"short-read"};
  TestIo Io;
  Io.Input = {std::byte{'a'}, std::byte{'b'}, std::byte{'c'}, std::byte{'d'}};
  Io.MaximumRead = 2;
  auto Result = RunProgram (Segment, Segment.size (), Arguments, Io);
  const std::vector<std::byte> Expected{
    std::byte{'a'}, std::byte{'b'}, std::byte{'y'}, std::byte{'z'},
  };
  return Expect (Result && *Result == 2, "short read count is returned in a0") &&
         Expect (Io.Output == Expected,
                 "short read writes only its prefix and preserves the suffix") &&
         Expect (Io.ReadCalls == 1 && Io.WriteCalls == 1,
                 "short read ECALL advances exactly once");
}

} // namespace

int main ()
{
  bool Passed = true;
  Passed = TestStartupArguments () && Passed;
  Passed = TestImageAndBssMapping () && Passed;
  Passed = TestExitStatus () && Passed;
  Passed = TestWriteContinuesAfterEcall () && Passed;
  Passed = TestReadWriteEcho () && Passed;
  Passed = TestInvalidReadBufferPrecedesHostIo () && Passed;
  Passed = TestBadDescriptor () && Passed;
  Passed = TestUnknownSystemCall () && Passed;
  Passed = TestCpuTrapPropagation () && Passed;
  Passed = TestFailedWriteCanBeRetried () && Passed;
  Passed = TestZeroLengthIoSkipsAddressAndAdapter () && Passed;
  Passed = TestHostOverCountIsRejected () && Passed;
  Passed = TestShortWriteCommitsProgress () && Passed;
  Passed = TestShortReadCommitsPrefix () && Passed;
  return Passed ? 0 : 1;
}
