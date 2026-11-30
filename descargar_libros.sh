#!/usr/bin/env bash
# Opcional: descarga los libros de data/urls.txt a data/libros/ para poder usar la fuente "local" sin internet.
# Uso: ./descargar_libros.sh
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p data/libros
n=0
while read -r url _; do                                # 1ª palabra de cada línea = la URL (lo demás es comentario)
  [[ -z "$url" || "$url" == \#* ]] && continue
  n=$((n + 1))
  curl -fsSL --retry 3 -o "$(printf 'data/libros/%03d_%s' "$n" "$(basename "$url")")" "$url"
  echo "descargado $n: $url"
done < data/urls.txt
