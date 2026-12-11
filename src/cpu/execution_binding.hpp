#pragma once

#include "decoder/decoder.hpp"

namespace riscv::cpu::internal {

enum class ExecutionKind {
  Unbound,
  Add,
  Addi,
  And,
  Andi,
  Andn,
  Auipc,
  Beq,
  Bge,
  Bgeu,
  Blt,
  Bltu,
  Bne,
  Div,
  Divu,
  Ebreak,
  Ecall,
  FaddS,
  FcvtSW,
  Fence,
  FdivS,
  FeqS,
  Flw,
  FmulS,
  FmvXW,
  FsubS,
  Jal,
  Jalr,
  Lb,
  Lbu,
  Lh,
  Lhu,
  Lui,
  Lw,
  Mul,
  Mulh,
  Mulhsu,
  Mulhu,
  Or,
  Ori,
  Rem,
  Remu,
  Sb,
  Sh,
  Sll,
  Slli,
  Slt,
  Slti,
  Sltiu,
  Sltu,
  SextB,
  SextH,
  Sra,
  Srai,
  Srl,
  Srli,
  Sub,
  Sw,
  Xor,
  Xori,
  ZextH,
};

struct ExecutionBinding {
  ExecutionKind Kind;
};

const ExecutionBinding &ExecutionBindingFor (decoder::InstructionId Id);

} // namespace riscv::cpu::internal
