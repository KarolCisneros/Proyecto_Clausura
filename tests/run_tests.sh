#!/usr/bin/env bash
# Pruebas automáticas (make test):
#   0) test_tokenizer: prueba exhaustiva (todos los puntos de corte) de los bordes de chunk;
#   1) genera un corpus sintético con casos borde (archivo vacío, sólo separadores, token de 9000
#      caracteres, acentos UTF-8, bytes inválidos, \r\n, libros de tamaños muy dispares);
#   2) para varias combinaciones (k libros, q procesos, opciones) ejecuta bow_mpi y bow_serial
#      por separado y verifica con `cmp` que ambos CSV son idénticos byte a byte;
#   3) si hay python3, compara además contra una implementación independiente en Python;
#   4) imprime una tabla con tiempos y speed-up (= T_serial / T_paralelo, una sola corrida).
set -uo pipefail
cd "$(dirname "$0")/.."
W=tests/work; L=$W/libros
mkdir -p "$L" "$W/out"
if [ ! -f "$L/01_grande.txt" ]; then
  echo ">> Generando corpus sintético en $L ..."
  awk -v seed=1 -v words=400000 -f tests/gen_corpus.awk > "$L/01_grande.txt"
  awk -v seed=2 -v words=60000  -f tests/gen_corpus.awk > "$L/02_mediano.txt"
  awk -v seed=3 -v words=9000   -f tests/gen_corpus.awk > "$L/03_chico.txt"
  awk -v seed=4 -v words=40     -f tests/gen_corpus.awk > "$L/04_diminuto.txt"
  : > "$L/05_vacio.txt"
  printf ' \n,.;  \n' > "$L/06_solo_separadores.txt"
  awk 'BEGIN{for(i=0;i<9000;i++) printf "z"; printf " fin\n"}' > "$L/07_token_larguisimo.txt"
  awk -v seed=8 -v words=150000 -f tests/gen_corpus.awk > "$L/08_grande2.txt"
fi

echo ">> Prueba exhaustiva de bordes de chunk (UTF-8)"
./build/test_tokenizer | tail -3 || { echo "FALLÓ test_tokenizer"; exit 1; }

PASS=0; FAIL=0
printf "\n%-34s %-3s %-3s %-10s %-9s %-9s %-8s %s\n" "caso" "k" "q" "balance" "T_serial" "T_paral" "speedup" "resultado"
run_case() {  # nombre  k  q  [opciones...]
  local name="$1" k="$2" q="$3"; shift 3
  local out="$W/out/${name// /_}_p.csv" ref="$W/out/${name// /_}_s.csv"
  rm -f "$out" "$ref"                       # nunca comparar CSV de una ejecución anterior
  local log log_s rc rc_s
  log=$(./run.sh "$q" "$k" --carpeta "$L" -o "$out" --tmp "$W/tmp" "$@" 2>&1); rc=$?
  log_s=$(./build/bow_serial "$k" --carpeta "$L" -o "$ref" --tmp "$W/tmp" "$@" 2>&1); rc_s=$?
  local ok="OK"
  if command -v python3 >/dev/null; then
    local ns=0 lo=0
    for a in "$@"; do [ "$a" = "--sin-stopwords" ] && ns=1; [ "$a" = "--solo-letras" ] && lo=1; done
    python3 tests/ref_check.py "$L" "$out" $ns $lo "$k" 2>&1 | grep -q "vocab=OK matriz=OK" || ok="FALLO(python)"
  fi
  # Si hay varios fallos se reporta el último de esta lista (el más de fondo).
  cmp -s "$out" "$ref" || ok="FALLO(CSV!=serial)"
  [ $rc_s -eq 0 ] || ok="FALLO(serial rc=$rc_s)"
  [ $rc -eq 0 ]   || ok="FALLO(paralelo rc=$rc)"
  local bal ts tp sp=""
  bal=$(echo "$log" | sed -n 's/.*= \([0-9.]*\) (1.000.*/\1/p')
  ts=$(echo "$log_s" | sed -n 's/^TIEMPO SERIAL total   : \([0-9.]*\) s/\1/p')
  tp=$(echo "$log" | sed -n 's/^PARALELO  total       : \([0-9.]*\) s/\1/p')
  if [ "$ok" = "OK" ]; then
    sp=$(awk -v s="$ts" -v p="$tp" 'BEGIN { if (s != "" && p + 0 > 0) printf "%.2fx", s / p }')
  fi
  printf "%-34s %-3s %-3s %-10s %-9s %-9s %-8s %s\n" "$name" "$k" "$q" "${bal:--}" "${ts:--}" "${tp:--}" "${sp:--}" "$ok"
  [ "$ok" = "OK" ] && PASS=$((PASS+1)) || { FAIL=$((FAIL+1)); echo "$log" | tail -15; echo "$log_s" | tail -8; }
}

run_case "q=1 (un solo proceso)"      8 1
run_case "k>q"                        8 3
run_case "k=q"                        8 8
run_case "k<q (k=2, q=5)"             2 5
run_case "k=1, q=4 (un libro)"        1 4
run_case "k=1 libro enorme, q=3"      1 3
run_case "q muy grande (q=12, k=8)"   8 12
run_case "stopwords (en+es)"           8 4 --sin-stopwords
run_case "solo letras"                8 4 --solo-letras
run_case "chunks diminutos (~1KB)"    8 5 --chunk-kb 1 --chunks-por-proc 4000
run_case "chunks diminutos + q=1"     8 1 --chunk-kb 1 --chunks-por-proc 4000

echo; echo "Resumen: $PASS correctos, $FAIL con fallo."
echo "Nota: con archivos locales el speed-up depende de los núcleos físicos disponibles;"
echo "con URLs la descarga en paralelo domina (ver README, sección Resultados)."
[ "$FAIL" -eq 0 ]
