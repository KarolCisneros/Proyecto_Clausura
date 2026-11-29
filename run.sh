#!/usr/bin/env bash
# Uso: ./run.sh <procesos> <num_libros|todos> [lista.txt] [opciones...]
#   ./run.sh 4 6 data/urls.txt                 # 6 libros desde URLs, 4 procesos
#   ./run.sh 4 todos --carpeta data/libros     # todos los .txt de una carpeta local
#   ./run.sh 4 todos                           # data/urls.txt si existe; si no, data/libros/
# Compila si falta bow_mpi y lanza SOLO la versión paralela (serial y speed-up: README, 3.1).
set -euo pipefail
if [ "$#" -lt 2 ]; then
  sed -n '2,6p' "$0" | sed 's/^# \{0,1\}//' >&2
  exit 2
fi
NP="$1"; shift
case "$NP" in ''|*[!0-9]*|0) echo "Error: <procesos> debe ser un entero positivo" >&2; exit 2;; esac
DIR="$(cd "$(dirname "$0")" && pwd)"
if [ ! -x "$DIR/build/bow_mpi" ]; then make -C "$DIR" >&2; fi
EXTRA=()
# OpenMPI se niega a lanzar más procesos que núcleos, salvo con --oversubscribe.
if mpirun --version 2>&1 | grep -qi "open mpi"; then
  EXTRA+=(--oversubscribe)
  [ "$(id -u)" -eq 0 ] && EXTRA+=(--allow-run-as-root)
fi
exec mpirun ${EXTRA[@]+"${EXTRA[@]}"} -np "$NP" "$DIR/build/bow_mpi" "$@"
