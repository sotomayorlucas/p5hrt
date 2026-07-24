#!/usr/bin/env bash
#
# Levanta un soak de larga duración con su monitoreo, en una sesión tmux de 4
# paneles que sobrevive a la desconexión SSH:
#
#   ┌───────────────────────┬───────────────────────┐
#   │ p5hrtd (daemon)       │ homepulse (workload)  │
#   ├───────────────────────┼───────────────────────┤
#   │ p5hrt-top (TUI)       │ p5hrt-web (:8080)     │
#   └───────────────────────┴───────────────────────┘
#
# El workload es HomePulse EN TIEMPO REAL (10 Hz), el duty cycle del producto,
# no un bench de estrés. Ver la TUI:  tmux attach -t p5hrt-soak   (Ctrl-B D sale
# sin matar). El panel web:  http://<IP-de-la-Pi>:8080  desde el navegador.
#
# Requiere tmux (sudo apt install tmux). Sin tmux, la alternativa que sobrevive
# a la desconexión es systemd: `sudo ./packaging/install.sh` deja p5hrtd y
# homepulse como servicios; luego corre p5hrt-top al entrar por SSH y p5hrt-web
# con `setsid p5hrt-web &` para el panel siempre encendido.
set -u
cd "$(dirname "$0")/.."

SESSION="${SESSION:-p5hrt-soak}"
SOCK="${SOCK:-/tmp/p5hrt-soak.sock}"
LOG="${LOG:-/tmp/p5hrt-soak.eventlog}"
MODELS="${MODELS:-models/telemetry}"
PORT="${PORT:-8080}"
BIN=./build

if ! command -v tmux >/dev/null 2>&1; then
    echo "tmux no está instalado. Instálalo con:  sudo apt install tmux" >&2
    echo "(o usa la alternativa systemd descrita en la cabecera de este guion)." >&2
    exit 1
fi
if tmux has-session -t "$SESSION" 2>/dev/null; then
    echo "ya existe la sesión '$SESSION'. Entra con: tmux attach -t $SESSION" >&2
    exit 1
fi

# Compilar lo necesario.
cmake -S . -B build -G Ninja >/dev/null 2>&1
ninja -C build p5hrtd homepulse p5hrt-top p5hrt-web >/dev/null 2>&1 || {
    echo "falló la compilación" >&2; exit 1; }

rm -f "$SOCK" "$LOG" "$LOG.corr"
D="$BIN/apps/daemon/p5hrtd"; HP="$BIN/apps/homepulse/homepulse"
TOP="$BIN/tools/p5hrt-top/p5hrt-top"; WEB="$BIN/tools/p5hrt-web/p5hrt-web"

# Pane 0: daemon. Los demás esperan a que el socket exista.
tmux new-session -d -s "$SESSION" -x 200 -y 50 \
    "echo '== p5hrtd =='; '$D' --socket '$SOCK' --models '$MODELS'"
WAIT="for _ in \$(seq 1 100); do [ -S '$SOCK' ] && break; sleep 0.1; done"

# Pane 1: homepulse en tiempo real (10 Hz), registrando eventos.
tmux split-window -h -t "$SESSION" \
    "$WAIT; echo '== homepulse (10 Hz) =='; '$HP' --socket '$SOCK' --model telemetry-v1 --log-path '$LOG'"
# Pane 2: p5hrt-top (bajo el daemon).
tmux split-window -v -t "${SESSION}.0" \
    "$WAIT; '$TOP' --socket '$SOCK' --log '$LOG'"
# Pane 3: p5hrt-web (bajo homepulse).
tmux split-window -v -t "${SESSION}.1" \
    "$WAIT; '$WEB' --port '$PORT' --socket '$SOCK' --log '$LOG'"

tmux select-layout -t "$SESSION" tiled >/dev/null
echo "Sesión '$SESSION' lista."
echo "  TUI:   tmux attach -t $SESSION      (Ctrl-B D para salir sin matar)"
echo "  Web:   http://<IP-de-la-Pi>:$PORT"
echo "  Parar: tmux kill-session -t $SESSION"
