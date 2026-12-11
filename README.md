# RISC-V interpreter

This project runs statically linked 32-bit RISC-V executables in ELF format.
The interpreter executes guest instructions one at a time, forwards standard
input and output, and returns the guest's exit status.

## How it works

1. The [ELF loader](src/executable/) validates the executable and identifies its
   loadable segments and entry point.
2. The [machine](src/machine/) copies the segments into guest memory, sets up
   the initial stack with `argc` and `argv`, and starts execution at the ELF
   entry point. It also handles the guest's `read`, `write`, and `exit` calls.
3. The [CPU](src/cpu/) fetches instructions from guest memory. The
   [decoder](src/decoder/) identifies each instruction and extracts its
   operands; the CPU applies its effects to registers, memory, or control flow.

At build time, a [Python generator](tools/decode_table/) combines upstream
instruction encodings with local operand recipes. The interpreter and
disassembler share the generated decoder. Instruction effects are implemented
separately in C++, so the decoder can recognize instructions the CPU does not
yet execute.

## Dependencies and tools

The repository includes four Git submodules:

- [riscv-opcodes](third_party/riscv-opcodes/) supplies the instruction encodings
  used to generate the decoder tables.
- [ELFIO](third_party/elfio/) parses ELF files for the loader and disassembler.
- [spdlog](third_party/spdlog/) provides debug logging in the ELF loader.
- [riscv-interpreter-task](third_party/riscv-interpreter-task/) supplies the
  guest programs used in end-to-end tests.

GNU Make, a C++23 compiler, and Python 3 build the host interpreter. The
`riscv64-unknown-elf` GCC and Binutils toolchain builds the **32-bit** guest
programs. You only need that cross-toolchain to build the guests; you can run
already-built guest ELFs without it. The acceptance tests use GNU Coreutils
`timeout` to stop stalled guests.

## Quick start: verify the interpreter

On Ubuntu 24.04, install the host build tools and RISC-V cross-toolchain:

```sh
sudo apt update
sudo apt install git g++ make python3 coreutils \
  gcc-riscv64-unknown-elf binutils-riscv64-unknown-elf
```

From the root of your clone, initialize the submodules and run the
[task suite](third_party/riscv-interpreter-task/README.md):

```sh
git submodule update --init --recursive
make test-task-all
```

This builds the host interpreter, rebuilds the guest binaries, and runs them.
Success ends with `PASS: full task acceptance suite`. The target times out stalled
guests and returns a nonzero status if any check fails. To rerun with the existing
guest binaries, use `make test-task-all-ready`.

## Run the task binaries manually

After the quick start, you can also use the upstream runner. Check its output:
it can report failures without returning a failing status.

```sh
make -C third_party/riscv-interpreter-task test \
  INTERPRETER="$(pwd)/build/riscv-interpreter"
```

To run one guest directly (this example exits with status 5):

```sh
build/riscv-interpreter \
  third_party/riscv-interpreter-task/bin/exit_code_argv/test_exit_code_argv 5
```

The task suite exercises RV32I, RV32M, and a subset of F and Zbb instructions.
Passing it does not imply full F or Zbb support.
