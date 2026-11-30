#!/usr/bin/env bash
# Pruebas automáticas (make test):
#   0) test_tokenizer: prueba exhaustiva (todos los puntos de corte) de los bordes de chunk, con UTF-8;
#   1) genera un corpus sintético con casos difíciles (archivo vacío, sólo separadores, palabra de 9000
#      letras, acentos, bytes inválidos, \r\n, libros de tamaños muy distintos);
#   2) para cada caso corre bow_serial y bow_mpi POR SEPARADO (como se usan de verdad), exige que los dos CSV
#      sean idénticos byte a byte y, si hay python3, que coincidan con una implementación independiente.
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; cd "$ROOT"
W=tests/work; rm -rf "$W"; mkdir -p "$W/corpus"

echo ">> Prueba exhaustiva de bordes de chunk (UTF-8)"
./build/test_tokenizer | tail -2 || { echo "FALLÓ test_tokenizer"; exit 1; }

C="$W/corpus"
awk -v seed=1 -v words=400000 -f tests/gen_corpus.awk > "$C/01_grande.txt"
awk -v seed=2 -v words=60000  -f tests/gen_corpus.awk > "$C/02_mediano.txt"
awk -v seed=3 -v words=9000   -f tests/gen_corpus.awk > "$C/03_chico.txt"
awk -v seed=4 -v words=40     -f tests/gen_corpus.awk > "$C/04_diminuto.txt"
: > "$C/05_vacio.txt"
printf ' \n,.;  \n' > "$C/06_solo_separadores.txt"
awk 'BEGIN{for(i=0;i<9000;i++) printf "z"; printf " fin\n"}' > "$C/07_token_larguisimo.txt"
awk -v seed=8 -v words=150000 -f tests/gen_corpus.awk > "$C/08_grande2.txt"

mpi() {   # mpi <binario> <procesos> <argumentos...>   (mismo lanzamiento que run.sh)
  local bin="$1" q="$2"; shift 2
  local extra=()
  if mpirun --version 2>&1 | grep -qi "open mpi"; then
    extra+=(--oversubscribe); [ "$(id -u)" -eq 0 ] && extra+=(--allow-run-as-root)
  fi
  mpirun ${extra[@]+"${extra[@]}"} -np "$q" "$ROOT/build/$bin" "$@"
}

PASS=0; FAIL=0
printf "\n%-30s %-7s %-3s %-13s %-9s %-9s %s\n" "caso" "libros" "q" "num/stopw" "T_serial" "T_paral" "resultado"
run_case() {   # run_case <nombre> <archivos|all> <q> <numeros> <stopwords> [binario]
  local name="$1" files="$2" q="$3" num="$4" stop="$5" bin="${6:-bow_mpi}"
  local d="$W/${name// /_}"; mkdir -p "$d/data/libros"
  if [ "$files" = all ]; then cp "$C"/*.txt "$d/data/libros/"; else for f in $files; do cp "$C/$f" "$d/data/libros/"; done; fi
  local k; k=$(ls "$d/data/libros" | wc -l)
  local ts tp ok="OK"
  ts=$(cd "$d" && "$ROOT/build/bow_serial" local "$num" "$stop" | sed -n 's/^Tiempo serial *: *\([0-9.]*\) s.*/\1/p') || ok="FALLO(serial)"
  tp=$(cd "$d" && mpi "$bin" "$q" local "$num" "$stop" | sed -n 's/^Tiempo paralelo *: *\([0-9.]*\) s.*/\1/p') || ok="FALLO(mpi)"
  cmp -s "$d/output/bag_of_words.csv" "$d/output/bag_of_words_serial.csv" || ok="FALLO(CSV!=serial)"
  if command -v python3 >/dev/null; then
    local ns=0 lo=0; [ "$stop" = no ] && ns=1; [ "$num" = no ] && lo=1
    python3 tests/ref_check.py "$d/data/libros" "$d/output/bag_of_words.csv" $ns $lo "$k" 2>&1 | grep -q "vocab=OK matriz=OK" || ok="FALLO(python)"
  fi
  printf "%-30s %-7s %-3s %-13s %-9s %-9s %s\n" "$name" "$k" "$q" "$num/$stop" "${ts:--}" "${tp:--}" "$ok"
  [ "$ok" = OK ] && PASS=$((PASS+1)) || FAIL=$((FAIL+1))
}

run_case "q=1 (un proceso)"        all                         1 si si
run_case "k>q (8 libros, q=3)"     all                         3 si si
run_case "k=q (8 libros, q=8)"     all                         8 si si
run_case "q>k (2 libros, q=5)"     "01_grande.txt 03_chico.txt" 5 si si
run_case "k=1, q=4"                02_mediano.txt              4 si si
run_case "k=1 enorme, q=3"         01_grande.txt               3 si si
run_case "q=12 > k=8"              all                         12 si si
run_case "sin numeros"             all                         4 no si
run_case "sin stopwords"           all                         4 si no
run_case "sin numeros ni stopwords" all                        4 no no
run_case "chunks ~1KB, q=5"        all                         5 si si bow_mpi_stress
run_case "chunks ~1KB, q=1"        all                         1 si si bow_mpi_stress

echo; echo "Resumen: $PASS correctos, $FAIL con fallo."
echo "Nota: con archivos locales el speed-up depende de los núcleos físicos; con URLs domina la descarga en paralelo."
[ "$FAIL" -eq 0 ]
