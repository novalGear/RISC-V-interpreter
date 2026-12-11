#include "cpu/execution_binding.hpp"

#include "decoder/decode_table.hpp"

#include <array>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace riscv::cpu::internal {
namespace {

using decoder::Interpretation;

struct OperandContract {
  std::string_view Name;
  Interpretation InterpretationKind;
  unsigned Width;
};

struct BindingContract {
  std::string_view Name;
  ExecutionKind Kind;
  std::span<const OperandContract> Operands;
};

constexpr std::array RegisterRegisterOperands{
  OperandContract{"rd", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"rs1", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"rs2", Interpretation::IntegerRegisterIndex, 5},
};
constexpr std::array RegisterImmediateOperands{
  OperandContract{"rd", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"rs1", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"imm", Interpretation::Signed, 12},
};
constexpr std::array RegisterSourceOperands{
  OperandContract{"rd", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"rs1", Interpretation::IntegerRegisterIndex, 5},
};
constexpr std::array ShiftImmediateOperands{
  OperandContract{"rd", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"rs1", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"shamt", Interpretation::Unsigned, 5},
};
constexpr std::array StoreOperands{
  OperandContract{"rs1", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"rs2", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"imm", Interpretation::Signed, 12},
};
constexpr std::array BranchOperands{
  OperandContract{"rs1", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"rs2", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"imm", Interpretation::Signed, 13},
};
constexpr std::array JumpOperands{
  OperandContract{"rd", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"imm", Interpretation::Signed, 21},
};
constexpr std::array UpperImmediateOperands{
  OperandContract{"rd", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"imm", Interpretation::Unsigned, 20},
};
constexpr std::array FenceOperands{
  OperandContract{"pred", Interpretation::FenceSet, 4},
  OperandContract{"succ", Interpretation::FenceSet, 4},
};
constexpr std::array FloatingBinaryOperands{
  OperandContract{"rd", Interpretation::FloatingRegisterIndex, 5},
  OperandContract{"rs1", Interpretation::FloatingRegisterIndex, 5},
  OperandContract{"rs2", Interpretation::FloatingRegisterIndex, 5},
  OperandContract{"rm", Interpretation::RoundingMode, 3},
};
constexpr std::array IntegerToFloatingOperands{
  OperandContract{"rd", Interpretation::FloatingRegisterIndex, 5},
  OperandContract{"rs1", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"rm", Interpretation::RoundingMode, 3},
};
constexpr std::array FloatingCompareOperands{
  OperandContract{"rd", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"rs1", Interpretation::FloatingRegisterIndex, 5},
  OperandContract{"rs2", Interpretation::FloatingRegisterIndex, 5},
};
constexpr std::array FloatingLoadOperands{
  OperandContract{"rd", Interpretation::FloatingRegisterIndex, 5},
  OperandContract{"rs1", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"imm", Interpretation::Signed, 12},
};
constexpr std::array FloatingToIntegerOperands{
  OperandContract{"rd", Interpretation::IntegerRegisterIndex, 5},
  OperandContract{"rs1", Interpretation::FloatingRegisterIndex, 5},
};
constexpr std::array<OperandContract, 0> NoOperands{};
constexpr std::array Contracts{
  BindingContract{"add", ExecutionKind::Add, RegisterRegisterOperands},
  BindingContract{"addi", ExecutionKind::Addi, RegisterImmediateOperands},
  BindingContract{"and", ExecutionKind::And, RegisterRegisterOperands},
  BindingContract{"andi", ExecutionKind::Andi, RegisterImmediateOperands},
  BindingContract{"andn", ExecutionKind::Andn, RegisterRegisterOperands},
  BindingContract{"auipc", ExecutionKind::Auipc, UpperImmediateOperands},
  BindingContract{"beq", ExecutionKind::Beq, BranchOperands},
  BindingContract{"bge", ExecutionKind::Bge, BranchOperands},
  BindingContract{"bgeu", ExecutionKind::Bgeu, BranchOperands},
  BindingContract{"blt", ExecutionKind::Blt, BranchOperands},
  BindingContract{"bltu", ExecutionKind::Bltu, BranchOperands},
  BindingContract{"bne", ExecutionKind::Bne, BranchOperands},
  BindingContract{"div", ExecutionKind::Div, RegisterRegisterOperands},
  BindingContract{"divu", ExecutionKind::Divu, RegisterRegisterOperands},
  BindingContract{"ebreak", ExecutionKind::Ebreak, NoOperands},
  BindingContract{"ecall", ExecutionKind::Ecall, NoOperands},
  BindingContract{"fadd_s", ExecutionKind::FaddS, FloatingBinaryOperands},
  BindingContract{"fcvt_s_w", ExecutionKind::FcvtSW, IntegerToFloatingOperands},
  BindingContract{"fence", ExecutionKind::Fence, FenceOperands},
  BindingContract{"fdiv_s", ExecutionKind::FdivS, FloatingBinaryOperands},
  BindingContract{"feq_s", ExecutionKind::FeqS, FloatingCompareOperands},
  BindingContract{"flw", ExecutionKind::Flw, FloatingLoadOperands},
  BindingContract{"fmul_s", ExecutionKind::FmulS, FloatingBinaryOperands},
  BindingContract{"fmv_x_w", ExecutionKind::FmvXW, FloatingToIntegerOperands},
  BindingContract{"fsub_s", ExecutionKind::FsubS, FloatingBinaryOperands},
  BindingContract{"jal", ExecutionKind::Jal, JumpOperands},
  BindingContract{"jalr", ExecutionKind::Jalr, RegisterImmediateOperands},
  BindingContract{"lb", ExecutionKind::Lb, RegisterImmediateOperands},
  BindingContract{"lbu", ExecutionKind::Lbu, RegisterImmediateOperands},
  BindingContract{"lh", ExecutionKind::Lh, RegisterImmediateOperands},
  BindingContract{"lhu", ExecutionKind::Lhu, RegisterImmediateOperands},
  BindingContract{"lui", ExecutionKind::Lui, UpperImmediateOperands},
  BindingContract{"lw", ExecutionKind::Lw, RegisterImmediateOperands},
  BindingContract{"mul", ExecutionKind::Mul, RegisterRegisterOperands},
  BindingContract{"mulh", ExecutionKind::Mulh, RegisterRegisterOperands},
  BindingContract{"mulhsu", ExecutionKind::Mulhsu, RegisterRegisterOperands},
  BindingContract{"mulhu", ExecutionKind::Mulhu, RegisterRegisterOperands},
  BindingContract{"or", ExecutionKind::Or, RegisterRegisterOperands},
  BindingContract{"ori", ExecutionKind::Ori, RegisterImmediateOperands},
  BindingContract{"rem", ExecutionKind::Rem, RegisterRegisterOperands},
  BindingContract{"remu", ExecutionKind::Remu, RegisterRegisterOperands},
  BindingContract{"sb", ExecutionKind::Sb, StoreOperands},
  BindingContract{"sh", ExecutionKind::Sh, StoreOperands},
  BindingContract{"sll", ExecutionKind::Sll, RegisterRegisterOperands},
  BindingContract{"slli", ExecutionKind::Slli, ShiftImmediateOperands},
  BindingContract{"slt", ExecutionKind::Slt, RegisterRegisterOperands},
  BindingContract{"slti", ExecutionKind::Slti, RegisterImmediateOperands},
  BindingContract{"sltiu", ExecutionKind::Sltiu, RegisterImmediateOperands},
  BindingContract{"sltu", ExecutionKind::Sltu, RegisterRegisterOperands},
  BindingContract{"sext_b", ExecutionKind::SextB, RegisterSourceOperands},
  BindingContract{"sext_h", ExecutionKind::SextH, RegisterSourceOperands},
  BindingContract{"sra", ExecutionKind::Sra, RegisterRegisterOperands},
  BindingContract{"srai", ExecutionKind::Srai, ShiftImmediateOperands},
  BindingContract{"srl", ExecutionKind::Srl, RegisterRegisterOperands},
  BindingContract{"srli", ExecutionKind::Srli, ShiftImmediateOperands},
  BindingContract{"sub", ExecutionKind::Sub, RegisterRegisterOperands},
  BindingContract{"sw", ExecutionKind::Sw, StoreOperands},
  BindingContract{"xor", ExecutionKind::Xor, RegisterRegisterOperands},
  BindingContract{"xori", ExecutionKind::Xori, RegisterImmediateOperands},
  BindingContract{"zext_h_rv32", ExecutionKind::ZextH, RegisterSourceOperands},
};

void ValidateOperands (
  const decoder::InstructionDescriptor &Descriptor,
  const BindingContract &Contract
  )
{
  if (Descriptor.operands.size () != Contract.Operands.size ()) {
    throw std::logic_error ("execution binding operand count mismatch");
  }

  for (std::size_t Index = 0; Index < Contract.Operands.size (); ++Index) {
    const decoder::OperandDescriptor &Operand = Descriptor.operands[Index];
    const OperandContract &Expected = Contract.Operands[Index];

    if (Operand.name != Expected.Name ||
        Operand.interpretation != Expected.InterpretationKind ||
        Operand.width != Expected.Width) {
      throw std::logic_error ("execution binding operand contract mismatch");
    }
  }
}

std::vector<ExecutionBinding> BuildBindings ()
{
  std::span<const decoder::InstructionDescriptor> Descriptors = decoder::InstructionTable ();
  std::vector<ExecutionBinding> Bindings (Descriptors.size (), {ExecutionKind::Unbound});
  std::array<bool, Contracts.size ()> Found{};

  for (std::size_t DescriptorIndex = 0; DescriptorIndex < Descriptors.size (); ++DescriptorIndex) {
    const decoder::InstructionDescriptor &Descriptor = Descriptors[DescriptorIndex];

    for (std::size_t ContractIndex = 0; ContractIndex < Contracts.size (); ++ContractIndex) {
      const BindingContract &Contract = Contracts[ContractIndex];

      if (Descriptor.name == Contract.Name) {
        if (Found[ContractIndex]) {
          throw std::logic_error ("duplicate descriptor for execution binding");
        }
        ValidateOperands (Descriptor, Contract);
        Bindings[DescriptorIndex] = ExecutionBinding{Contract.Kind};
        Found[ContractIndex] = true;
        break;
      }
    }
  }

  for (bool WasFound : Found) {
    if (!WasFound) {
      throw std::logic_error ("missing descriptor for execution binding");
    }
  }

  return Bindings;
}

const std::vector<ExecutionBinding> &Bindings ()
{
  static const std::vector<ExecutionBinding> Table = BuildBindings ();
  return Table;
}

} // namespace

const ExecutionBinding &ExecutionBindingFor (decoder::InstructionId Id)
{
  return Bindings ()[Id.Ordinal_];
}

} // namespace riscv::cpu::internal
