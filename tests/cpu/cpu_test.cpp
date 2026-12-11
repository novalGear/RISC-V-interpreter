#include "cpu/cpu.hpp"
#include "decoder/decoder.hpp"
#include "machine/memory.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string_view>

namespace {

using riscv::cpu::Cpu;
using riscv::cpu::Trap;
using riscv::cpu::TrapCause;
using riscv::machine::Memory;
using riscv::machine::MemoryFault;
using riscv::machine::MemoryFaultKind;

constexpr std::uint32_t EncodeR (
  std::uint32_t Funct7,
  std::uint32_t Rs2,
  std::uint32_t Rs1,
  std::uint32_t Funct3,
  std::uint32_t Rd
  )
{
  return (Funct7 << 25) | (Rs2 << 20) | (Rs1 << 15) | (Funct3 << 12) | (Rd << 7) |
         0x33U;
}

constexpr std::uint32_t EncodeFloat (
  std::uint32_t Funct7,
  std::uint32_t Rs2,
  std::uint32_t Rs1,
  std::uint32_t Rm,
  std::uint32_t Rd
  )
{
  return (Funct7 << 25) | (Rs2 << 20) | (Rs1 << 15) | (Rm << 12) | (Rd << 7) |
         0x53U;
}

constexpr std::uint32_t EncodeI (
  std::uint32_t Immediate,
  std::uint32_t Rs1,
  std::uint32_t Funct3,
  std::uint32_t Rd,
  std::uint32_t Opcode = 0x13U
  )
{
  return ((Immediate & 0xfffU) << 20) | (Rs1 << 15) | (Funct3 << 12) | (Rd << 7) |
         Opcode;
}

constexpr std::uint32_t EncodeS (
  std::uint32_t Immediate,
  std::uint32_t Rs2,
  std::uint32_t Rs1,
  std::uint32_t Funct3
  )
{
  return ((Immediate & 0xfe0U) << 20) | (Rs2 << 20) | (Rs1 << 15) | (Funct3 << 12) |
         ((Immediate & 0x1fU) << 7) | 0x23U;
}

constexpr std::uint32_t EncodeB (
  std::uint32_t Immediate,
  std::uint32_t Rs2,
  std::uint32_t Rs1,
  std::uint32_t Funct3
  )
{
  return ((Immediate & 0x1000U) << 19) | ((Immediate & 0x7e0U) << 20) |
         (Rs2 << 20) | (Rs1 << 15) | (Funct3 << 12) |
         ((Immediate & 0x1eU) << 7) | ((Immediate & 0x800U) >> 4) | 0x63U;
}

constexpr std::uint32_t EncodeU (
  std::uint32_t Immediate,
  std::uint32_t Rd,
  std::uint32_t Opcode
  )
{
  return (Immediate << 12) | (Rd << 7) | Opcode;
}

bool Expect (bool Condition, std::string_view Description)
{
  if (!Condition) {
    std::cerr << "FAILED: " << Description << '\n';
  }

  return Condition;
}

bool PutInstruction (Memory &Memory, std::uint32_t Address, std::uint32_t Word)
{
  return Expect (Memory.Write32 (Address, Word).has_value (), "instruction setup");
}

bool ExpectTrap (
  const std::expected<void, Trap> &Result,
  TrapCause Cause,
  std::uint32_t Pc,
  std::string_view Description
  )
{
  if (!Expect (!Result.has_value (), Description)) {
    return false;
  }

  const Trap &Caught = Result.error ();
  return Expect (Caught.Cause == Cause, "trap cause") &&
         Expect (Caught.Pc == Pc, "faulting PC");
}

bool ExpectFaultAddress (
  const std::expected<void, Trap> &Result,
  std::uint32_t Address,
  std::string_view Description
  )
{
  if (!Expect (!Result.has_value (), Description)) {
    return false;
  }

  return Expect (Result.error ().FaultAddress == Address, Description);
}

template<typename Value>
bool ExpectMemoryFault (
  const std::expected<Value, MemoryFault> &Result,
  MemoryFaultKind Kind,
  std::string_view Description
  )
{
  if (!Expect (!Result.has_value (), Description)) {
    return false;
  }

  return Expect (Result.error ().Kind == Kind, Description);
}

bool TestMemoryAccess ()
{
  Memory GuestMemory (8);
  bool Passed = Expect (GuestMemory.Write32 (0, 0x78563412U).has_value (), "write word");
  Passed = Expect (GuestMemory.Read32 (0).value () == 0x78563412U, "little-endian round trip") && Passed;
  Passed = Expect (GuestMemory.Read8 (0).value () == std::byte{0x12}, "byte reads low address first") && Passed;
  Passed = Expect (GuestMemory.Read16 (2).value () == 0x7856U, "halfword reads little-endian") && Passed;
  Passed = Expect (GuestMemory.Write8 (1, 0xabU).has_value (), "write byte") && Passed;
  Passed = Expect (GuestMemory.Read16 (0).value () == 0xab12U, "byte write changes one byte") && Passed;
  Passed = Expect (GuestMemory.Write16 (4, 0xcdefU).has_value (), "write halfword") && Passed;
  Passed = Expect (GuestMemory.Read8 (4).value () == std::byte{0xef}, "halfword low byte") && Passed;
  Passed = Expect (GuestMemory.Read8 (5).value () == std::byte{0xcd}, "halfword high byte") && Passed;

  const auto Misaligned = GuestMemory.Read32 (2);
  Passed = ExpectMemoryFault (Misaligned, MemoryFaultKind::Misaligned, "misaligned read fails") && Passed;
  Passed = ExpectMemoryFault (
    GuestMemory.Read16 (1), MemoryFaultKind::Misaligned, "misaligned halfword read fails"
    ) && Passed;

  const auto OutOfRange = GuestMemory.Write32 (8, 0xffffffffU);
  Passed = ExpectMemoryFault (OutOfRange, MemoryFaultKind::AccessFault, "out-of-range write fails") && Passed;
  Passed = Expect (
    GuestMemory.Read32 (4).value () == 0x0000cdefU,
    "failed write changes no bytes"
    ) && Passed;

  Memory ShortMemory (6);
  const auto PartialWrite = ShortMemory.Write32 (4, 0xaabbccddU);
  Passed = ExpectMemoryFault (
    PartialWrite, MemoryFaultKind::AccessFault, "partial out-of-range write fails"
    ) && Passed;
  Passed = Expect (
    ShortMemory.Read8 (4).value () == std::byte{0},
    "failed write preserves first prefix byte"
    ) && Passed;
  Passed = Expect (
    ShortMemory.Read8 (5).value () == std::byte{0},
    "failed write preserves second prefix byte"
    ) && Passed;

  Memory ShortHalfwordMemory (5);
  Passed = ExpectMemoryFault (
    ShortHalfwordMemory.Write16 (4, 0xaabbU),
    MemoryFaultKind::AccessFault,
    "partial halfword write fails"
    ) && Passed;
  Passed = Expect (
    ShortHalfwordMemory.Read8 (4).value () == std::byte{0},
    "failed halfword write preserves prefix byte"
    ) && Passed;
  return Passed;
}

bool TestBulkMemoryAccess ()
{
  Memory GuestMemory (8);
  constexpr std::array Source{
    std::byte{0x12},
    std::byte{0x34},
    std::byte{0x56},
    std::byte{0x78},
  };
  std::array<std::byte, Source.size ()> Destination{};

  bool Passed = Expect (
    GuestMemory.WriteBytes (4, Source).has_value (),
    "bulk write may end at upper bound"
    );
  Passed = Expect (
    GuestMemory.ReadBytes (4, Destination).has_value (),
    "bulk read may end at upper bound"
    ) && Passed;
  Passed = Expect (Destination == Source, "bulk byte round trip") && Passed;

  Passed = Expect (
    GuestMemory.FillBytes (2, 4, std::byte{0xa5}).has_value (),
    "bulk fill succeeds"
    ) && Passed;
  constexpr std::array Filled{
    std::byte{0xa5},
    std::byte{0xa5},
    std::byte{0xa5},
    std::byte{0xa5},
  };
  Destination.fill (std::byte{0});
  Passed = Expect (GuestMemory.ReadBytes (2, Destination).has_value (), "read filled bytes") && Passed;
  Passed = Expect (Destination == Filled, "bulk fill writes every byte") && Passed;
  Passed = Expect (GuestMemory.FillBytes (2, 4).has_value (), "bulk zero fill succeeds") && Passed;
  Destination.fill (std::byte{0xff});
  Passed = Expect (GuestMemory.ReadBytes (2, Destination).has_value (), "read zeroed bytes") && Passed;
  Passed = Expect (
    Destination == std::array<std::byte, 4>{},
    "default bulk fill writes zero bytes"
    ) && Passed;

  Passed = Expect (
    GuestMemory.ReadBytes (8, std::span<std::byte>{}).has_value (),
    "empty read succeeds at upper bound"
    ) && Passed;
  Passed = Expect (
    GuestMemory.WriteBytes (8, std::span<const std::byte>{}).has_value (),
    "empty write succeeds at upper bound"
    ) && Passed;
  Passed = Expect (
    GuestMemory.FillBytes (8, 0).has_value (),
    "empty fill succeeds at upper bound"
    ) && Passed;
  Passed = ExpectMemoryFault (
    GuestMemory.FillBytes (9, 0),
    MemoryFaultKind::AccessFault,
    "empty range beyond upper bound fails"
    ) && Passed;

  const std::byte LastByte = GuestMemory.Read8 (7).value ();
  constexpr std::array TooLarge{std::byte{0x11}, std::byte{0x22}};
  Passed = ExpectMemoryFault (
    GuestMemory.WriteBytes (7, TooLarge),
    MemoryFaultKind::AccessFault,
    "out-of-range bulk write fails"
    ) && Passed;
  Passed = Expect (
    GuestMemory.Read8 (7).value () == LastByte,
    "failed bulk write changes no bytes"
    ) && Passed;
  Passed = ExpectMemoryFault (
    GuestMemory.FillBytes (7, 2, std::byte{0xee}),
    MemoryFaultKind::AccessFault,
    "out-of-range bulk fill fails"
    ) && Passed;
  Passed = Expect (
    GuestMemory.Read8 (7).value () == LastByte,
    "failed bulk fill changes no bytes"
    ) && Passed;

  std::array FailedReadDestination{std::byte{0xcc}, std::byte{0xdd}};
  Passed = ExpectMemoryFault (
    GuestMemory.ReadBytes (7, FailedReadDestination),
    MemoryFaultKind::AccessFault,
    "out-of-range bulk read fails"
    ) && Passed;
  Passed = Expect (
    FailedReadDestination == std::array{std::byte{0xcc}, std::byte{0xdd}},
    "failed bulk read leaves destination unchanged"
    ) && Passed;
  Passed = ExpectMemoryFault (
    GuestMemory.FillBytes (std::numeric_limits<std::uint32_t>::max (), 2),
    MemoryFaultKind::AccessFault,
    "overflowing guest range fails"
    ) && Passed;
  return Passed;
}

bool TestArithmeticX0AndAliasing ()
{
  Memory GuestMemory (32);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, 0x002080b3U); // add x1, x1, x2
  Passed = PutInstruction (GuestMemory, 4, 0xfff08013U) && Passed; // addi x0, x1, -1
  Passed = PutInstruction (GuestMemory, 8, 0xffe08193U) && Passed; // addi x3, x1, -2
  Passed = PutInstruction (GuestMemory, 12, 0x002001b3U) && Passed; // add x3, x0, x2
  Passed = PutInstruction (GuestMemory, 16, EncodeR (0x20, 2, 1, 0, 2)) && Passed;
  Passed = PutInstruction (GuestMemory, 20, EncodeI (0xfffU, 1, 4, 1)) && Passed;
  Processor.SetRegister (1, 0xffffffffU);
  Processor.SetRegister (2, 2);

  Passed = Expect (Processor.Step ().has_value (), "aliased add executes") && Passed;
  Passed = Expect (Processor.Register (1) == 1, "add wraps and reads before write") && Passed;
  Passed = Expect (Processor.Pc () == 4, "sequential PC advances") && Passed;
  Passed = Expect (Processor.Step ().has_value (), "addi to x0 executes") && Passed;
  Passed = Expect (Processor.Register (0) == 0, "x0 remains zero") && Passed;
  Passed = Expect (Processor.Pc () == 8, "second sequential PC") && Passed;
  Passed = Expect (Processor.Step ().has_value (), "signed addi executes") && Passed;
  Passed = Expect (Processor.Register (3) == 0xffffffffU, "addi uses wrapping immediate") && Passed;
  Processor.SetRegister (0, 0xffffffffU);
  Passed = Expect (Processor.Step ().has_value (), "add sourcing x0 executes") && Passed;
  Passed = Expect (Processor.Register (3) == 2, "x0 reads as zero") && Passed;
  Processor.SetRegister (1, 10);
  Processor.SetRegister (2, 3);
  Passed = Expect (Processor.Step ().has_value (), "sub aliased with rs2 executes") && Passed;
  Passed = Expect (Processor.Register (2) == 7, "destination reads rs2 before write") && Passed;
  Processor.SetRegister (1, 0xaaaaaaaaU);
  Passed = Expect (Processor.Step ().has_value (), "xori aliased with rs1 executes") && Passed;
  Passed = Expect (Processor.Register (1) == 0x55555555U, "immediate source is read before write") && Passed;
  return Passed;
}

bool TestRegisterIntegerOperations ()
{
  struct Case {
    std::uint32_t Instruction;
    std::uint32_t Left;
    std::uint32_t Right;
    std::uint32_t Expected;
    std::string_view Description;
  };
  constexpr std::array Cases{
    Case{EncodeR (0x00, 2, 1, 0, 3), 0x7fffffffU, 1, 0x80000000U, "add signed boundary"},
    Case{EncodeR (0x20, 2, 1, 0, 3), 0x80000000U, 1, 0x7fffffffU, "sub signed boundary"},
    Case{EncodeR (0x00, 2, 1, 1, 3), 1, 32, 1, "sll masks register shift to zero"},
    Case{EncodeR (0x00, 2, 1, 1, 3), 1, 63, 0x80000000U, "sll masks register shift to 31"},
    Case{EncodeR (0x00, 2, 1, 2, 3), 0xffffffffU, 0, 1, "slt compares signed values"},
    Case{EncodeR (0x00, 2, 1, 3, 3), 0xffffffffU, 0, 0, "sltu disagrees with signed comparison"},
    Case{EncodeR (0x00, 2, 1, 4, 3), 0xa5a5ffffU, 0x0f0ff0f0U, 0xaaaa0f0fU, "xor"},
    Case{EncodeR (0x00, 2, 1, 5, 3), 0x80000000U, 32, 0x80000000U, "srl masks register shift to zero"},
    Case{EncodeR (0x00, 2, 1, 5, 3), 0x80000000U, 63, 1, "srl masks register shift to 31"},
    Case{EncodeR (0x20, 2, 1, 5, 3), 0x80000000U, 63, 0xffffffffU, "sra masks and sign-fills"},
    Case{EncodeR (0x00, 2, 1, 6, 3), 0xa5000000U, 0x00a50000U, 0xa5a50000U, "or"},
    Case{EncodeR (0x00, 2, 1, 7, 3), 0xa5a5ffffU, 0x0f0ff0f0U, 0x0505f0f0U, "and"},
  };

  Memory GuestMemory (Cases.size () * 4);
  Cpu Processor (GuestMemory);
  bool Passed = true;
  for (std::size_t Index = 0; Index < Cases.size (); ++Index) {
    const Case &Current = Cases[Index];
    Passed = PutInstruction (GuestMemory, Index * 4, Current.Instruction) && Passed;
    Processor.SetRegister (1, Current.Left);
    Processor.SetRegister (2, Current.Right);
    Passed = Expect (Processor.Step ().has_value (), Current.Description) && Passed;
    Passed = Expect (Processor.Register (3) == Current.Expected, Current.Description) && Passed;
  }
  return Passed;
}

bool TestImmediateIntegerOperations ()
{
  struct Case {
    std::uint32_t Instruction;
    std::uint32_t Source;
    std::uint32_t Expected;
    std::string_view Description;
  };
  constexpr std::array Cases{
    Case{EncodeI (1, 1, 0, 3), 0x7fffffffU, 0x80000000U, "addi signed boundary"},
    Case{EncodeI (0x800, 1, 2, 3), 0xfffff800U, 0, "slti equal immediate minimum"},
    Case{EncodeI (0x7ff, 1, 2, 3), 0x80000000U, 1, "slti signed boundary"},
    Case{EncodeI (0xfff, 1, 3, 3), 0, 1, "sltiu sign-extends before unsigned comparison"},
    Case{EncodeI (0xfff, 1, 3, 3), 0xffffffffU, 0, "sltiu unsigned equality"},
    Case{EncodeI (0xf0f, 1, 4, 3), 0xaaaa0000U, 0x5555ff0fU, "xori sign-extended immediate"},
    Case{EncodeI (0xf0f, 1, 6, 3), 0x000000f0U, 0xffffffffU, "ori sign-extended immediate"},
    Case{EncodeI (0xf0f, 1, 7, 3), 0x12345678U, 0x12345608U, "andi sign-extended immediate"},
    Case{EncodeI (0, 1, 1, 3), 0x80000001U, 0x80000001U, "slli zero"},
    Case{EncodeI (31, 1, 1, 3), 1, 0x80000000U, "slli 31"},
    Case{EncodeI (0, 1, 5, 3), 0x80000001U, 0x80000001U, "srli zero"},
    Case{EncodeI (31, 1, 5, 3), 0x80000000U, 1, "srli 31"},
    Case{EncodeI (0x400, 1, 5, 3), 0x80000001U, 0x80000001U, "srai zero"},
    Case{EncodeI (0x41f, 1, 5, 3), 0x80000000U, 0xffffffffU, "srai 31"},
  };

  Memory GuestMemory (Cases.size () * 4);
  Cpu Processor (GuestMemory);
  bool Passed = true;
  for (std::size_t Index = 0; Index < Cases.size (); ++Index) {
    const Case &Current = Cases[Index];
    Passed = PutInstruction (GuestMemory, Index * 4, Current.Instruction) && Passed;
    Processor.SetRegister (1, Current.Source);
    Passed = Expect (Processor.Step ().has_value (), Current.Description) && Passed;
    Passed = Expect (Processor.Register (3) == Current.Expected, Current.Description) && Passed;
  }
  return Passed;
}

bool TestMultiplyExtension ()
{
  struct Case {
    std::uint32_t Funct3;
    std::uint32_t Left;
    std::uint32_t Right;
    std::uint32_t Expected;
    std::string_view Description;
  };
  constexpr std::array Cases{
    Case{0, 0xfffffffeU, 3, 0xfffffffaU, "mul returns low half"},
    Case{1, 0xfffffffeU, 3, 0xffffffffU, "mulh signed high half"},
    Case{2, 0xfffffffeU, 0xffffffffU, 0xfffffffeU, "mulhsu mixed-sign high half"},
    Case{3, 0xfffffffeU, 0xffffffffU, 0xfffffffdU, "mulhu unsigned high half"},
  };

  Memory GuestMemory (Cases.size () * 4);
  Cpu Processor (GuestMemory);
  bool Passed = true;
  for (std::size_t Index = 0; Index < Cases.size (); ++Index) {
    const Case &Current = Cases[Index];
    Passed = PutInstruction (
      GuestMemory, Index * 4, EncodeR (0x01, 2, 1, Current.Funct3, 3)
      ) && Passed;
    Processor.SetRegister (1, Current.Left);
    Processor.SetRegister (2, Current.Right);
    Passed = Expect (Processor.Step ().has_value (), Current.Description) && Passed;
    Passed = Expect (Processor.Register (3) == Current.Expected, Current.Description) && Passed;
  }
  return Passed;
}

bool TestDivideExtension ()
{
  struct Case {
    std::uint32_t Funct3;
    std::uint32_t Dividend;
    std::uint32_t Divisor;
    std::uint32_t Expected;
    std::string_view Description;
  };
  constexpr std::array Cases{
    Case{4, 0xfffffff9U, 3, 0xfffffffeU, "div rounds toward zero"},
    Case{5, 0xfffffff9U, 3, 0x55555553U, "divu uses unsigned operands"},
    Case{6, 0xfffffff8U, 3, 0xfffffffeU, "rem follows signed dividend"},
    Case{7, 0xfffffff8U, 3, 2, "remu uses unsigned operands"},
    Case{4, 7, 0, 0xffffffffU, "div by zero"},
    Case{5, 7, 0, 0xffffffffU, "divu by zero"},
    Case{6, 0x80000001U, 0, 0x80000001U, "rem by zero returns dividend"},
    Case{7, 0x80000001U, 0, 0x80000001U, "remu by zero returns dividend"},
    Case{4, 0x80000000U, 0xffffffffU, 0x80000000U, "div minimum overflow"},
    Case{6, 0x80000000U, 0xffffffffU, 0, "rem minimum overflow"},
  };

  Memory GuestMemory (Cases.size () * 4);
  Cpu Processor (GuestMemory);
  bool Passed = true;
  for (std::size_t Index = 0; Index < Cases.size (); ++Index) {
    const Case &Current = Cases[Index];
    Passed = PutInstruction (
      GuestMemory, Index * 4, EncodeR (0x01, 2, 1, Current.Funct3, 3)
      ) && Passed;
    Processor.SetRegister (1, Current.Dividend);
    Processor.SetRegister (2, Current.Divisor);
    Passed = Expect (Processor.Step ().has_value (), Current.Description) && Passed;
    Passed = Expect (Processor.Register (3) == Current.Expected, Current.Description) && Passed;
  }
  return Passed;
}

bool TestBundledZbbExtensions ()
{
  struct Case {
    std::uint32_t Instruction;
    std::uint32_t Expected;
    std::string_view Description;
  };
  constexpr std::array Cases{
    Case{EncodeI (0x604, 1, 1, 3), 0xffffff80U, "sext.b sign-extends byte"},
    Case{EncodeI (0x605, 1, 1, 3), 0xffff8080U, "sext.h sign-extends halfword"},
    Case{EncodeR (0x04, 0, 1, 4, 3), 0x00008080U, "zext.h zero-extends halfword"},
  };

  Memory GuestMemory (Cases.size () * 4);
  Cpu Processor (GuestMemory);
  Processor.SetRegister (1, 0xdead8080U);
  bool Passed = true;
  for (std::size_t Index = 0; Index < Cases.size (); ++Index) {
    const Case &Current = Cases[Index];
    Passed = PutInstruction (GuestMemory, Index * 4, Current.Instruction) && Passed;
    Passed = Expect (Processor.Step ().has_value (), Current.Description) && Passed;
    Passed = Expect (Processor.Register (3) == Current.Expected, Current.Description) && Passed;
  }
  return Passed;
}

bool TestAndn ()
{
  Memory GuestMemory (8);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, EncodeR (0x20, 2, 1, 7, 2));
  Passed = PutInstruction (GuestMemory, 4, EncodeR (0x20, 0, 1, 7, 0)) && Passed;
  Processor.SetRegister (1, 0x12345678U);
  Processor.SetRegister (2, 0x87654321U);

  Passed = Expect (Processor.Step ().has_value (), "andn executes") && Passed;
  Passed = Expect (Processor.Register (2) == 0x10101458U, "andn clears rs2 bits in rs1") && Passed;
  Passed = Expect (Processor.Pc () == 4, "andn advances PC") && Passed;
  Passed = Expect (Processor.Step ().has_value (), "andn to x0 executes") && Passed;
  Passed = Expect (Processor.Register (0) == 0, "andn discards x0 result") && Passed;
  return Passed;
}

bool TestFloatingArithmeticAndConversion ()
{
  struct ArithmeticCase {
    std::uint32_t Funct7;
    std::uint32_t Left;
    std::uint32_t Right;
    std::uint32_t Expected;
    std::string_view Description;
  };
  constexpr std::array Cases{
    ArithmeticCase{0x00, 0x3fc00000U, 0x40100000U, 0x40700000U, "fadd.s"},
    ArithmeticCase{0x04, 0x3fc00000U, 0x40100000U, 0xbf400000U, "fsub.s"},
    ArithmeticCase{0x08, 0x3fc00000U, 0x40100000U, 0x40580000U, "fmul.s"},
    ArithmeticCase{0x0c, 0x40100000U, 0x3fc00000U, 0x3fc00000U, "fdiv.s"},
  };

  Memory GuestMemory ((Cases.size () + 4) * 4);
  Cpu Processor (GuestMemory);
  bool Passed = Expect (Processor.Frm () == 0, "frm initializes to RNE");
  Passed = Expect (Processor.Fflags () == 0, "fflags initializes clear") && Passed;
  for (std::size_t Index = 0; Index < Cases.size (); ++Index) {
    const ArithmeticCase &Current = Cases[Index];
    Passed = PutInstruction (
      GuestMemory, Index * 4, EncodeFloat (Current.Funct7, 2, 1, 0, 3)
      ) && Passed;
    Processor.SetFloatRegisterBits (1, Current.Left);
    Processor.SetFloatRegisterBits (2, Current.Right);
    Passed = Expect (Processor.Step ().has_value (), Current.Description) && Passed;
    Passed = Expect (
      Processor.FloatRegisterBits (3) == Current.Expected, Current.Description
      ) && Passed;
  }

  Passed = PutInstruction (GuestMemory, 16, EncodeFloat (0x68, 0, 1, 0, 3)) && Passed;
  Processor.SetRegister (1, 0xfffffffdU);
  Passed = Expect (Processor.Step ().has_value (), "fcvt.s.w exact executes") && Passed;
  Passed = Expect (
    Processor.FloatRegisterBits (3) == 0xc0400000U, "fcvt.s.w converts signed word"
    ) && Passed;

  Passed = PutInstruction (GuestMemory, 20, EncodeFloat (0x68, 0, 1, 7, 3)) && Passed;
  Processor.SetRegister (1, 0x01000001U);
  Passed = Expect (Processor.Step ().has_value (), "dynamic RNE fcvt.s.w executes") && Passed;
  Passed = Expect (
    Processor.FloatRegisterBits (3) == 0x4b800000U, "fcvt.s.w rounds to nearest even"
    ) && Passed;
  Passed = Expect (Processor.Fflags () == 0x01U, "inexact conversion accrues NX") && Passed;

  Passed = PutInstruction (GuestMemory, 24, EncodeFloat (0x00, 2, 1, 5, 3)) && Passed;
  Processor.SetFloatRegisterBits (3, 0xdeadbeefU);
  auto Result = Processor.Step ();
  Passed = ExpectTrap (
    Result, TrapCause::IllegalInstruction, 24, "invalid static rounding mode traps"
    ) && Passed;
  Passed = Expect (
    Processor.FloatRegisterBits (3) == 0xdeadbeefU, "rounding trap preserves destination"
    ) && Passed;
  Passed = Expect (Processor.Fflags () == 0x01U, "rounding trap preserves flags") && Passed;
  Passed = Expect (Processor.Pc () == 24, "rounding trap preserves PC") && Passed;

  Passed = PutInstruction (GuestMemory, 28, EncodeFloat (0x00, 2, 1, 7, 3)) && Passed;
  Processor.SetPc (28);
  Processor.SetFrm (1);
  Result = Processor.Step ();
  Passed = ExpectTrap (
    Result, TrapCause::IllegalInstruction, 28, "unsupported dynamic rounding mode traps"
    ) && Passed;
  Passed = Expect (
    Processor.FloatRegisterBits (3) == 0xdeadbeefU, "dynamic rounding trap preserves destination"
    ) && Passed;
  Passed = Expect (Processor.Fflags () == 0x01U, "dynamic rounding trap preserves flags") && Passed;
  return Passed;
}

bool TestFloatingRawTransfersAndLoadFaults ()
{
  Memory GuestMemory (64);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, EncodeI (0, 1, 2, 3, 0x07U));
  Passed = PutInstruction (GuestMemory, 4, EncodeFloat (0x70, 0, 3, 0, 4)) && Passed;
  Passed = PutInstruction (GuestMemory, 8, EncodeI (0, 1, 2, 5, 0x07U)) && Passed;
  Passed = Expect (GuestMemory.Write32 (48, 0x7fa12345U).has_value (), "flw data setup") && Passed;
  Processor.SetRegister (1, 48);

  Passed = Expect (Processor.Step ().has_value (), "flw executes") && Passed;
  Passed = Expect (
    Processor.FloatRegisterBits (3) == 0x7fa12345U, "flw preserves raw NaN payload"
    ) && Passed;
  Passed = Expect (Processor.Step ().has_value (), "fmv.x.w executes") && Passed;
  Passed = Expect (Processor.Register (4) == 0x7fa12345U, "fmv.x.w preserves raw bits") && Passed;

  Processor.SetFloatRegisterBits (5, 0x12345678U);
  Processor.SetRegister (1, 50);
  auto Result = Processor.Step ();
  Passed = ExpectTrap (
    Result, TrapCause::LoadAddressMisaligned, 8, "misaligned flw traps"
    ) && Passed;
  Passed = ExpectFaultAddress (Result, 50, "flw reports fault address") && Passed;
  Passed = Expect (
    Processor.FloatRegisterBits (5) == 0x12345678U, "failed flw preserves destination"
    ) && Passed;
  Passed = Expect (Processor.Pc () == 8, "failed flw preserves PC") && Passed;
  return Passed;
}

bool TestFloatingExceptionalCasesAndFlags ()
{
  Memory GuestMemory (28);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, EncodeFloat (0x00, 2, 1, 0, 3));
  Passed = PutInstruction (GuestMemory, 4, EncodeFloat (0x50, 2, 1, 2, 4)) && Passed;
  Passed = PutInstruction (GuestMemory, 8, EncodeFloat (0x50, 2, 1, 2, 4)) && Passed;
  Passed = PutInstruction (GuestMemory, 12, EncodeFloat (0x50, 2, 1, 2, 4)) && Passed;
  Passed = PutInstruction (GuestMemory, 16, EncodeFloat (0x0c, 2, 1, 0, 3)) && Passed;
  Passed = PutInstruction (GuestMemory, 20, EncodeFloat (0x0c, 2, 1, 0, 3)) && Passed;
  Passed = PutInstruction (GuestMemory, 24, EncodeFloat (0x00, 2, 1, 0, 3)) && Passed;

  Processor.SetFloatRegisterBits (1, 0x7fc12345U);
  Processor.SetFloatRegisterBits (2, 0x3f800000U);
  Passed = Expect (Processor.Step ().has_value (), "quiet NaN arithmetic executes") && Passed;
  Passed = Expect (
    Processor.FloatRegisterBits (3) == 0x7fc00000U, "arithmetic NaN is canonical"
    ) && Passed;
  Passed = Expect (Processor.Fflags () == 0, "quiet NaN arithmetic does not raise NV") && Passed;

  Processor.SetFloatRegisterBits (1, 0x00000000U);
  Processor.SetFloatRegisterBits (2, 0x80000000U);
  Passed = Expect (Processor.Step ().has_value (), "feq.s signed zero executes") && Passed;
  Passed = Expect (Processor.Register (4) == 1, "feq.s considers signed zeros equal") && Passed;

  Processor.SetFloatRegisterBits (1, 0x7fc12345U);
  Processor.SetFloatRegisterBits (2, 0x7fc54321U);
  Passed = Expect (Processor.Step ().has_value (), "feq.s quiet NaN executes") && Passed;
  Passed = Expect (Processor.Register (4) == 0, "feq.s quiet NaN is unordered") && Passed;
  Passed = Expect (Processor.Fflags () == 0, "feq.s quiet NaN does not raise NV") && Passed;

  Processor.SetFloatRegisterBits (1, 0x7f812345U);
  Passed = Expect (Processor.Step ().has_value (), "feq.s signaling NaN executes") && Passed;
  Passed = Expect (Processor.Register (4) == 0, "feq.s signaling NaN is unordered") && Passed;
  Passed = Expect (Processor.Fflags () == 0x10U, "feq.s signaling NaN raises NV") && Passed;

  Processor.SetFloatRegisterBits (1, 0x3f800000U);
  Processor.SetFloatRegisterBits (2, 0);
  Passed = Expect (Processor.Step ().has_value (), "finite divide by zero executes") && Passed;
  Passed = Expect (Processor.FloatRegisterBits (3) == 0x7f800000U, "division produces infinity") && Passed;
  Passed = Expect (Processor.Fflags () == 0x18U, "DZ accrues with prior NV") && Passed;

  Processor.SetFloatRegisterBits (1, 0);
  Passed = Expect (Processor.Step ().has_value (), "zero divided by zero executes") && Passed;
  Passed = Expect (
    Processor.FloatRegisterBits (3) == 0x7fc00000U, "invalid division produces canonical NaN"
    ) && Passed;
  Passed = Expect (Processor.Fflags () == 0x18U, "invalid and divide flags remain accrued") && Passed;

  Processor.SetFloatRegisterBits (1, 0x7f812345U);
  Processor.SetFloatRegisterBits (2, 0x3f800000U);
  Passed = Expect (Processor.Step ().has_value (), "signaling NaN arithmetic executes") && Passed;
  Passed = Expect (
    Processor.FloatRegisterBits (3) == 0x7fc00000U, "signaling NaN arithmetic canonicalizes"
    ) && Passed;
  Passed = Expect (Processor.Fflags () == 0x18U, "arithmetic flags stay accumulated") && Passed;

  struct InvalidArithmeticCase {
    std::uint32_t Instruction;
    std::uint32_t Left;
    std::uint32_t Right;
    std::string_view Description;
  };
  constexpr std::array InvalidArithmeticCases{
    InvalidArithmeticCase{
      EncodeFloat (0x0c, 2, 1, 0, 3), 0, 0, "zero divided by zero independently raises NV"
    },
    InvalidArithmeticCase{
      EncodeFloat (0x00, 2, 1, 0, 3), 0x7f812345U, 0x3f800000U,
      "signaling NaN arithmetic independently raises NV"
    },
  };
  for (const InvalidArithmeticCase &Current : InvalidArithmeticCases) {
    Memory FreshMemory (4);
    Cpu FreshProcessor (FreshMemory);
    Passed = PutInstruction (FreshMemory, 0, Current.Instruction) && Passed;
    FreshProcessor.SetFloatRegisterBits (1, Current.Left);
    FreshProcessor.SetFloatRegisterBits (2, Current.Right);
    Passed = Expect (FreshProcessor.Step ().has_value (), Current.Description) && Passed;
    Passed = Expect (FreshProcessor.Fflags () == 0x10U, Current.Description) && Passed;
  }
  return Passed;
}

bool TestUpperImmediateOperations ()
{
  Memory GuestMemory (4100);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, EncodeU (0xfffffU, 3, 0x37U));
  Passed = PutInstruction (GuestMemory, 4096, EncodeU (0xfffffU, 4, 0x17U)) && Passed;

  Passed = Expect (Processor.Step ().has_value (), "lui executes") && Passed;
  Passed = Expect (Processor.Register (3) == 0xfffff000U, "lui places all upper bits") && Passed;
  Processor.SetPc (4096);
  Passed = Expect (Processor.Step ().has_value (), "auipc executes") && Passed;
  Passed = Expect (Processor.Register (4) == 0, "auipc wraps in RV32") && Passed;
  return Passed;
}

bool TestLoadAndStore ()
{
  Memory GuestMemory (64);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, 0x0000a183U); // lw x3, 0(x1)
  Passed = PutInstruction (GuestMemory, 4, 0x0020a223U) && Passed; // sw x2, 4(x1)
  Passed = Expect (GuestMemory.Write32 (48, 0x80000001U).has_value (), "data setup") && Passed;
  Processor.SetRegister (1, 48);
  Processor.SetRegister (2, 0xdeadbeefU);

  Passed = Expect (Processor.Step ().has_value (), "lw executes") && Passed;
  Passed = Expect (Processor.Register (3) == 0x80000001U, "lw preserves all bits") && Passed;
  Passed = Expect (Processor.Step ().has_value (), "sw executes") && Passed;
  Passed = Expect (GuestMemory.Read32 (52).value () == 0xdeadbeefU, "sw writes data") && Passed;
  return Passed;
}

bool TestBranchesAndJump ()
{
  Memory GuestMemory (64);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, 0x00208463U); // beq x1, x2, 8
  Passed = PutInstruction (GuestMemory, 4, 0x00208463U) && Passed;
  Passed = PutInstruction (GuestMemory, 8, 0x008002efU) && Passed; // jal x5, 8
  Processor.SetRegister (1, 7);
  Processor.SetRegister (2, 7);

  Passed = Expect (Processor.Step ().has_value (), "taken beq executes") && Passed;
  Passed = Expect (Processor.Pc () == 8, "taken beq target") && Passed;
  Passed = Expect (Processor.Step ().has_value (), "jal executes") && Passed;
  Passed = Expect (Processor.Register (5) == 12, "jal link address") && Passed;
  Passed = Expect (Processor.Pc () == 16, "jal target") && Passed;

  Processor.SetPc (4);
  Processor.SetRegister (2, 8);
  Passed = Expect (Processor.Step ().has_value (), "untaken beq executes") && Passed;
  Passed = Expect (Processor.Pc () == 8, "untaken beq advances") && Passed;
  return Passed;
}

bool TestAllBranchConditions ()
{
  struct Case {
    std::uint32_t Funct3;
    std::uint32_t TakenLeft;
    std::uint32_t TakenRight;
    std::uint32_t UntakenLeft;
    std::uint32_t UntakenRight;
    std::string_view Description;
  };
  constexpr std::array Cases{
    Case{0, 7, 7, 7, 8, "beq"},
    Case{1, 7, 8, 7, 7, "bne"},
    Case{4, 0x80000000U, 0, 0, 0x80000000U, "blt signed"},
    Case{5, 0, 0x80000000U, 0x80000000U, 0, "bge signed"},
    Case{6, 0, 0xffffffffU, 0xffffffffU, 0, "bltu unsigned"},
    Case{7, 0xffffffffU, 0, 0, 0xffffffffU, "bgeu unsigned"},
  };

  Memory GuestMemory (12);
  Cpu Processor (GuestMemory);
  bool Passed = true;
  for (const Case &Current : Cases) {
    Passed = PutInstruction (
      GuestMemory, 0, EncodeB (8, 2, 1, Current.Funct3)
      ) && Passed;
    Processor.SetPc (0);
    Processor.SetRegister (1, Current.TakenLeft);
    Processor.SetRegister (2, Current.TakenRight);
    Passed = Expect (Processor.Step ().has_value (), Current.Description) && Passed;
    Passed = Expect (Processor.Pc () == 8, Current.Description) && Passed;

    Processor.SetPc (0);
    Processor.SetRegister (1, Current.UntakenLeft);
    Processor.SetRegister (2, Current.UntakenRight);
    Passed = Expect (Processor.Step ().has_value (), Current.Description) && Passed;
    Passed = Expect (Processor.Pc () == 4, Current.Description) && Passed;
  }
  Passed = PutInstruction (GuestMemory, 8, EncodeB (0x1ff8U, 2, 1, 0)) && Passed;
  Processor.SetPc (8);
  Processor.SetRegister (1, 9);
  Processor.SetRegister (2, 9);
  Passed = Expect (Processor.Step ().has_value (), "negative branch offset executes") && Passed;
  Passed = Expect (Processor.Pc () == 0, "negative branch reaches wrapped-back target") && Passed;
  return Passed;
}

bool TestJalr ()
{
  Memory GuestMemory (32);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, EncodeI (1, 1, 0, 5, 0x67U));
  Passed = PutInstruction (GuestMemory, 4, EncodeI (12, 1, 0, 1, 0x67U)) && Passed;
  Passed = PutInstruction (GuestMemory, 8, EncodeI (0, 2, 0, 0, 0x67U)) && Passed;
  Passed = PutInstruction (GuestMemory, 12, EncodeI (2, 1, 0, 5, 0x67U)) && Passed;

  Processor.SetRegister (1, 8);
  Passed = Expect (Processor.Step ().has_value (), "jalr clears target bit zero") && Passed;
  Passed = Expect (Processor.Register (5) == 4, "jalr writes link") && Passed;
  Passed = Expect (Processor.Pc () == 8, "jalr cleared target") && Passed;

  Processor.SetPc (4);
  Processor.SetRegister (1, 4);
  Passed = Expect (Processor.Step ().has_value (), "jalr rd equals rs1") && Passed;
  Passed = Expect (Processor.Register (1) == 8, "jalr aliases after reading base") && Passed;
  Passed = Expect (Processor.Pc () == 16, "aliased jalr target uses old base") && Passed;

  Processor.SetPc (8);
  Processor.SetRegister (2, 24);
  Passed = Expect (Processor.Step ().has_value (), "jalr to x0") && Passed;
  Passed = Expect (Processor.Register (0) == 0, "jalr discards x0 link") && Passed;
  Passed = Expect (Processor.Pc () == 24, "jalr x0 still jumps") && Passed;

  Processor.SetPc (12);
  Processor.SetRegister (1, 8);
  Processor.SetRegister (5, 0xabcdef01U);
  auto Result = Processor.Step ();
  Passed = ExpectTrap (
    Result, TrapCause::InstructionAddressMisaligned, 12, "misaligned jalr traps"
    ) && Passed;
  Passed = ExpectFaultAddress (Result, 10, "jalr misaligned target") && Passed;
  Passed = Expect (Processor.Register (5) == 0xabcdef01U, "jalr trap precedes link commit") && Passed;
  Passed = Expect (Processor.Pc () == 12, "jalr trap preserves PC") && Passed;
  return Passed;
}

bool TestNarrowLoadsAndStores ()
{
  Memory GuestMemory (96);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, EncodeI (0, 1, 0, 3, 0x03U));
  Passed = PutInstruction (GuestMemory, 4, EncodeI (0, 1, 4, 4, 0x03U)) && Passed;
  Passed = PutInstruction (GuestMemory, 8, EncodeI (2, 1, 1, 5, 0x03U)) && Passed;
  Passed = PutInstruction (GuestMemory, 12, EncodeI (2, 1, 5, 6, 0x03U)) && Passed;
  Passed = PutInstruction (GuestMemory, 16, EncodeS (0, 2, 1, 0)) && Passed;
  Passed = PutInstruction (GuestMemory, 20, EncodeS (2, 2, 1, 1)) && Passed;
  Passed = Expect (GuestMemory.Write32 (64, 0x80017f80U).has_value (), "narrow load setup") && Passed;
  Passed = Expect (GuestMemory.Write32 (68, 0x11223344U).has_value (), "narrow store setup") && Passed;
  Processor.SetRegister (1, 64);

  Passed = Expect (Processor.Step ().has_value (), "lb executes") && Passed;
  Passed = Expect (Processor.Register (3) == 0xffffff80U, "lb sign-extends") && Passed;
  Passed = Expect (Processor.Step ().has_value (), "lbu executes") && Passed;
  Passed = Expect (Processor.Register (4) == 0x80U, "lbu zero-extends") && Passed;
  Passed = Expect (Processor.Step ().has_value (), "lh executes") && Passed;
  Passed = Expect (Processor.Register (5) == 0xffff8001U, "lh is little-endian and sign-extends") && Passed;
  Passed = Expect (Processor.Step ().has_value (), "lhu executes") && Passed;
  Passed = Expect (Processor.Register (6) == 0x8001U, "lhu is little-endian and zero-extends") && Passed;

  Processor.SetRegister (1, 68);
  Processor.SetRegister (2, 0xaabbccddU);
  Passed = Expect (Processor.Step ().has_value (), "sb executes") && Passed;
  Passed = Expect (GuestMemory.Read32 (68).value () == 0x112233ddU, "sb writes only low byte") && Passed;
  Passed = Expect (Processor.Step ().has_value (), "sh executes") && Passed;
  Passed = Expect (GuestMemory.Read32 (68).value () == 0xccdd33ddU, "sh writes little-endian low halfword") && Passed;
  return Passed;
}

bool TestNarrowDataFaults ()
{
  Memory GuestMemory (65);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, EncodeI (0, 1, 0, 3, 0x03U)); // lb
  Passed = PutInstruction (GuestMemory, 4, EncodeI (0, 1, 1, 3, 0x03U)) && Passed; // lh
  Passed = PutInstruction (GuestMemory, 8, EncodeS (0, 2, 1, 0)) && Passed; // sb
  Passed = PutInstruction (GuestMemory, 12, EncodeS (0, 2, 1, 1)) && Passed; // sh
  Processor.SetRegister (2, 0xaabbccddU);
  Processor.SetRegister (3, 0x12345678U);

  Processor.SetRegister (1, 65);
  auto Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::LoadAccessFault, 0, "lb access fault") && Passed;
  Passed = Expect (Processor.Register (3) == 0x12345678U, "failed lb preserves destination") && Passed;
  Passed = Expect (Processor.Pc () == 0, "failed lb preserves PC") && Passed;

  Processor.SetPc (4);
  Processor.SetRegister (1, 63);
  Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::LoadAddressMisaligned, 4, "lh alignment fault") && Passed;
  Passed = ExpectFaultAddress (Result, 63, "lh misaligned address") && Passed;
  Passed = Expect (Processor.Pc () == 4, "misaligned lh preserves PC") && Passed;
  Processor.SetRegister (1, 64);
  Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::LoadAccessFault, 4, "lh access fault") && Passed;
  Passed = Expect (Processor.Register (3) == 0x12345678U, "failed lh preserves destination") && Passed;
  Passed = Expect (Processor.Pc () == 4, "failed lh preserves PC") && Passed;

  Processor.SetPc (8);
  Processor.SetRegister (1, 65);
  Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::StoreAccessFault, 8, "sb access fault") && Passed;
  Passed = Expect (Processor.Register (2) == 0xaabbccddU, "failed sb preserves source") && Passed;
  Passed = Expect (GuestMemory.Read8 (64).value () == std::byte{0}, "failed sb preserves memory") && Passed;
  Passed = Expect (Processor.Pc () == 8, "failed sb preserves PC") && Passed;

  Processor.SetPc (12);
  Processor.SetRegister (1, 63);
  Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::StoreAddressMisaligned, 12, "sh alignment fault") && Passed;
  Passed = ExpectFaultAddress (Result, 63, "sh misaligned address") && Passed;
  Passed = Expect (GuestMemory.Read8 (64).value () == std::byte{0}, "misaligned sh preserves memory") && Passed;
  Passed = Expect (Processor.Register (2) == 0xaabbccddU, "misaligned sh preserves source") && Passed;
  Passed = Expect (Processor.Pc () == 12, "misaligned sh preserves PC") && Passed;

  Processor.SetRegister (1, 64);
  Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::StoreAccessFault, 12, "sh access fault") && Passed;
  Passed = Expect (GuestMemory.Read8 (64).value () == std::byte{0}, "failed sh is atomic") && Passed;
  Passed = Expect (Processor.Register (2) == 0xaabbccddU, "failed sh preserves source") && Passed;
  Passed = Expect (Processor.Pc () == 12, "failed sh preserves PC") && Passed;
  return Passed;
}

bool TestFenceAndEnvironment ()
{
  Memory GuestMemory (12);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, 0x0ff0000fU); // fence iorw, iorw
  Passed = PutInstruction (GuestMemory, 4, 0x00000073U) && Passed; // ecall
  Passed = PutInstruction (GuestMemory, 8, 0x00100073U) && Passed; // ebreak
  Processor.SetRegister (1, 0x12345678U);

  Passed = Expect (Processor.Step ().has_value (), "fence executes as ordering no-op") && Passed;
  Passed = Expect (Processor.Pc () == 4, "fence advances PC") && Passed;
  Passed = Expect (Processor.Register (1) == 0x12345678U, "fence preserves registers") && Passed;
  auto Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::EnvironmentCall, 4, "ecall traps") && Passed;
  Passed = Expect (Processor.Pc () == 4, "ecall preserves PC") && Passed;
  Passed = Expect (Processor.Register (1) == 0x12345678U, "ecall preserves registers") && Passed;
  Passed = Expect (!Result.error ().FaultAddress.has_value (), "ecall has no fault address") && Passed;
  Processor.SetPc (8);
  Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::Breakpoint, 8, "ebreak traps") && Passed;
  Passed = Expect (Processor.Pc () == 8, "ebreak preserves PC") && Passed;
  Passed = Expect (Processor.Register (1) == 0x12345678U, "ebreak preserves registers") && Passed;
  Passed = Expect (!Result.error ().FaultAddress.has_value (), "ebreak has no fault address") && Passed;
  return Passed;
}

bool TestIllegalInstructions ()
{
  constexpr std::uint32_t Orn = EncodeR (0x20, 2, 1, 6, 3);
  Memory GuestMemory (8);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, 0xffffffffU);
  Passed = PutInstruction (GuestMemory, 4, Orn) && Passed;
  Passed = Expect (riscv::decoder::Decode (Orn).has_value (), "orn is recognized") && Passed;
  Processor.SetRegister (3, 0x12345678U);

  auto Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::IllegalInstruction, 0, "unsupported instruction traps") && Passed;
  Passed = Expect (Processor.Pc () == 0, "unsupported instruction preserves PC") && Passed;
  Passed = Expect (
    Processor.Register (3) == 0x12345678U,
    "unsupported instruction preserves registers"
    ) && Passed;

  constexpr std::array ExtensionAddresses{4U};
  for (std::uint32_t Address : ExtensionAddresses) {
    Processor.SetPc (Address);
    Result = Processor.Step ();
    Passed = ExpectTrap (
      Result, TrapCause::IllegalInstruction, Address, "unbound extension instruction traps"
      ) && Passed;
    Passed = Expect (Processor.Pc () == Address, "unbound extension preserves PC") && Passed;
    Passed = Expect (
      Processor.Register (3) == 0x12345678U,
      "unbound extension preserves registers"
      ) && Passed;
  }
  return Passed;
}

bool TestFetchFaults ()
{
  Memory GuestMemory (16);
  Cpu Processor (GuestMemory);
  Processor.SetRegister (1, 99);
  Processor.SetPc (2);

  auto Result = Processor.Step ();
  bool Passed = ExpectTrap (
    Result, TrapCause::InstructionAddressMisaligned, 2, "misaligned fetch traps"
    );
  Passed = ExpectFaultAddress (Result, 2, "misaligned fetch address") && Passed;
  Passed = Expect (
    Processor.Register (1) == 99 && Processor.Pc () == 2,
    "fetch trap preserves state"
    ) && Passed;

  Processor.SetPc (16);
  Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::InstructionAccessFault, 16, "fetch access traps") && Passed;
  Passed = ExpectFaultAddress (Result, 16, "fetch access address") && Passed;
  Passed = Expect (
    Processor.Register (1) == 99 && Processor.Pc () == 16,
    "access trap preserves state"
    ) && Passed;
  return Passed;
}

bool TestDataFaultsAndFailedStoreAtomicity ()
{
  Memory GuestMemory (32);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, 0x0000a183U); // lw x3, 0(x1)
  Passed = PutInstruction (GuestMemory, 4, 0x0020a023U) && Passed; // sw x2, 0(x1)
  Passed = Expect (GuestMemory.Write32 (16, 0xaabbccddU).has_value (), "sentinel setup") && Passed;
  Processor.SetRegister (1, 18);
  Processor.SetRegister (2, 0x11223344U);
  Processor.SetRegister (3, 0x55667788U);

  auto Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::LoadAddressMisaligned, 0, "misaligned load traps") && Passed;
  Passed = ExpectFaultAddress (Result, 18, "misaligned load address") && Passed;
  Passed = Expect (Processor.Register (1) == 18, "misaligned load preserves base register") && Passed;
  Passed = Expect (Processor.Register (2) == 0x11223344U, "misaligned load preserves source register") && Passed;
  Passed = Expect (Processor.Register (3) == 0x55667788U, "misaligned load preserves destination") && Passed;
  Passed = Expect (GuestMemory.Read32 (16).value () == 0xaabbccddU,
                   "misaligned load preserves memory") && Passed;
  Passed = Expect (Processor.Pc () == 0, "misaligned load preserves PC") && Passed;

  Processor.SetPc (4);
  Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::StoreAddressMisaligned, 4, "misaligned store traps") && Passed;
  Passed = ExpectFaultAddress (Result, 18, "misaligned store address") && Passed;
  Passed = Expect (Processor.Register (1) == 18, "misaligned store preserves base register") && Passed;
  Passed = Expect (Processor.Register (2) == 0x11223344U, "misaligned store preserves source register") && Passed;
  Passed = Expect (Processor.Register (3) == 0x55667788U, "misaligned store preserves other registers") && Passed;
  Passed = Expect (GuestMemory.Read32 (16).value () == 0xaabbccddU,
                   "misaligned store preserves memory") && Passed;
  Passed = Expect (Processor.Pc () == 4, "misaligned store preserves PC") && Passed;

  Processor.SetPc (0);
  Processor.SetRegister (1, 32);
  Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::LoadAccessFault, 0, "load access traps") && Passed;
  Passed = ExpectFaultAddress (Result, 32, "load access address") && Passed;
  Passed = Expect (Processor.Register (1) == 32, "load access preserves base register") && Passed;
  Passed = Expect (Processor.Register (2) == 0x11223344U, "load access preserves source register") && Passed;
  Passed = Expect (Processor.Register (3) == 0x55667788U, "load access precedes writeback") && Passed;
  Passed = Expect (GuestMemory.Read32 (16).value () == 0xaabbccddU,
                   "load access preserves memory") && Passed;
  Passed = Expect (Processor.Pc () == 0, "load access preserves PC") && Passed;

  Processor.SetPc (4);
  Processor.SetRegister (1, 32);
  Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::StoreAccessFault, 4, "store access traps") && Passed;
  Passed = ExpectFaultAddress (Result, 32, "store access address") && Passed;
  Passed = Expect (Processor.Register (1) == 32, "store access preserves base register") && Passed;
  Passed = Expect (Processor.Register (2) == 0x11223344U, "store access preserves source register") && Passed;
  Passed = Expect (Processor.Register (3) == 0x55667788U, "store access preserves other registers") && Passed;
  Passed = Expect (GuestMemory.Read32 (16).value () == 0xaabbccddU,
                   "store access preserves memory") && Passed;
  Passed = Expect (Processor.Pc () == 4, "store access preserves PC") && Passed;
  return Passed;
}

bool TestControlFlowFaultBeforeCommit ()
{
  Memory GuestMemory (32);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, 0x00108163U); // beq x1, x1, 2
  Passed = PutInstruction (GuestMemory, 4, 0x002002efU) && Passed; // jal x5, 2
  Passed = PutInstruction (GuestMemory, 8, 0x00208163U) && Passed; // beq x1, x2, 2
  Processor.SetRegister (1, 1);
  Processor.SetRegister (5, 0xabcdef01U);

  auto Result = Processor.Step ();
  Passed = ExpectTrap (
    Result, TrapCause::InstructionAddressMisaligned, 0, "taken misaligned branch traps"
    ) && Passed;
  Passed = ExpectFaultAddress (Result, 2, "branch target address") && Passed;
  Passed = Expect (Processor.Pc () == 0, "branch trap preserves PC") && Passed;

  Processor.SetPc (4);
  Result = Processor.Step ();
  Passed = ExpectTrap (Result, TrapCause::InstructionAddressMisaligned, 4, "misaligned jal traps") && Passed;
  Passed = ExpectFaultAddress (Result, 6, "jal target address") && Passed;
  Passed = Expect (Processor.Register (5) == 0xabcdef01U, "jal trap precedes link write") && Passed;
  Passed = Expect (Processor.Pc () == 4, "jal trap preserves PC") && Passed;

  Processor.SetPc (8);
  Processor.SetRegister (2, 2);
  Passed = Expect (Processor.Step ().has_value (), "untaken misaligned branch target is ignored") && Passed;
  Passed = Expect (Processor.Pc () == 12, "untaken branch advances sequentially") && Passed;
  return Passed;
}

bool TestAddressAndControlFlowWrapping ()
{
  Memory GuestMemory (32);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, 0x0100a183U); // lw x3, 16(x1)
  Passed = PutInstruction (GuestMemory, 4, 0xffdff2efU) && Passed; // jal x5, -4
  Passed = Expect (GuestMemory.Write32 (8, 0x12345678U).has_value (), "wrapped data setup") && Passed;
  Processor.SetRegister (1, 0xfffffff8U);

  Passed = Expect (Processor.Step ().has_value (), "wrapped effective address executes") && Passed;
  Passed = Expect (Processor.Register (3) == 0x12345678U, "effective address wraps in RV32") && Passed;
  Passed = Expect (Processor.Step ().has_value (), "wrapped jal target executes") && Passed;
  Passed = Expect (Processor.Register (5) == 8, "wrapped jal link is sequential PC") && Passed;
  Passed = Expect (Processor.Pc () == 0, "jal target wraps in RV32") && Passed;
  return Passed;
}

bool TestAlignedJumpFaultsOnNextFetch ()
{
  Memory GuestMemory (16);
  Cpu Processor (GuestMemory);
  bool Passed = PutInstruction (GuestMemory, 0, 0x010002efU); // jal x5, 16

  Passed = Expect (Processor.Step ().has_value (), "aligned out-of-range jal commits") && Passed;
  Passed = Expect (Processor.Register (5) == 4 && Processor.Pc () == 16, "jal effects commit") && Passed;
  Passed = ExpectTrap (
    Processor.Step (), TrapCause::InstructionAccessFault, 16, "next fetch traps"
    ) && Passed;
  return Passed;
}

bool TestHostRegisterIndexValidation ()
{
  Memory GuestMemory (4);
  Cpu Processor (GuestMemory);
  bool ReadRejected = false;
  bool WriteRejected = false;
  bool FloatReadRejected = false;
  bool FloatWriteRejected = false;

  try {
    static_cast<void> (Processor.Register (32));
  } catch (const std::out_of_range &) {
    ReadRejected = true;
  }
  try {
    Processor.SetRegister (32, 1);
  } catch (const std::out_of_range &) {
    WriteRejected = true;
  }
  try {
    static_cast<void> (Processor.FloatRegisterBits (32));
  } catch (const std::out_of_range &) {
    FloatReadRejected = true;
  }
  try {
    Processor.SetFloatRegisterBits (32, 1);
  } catch (const std::out_of_range &) {
    FloatWriteRejected = true;
  }

  return Expect (ReadRejected, "invalid host register read is rejected") &&
          Expect (WriteRejected, "invalid host register write is rejected") &&
          Expect (FloatReadRejected, "invalid host floating register read is rejected") &&
          Expect (FloatWriteRejected, "invalid host floating register write is rejected");
}

} // namespace

int main ()
{
  bool Passed = TestMemoryAccess ();
  Passed = TestBulkMemoryAccess () && Passed;
  Passed = TestArithmeticX0AndAliasing () && Passed;
  Passed = TestRegisterIntegerOperations () && Passed;
  Passed = TestImmediateIntegerOperations () && Passed;
  Passed = TestMultiplyExtension () && Passed;
  Passed = TestDivideExtension () && Passed;
  Passed = TestBundledZbbExtensions () && Passed;
  Passed = TestAndn () && Passed;
  Passed = TestFloatingArithmeticAndConversion () && Passed;
  Passed = TestFloatingRawTransfersAndLoadFaults () && Passed;
  Passed = TestFloatingExceptionalCasesAndFlags () && Passed;
  Passed = TestUpperImmediateOperations () && Passed;
  Passed = TestLoadAndStore () && Passed;
  Passed = TestNarrowLoadsAndStores () && Passed;
  Passed = TestNarrowDataFaults () && Passed;
  Passed = TestBranchesAndJump () && Passed;
  Passed = TestAllBranchConditions () && Passed;
  Passed = TestJalr () && Passed;
  Passed = TestFenceAndEnvironment () && Passed;
  Passed = TestIllegalInstructions () && Passed;
  Passed = TestFetchFaults () && Passed;
  Passed = TestDataFaultsAndFailedStoreAtomicity () && Passed;
  Passed = TestControlFlowFaultBeforeCommit () && Passed;
  Passed = TestAlignedJumpFaultsOnNextFetch () && Passed;
  Passed = TestAddressAndControlFlowWrapping () && Passed;
  Passed = TestHostRegisterIndexValidation () && Passed;
  return Passed ? 0 : 1;
}
