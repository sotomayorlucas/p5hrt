#!/usr/bin/env bash
# Un UNICO proceso de vida larga que modula su CPU periodicamente (rafaga BURN s
# cada PERIOD s). A diferencia de rafagas efimeras, MANTIENE su PID, asi que su
# utime en /proc/<pid>/stat oscila a la frecuencia y el atribuidor del warden lo
# caza. Se autotermina a DUR s.
PERIOD="${1:-12.8}"; BURN="${2:-3}"; DUR="${3:-120}"
idle=$(awk "BEGIN{print $PERIOD-$BURN}")
end=$((SECONDS + DUR))
while [ "$SECONDS" -lt "$end" ]; do
    t=$((SECONDS + BURN)); while [ "$SECONDS" -lt "$t" ]; do :; done   # quemar 1 core
    sleep "$idle"
done
