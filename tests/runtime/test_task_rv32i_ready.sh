#!/bin/sh

set -eu

if [ "$#" -lt 2 ] || [ "$#" -gt 3 ]; then
  printf '%s\n' "usage: $0 <interpreter> <task-repository> [rv32i|full]" >&2
  exit 2
fi

interpreter=$1
task_repository=$2
suite=${3:-rv32i}
echo_elf="$task_repository/bin/echo/test_echo"
argv_elf="$task_repository/bin/exit_code_argv/test_exit_code_argv"
fib_elf="$task_repository/bin/rec/fib"
run_timeout=${TASK_RUN_TIMEOUT:-${RV32I_RUN_TIMEOUT:-30}}
fib_timeout=${TASK_FIB_TIMEOUT:-${RV32I_FIB_TIMEOUT:-300}}
algo_timeout=${TASK_ALGO_TIMEOUT:-600}
failures=0

if [ "$suite" != rv32i ] && [ "$suite" != full ]; then
  printf 'unknown acceptance suite: %s\n' "$suite" >&2
  exit 2
fi

record_failure() {
  printf '%s\n' "$1" >&2
  failures=$((failures + 1))
}

for elf in "$echo_elf" "$argv_elf"; do
  if [ ! -f "$elf" ]; then
    record_failure "missing task ELF: $elf"
  fi
done

temporary_directory=$(mktemp -d)
trap 'rm -rf "$temporary_directory"' EXIT HUP INT TERM
input="$temporary_directory/input"
output="$temporary_directory/output"

cat >"$input" <<'EOF'
12345
A
B
C
Lorem ipsum dolor sit amet, consectetuer adipiscing elit.
EOF

if [ -f "$echo_elf" ]; then
  if timeout "$run_timeout" "$interpreter" "$echo_elf" <"$input" >"$output"; then
    echo_status=0
  else
    echo_status=$?
  fi
  expected_echo_status=$(wc -c <"$input")
  expected_echo_status=$((expected_echo_status % 256))
  if [ "$echo_status" -eq 124 ]; then
    record_failure "echo: timed out after $run_timeout seconds"
  elif [ "$echo_status" -ne "$expected_echo_status" ]; then
    record_failure "echo: expected status $expected_echo_status, got $echo_status"
  elif ! cmp -s "$input" "$output"; then
    record_failure 'echo: output differs from input'
  else
    printf 'PASS: echo (status %s, exact output)\n' "$echo_status"
  fi
fi

if [ -f "$argv_elf" ]; then
  for expected_status in 1 5 99; do
    if timeout "$run_timeout" "$interpreter" "$argv_elf" "$expected_status"; then
      actual_status=0
    else
      actual_status=$?
    fi
    if [ "$actual_status" -eq 124 ]; then
      record_failure "exit_code_argv $expected_status: timed out after $run_timeout seconds"
    elif [ "$actual_status" -ne "$expected_status" ]; then
      record_failure "exit_code_argv: expected status $expected_status, got $actual_status"
    else
      printf 'PASS: exit_code_argv %s (status %s)\n' \
        "$expected_status" "$actual_status"
    fi
  done
fi

run_zero_class() {
  class=$1
  timeout_seconds=$2
  pattern=$3
  count=0

  for elf in $pattern; do
    if [ ! -f "$elf" ]; then
      continue
    fi
    count=$((count + 1))
    name=$(basename "$elf")
    if timeout "$timeout_seconds" "$interpreter" "$elf"; then
      actual_status=0
    else
      actual_status=$?
    fi
    if [ "$actual_status" -eq 124 ]; then
      record_failure "$class $name: timed out after $timeout_seconds seconds"
    elif [ "$actual_status" -ne 0 ]; then
      record_failure "$class $name: expected status 0, got $actual_status"
    else
      printf 'PASS: %s %s (status 0)\n' "$class" "$name"
    fi
  done

  if [ "$count" -eq 0 ]; then
    record_failure "no $class task ELFs found for $pattern"
  fi
}

run_zero_class rv32i "$run_timeout" "$task_repository/bin/rv32i/test_*"

if [ "$suite" = full ]; then
  run_zero_class rv32im "$run_timeout" "$task_repository/bin/rv32im/test_*"
  run_zero_class rv32imf "$run_timeout" "$task_repository/bin/rv32imf/test_*"
  run_zero_class rv32imf_zbb "$run_timeout" "$task_repository/bin/rv32imf_zbb/test_*"
fi

if [ -f "$fib_elf" ]; then
  run_zero_class rec "$fib_timeout" "$fib_elf"
else
  record_failure "missing task ELF: $fib_elf"
fi

if [ "$suite" = full ]; then
  run_zero_class algo "$algo_timeout" "$task_repository/bin/algo/*"
fi

if [ "$failures" -ne 0 ]; then
  printf 'FAIL: %s acceptance check(s) failed\n' "$failures" >&2
  exit 1
fi

printf 'PASS: %s task acceptance suite\n' "$suite"
