#include "cpu/cpu.hpp"

#include "cpu/execution_binding.hpp"
#include "decoder/decoder.hpp"
#include "machine/memory.hpp"

#include <bit>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>

namespace riscv::cpu {
namespace {

static_assert (
  std::numeric_limits<float>::is_iec559 &&
  std::numeric_limits<float>::radix == 2 &&
  std::numeric_limits<float>::digits == 24 &&
  std::numeric_limits<float>::max_exponent == 128,
  "F execution requires host IEEE 754 binary32 float"
  );

constexpr std::uint32_t InstructionSize = 4;
constexpr std::uint32_t RegisterShiftMask = 31;
constexpr std::uint32_t SignedMinimum = std::uint32_t{1} << 31;
constexpr std::uint32_t FloatExponentMask = 0x7f800000U;
constexpr std::uint32_t FloatFractionMask = 0x007fffffU;
constexpr std::uint32_t FloatQuietBit = 0x00400000U;
constexpr std::uint32_t CanonicalNan = 0x7fc00000U;
constexpr std::uint8_t FlagInexact = 1U << 0;
constexpr std::uint8_t FlagUnderflow = 1U << 1;
constexpr std::uint8_t FlagOverflow = 1U << 2;
constexpr std::uint8_t FlagDivideByZero = 1U << 3;
constexpr std::uint8_t FlagInvalid = 1U << 4;
constexpr std::uint8_t AllFloatFlags = 0x1fU;

struct FloatResult {
  std::uint32_t Bits;
  std::uint8_t Flags;
};

enum class FloatOperation {
  Add,
  Subtract,
  Multiply,
  Divide,
};

bool IsNan (std::uint32_t Bits) noexcept
{
  return (Bits & FloatExponentMask) == FloatExponentMask &&
         (Bits & FloatFractionMask) != 0;
}

bool IsSignalingNan (std::uint32_t Bits) noexcept
{
  return IsNan (Bits) && (Bits & FloatQuietBit) == 0;
}

std::uint8_t HostFloatFlags () noexcept
{
  int Exceptions = std::fetestexcept (FE_ALL_EXCEPT);
  std::uint8_t Flags = 0;
  Flags |= (Exceptions & FE_INEXACT) != 0 ? FlagInexact : 0;
  Flags |= (Exceptions & FE_UNDERFLOW) != 0 ? FlagUnderflow : 0;
  Flags |= (Exceptions & FE_OVERFLOW) != 0 ? FlagOverflow : 0;
  Flags |= (Exceptions & FE_DIVBYZERO) != 0 ? FlagDivideByZero : 0;
  Flags |= (Exceptions & FE_INVALID) != 0 ? FlagInvalid : 0;
  return Flags;
}

FloatResult CalculateFloatBinary (
  FloatOperation Operation,
  std::uint32_t LeftBits,
  std::uint32_t RightBits
  ) noexcept
{
  std::fenv_t SavedEnvironment;
  std::fegetenv (&SavedEnvironment);
  std::feclearexcept (FE_ALL_EXCEPT);
  std::fesetround (FE_TONEAREST);

  volatile float Left = std::bit_cast<float> (LeftBits);
  volatile float Right = std::bit_cast<float> (RightBits);
  volatile float Result = 0.0F;
  switch (Operation) {
  case FloatOperation::Add: Result = Left + Right; break;
  case FloatOperation::Subtract: Result = Left - Right; break;
  case FloatOperation::Multiply: Result = Left * Right; break;
  case FloatOperation::Divide: Result = Left / Right; break;
  }

  std::uint32_t ResultBits = std::bit_cast<std::uint32_t> (static_cast<float> (Result));
  std::uint8_t Flags = HostFloatFlags ();
  std::fesetenv (&SavedEnvironment);
  if (IsNan (LeftBits) || IsNan (RightBits) || IsNan (ResultBits)) {
    ResultBits = CanonicalNan;
  }
  return FloatResult{ResultBits, Flags};
}

FloatResult ConvertSignedWordToFloat (std::uint32_t Bits) noexcept
{
  std::fenv_t SavedEnvironment;
  std::fegetenv (&SavedEnvironment);
  std::feclearexcept (FE_ALL_EXCEPT);
  std::fesetround (FE_TONEAREST);

  volatile std::int32_t Source = std::bit_cast<std::int32_t> (Bits);
  volatile float Result = static_cast<float> (Source);
  std::uint32_t ResultBits = std::bit_cast<std::uint32_t> (static_cast<float> (Result));
  std::uint8_t Flags = HostFloatFlags ();
  std::fesetenv (&SavedEnvironment);
  return FloatResult{ResultBits, Flags};
}

bool SignedLessThan (std::uint32_t Left, std::uint32_t Right) noexcept
{
  constexpr std::uint32_t SignBit = std::uint32_t{1} << 31;
  return (Left ^ SignBit) < (Right ^ SignBit);
}

std::int64_t SignedValue (std::uint32_t Value) noexcept
{
  constexpr std::int64_t Modulus = std::int64_t{1} << 32;
  return Value < SignedMinimum ? Value : static_cast<std::int64_t> (Value) - Modulus;
}

std::uint32_t SignedDivide (std::uint32_t Dividend, std::uint32_t Divisor) noexcept
{
  if (Divisor == 0) {
    return UINT32_MAX;
  }
  if (Dividend == SignedMinimum && Divisor == UINT32_MAX) {
    return SignedMinimum;
  }

  return static_cast<std::uint32_t> (SignedValue (Dividend) / SignedValue (Divisor));
}

std::uint32_t SignedRemainder (std::uint32_t Dividend, std::uint32_t Divisor) noexcept
{
  if (Divisor == 0) {
    return Dividend;
  }
  if (Dividend == SignedMinimum && Divisor == UINT32_MAX) {
    return 0;
  }

  return static_cast<std::uint32_t> (SignedValue (Dividend) % SignedValue (Divisor));
}

template<unsigned Width>
std::uint32_t SignExtend (std::uint32_t Value) noexcept
{
  static_assert (Width > 0 && Width < 32);
  std::uint32_t SignBit = std::uint32_t{1} << (Width - 1);
  std::uint32_t Mask = (std::uint32_t{1} << Width) - 1;
  return ((Value & Mask) ^ SignBit) - SignBit;
}

std::uint32_t ArithmeticShiftRight (std::uint32_t Value, std::uint32_t Amount) noexcept
{
  Amount &= RegisterShiftMask;
  if (Amount == 0) {
    return Value;
  }

  std::uint32_t Shifted = Value >> Amount;
  if ((Value & (std::uint32_t{1} << 31)) == 0) {
    return Shifted;
  }

  return Shifted | (~std::uint32_t{0} << (32 - Amount));
}

bool BranchCondition (
  internal::ExecutionKind Kind,
  std::uint32_t Left,
  std::uint32_t Right
  ) noexcept
{
  switch (Kind) {
  case internal::ExecutionKind::Beq:
    return Left == Right;
  case internal::ExecutionKind::Bge:
    return !SignedLessThan (Left, Right);
  case internal::ExecutionKind::Bgeu:
    return Left >= Right;
  case internal::ExecutionKind::Blt:
    return SignedLessThan (Left, Right);
  case internal::ExecutionKind::Bltu:
    return Left < Right;
  case internal::ExecutionKind::Bne:
    return Left != Right;
  default:
    return false;
  }
}

Trap MemoryTrap (
  const machine::MemoryFault &Fault,
  std::uint32_t Pc,
  TrapCause MisalignedCause,
  TrapCause AccessCause
  )
{
  TrapCause Cause = Fault.Kind == machine::MemoryFaultKind::Misaligned
                      ? MisalignedCause
                      : AccessCause;
  return Trap{Cause, Pc, Fault.Address};
}

std::optional<Trap> MisalignedTargetTrap (std::uint32_t Target, std::uint32_t Pc)
{
  if ((Target & (InstructionSize - 1)) != 0) {
    return Trap{TrapCause::InstructionAddressMisaligned, Pc, Target};
  }

  return std::nullopt;
}

} // namespace

Cpu::Cpu (machine::Memory &Memory) noexcept
  : Memory_ (Memory)
{
}

std::uint32_t Cpu::Register (std::size_t Index) const
{
  if (Index >= Registers_.size ()) {
    throw std::out_of_range ("RISC-V integer register index must be less than 32");
  }

  return Index == 0 ? 0 : Registers_[Index];
}

void Cpu::SetRegister (std::size_t Index, std::uint32_t Value)
{
  if (Index >= Registers_.size ()) {
    throw std::out_of_range ("RISC-V integer register index must be less than 32");
  }

  if (Index != 0) {
    Registers_[Index] = Value;
  }
}

std::uint32_t Cpu::FloatRegisterBits (std::size_t Index) const
{
  if (Index >= FloatRegisters_.size ()) {
    throw std::out_of_range ("RISC-V floating-point register index must be less than 32");
  }
  return FloatRegisters_[Index];
}

void Cpu::SetFloatRegisterBits (std::size_t Index, std::uint32_t Value)
{
  if (Index >= FloatRegisters_.size ()) {
    throw std::out_of_range ("RISC-V floating-point register index must be less than 32");
  }
  FloatRegisters_[Index] = Value;
}

std::uint8_t Cpu::Frm () const noexcept
{
  return Frm_;
}

void Cpu::SetFrm (std::uint8_t Value)
{
  if (Value > 7) {
    throw std::out_of_range ("RISC-V frm must fit in three bits");
  }
  Frm_ = Value;
}

std::uint8_t Cpu::Fflags () const noexcept
{
  return Fflags_;
}

void Cpu::SetFflags (std::uint8_t Value)
{
  if ((Value & ~AllFloatFlags) != 0) {
    throw std::out_of_range ("RISC-V fflags must fit in five bits");
  }
  Fflags_ = Value;
}

std::uint32_t Cpu::Pc () const noexcept
{
  return Pc_;
}

void Cpu::SetPc (std::uint32_t Value) noexcept
{
  Pc_ = Value;
}

std::expected<void, Trap> Cpu::Step ()
{
  std::expected<std::uint32_t, machine::MemoryFault> Fetched = Memory_.Read32 (Pc_);

  if (!Fetched) {
    return std::unexpected (MemoryTrap (
      Fetched.error (),
      Pc_,
      TrapCause::InstructionAddressMisaligned,
      TrapCause::InstructionAccessFault
      ));
  }

  std::expected<decoder::DecodedInstruction, decoder::DecodeError> Decoded =
    decoder::Decode (*Fetched);
  if (!Decoded) {
    return std::unexpected (Trap{TrapCause::IllegalInstruction, Pc_, std::nullopt});
  }

  const internal::ExecutionBinding &Binding = internal::ExecutionBindingFor (Decoded->Id ());
  std::span<const decoder::DecodedOperand> Operands = Decoded->Operands ();
  std::uint32_t NextPc = Pc_ + InstructionSize;

  switch (Binding.Kind) {
  case internal::ExecutionKind::Add: {
    std::uint32_t Result = Register (Operands[1].value) + Register (Operands[2].value);
    SetRegister (Operands[0].value, Result);
    break;
  }
  case internal::ExecutionKind::Addi: {
    std::uint32_t Result = Register (Operands[1].value) + Operands[2].value;
    SetRegister (Operands[0].value, Result);
    break;
  }
  case internal::ExecutionKind::And:
    SetRegister (
      Operands[0].value,
      Register (Operands[1].value) & Register (Operands[2].value)
      );
    break;
  case internal::ExecutionKind::Andi:
    SetRegister (Operands[0].value, Register (Operands[1].value) & Operands[2].value);
    break;
  case internal::ExecutionKind::Andn:
    SetRegister (
      Operands[0].value,
      Register (Operands[1].value) & ~Register (Operands[2].value)
      );
    break;
  case internal::ExecutionKind::Auipc:
    SetRegister (Operands[0].value, Pc_ + (Operands[1].value << 12));
    break;
  case internal::ExecutionKind::Beq:
  case internal::ExecutionKind::Bge:
  case internal::ExecutionKind::Bgeu:
  case internal::ExecutionKind::Blt:
  case internal::ExecutionKind::Bltu:
  case internal::ExecutionKind::Bne: {
    std::uint32_t Left = Register (Operands[0].value);
    std::uint32_t Right = Register (Operands[1].value);
    if (BranchCondition (Binding.Kind, Left, Right)) {
      NextPc = Pc_ + Operands[2].value;
      if (std::optional<Trap> TargetTrap = MisalignedTargetTrap (NextPc, Pc_)) {
        return std::unexpected (*TargetTrap);
      }
    }
    break;
  }
  case internal::ExecutionKind::Div:
    SetRegister (
      Operands[0].value,
      SignedDivide (Register (Operands[1].value), Register (Operands[2].value))
      );
    break;
  case internal::ExecutionKind::Divu: {
    std::uint32_t Dividend = Register (Operands[1].value);
    std::uint32_t Divisor = Register (Operands[2].value);
    SetRegister (Operands[0].value, Divisor == 0 ? UINT32_MAX : Dividend / Divisor);
    break;
  }
  case internal::ExecutionKind::Ebreak:
    return std::unexpected (Trap{TrapCause::Breakpoint, Pc_, std::nullopt});
  case internal::ExecutionKind::Ecall:
    return std::unexpected (Trap{TrapCause::EnvironmentCall, Pc_, std::nullopt});
  case internal::ExecutionKind::FaddS:
  case internal::ExecutionKind::FdivS:
  case internal::ExecutionKind::FmulS:
  case internal::ExecutionKind::FsubS: {
    std::uint32_t RoundingMode = Operands[3].value == 7 ? Frm_ : Operands[3].value;
    if (RoundingMode != 0) {
      return std::unexpected (Trap{TrapCause::IllegalInstruction, Pc_, std::nullopt});
    }
    FloatOperation Operation = FloatOperation::Add;
    if (Binding.Kind == internal::ExecutionKind::FsubS) {
      Operation = FloatOperation::Subtract;
    } else if (Binding.Kind == internal::ExecutionKind::FmulS) {
      Operation = FloatOperation::Multiply;
    } else if (Binding.Kind == internal::ExecutionKind::FdivS) {
      Operation = FloatOperation::Divide;
    }
    FloatResult Result = CalculateFloatBinary (
      Operation,
      FloatRegisterBits (Operands[1].value),
      FloatRegisterBits (Operands[2].value)
      );
    SetFloatRegisterBits (Operands[0].value, Result.Bits);
    Fflags_ |= Result.Flags;
    break;
  }
  case internal::ExecutionKind::FcvtSW: {
    std::uint32_t RoundingMode = Operands[2].value == 7 ? Frm_ : Operands[2].value;
    if (RoundingMode != 0) {
      return std::unexpected (Trap{TrapCause::IllegalInstruction, Pc_, std::nullopt});
    }
    FloatResult Result = ConvertSignedWordToFloat (Register (Operands[1].value));
    SetFloatRegisterBits (Operands[0].value, Result.Bits);
    Fflags_ |= Result.Flags;
    break;
  }
  case internal::ExecutionKind::Fence:
    break;
  case internal::ExecutionKind::FeqS: {
    std::uint32_t LeftBits = FloatRegisterBits (Operands[1].value);
    std::uint32_t RightBits = FloatRegisterBits (Operands[2].value);
    bool Unordered = IsNan (LeftBits) || IsNan (RightBits);
    std::uint32_t Equal = Unordered
                            ? 0
                            : std::bit_cast<float> (LeftBits) ==
                                std::bit_cast<float> (RightBits);
    SetRegister (Operands[0].value, Equal);
    if (IsSignalingNan (LeftBits) || IsSignalingNan (RightBits)) {
      Fflags_ |= FlagInvalid;
    }
    break;
  }
  case internal::ExecutionKind::Flw: {
    std::uint32_t Address = Register (Operands[1].value) + Operands[2].value;
    std::expected<std::uint32_t, machine::MemoryFault> Value = Memory_.Read32 (Address);
    if (!Value) {
      return std::unexpected (MemoryTrap (
        Value.error (), Pc_, TrapCause::LoadAddressMisaligned, TrapCause::LoadAccessFault
        ));
    }
    SetFloatRegisterBits (Operands[0].value, *Value);
    break;
  }
  case internal::ExecutionKind::FmvXW:
    SetRegister (Operands[0].value, FloatRegisterBits (Operands[1].value));
    break;
  case internal::ExecutionKind::Jal: {
    std::uint32_t Target = Pc_ + Operands[1].value;

    if (std::optional<Trap> TargetTrap = MisalignedTargetTrap (Target, Pc_)) {
      return std::unexpected (*TargetTrap);
    }
    SetRegister (Operands[0].value, NextPc);
    NextPc = Target;
    break;
  }
  case internal::ExecutionKind::Jalr: {
    std::uint32_t Base = Register (Operands[1].value);
    std::uint32_t Target = (Base + Operands[2].value) & ~std::uint32_t{1};

    if (std::optional<Trap> TargetTrap = MisalignedTargetTrap (Target, Pc_)) {
      return std::unexpected (*TargetTrap);
    }
    SetRegister (Operands[0].value, NextPc);
    NextPc = Target;
    break;
  }
  case internal::ExecutionKind::Lb:
  case internal::ExecutionKind::Lbu: {
    std::uint32_t Address = Register (Operands[1].value) + Operands[2].value;
    std::expected<std::byte, machine::MemoryFault> Value = Memory_.Read8 (Address);

    if (!Value) {
      return std::unexpected (MemoryTrap (
        Value.error (), Pc_, TrapCause::LoadAddressMisaligned, TrapCause::LoadAccessFault
        ));
    }
    std::uint32_t Extended = std::to_integer<std::uint32_t> (*Value);
    if (Binding.Kind == internal::ExecutionKind::Lb) {
      Extended = SignExtend<8> (Extended);
    }
    SetRegister (Operands[0].value, Extended);
    break;
  }
  case internal::ExecutionKind::Lh:
  case internal::ExecutionKind::Lhu: {
    std::uint32_t Address = Register (Operands[1].value) + Operands[2].value;
    std::expected<std::uint16_t, machine::MemoryFault> Value = Memory_.Read16 (Address);

    if (!Value) {
      return std::unexpected (MemoryTrap (
        Value.error (), Pc_, TrapCause::LoadAddressMisaligned, TrapCause::LoadAccessFault
        ));
    }
    std::uint32_t Extended = *Value;
    if (Binding.Kind == internal::ExecutionKind::Lh) {
      Extended = SignExtend<16> (Extended);
    }
    SetRegister (Operands[0].value, Extended);
    break;
  }
  case internal::ExecutionKind::Lui:
    SetRegister (Operands[0].value, Operands[1].value << 12);
    break;
  case internal::ExecutionKind::Lw: {
    std::uint32_t Address = Register (Operands[1].value) + Operands[2].value;
    std::expected<std::uint32_t, machine::MemoryFault> Value = Memory_.Read32 (Address);

    if (!Value) {
      return std::unexpected (MemoryTrap (
        Value.error (), Pc_, TrapCause::LoadAddressMisaligned, TrapCause::LoadAccessFault
        ));
    }
    SetRegister (Operands[0].value, *Value);
    break;
  }
  case internal::ExecutionKind::Mul: {
    std::uint64_t Product =
      static_cast<std::uint64_t> (Register (Operands[1].value)) *
      Register (Operands[2].value);
    SetRegister (Operands[0].value, static_cast<std::uint32_t> (Product));
    break;
  }
  case internal::ExecutionKind::Mulh: {
    std::int64_t Product =
      SignedValue (Register (Operands[1].value)) * SignedValue (Register (Operands[2].value));
    SetRegister (Operands[0].value, static_cast<std::uint64_t> (Product) >> 32);
    break;
  }
  case internal::ExecutionKind::Mulhsu: {
    std::int64_t Product =
      SignedValue (Register (Operands[1].value)) * Register (Operands[2].value);
    SetRegister (Operands[0].value, static_cast<std::uint64_t> (Product) >> 32);
    break;
  }
  case internal::ExecutionKind::Mulhu: {
    std::uint64_t Product =
      static_cast<std::uint64_t> (Register (Operands[1].value)) *
      Register (Operands[2].value);
    SetRegister (Operands[0].value, Product >> 32);
    break;
  }
  case internal::ExecutionKind::Or:
    SetRegister (
      Operands[0].value,
      Register (Operands[1].value) | Register (Operands[2].value)
      );
    break;
  case internal::ExecutionKind::Ori:
    SetRegister (Operands[0].value, Register (Operands[1].value) | Operands[2].value);
    break;
  case internal::ExecutionKind::Rem:
    SetRegister (
      Operands[0].value,
      SignedRemainder (Register (Operands[1].value), Register (Operands[2].value))
      );
    break;
  case internal::ExecutionKind::Remu: {
    std::uint32_t Dividend = Register (Operands[1].value);
    std::uint32_t Divisor = Register (Operands[2].value);
    SetRegister (Operands[0].value, Divisor == 0 ? Dividend : Dividend % Divisor);
    break;
  }
  case internal::ExecutionKind::Sb: {
    std::uint32_t Address = Register (Operands[0].value) + Operands[2].value;
    std::uint32_t Value = Register (Operands[1].value);
    std::expected<void, machine::MemoryFault> Stored =
      Memory_.Write8 (Address, static_cast<std::uint8_t> (Value));

    if (!Stored) {
      return std::unexpected (MemoryTrap (
        Stored.error (), Pc_, TrapCause::StoreAddressMisaligned, TrapCause::StoreAccessFault
        ));
    }
    break;
  }
  case internal::ExecutionKind::Sh: {
    std::uint32_t Address = Register (Operands[0].value) + Operands[2].value;
    std::uint32_t Value = Register (Operands[1].value);
    std::expected<void, machine::MemoryFault> Stored =
      Memory_.Write16 (Address, static_cast<std::uint16_t> (Value));

    if (!Stored) {
      return std::unexpected (MemoryTrap (
        Stored.error (), Pc_, TrapCause::StoreAddressMisaligned, TrapCause::StoreAccessFault
        ));
    }
    break;
  }
  case internal::ExecutionKind::Sll: {
    std::uint32_t Amount = Register (Operands[2].value) & RegisterShiftMask;
    SetRegister (Operands[0].value, Register (Operands[1].value) << Amount);
    break;
  }
  case internal::ExecutionKind::Slli:
    SetRegister (Operands[0].value, Register (Operands[1].value) << Operands[2].value);
    break;
  case internal::ExecutionKind::Slt:
    SetRegister (
      Operands[0].value,
      SignedLessThan (Register (Operands[1].value), Register (Operands[2].value))
      );
    break;
  case internal::ExecutionKind::Slti:
    SetRegister (
      Operands[0].value,
      SignedLessThan (Register (Operands[1].value), Operands[2].value)
      );
    break;
  case internal::ExecutionKind::Sltiu:
    SetRegister (Operands[0].value, Register (Operands[1].value) < Operands[2].value);
    break;
  case internal::ExecutionKind::Sltu:
    SetRegister (
      Operands[0].value,
      Register (Operands[1].value) < Register (Operands[2].value)
      );
    break;
  case internal::ExecutionKind::SextB:
    SetRegister (Operands[0].value, SignExtend<8> (Register (Operands[1].value)));
    break;
  case internal::ExecutionKind::SextH:
    SetRegister (Operands[0].value, SignExtend<16> (Register (Operands[1].value)));
    break;
  case internal::ExecutionKind::Sra: {
    std::uint32_t Amount = Register (Operands[2].value) & RegisterShiftMask;
    SetRegister (
      Operands[0].value,
      ArithmeticShiftRight (Register (Operands[1].value), Amount)
      );
    break;
  }
  case internal::ExecutionKind::Srai:
    SetRegister (
      Operands[0].value,
      ArithmeticShiftRight (Register (Operands[1].value), Operands[2].value)
      );
    break;
  case internal::ExecutionKind::Srl: {
    std::uint32_t Amount = Register (Operands[2].value) & RegisterShiftMask;
    SetRegister (Operands[0].value, Register (Operands[1].value) >> Amount);
    break;
  }
  case internal::ExecutionKind::Srli:
    SetRegister (Operands[0].value, Register (Operands[1].value) >> Operands[2].value);
    break;
  case internal::ExecutionKind::Sub:
    SetRegister (
      Operands[0].value,
      Register (Operands[1].value) - Register (Operands[2].value)
      );
    break;
  case internal::ExecutionKind::Sw: {
    std::uint32_t Address = Register (Operands[0].value) + Operands[2].value;
    std::uint32_t Value = Register (Operands[1].value);
    std::expected<void, machine::MemoryFault> Stored = Memory_.Write32 (Address, Value);

    if (!Stored) {
      return std::unexpected (MemoryTrap (
        Stored.error (), Pc_, TrapCause::StoreAddressMisaligned, TrapCause::StoreAccessFault
        ));
    }
    break;
  }
  case internal::ExecutionKind::Xor:
    SetRegister (
      Operands[0].value,
      Register (Operands[1].value) ^ Register (Operands[2].value)
      );
    break;
  case internal::ExecutionKind::Xori:
    SetRegister (Operands[0].value, Register (Operands[1].value) ^ Operands[2].value);
    break;
  case internal::ExecutionKind::ZextH:
    SetRegister (Operands[0].value, Register (Operands[1].value) & 0xffffU);
    break;
  case internal::ExecutionKind::Unbound:
    return std::unexpected (Trap{TrapCause::IllegalInstruction, Pc_, std::nullopt});
  }

  Pc_ = NextPc;
  return {};
}

} // namespace riscv::cpu
