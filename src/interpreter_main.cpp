#include "executable/elf_loader.hpp"
#include "machine/machine.hpp"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <expected>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <unistd.h>

namespace {

constexpr int InterpreterFailureStatus = 125;

bool ConfigureHostIo ()
{
  if (std::signal (SIGPIPE, SIG_IGN) != SIG_ERR) {
    return true;
  }

  std::cerr << "riscv-interpreter: failed to ignore SIGPIPE\n";
  return false;
}

template<class... Visitors>
struct Overloaded : Visitors... {
  using Visitors::operator()...;
};

const char *TrapCauseName (riscv::cpu::TrapCause Cause)
{
  using riscv::cpu::TrapCause;
  switch (Cause) {
  case TrapCause::InstructionAddressMisaligned: return "instruction-address-misaligned";
  case TrapCause::InstructionAccessFault: return "instruction-access-fault";
  case TrapCause::IllegalInstruction: return "illegal-instruction";
  case TrapCause::LoadAddressMisaligned: return "load-address-misaligned";
  case TrapCause::LoadAccessFault: return "load-access-fault";
  case TrapCause::StoreAddressMisaligned: return "store-address-misaligned";
  case TrapCause::StoreAccessFault: return "store-access-fault";
  case TrapCause::EnvironmentCall: return "environment-call";
  case TrapCause::Breakpoint: return "breakpoint";
  }
  return "unknown";
}

const char *MemoryFaultName (riscv::machine::MemoryFaultKind Kind)
{
  using riscv::machine::MemoryFaultKind;
  switch (Kind) {
  case MemoryFaultKind::Misaligned: return "misaligned";
  case MemoryFaultKind::AccessFault: return "access-fault";
  }
  return "unknown";
}

void PrintAddress (std::ostream &Output, std::uint32_t Address)
{
  Output << "0x" << std::hex << std::setw (8) << std::setfill ('0') << Address
         << std::dec << std::setfill (' ');
}

void PrintRunError (std::ostream &Output, const riscv::machine::MachineRunError &Error)
{
  using namespace riscv::machine;
  std::visit (Overloaded{
    [&Output] (const UnknownSystemCallError &Detail) {
      Output << "unknown syscall " << Detail.SystemCall << " at PC ";
      PrintAddress (Output, Detail.Pc);
    },
    [&Output] (const BadFileDescriptorError &Detail) {
      Output << "syscall " << Detail.SystemCall << " rejected descriptor "
             << Detail.Descriptor << " at PC ";
      PrintAddress (Output, Detail.Pc);
    },
    [&Output] (const GuestMemoryError &Detail) {
      Output << "syscall " << Detail.SystemCall << " memory "
             << MemoryFaultName (Detail.Fault.Kind) << " at address ";
      PrintAddress (Output, Detail.Fault.Address);
      Output << ", descriptor " << Detail.Descriptor << ", requested "
             << Detail.Requested << " bytes at PC ";
      PrintAddress (Output, Detail.Pc);
    },
    [&Output] (const HostIoFailureError &Detail) {
      Output << "syscall " << Detail.SystemCall << " host I/O failed for descriptor "
             << Detail.Descriptor << " at PC ";
      PrintAddress (Output, Detail.Pc);
      Output << ": " << Detail.Message;
    },
    [&Output] (const InvalidHostByteCountError &Detail) {
      Output << "syscall " << Detail.SystemCall << " host returned " << Detail.Returned
             << " bytes for a " << Detail.Requested << "-byte request on descriptor "
             << Detail.Descriptor << " at PC ";
      PrintAddress (Output, Detail.Pc);
    },
    [&Output] (const CpuTrapError &Detail) {
      Output << "CPU trap " << TrapCauseName (Detail.Trap.Cause) << " at PC ";
      PrintAddress (Output, Detail.Trap.Pc);
      if (Detail.Trap.FaultAddress) {
        Output << ", fault address ";
        PrintAddress (Output, *Detail.Trap.FaultAddress);
      }
    },
    [&Output] (const HostResourceFailureError &Detail) {
      Output << "syscall " << Detail.SystemCall << " host resource failure for "
             << Detail.Requested << " bytes on descriptor " << Detail.Descriptor
             << " at PC ";
      PrintAddress (Output, Detail.Pc);
      Output << ": " << Detail.Message;
    },
  }, Error);
}

class StdioHostIo final : public riscv::machine::HostIo {
public:
  [[nodiscard]]
  std::expected<std::size_t, riscv::machine::HostIoError> Read (
    std::span<std::byte> Bytes
    ) override
  {
    ssize_t Transferred;
    do {
      Transferred = ::read (STDIN_FILENO, Bytes.data (), Bytes.size ());
    } while (Transferred < 0 && errno == EINTR);
    if (Transferred < 0) {
      return std::unexpected (riscv::machine::HostIoError{
        std::string ("stdin read failed: ") + std::strerror (errno),
      });
    }
    return static_cast<std::size_t> (Transferred);
  }

  [[nodiscard]]
  std::expected<std::size_t, riscv::machine::HostIoError> Write (
    std::span<const std::byte> Bytes
    ) override
  {
    ssize_t Transferred;
    do {
      Transferred = ::write (STDOUT_FILENO, Bytes.data (), Bytes.size ());
    } while (Transferred < 0 && errno == EINTR);
    if (Transferred < 0) {
      return std::unexpected (riscv::machine::HostIoError{
        std::string ("stdout write failed: ") + std::strerror (errno),
      });
    }
    return static_cast<std::size_t> (Transferred);
  }
};

} // namespace

int main (int ArgumentCount, char **Arguments)
{
  if (ArgumentCount < 2) {
    std::cerr << "usage: riscv-interpreter <elf> [guest args...]\n";
    return InterpreterFailureStatus;
  }
  if (!ConfigureHostIo ()) {
    return InterpreterFailureStatus;
  }

  const std::filesystem::path ElfPath (Arguments[1]);
  auto Image = riscv::executable::LoadElf (ElfPath);
  if (!Image) {
    std::cerr << "riscv-interpreter: ELF load failed: "
              << Image.error ().message << '\n';
    return InterpreterFailureStatus;
  }

  std::vector<std::string_view> GuestArguments;
  GuestArguments.reserve (static_cast<std::size_t> (ArgumentCount - 1));
  for (int Index = 1; Index < ArgumentCount; ++Index) {
    GuestArguments.emplace_back (Arguments[Index]);
  }

  StdioHostIo Io;
  auto Created = riscv::machine::Machine::Create (*Image, GuestArguments);
  if (!Created) {
    std::cerr << "riscv-interpreter: machine creation failed: "
              << Created.error ().Message << '\n';
    return InterpreterFailureStatus;
  }

  auto Result = (*Created)->Run (Io);
  if (!Result) {
    std::cerr << "riscv-interpreter: machine run failed: ";
    PrintRunError (std::cerr, Result.error ());
    std::cerr << '\n';
    return InterpreterFailureStatus;
  }
  return *Result;
}
