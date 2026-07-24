#!/usr/bin/env bash
# Limpia restos de una jitter-capture abortada y reanuda el soak.
set +e
# matar cualquier daemon manual sobre el socket de jitter (por linea de comando)
for pid in $(ps -eo pid,args | awk '/p5hrt-jitter\.sock/ && !/awk/ {print $1}'); do
    kill "$pid" 2>/dev/null
done
# matar burners de CPU sueltos (bucles bash ocupados)
for pid in $(ps -eo pid,args | awk '/do :; done/ && !/awk/ {print $1}'); do
    kill "$pid" 2>/dev/null
done
sleep 1
rm -f /tmp/p5hrt-jitter.sock
echo "--- procesos restantes sobre el socket de jitter ---"
ps -eo pid,args | awk '/p5hrt-jitter\.sock/ && !/awk/' || echo "(ninguno)"
echo "--- reanudando el soak ---"
sudo systemctl start p5hrtd; sleep 1; sudo systemctl start homepulse
sleep 1
systemctl is-active p5hrtd homepulse p5hrt-web
