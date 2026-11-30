# Proyecto Clausura — Bolsa de Palabras con MPI (C++)

Cómputo Paralelo y en la Nube. Construye la matriz de **Bolsa de Palabras** (libros × palabras) de los libros que
le des, en **serial** y en **paralelo (MPI)**, la guarda en **CSV** e imprime los **tiempos y el speed-up**.

```bash
make                                  # compilar (una vez)
./run.sh 4 urls si si                 # 4 procesos, libros desde URLs, con números, con stopwords
```

> **Idea del paralelo:** cada libro se corta en *chunks* (trozos de bytes parejos) y los chunks se reparten entre
> los procesos, así **todos trabajan** aunque haya pocos libros (k < q) o libros de tamaños muy distintos.

---

## 1. Cómo se corre

```
./run.sh <procesos> <fuente> <incluir_numeros> <incluir_stopwords>
```

| Argumento | Valores | Significado |
|---|---|---|
| `procesos` | entero ≥ 1 | número de procesos MPI (q) |
| `fuente` | `urls` \| `local` | `urls`: descarga los libros listados en `data/urls.txt`. `local`: usa los `.txt` de `data/libros/` |
| `incluir_numeros` | `si` \| `no` | `si`: los números cuentan como palabras (`1816`). `no`: sólo letras |
| `incluir_stopwords` | `si` \| `no` | `si`: se cuentan las palabras vacías (`the`, `of`, `de`, `la`...). `no`: se eliminan (inglés y español) |

Ejemplos:

```bash
./run.sh 4 urls si si       # URLs, con números y con stopwords
./run.sh 8 local no no      # carpeta local, sin números y sin stopwords
```

Si algún argumento viene mal, sólo se muestra el orden y el nombre de cada argumento.

**Qué imprime** (y nada más):

```
Tiempo serial   : 4.2573 s
Tiempo paralelo : 1.2772 s  (4 procesos)
Libros compartidos entre procesos: 6 de 7 | reunir y sumar conteos parciales: 0.0065 s
Speed-up        : 3.33x
```

* **Libros compartidos:** cuántos libros tienen chunks en más de un proceso (si ninguno, dice `ninguno`), y cuánto tardó
  reunir y sumar los conteos parciales en el proceso 0 (`MPI_Gather` + sumar).
* El CSV queda en **`output/bag_of_words.csv`** (paralelo). El serial escribe `output/bag_of_words_serial.csv`; `run.sh`
  verifica que sean idénticos y sólo avisa si no lo son.

### Cómo se obtiene el speed-up (serial y paralelo por separado)

`bow_serial` y `bow_mpi` son **programas independientes**; el speed-up sale de dividir sus tiempos:

```
speed-up = Tiempo serial / Tiempo paralelo
```

`run.sh` lo hace por ustedes (corre el paralelo, luego el serial, y divide). A mano sería:

```bash
build/bow_serial local si si                       # imprime  Tiempo serial   : 0.0438 s
mpirun -np 4 build/bow_mpi local si si             # imprime  Tiempo paralelo : 0.0470 s  (4 procesos)
# speed-up = 0.0438 / 0.0470 = 0.93x
```

Las dos medidas incluyen lo mismo: **descarga (si hay URLs) + conteo + armar la matriz + escribir el CSV**. Con URLs, cada
una descarga desde cero. `run.sh` corre primero el paralelo y luego el serial: si hay efectos de caché (archivos ya leídos),
favorecen al serial, así que el speed-up impreso es conservador. La red varía entre corridas: repitan si quedan cerca de 1.2×.

---

## 2. De dónde salen los libros

* **`urls`** → `data/urls.txt`: **una URL por línea**, sin comas ni comillas. Las líneas vacías, las que empiezan con `#` y
  los comentarios al final de la línea (`url   # nota`) se ignoran. El orden de las líneas = el orden de las filas del CSV.
  Para Gutenberg usa texto plano: `https://www.gutenberg.org/cache/epub/<ID>/pg<ID>.txt`.
* **`local`** → todos los archivos `.txt` de `data/libros/`, en orden alfabético.
* Se usan **todos** los libros de la fuente. Para usar menos, quiten líneas del `.txt` o archivos de la carpeta.
* `./descargar_libros.sh` (opcional) baja los libros de `data/urls.txt` a `data/libros/`, para usar `local` sin internet.

## 3. Archivos

```
proyecto/
├── source/
│   ├── tokenizer.hpp    # cómo se cuentan las palabras (por rango de bytes, con UTF-8)
│   ├── matrix_io.hpp    # matriz libros×vocabulario, escritura del CSV, empaquetado de conteos para MPI
│   ├── corpus.hpp       # argumentos, lista de libros, descarga, chunks y reparto entre procesos
│   ├── bow_serial.cpp   # programa SERIAL
│   └── bow_mpi.cpp      # programa PARALELO (MPI)
├── data/urls.txt        # lista de URLs      ·   data/libros/  # libros .txt locales
├── run.sh               # corre paralelo + serial e imprime tiempos y speed-up
├── descargar_libros.sh  # (opcional) URLs -> data/libros/
├── Makefile             # make | make test | make clean
└── tests/               # make test
```

Requisitos: C++17, MPI (`mpicxx`, `mpirun`) y libcurl con cabeceras:
`sudo apt install build-essential openmpi-bin libopenmpi-dev libcurl4-openssl-dev` (Linux/macOS/WSL).

---

## 4. Qué cuenta como palabra (`tokenizer.hpp`)

Texto en **UTF-8**: inglés, español, francés, portugués, alemán, italiano.

1. **Letra** = `a-z`, `A-Z`, dígitos (si `incluir_numeros = si`) o letra latina acentuada (`á é í ó ú ü ñ ç ß œ ...`).
2. Todo se pasa a **minúscula** (`Él` → `él`).
3. **Palabra** = secuencia máxima de letras; se descartan las de **1 sola letra**.
4. Cualquier otro byte (espacio, puntuación, `“ ” — ¿ ¡`, apóstrofo, bytes inválidos) es **separador**. Por eso `won't`
   queda como `won` (la `t` se descarta) y `"el hombre dijo- hola"` da `el`, `hombre`, `dijo`, `hola`.

## 5. Cómo funciona el paralelo (`bow_mpi.cpp`)

```
1. Todos leen los argumentos y arman la misma lista de libros
2. [urls] el proceso (i mod q) descarga el libro i
3. El proceso 0 mide los archivos y avisa los tamaños → todos calculan los mismos chunks y el mismo reparto
4. Cada proceso cuenta las palabras de SUS chunks
5. Los procesos mandan sus conteos al proceso 0 (MPI_Gather + MPI_Gatherv)
6. El proceso 0 suma, arma la matriz y escribe el CSV
```

* **Chunks:** tamaño objetivo = `total / (4·q)`, nunca menor a 64 KB ni mayor a 32 MB; cada libro se corta en trozos
  iguales. (Constantes `BOW_MIN_CHUNK` y `BOW_CHUNKS_PER_PROC` en `corpus.hpp`.)
* **Reparto (LPT):** de la tarea más grande a la más chica, cada una al proceso con menos bytes acumulados. Es
  determinista: todos calculan la misma tabla **sin mensajes y sin proceso maestro**.
* **Bordes de palabra:** un chunk `[s, e)` es dueño de las palabras cuyo **primer byte** cae en `[s, e)`. Si el chunk
  arranca a mitad de palabra (o entre los 2 bytes de una `é`) la salta; si termina a mitad de palabra, la lee completa. Cada
  palabra tiene un único dueño. `tests/test_tokenizer.cpp` lo verifica cortando textos con acentos en **todos** los puntos posibles.
* **Contra bloqueos:** antes de cada paso colectivo, `all_ok()` hace que **todos** los procesos acuerden si hubo un error;
  si lo hubo, todos salen juntos y ninguno queda esperando.
* El proceso 0 no empaqueta sus propios conteos (los conserva en memoria) y **suma** los parciales del mismo libro.

## 6. Qué hace cada función

| Archivo | Función | Para qué sirve |
|---|---|---|
| `corpus.hpp` | `parse_args` / `print_usage` | leer los 3 argumentos / mostrar el orden correcto si vienen mal |
| | `token_options` | pasar las opciones de consola al tokenizador |
| | `load_sources` | armar la lista de libros (URLs o archivos locales) |
| | `download_to_file` | descargar una URL a un archivo (con reintentos) |
| | `book_path` / `cleanup_dir` | dónde se lee el libro i / borrar descargas temporales |
| | `plan_chunks` | cortar los libros en chunks parejos |
| | `assign_lpt` | repartir los chunks entre procesos balanceando bytes |
| `tokenizer.hpp` | `token_table`, `latin_lower_second`, `letter_at`, `letter_ends_at` | decidir si un byte (o par de bytes) es letra y pasarla a minúscula |
| | `count_in_buffer` | contar las palabras de un chunk en memoria |
| | `pread_full` / `count_file_range` | leer un trozo del archivo y contarlo |
| `matrix_io.hpp` | `build_matrix` | unir vocabularios, ordenarlos y llenar la matriz |
| | `write_csv` | escribir el CSV |
| | `pack_book` / `unpack_books` | empaquetar/sumar conteos para enviarlos por MPI |
| `bow_serial.cpp` | `run_serial` | pipeline serial completo (descarga, conteo, matriz, CSV) |
| `bow_mpi.cpp` | `all_ok` | acuerdo global de errores entre procesos |
| | `download_my_books` | descargar los libros que le tocan a este proceso |
| | `measure_books` / `sees_same_files` | tamaños de los archivos / comprobar que todos ven los mismos |
| | `count_my_chunks` | contar los chunks de este proceso |
| | `count_shared_books` | cuántos libros se repartieron entre varios procesos |
| | `run` | el programa completo, en 6 pasos comentados |

## 7. Resultados de prueba

Entorno de desarrollo: OpenMPI 4.1.6 en una máquina de **1 solo núcleo** (no puede mostrar aceleración de CPU).

**URLs** (7 libros de ~340 KB en un servidor local con 0.6 s de latencia simulada por descarga):

| q | T paralelo | T serial | Speed-up |
|--:|---:|---:|---:|
| 4 | 1.28 s | 4.26 s | 3.33× |
| 7 | 0.65 s | 4.25 s | 6.50× |

**Local** (8 libros sintéticos, 3.7 MB, 1 núcleo): ≈ 0.9× (todo dura ~45 ms y no hay núcleos extra). Con varios
núcleos y corpus grandes el conteo sí escala.

`make test` (12 casos: q=1, k>q, k=q, q>k, k=1, q=12, con/sin números, con/sin stopwords, chunks de ~1 KB) pasa completo:
CSV serial = CSV paralelo **byte a byte** y coincide con una implementación independiente en Python.

## 8. Limitaciones

* La **descarga** de un libro la hace un solo proceso: con k=1 y URLs el speed-up es ≈ 1× (la descarga domina). Con URLs el techo
  es *descarga total ÷ descarga del libro más grande*, no q. Partirla requeriría peticiones HTTP `Range`.
* Con archivos locales el speed-up depende de los núcleos físicos y del tamaño del corpus.
* No pude probar contra gutenberg.org desde mi entorno: corran la prueba final con las URLs reales.
* Varios nodos: hace falta sistema de archivos compartido (el programa lo detecta y avisa).
* Se asume UTF-8 (Gutenberg lo sirve así). Sólo se leen archivos `.txt` en minúsculas. Otros alfabetos (griego, cirílico) son separadores.
* `incluir_stopwords = no` usa una lista conjunta inglés + español: en un texto en inglés también quita `sin` o `son`.

## 9. Problemas frecuentes

* `curl/curl.h` no encontrado → `sudo apt install libcurl4-openssl-dev`.
* *"not enough slots"* de OpenMPI → usen `./run.sh` (agrega `--oversubscribe`).
* Como root (contenedores) → `run.sh` agrega `--allow-run-as-root`.
* `no hay libros en data/libros` → pongan `.txt` ahí o corran `./descargar_libros.sh`.
* `HTTP 429/403` de Gutenberg → demasiadas peticiones seguidas; esperen unos minutos o usen la fuente `local`.
