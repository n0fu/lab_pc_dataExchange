#!/bin/bash
set -eu
tmp=$(mktemp -d)
printf 'iface=lo\nmachine=0\nsize=2048\ncrash_at=1\n' > "$tmp/test.ini"
gdb -nx -batch -ex run -ex "generate-core-file $tmp/core" --args ./node "$tmp/test.ini"
gdb -nx -batch -ex bt ./node "$tmp/core" > backtrace.txt
grep diagnostic_crash backtrace.txt
echo "Core: $tmp/core"
