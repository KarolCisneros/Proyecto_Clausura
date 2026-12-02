#!/usr/bin/env bash
# Uso: ./run.sh <procesos> <fuente> <incluir_numeros> <incluir_stopwords>
#   procesos           entero >= 1
#   fuente             urls | local
#   incluir_numeros    si | no
#   incluir_stopwords  si | no
# Corre la versión paralela y la serial POR SEPARADO, deja los CSV en output/ e imprime los tiempos y el speed-up.
set -euo pipefail
uso() { sed -n '2,6p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }

[ "$#" -eq 4 ] || uso
NP="$1"; FUENTE="$2"; NUM="$3"; STOP="$4"
case "$NP"     in ''|*[!0-9]*|0) uso;; esac
case "$FUENTE" in urls|local) ;; *) uso;; esac
case "$NUM"    in si|no) ;; *) uso;; esac
case "$STOP"   in si|no) ;; *) uso;; esac

cd "$(dirname "$0")"                                   # las rutas data/ y output/ son relativas al proyecto
if [ ! -x build/bow_mpi ] || [ ! -x build/bow_serial ]; then make -s >&2; fi

EXTRA=()                                               # OpenMPI no deja pedir más procesos que núcleos sin esto
if mpirun --version 2>&1 | grep -qi "open mpi"; then
  EXTRA+=(--oversubscribe)
  [ "$(id -u)" -eq 0 ] && EXTRA+=(--allow-run-as-root)
fi

# Primero el paralelo y luego el serial: si hay algún efecto de caché (archivos ya leídos, DNS), favorece al
# serial, así que el speed-up que se imprime es conservador.
PAR=$(mpirun ${EXTRA[@]+"${EXTRA[@]}"} -np "$NP" build/bow_mpi "$FUENTE" "$NUM" "$STOP")
SER=$(build/bow_serial "$FUENTE" "$NUM" "$STOP")

T_PAR=$(sed -n 's/^Tiempo paralelo *: *\([0-9.]*\) s.*/\1/p' <<< "$PAR")
T_SER=$(sed -n 's/^Tiempo serial *: *\([0-9.]*\) s.*/\1/p' <<< "$SER")

echo "$SER"
echo "$PAR"
awk -v s="$T_SER" -v p="$T_PAR" 'BEGIN { printf "Speed-up        : %.2fx\n", (p > 0 ? s / p : 0) }'
cmp -s output/bag_of_words.csv output/bag_of_words_serial.csv || echo "ATENCION: el CSV serial y el paralelo NO coinciden" >&2
