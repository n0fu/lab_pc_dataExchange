#!/bin/bash
set -eu
cd -- "$(dirname -- "$0")"
base=$PWD
chmod u+x node
if ((EUID)); then exec sudo bash ./run.sh "$@"; fi
count=${1:-1000}
[[ $count =~ ^[1-9][0-9]{0,6}$ ]] || exit 2
out=$(mktemp -d "$base/results-XXXXXX")
echo "$out"
read -ra cpus <<< "${CPUS:--2 -2 -2}"
[[ ${#cpus[@]} == 3 ]] || exit 2
fifo=${FIFO:-10}
spin=${SPIN:-2}
warm=${WARMUP:-10}
jumbo=1
slot=${SLOT_US:-1}
first_id=$((1 + RANDOM))
pids=()
cleanup(){ for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done; }
trap cleanup EXIT
status=0
for k in 2; do
  mkdir "$out/$k"
  cd "$out/$k"
  for m in 1 2 0; do
    printf 'iface=lo\nmachine=%s\nsize=%s\ncycles=%s\nrun_id=%s\nwindow_us=200\n' "$m" "$((1024*k))" "$count" "$((first_id+k))" > "$m.ini"
    printf 'cpu=%s\nfifo=%s\nspin=%s\nwarmup=%s\n' "${cpus[m]}" "$fifo" "$spin" "$warm" >> "$m.ini"
    printf 'jumbo=%s\nslot_us=%s\n' "$jumbo" "$slot" >> "$m.ini"
    printf 'ring=%s\nphase_us=%s\nadvance_us=%s\n' "${RING:-1}" "${PHASE:-350}" "${ADVANCE:-150}" >> "$m.ini"
    touch "$m.log"
    "$base/node" "$m.ini" > "$m.log" 2>&1 &
    pids+=("$!")
    for i in {1..100}; do
      if grep -q ready "$m.log"; then break; fi
      sleep .03
    done
    grep -q ready "$m.log" || { cat "$m.log"; exit 2; }
  done
  for pid in "${pids[@]}"; do
    rc=0
    wait "$pid" || rc=$?
    case $rc in
      0) ;;
      4) if ((status==0)); then status=4; fi ;;
      3) status=3 ;;
      *) cat ./*.log; exit 2 ;;
    esac
  done
  pids=()
  cat report-*.txt
done
bash "$base/summary.sh" "$out" "$count" || exit $?
exit "$status"
