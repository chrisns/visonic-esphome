#!/bin/bash
# Run the bare-metal test binary under QEMU and judge it by its last line.
#   run_qemu.sh <suite.elf> <output file>
# The suite ends by printing "N tests, M checks, F failures". This QEMU does not leave by
# itself when the guest powers off, so wait for that line (or four minutes), then stop
# this emulator, and only this one, by its process id.
set -u
elf="$1"
out="$2"
qemu="${QEMU:-qemu-system-riscv32}"
rm -f "$out"
"$qemu" -machine virt -bios none -nographic -monitor none -serial "file:$out" -kernel "$elf" \
  < /dev/null > "$out.qemu" 2>&1 &
pid=$!
for _ in $(seq 480); do
  grep -q "checks, [0-9]* failures" "$out" 2>/dev/null && break
  kill -0 "$pid" 2>/dev/null || break
  perl -e 'select(undef, undef, undef, 0.5)'
done
kill "$pid" 2>/dev/null || true
wait "$pid" 2>/dev/null || true
if [ ! -s "$out" ]; then
  echo "riscv: the emulator printed nothing" >&2
  cat "$out.qemu" >&2
  exit 1
fi
grep -v "^ok  " "$out"
if ! grep -q "checks, 0 failures" "$out"; then
  echo "riscv: the suite did not finish with 0 failures" >&2
  exit 1
fi
