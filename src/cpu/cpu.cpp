#include "cpu/cpu.hpp"

#include "cpu/execution_binding.hpp"
#include "decoder/decoder.hpp"
#include "machine/memory.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <stdexcept>

namespace riscv::cpu {
namespace {

constexpr std::uint32_t InstructionSize = 4;
constexpr std::uint32_t RegisterShiftMask = 31;

bool SignedLessThan (std::uint32_t Left, std::uint32_t Right) noexcept
{
  constexpr std::uint32_t SignBit = std::uint32_t{1} << 31;
  return (Left ^ SignBit) < (Right ^ SignBit);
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
  case internal::ExecutionKind::Ebreak:
    return std::unexpected (Trap{TrapCause::Breakpoint, Pc_, std::nullopt});
  case internal::ExecutionKind::Ecall:
    return std::unexpected (Trap{TrapCause::EnvironmentCall, Pc_, std::nullopt});
  case internal::ExecutionKind::Fence:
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
  case internal::ExecutionKind::Or:
    SetRegister (
      Operands[0].value,
      Register (Operands[1].value) | Register (Operands[2].value)
      );
    break;
  case internal::ExecutionKind::Ori:
    SetRegister (Operands[0].value, Register (Operands[1].value) | Operands[2].value);
    break;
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
  case internal::ExecutionKind::Unbound:
    return std::unexpected (Trap{TrapCause::IllegalInstruction, Pc_, std::nullopt});
  }

  Pc_ = NextPc;
  return {};
}

} // namespace riscv::cpu
