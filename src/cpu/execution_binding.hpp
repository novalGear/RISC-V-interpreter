#pragma once

#include "decoder/decoder.hpp"

namespace riscv::cpu::internal {

enum class ExecutionKind {
  Unbound,
  Add,
  Addi,
  And,
  Andi,
  Auipc,
  Beq,
  Bge,
  Bgeu,
  Blt,
  Bltu,
  Bne,
  Ebreak,
  Ecall,
  Fence,
  Jal,
  Jalr,
  Lb,
  Lbu,
  Lh,
  Lhu,
  Lui,
  Lw,
  Or,
  Ori,
  Sb,
  Sh,
  Sll,
  Slli,
  Slt,
  Slti,
  Sltiu,
  Sltu,
  Sra,
  Srai,
  Srl,
  Srli,
  Sub,
  Sw,
  Xor,
  Xori,
};

struct ExecutionBinding {
  ExecutionKind Kind;
};

const ExecutionBinding &ExecutionBindingFor (decoder::InstructionId Id);

} // namespace riscv::cpu::internal
