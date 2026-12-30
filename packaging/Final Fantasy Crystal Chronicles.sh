#!/bin/bash
# Final Fantasy Crystal Chronicles (GameCube) - port nativo para portateis ARM64, estilo PortMaster
XDG_DATA_HOME=${XDG_DATA_HOME:-$HOME/.local/share}
for controlfolder in /opt/system/Tools/PortMaster /opt/tools/PortMaster "$XDG_DATA_HOME/PortMaster" /roms/ports/PortMaster; do
  [ -f "$controlfolder/control.txt" ] && break
done
if [ -f "$controlfolder/control.txt" ]; then
  source "$controlfolder/control.txt"
  [ -f "${controlfolder}/mod_${CFW_NAME}.txt" ] && source "${controlfolder}/mod_${CFW_NAME}.txt"
  get_controls
fi

# A pasta fica ao lado deste arquivo; no muOS os atalhos e as pastas ficam em lugares diferentes.
for dir in "$(dirname "$(readlink -f "$0")")/ffcc" "/$directory/ports/ffcc" /mnt/mmc/ports/ffcc /mnt/sdcard/ports/ffcc; do
  [ -f "$dir/ffcc" ] && break
done
cd "$dir" || exit 1
[ -f log.txt ] && mv -f log.txt log_anterior.txt
exec > log.txt 2>&1
echo "Sistema: ${CFW_NAME:-?} ${CFW_VERSION}, aparelho: ${DEVICE_NAME:-?} (${DEVICE_CPU:-?}), $(uname -r)"

RK3326=/sys/class/devfreq/ff400000.gpu # o chip do R36S
case "$CFW_NAME" in *ArkOS*) arkos=1 ;; "") [ -d $RK3326 ] && arkos=1 ;; esac
# Os outros sistemas escolhem sozinhos como mostrar a imagem.
[ -n "$arkos" ] && [ -z "$WAYLAND_DISPLAY$DISPLAY" ] && export SDL_VIDEODRIVER=${SDL_VIDEODRIVER:-kmsdrm}
[ -n "$sdl_controllerconfig" ] && export SDL_GAMECONTROLLERCONFIG="$sdl_controllerconfig"

disc=""
for f in gamefiles/*; do
  case "${f,,}" in *.iso | *.gcm | *.rvz) disc="$f"; break ;; esac
done
if [ -z "$disc" ]; then
  echo "Coloque a ISO americana (GCCE01) em $PWD/gamefiles"
  type pm_message >/dev/null 2>&1 && { pm_message "Coloque a ISO americana (GCCE01) em ports/ffcc/gamefiles"; sleep 5; pm_finish; }
  exit 1
fi

root() { if [ "$(id -u)" = 0 ]; then sh -c "$1" 2>/dev/null; else sudo -n sh -c "$1" 2>/dev/null; fi; }
# Ajustes medidos no RK3326; em outro chip o sistema decide. Tudo volta ao que era ao sair.
F=() V=() OLD=()
if [ -d $RK3326 ]; then
  F=(/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq)
  V=(${FFCC_CPU_MAX:-1008000})
  if [ -n "$arkos" ]; then
    F+=(/sys/class/devfreq/dmc/min_freq /sys/class/thermal/thermal_zone0/trip_point_0_temp
        /sys/class/thermal/thermal_zone0/sustainable_power)
    V+=(786000000 80000 1100)
  fi
fi
for i in "${!F[@]}"; do
  OLD[$i]=$(cat "${F[$i]}" 2>/dev/null)
  [ -n "${OLD[$i]}" ] && root "echo ${V[$i]} > ${F[$i]}"
done
back() {
  # o gptokeyb roda como root: sem o root ele sobra gastando CPU depois de cada partida
  [ -n "$hotkeys" ] && root "pkill -P $hotkeys; kill $hotkeys"
  for i in "${!F[@]}"; do [ -n "${OLD[$i]}" ] && root "echo ${OLD[$i]} > ${F[$i]}"; done
  [ -z "$arkos" ] && type pm_finish >/dev/null 2>&1 && pm_finish
}
trap back EXIT
# Ao abrir um jogo, o menu do ArkOS4Clone deixa o limite da GPU em 200 MHz e nao devolve: tudo rodava pela metade.
# Volta ao maximo do aparelho; o limite baixo nao e restaurado ao sair.
top=$(tr ' ' '\n' < $RK3326/available_frequencies 2>/dev/null | grep -E '^[0-9]+$' | sort -n | tail -1)
[ -n "$top" ] && root "echo $top > $RK3326/max_freq"

# Le o cartao na velocidade dele, sem imitar o leitor de disco do GameCube (FFCC_SLOW_DISC=1 volta a imitar).
[ -z "$FFCC_SLOW_DISC" ] && export GCRT_FAST_DISC=1
[ -x ./ffcc ] || chmod +x ./ffcc 2>/dev/null || root "chmod +x '$PWD/ffcc'"
mkdir -p saves cache conf
export HOTKEY="${HOTKEY:-back}"
[ -n "$GPTOKEYB" ] && { $GPTOKEYB "ffcc" & hotkeys=$!; }
[ -z "$arkos" ] && type pm_platform_helper >/dev/null 2>&1 && pm_platform_helper "$PWD/ffcc"
./ffcc "$disc" saves cache $FFCC_ARGS
status=$?
[ "$status" -gt 128 ] && [ "$status" -ne 143 ] && echo "O jogo foi encerrado pelo sinal $((status - 128))."
exit $status
