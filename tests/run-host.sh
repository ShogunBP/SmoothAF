#!/bin/sh
# Public checkout only. Loader validation and physical log replay are separate.
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for test in tests/test_smoothaf_*.c tests/benchmark_smoothaf.c; do
    set --
    if [ "$test" = tests/test_smoothaf_logger.c ]; then
        set -- -pthread -DSMOOTHAF_HOST_TEST src/smoothaf_logger.c src/smoothaf_logger_fio.c
    fi
    case "$test" in
        *observability*.c) set -- src/smoothaf_observability.c ;;
        *logger_tsv.c) set -- -DSMOOTHAF_HOST_TEST src/smoothaf_logger.c src/smoothaf_logger_fio.c ;;
    esac
    gcc -std=c99 -O2 -Wall -Wextra -Isrc "$test" "$@" -o "$work/test"
    if [ "$test" = tests/test_smoothaf_logger.c ]; then
        (cd "$work" && ./test)
    else
        "$work/test"
    fi
done
python3 -B tests/test_smoothaf_menu_regression.py
python3 -B tests/test_smoothaf_log_fixtures.py
python3 -B tests/test_smoothaf_d1.py
python3 -B tests/test_tracking_task.py
