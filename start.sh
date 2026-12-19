#!/usr/bin/env bash
# Ubuntu x86-64, no installation or build step.
set -euo pipefail
case $0 in
    */*) cd -- "${0%/*}" ;;
esac
bin=./node
if [[ $OSTYPE != linux* || $MACHTYPE != x86_64-* ]]; then
    echo "Эта сборка предназначена для Ubuntu x86-64 (Intel/AMD)." >&2
    exit 1
fi
if [[ ! -f $bin || ! -f config.ini ]]; then
    echo "Распакуйте всю папку MAXIMOV-2K вместе с программой и config.ini." >&2
    exit 1
fi
[[ -x $bin ]] || chmod u+x "$bin"
if [[ ! -x $bin ]]; then
    echo 'Распакуйте архив в домашнюю папку Ubuntu, где разрешён запуск программ.' >&2
    exit 1
fi
case ${1:-} in
    --list) exec "$bin" --list ;;
    --check) exec "$bin" --check < config.ini ;;
    -h|--help)
        echo 'bash start.sh [enp3s0] [--cpu N] [--no-rt]'
        echo 'bash start.sh --list    Показать интерфейсы'
        echo 'bash start.sh --check   Проверить конфигурацию без изменения сети'
        exit 0 ;;
esac

iface=""
if (( $# )) && [[ $1 != -* ]]; then
    iface=$1
    shift
elif [[ -f interface.txt ]]; then
    while IFS= read -r line || [[ -n $line ]]; do
        line=${line%%#*}
        line=${line//$'\r'/}
        read -r iface _ <<< "$line"
        if [[ -n $iface ]]; then break; fi
    done < interface.txt
fi
if [[ -z "$iface" ]]; then
    "$bin" --list
    read -r -p "Имя выделенной Ethernet-карты этого ПК (например enp3s0) > " iface
fi
if [[ ! "$iface" =~ ^[a-zA-Z0-9_][a-zA-Z0-9_.-]{0,14}$ ]]; then
    echo 'Неверное имя интерфейса.' >&2
    exit 2
fi
echo "Тестовый порт $iface. При необходимости программа временно поднимет порт и увеличит MTU."
priv=()
if (( EUID != 0 )); then priv=(sudo); fi
mkdir -p results
printf -v stamp '%(%Y%m%d-%H%M%S)T' -1
run=$(mktemp -d "results/$stamp-XXXXXXXX")
echo "Результаты в $PWD/$run"
set +e
"${priv[@]}" "$bin" --auto "$iface" "$run" "$@" 2>&1 | tee "$run/run.log"
codes=("${PIPESTATUS[@]}")
set -e
if (( codes[1] )); then
    echo "Ошибка записи журнала в $run." >&2
    exit 1
fi
code=${codes[0]}
if [[ $code == 0 || $code == 3 || $code == 4 ]]; then
    echo "Готово. CSV и журнал сохранены в $PWD/$run"
    if [[ $code != 0 ]]; then
        echo "CHECK — есть превышения, неопределённые измерения, пропуски или потери. Подробности в run.log."
    fi
fi
exit "$code"
