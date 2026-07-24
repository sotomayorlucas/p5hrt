#!/usr/bin/env bash
# Mide latencia-vs-MACs de la escalera de modelos: para cada HEF, p5hrt-direct a
# in-flight 1 en el Hailo, capturando el round-trip y la latencia interna del
# Hailo. Prueba la tesis: la latencia se mantiene ~plana mientras los MACs
# crecen 100x -el round-trip es coste fijo, el computo un error de redondeo-.
# Pausa el soak para liberar el dispositivo.
set -u
cd "$(dirname "$0")/.."
DIRECT=./build/bench/direct/p5hrt-direct
MD=models/telemetry

# MACs por escala (de sweep_models.py).
declare -A MACS=( [1]=663808 [2]=2507264 [4]=9733120 [8]=38340608 [16]=152178688 )

echo "pausando el soak para liberar el Hailo..."
sudo systemctl stop homepulse p5hrtd; sleep 1

printf "%3s %14s %12s  %10s  %10s\n" m canales MACs rtrip_p50 hw_p50
for m in 1 2 4 8 16; do
    hef="$MD/sweep_m$m.hef"
    if [ ! -f "$hef" ]; then printf "%3s  (sin hef, no compilo)\n" "$m"; continue; fi
    "$DIRECT" --hef "$hef" --async-only --in-flight 1 --frames 3000 --warmup 300 \
        --hw-latency --affinity 3 --json-output "/tmp/sweep_m$m.json" >"/tmp/sweep_m$m.txt" 2>&1 || true
    ch="$((8*m))/$((16*m))/$((32*m))"
    # extraer del JSON con python (async in-flight 1 p50 + hw latency)
    read rt hw < <(.venv/bin/python 2>/dev/null - "/tmp/sweep_m$m.json" <<'PY'
import json,sys
try:
    d=json.load(open(sys.argv[1]))
except Exception:
    print("NA NA"); sys.exit()
def find_lat(o):
    # buscar recursivamente una entrada async in-flight 1 con p50
    best=None
    def walk(x):
        nonlocal best
        if isinstance(x,dict):
            if ('p50' in x or 'p50_us' in x): best=best or x
            for v in x.values(): walk(v)
        elif isinstance(x,list):
            for v in x: walk(v)
    walk(o); return best
lat=find_lat(d) or {}
p50=lat.get('p50_us') or lat.get('p50') or 'NA'
# hw latency: buscar clave con 'hw'
hw='NA'
def walkhw(x,k=''):
    global hw
    if isinstance(x,dict):
        for kk,v in x.items():
            if 'hw' in kk.lower() and isinstance(v,(int,float)): hw=round(v,1)
            walkhw(v,kk)
    elif isinstance(x,list):
        for v in x: walkhw(v,k)
walkhw(d)
print(p50, hw)
PY
)
    : "${rt:=NA}"; : "${hw:=NA}"
    printf "%3s %14s %12s  %10s  %10s\n" "$m" "$ch" "${MACS[$m]}" "$rt" "$hw"
done

echo "reanudando el soak..."
sudo systemctl start p5hrtd; sleep 1; sudo systemctl start homepulse
echo "listo. JSON crudos en /tmp/sweep_m*.json"
