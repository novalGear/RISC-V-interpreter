#pragma once

#include "cpu/cpu.hpp"
#include "executable/elf_loader.hpp"
#include "machine/memory.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <variant>

namespace riscv::machine {

struct HostIoError {
  std::string Message;
};

class HostIo {
public:
  virtual ~HostIo () = default;

  // An error means that no bytes were transferred. Partial progress is a
  // successful short transfer so an ECALL is never retried after host I/O.
  [[nodiscard]]
  virtual std::expected<std::size_t, HostIoError> Read (std::span<std::byte> Bytes) = 0;

  [[nodiscard]]
  virtual std::expected<std::size_t, HostIoError> Write (
    std::span<const std::byte> Bytes
    ) = 0;
};

enum class MachineCreateErrorCode {
  InvalidLayout,
  HostResourceFailure,
};

struct MachineCreateError {
  MachineCreateErrorCode Code;
  std::string_view Message;
};

struct UnknownSystemCallError {
  std::uint32_t Pc;
  std::uint32_t SystemCall;
};

struct BadFileDescriptorError {
  std::uint32_t Pc;
  std::uint32_t SystemCall;
  std::uint32_t Descriptor;
};

struct GuestMemoryError {
  std::uint32_t Pc;
  std::uint32_t SystemCall;
  std::uint32_t Descriptor;
  std::uint32_t Requested;
  MemoryFault Fault;
};

struct HostIoFailureError {
  std::uint32_t Pc;
  std::uint32_t SystemCall;
  std::uint32_t Descriptor;
  std::uint32_t Requested;
  std::string Message;
};

struct InvalidHostByteCountError {
  std::uint32_t Pc;
  std::uint32_t SystemCall;
  std::uint32_t Descriptor;
  std::uint32_t Requested;
  std::size_t Returned;
};

struct CpuTrapError {
  cpu::Trap Trap;
};

struct HostResourceFailureError {
  std::uint32_t Pc;
  std::uint32_t SystemCall;
  std::uint32_t Descriptor;
  std::uint32_t Requested;
  std::string_view Message;
};

using MachineRunError = std::variant<
  UnknownSystemCallError,
  BadFileDescriptorError,
  GuestMemoryError,
  HostIoFailureError,
  InvalidHostByteCountError,
  CpuTrapError,
  HostResourceFailureError
  >;

class Machine {
public:
  [[nodiscard]]
  static std::expected<std::unique_ptr<Machine>, MachineCreateError> Create (
    const executable::ExecutableImage &Image,
    std::span<const std::string_view> Arguments
    );

  Machine (const Machine &) = delete;
  Machine &operator= (const Machine &) = delete;
  Machine (Machine &&) = delete;
  Machine &operator= (Machine &&) = delete;

  [[nodiscard]] std::expected<int, MachineRunError> Run (HostIo &Io);

private:
  explicit Machine (std::size_t MemorySize);

  [[nodiscard]] std::expected<void, MachineRunError> HandleEnvironmentCall (HostIo &Io);

  std::size_t MemorySize_;
  Memory Memory_;
  cpu::Cpu Cpu_;
};

} // namespace riscv::machine
