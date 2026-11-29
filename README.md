# Proyecto Clausura — Bolsa de Palabras con MPI (C++)

Cómputo Paralelo y en la Nube. Versión **serial** y versión **paralela (MPI)** que construyen la matriz
de Bolsa de Palabras (BoW) de **k libros** (la paralela con **q procesos**) y la guardan en **CSV**.
Son dos programas independientes: el **speed-up** se obtiene corriendo ambos por separado ([sección 3.1](#31-cómo-obtener-el-speed-up)).
Los libros pueden venir de una **lista de URLs** (Project Gutenberg) o, si no hay URLs, de una **carpeta local**
con archivos `.txt`.

> **Idea central:** cada libro se corta en *chunks* (trozos de bytes) parejos y los chunks se reparten entre
> los q procesos con un reparto determinista que balancea la carga. Así **todos los procesos trabajan**
> aunque haya pocos libros (k < q) o libros de tamaños muy distintos. Cada proceso cuenta sus palabras,
> y el proceso 0 junta los conteos parciales y escribe el CSV.

---

## 1. Estructura

```
proyecto/
├── source/
│   ├── tokenizer.hpp         # tokenización/conteo por RANGO de bytes (con bordes de palabra exactos)
│   ├── corpus.hpp            # argumentos, fuente de libros (URLs/carpeta), descarga, plan de chunks, reparto LPT
│   ├── matrix_io.hpp         # matriz libros×vocabulario, escritura del CSV, serialización para MPI
│   ├── serial_pipeline.hpp   # pipeline serial completo (lo usa bow_serial)
│   ├── bow_serial.cpp        # programa SERIAL independiente
│   ├── bow_mpi.cpp           # programa PARALELO (MPI)
│   └── bow_prep.cpp          # preprocesamiento: descarga una lista a una carpeta y limpia Gutenberg
├── data/
│   ├── urls.txt              # lista de ejemplo (6 libros de Gutenberg)
│   └── libros/               # carpeta local por defecto para archivos .txt
├── tests/                    # run_tests.sh, test_tokenizer.cpp, gen_corpus.awk, ref_check.py (make test)
├── Makefile                  # make | make test | make clean
├── run.sh                    # ./run.sh <procesos> <k|todos> [lista.txt] [opciones]
└── README.md
```

## 2. Requisitos y compilación

* C++17 y MPI (OpenMPI o MPICH): `mpicxx`, `mpirun`. **libcurl** con cabeceras para descargar por HTTPS.
  `sudo apt install build-essential openmpi-bin libopenmpi-dev libcurl4-openssl-dev`
* Linux/macOS/WSL (usa `pread`).

```bash
make          # build/bow_mpi, build/bow_serial, build/bow_prep   (flags: -O3 -std=c++17)
make test     # prueba exhaustiva de bordes (UTF-8) + serial == paralelo en 11 escenarios + tiempos/speed-up
```

`make test` corre `bow_mpi` y `bow_serial` por separado en cada escenario, compara sus CSV con `cmp` (y contra Python,
si está instalado) y calcula el speed-up con una sola corrida de cada uno. Para reportar resultados usa la sección 3.1.

## 3. Uso

```bash
./run.sh <procesos> <num_libros|todos> [lista.txt] [opciones]

# 1) Desde la lista de URLs, 6 libros, 4 procesos
./run.sh 4 6 data/urls.txt

# 2) Desde una carpeta local con .txt (todos los que haya)
./run.sh 4 todos --carpeta data/libros

# 3) Sin indicar nada: usa data/urls.txt si existe; si no, los .txt de data/libros/
./run.sh 4 todos

# Equivalente sin el script
mpirun -np 4 build/bow_mpi 6 data/urls.txt

# Versión serial (programa aparte, mismos argumentos)
build/bow_serial 6 data/urls.txt
```

El número de procesos lo fija `mpirun -np q` (en MPI se decide al lanzar); `run.sh` lo recibe como primer
argumento y agrega `--oversubscribe` (OpenMPI) si pides más procesos que núcleos.

| Opción | Efecto |
|---|---|
| `--carpeta DIR` | usa todos los `*.txt` de `DIR` (orden alfabético), ignora la lista |
| `-o RUTA` | CSV de salida (defecto `output/bag_of_words.csv`; en `bow_serial`, `output/bag_of_words_serial.csv`) |
| `--tmp DIR` | carpeta de descargas temporales (defecto `tmp_libros/`) |
| `--reusar-descargas` | no vuelve a descargar archivos ya presentes en `--tmp` (y no los borra) |
| `--sin-stopwords` | elimina palabras vacías del **inglés y del español** (`the`, `of`, `de`, `la`, ...) |
| `--solo-letras` | palabras sólo con letras, sin dígitos (por defecto letras **y dígitos**) |
| `--chunk-kb N` | tamaño **mínimo** de chunk en KB (defecto 64) |
| `--chunks-por-proc N` | chunks objetivo por proceso (defecto 4); más = reparto más fino |

### 3.1 Cómo obtener el speed-up

Todos los comandos se ejecutan desde la carpeta raíz del proyecto.

**Paso 0. Compilar desde cero**

```bash
make clean && make
```

**Paso 1. Preparar los libros** (recomendado: mide cómputo y archivos, sin el ruido de la red). Si ya tienes los `.txt` en `data/libros/`, omítelo.

```bash
build/bow_prep data/urls.txt data/libros --limpiar
```

**Paso 2. Correr la versión serial** y anotar `TIEMPO SERIAL total`

```bash
build/bow_serial todos --carpeta data/libros
# genera output/bag_of_words_serial.csv
```

**Paso 3. Correr la versión paralela** (aquí con 4 procesos) y anotar `PARALELO  total`

```bash
./run.sh 4 todos --carpeta data/libros
# equivalente: mpirun -np 4 build/bow_mpi todos --carpeta data/libros
# genera output/bag_of_words.csv
```

**Paso 4. Comprobar que ambos resultados son idénticos**

```bash
cmp output/bag_of_words_serial.csv output/bag_of_words.csv && echo "IDENTICOS"
```

Si `cmp` reporta una diferencia, los tiempos no son comparables: revisa que ambos hayan recibido los mismos argumentos.

**Paso 5. Calcular speed-up y eficiencia**

$$S(q)=\frac{T_{\text{serial}}}{T_{\text{paralelo}}(q)},\qquad E(q)=\frac{S(q)}{q}$$

```bash
# sustituye por tus tiempos:  Ts = serial, Tp = paralelo, q = procesos
awk -v Ts=1.45 -v Tp=1.05 -v q=2 'BEGIN { S = Ts/Tp; printf "speed-up = %.2fx | eficiencia = %.1f %%\n", S, 100*S/q }'
```

La meta del proyecto se cumple si $S(q) > 1.2$.

#### Medición recomendada (varias repeticiones y varios q)

Un solo tiempo varía bastante. Haz una corrida de calentamiento (para que los dos programas encuentren los libros en la
caché del sistema), repite 5 veces y usa la **mediana** (el 3.er valor ya ordenado):

```bash
build/bow_serial todos --carpeta data/libros > /dev/null      # calentamiento

# Serial: 5 tiempos ordenados
for i in 1 2 3 4 5; do
  build/bow_serial todos --carpeta data/libros | grep "TIEMPO SERIAL" | awk '{print $(NF-1)}'
done | sort -n

# Paralelo: 5 tiempos ordenados por cada q
for q in 2 4 8; do
  echo "q = $q"
  for i in 1 2 3 4 5; do
    ./run.sh $q todos --carpeta data/libros | grep "PARALELO  total" | awk '{print $(NF-1)}'
  done | sort -n
done
```

Usa un q no mayor que el número de núcleos (`nproc`); con más procesos que núcleos compiten por la CPU.

#### Speed-up incluyendo la descarga desde URLs

```bash
build/bow_serial 6 data/urls.txt
./run.sh 4 6 data/urls.txt
cmp output/bag_of_words_serial.csv output/bag_of_words.csv && echo "IDENTICOS"
```

* **No uses `--reusar-descargas`** al medir: ambos deben descargar desde cero (usan carpetas distintas, `tmp_libros/serial` y `tmp_libros/par`).
* Pasa a los dos programas **los mismos** `k`, lista o carpeta, `--sin-stopwords` y `--solo-letras`.
* Este speed-up incluye el efecto de descargar en paralelo, así que repórtalo aparte del medido con archivos locales.
* Repetir muchas descargas seguidas puede provocar un `HTTP 403/429` de Gutenberg.

### Formato de la lista de URLs

* **Una entrada por línea**, texto plano. Sin comas, comillas ni encabezado.
* Entrada = URL `http(s)://...` **o** ruta de un `.txt` local (se pueden mezclar).
* Se ignoran líneas vacías, líneas que empiezan con `#` y comentarios al final (`url   # nota`).
* Se usan **las primeras k** entradas; el orden de la lista = el orden de las filas del CSV. Si hay menos de
  k, el programa termina con un error claro. Puede haber entradas repetidas.
* Para Gutenberg usa el texto plano: `https://www.gutenberg.org/cache/epub/<ID>/pg<ID>.txt`.

### Cómo decide de dónde salen los libros

1. `--carpeta DIR` → los `.txt` de esa carpeta.
2. Si se da `lista.txt` → sus entradas (si está vacía, se usa la carpeta por defecto; si no se puede abrir, error).
3. Si no se da nada → `data/urls.txt` si existe y tiene entradas; si no, los `.txt` de `data/libros/`.

El reporte imprime qué fuente se usó.

### Salidas

* **`output/bag_of_words.csv`** (lo escribe `bow_mpi`): línea 1 = vocabulario (orden alfabético); luego **una fila por libro** en el
  orden de entrada, con la frecuencia de cada palabra (0 si no aparece). Se carga con `pd.read_csv(...)`.
* **`output/bag_of_words_serial.csv`** (lo escribe `bow_serial`): mismo formato; debe ser idéntico **byte a byte** al paralelo.
* **Consola de `bow_mpi` (rank 0):** fuente, k, q, corpus y chunks, balance de carga y tiempos del paralelo por fase.
* **Consola de `bow_serial`:** fuente, k, tamaño de la matriz y tiempos del serial por etapa.

---

## 4. Preprocesamiento de los libros

**Tokenización** (`tokenizer.hpp`, idéntica en serial y paralelo). El texto se lee como **UTF-8**, así que
funciona con libros en inglés, español, francés, portugués, alemán e italiano:

1. Una **letra** es `a-z`, `A-Z`, un dígito `0-9`, o una letra latina acentuada (`á é í ó ú ü ñ ç à è â ê î ô û ë ï ö ä ß œ ...`,
   mayúsculas incluidas). `×` y `÷` **no** son letras.
2. Todo se pasa a **minúscula** (`Él` → `él`, `SEÑOR` → `señor`, `Œuvre` → `œuvre`).
3. **Palabra** = secuencia máxima de letras. Se descartan las de **1 sola letra** (`a`, `y`, `ñ`).
4. **Todo lo demás es separador**: espacios, puntuación, comillas `“ ”`, guiones largos `—`, `¿ ¡`, bytes inválidos.
   Sólo hay que reconocer las letras; los símbolos cortan la palabra solos. Así
   `"el hombre dijo- hola soy tu padre"` da `el`, `hombre`, `dijo`, `hola`, `soy`, `tu`, `padre`.

`_` no forma parte de las palabras (en Gutenberg `_texto_` marca cursivas). Equivale a `CountVectorizer` del notebook,
pero con las letras acentuadas incluidas. Ejemplo real (salida del programa): `jardín`, `jugó`, `niño`, `señor`, `qué`, `él`,
`café`, `naïve`, `œuvre` quedan enteras. Opcionalmente `--sin-stopwords` (lista de NLTK en inglés + lista básica en
español) y `--solo-letras`.

**`bow_prep`** (descarga y limpieza previa, opcional):

```bash
build/bow_prep data/urls.txt data/libros --limpiar
./run.sh 4 todos --carpeta data/libros        # ya sin internet
```

Descarga cada entrada a `data/libros/NNN_<nombre>.txt` (NNN = posición en la lista, así el orden alfabético = orden
de la lista), omite lo ya descargado (`--forzar` para repetir) y con `--limpiar` elimina la cabecera y el pie de
licencia de Gutenberg (conserva lo que hay entre `*** START OF` y `*** END OF`).

---

## 5. Arquitectura paralela

```
Rank 0: argumentos + fuente de libros ──Bcast──▶ todos
[si hay URLs] libro i lo descarga el rank (i mod q) ─▶ carpeta temporal ─▶ Allreduce (barrera + errores)
Rank 0: tamaños de los archivos ──Bcast──▶ todos
Todos (sin comunicar): misma lista de chunks + mismo reparto LPT
Cada rank: lee SÓLO sus chunks ─▶ cuenta palabras ─▶ unordered_map por libro
Allreduce (¿hubo errores? ¿tamaño total?)
Ranks ≠ 0: empaquetan conteos ──Gather + Gatherv──▶ Rank 0
Rank 0: suma parciales ─▶ unión de vocabularios ─▶ matriz ─▶ CSV
```

### 5.1 Chunks

Con `Total` = bytes de todos los libros y `P` = 4 chunks por proceso:

```
chunk = clamp( ceil(Total / (P·q)),  mínimo 64 KB,  máximo 32 MB )
```

* ~4 chunks por proceso dan granularidad suficiente para balancear (aun si k < q o hay un libro gigante).
* El mínimo evita fragmentar libros chicos; el máximo acota la memoria por lectura.
* Cada libro de n bytes se corta en `ceil(n/chunk)` trozos **del mismo tamaño** (±1 byte), así no queda una "cola" diminuta.
* Un libro vacío no genera tareas (su fila queda en ceros).

### 5.2 Reparto LPT (mejora sobre `task_index mod q`)

Los chunks se ordenan del más grande al más chico y cada uno se asigna al proceso con **menos bytes acumulados**
(*longest processing time first*; empates por menor rango). Es **determinista**: todos los procesos calculan la
misma tabla en local, **sin maestro y sin mensajes**, y la carga máxima queda a ≤ 4/3 del óptimo. Con el
reparto cíclico simple, los chunks finales más chicos de cada libro desbalancean; LPT los usa para rellenar.
El reporte muestra el **balance** (carga máxima / carga promedio; 1.000 es perfecto).

### 5.3 Bordes de palabra exactos

Un chunk `[s, e)` es **dueño de las palabras cuyo primer byte está en `[s, e)`**:

* **Inicio:** si el byte `s-1` es de palabra, la palabra en curso empezó en el chunk anterior → se descarta hasta el primer separador.
* **Fin:** una palabra que empieza antes de `e` se lee **completa** aunque termine después (se leen bytes extra hasta un separador).

```
... el  zorro  ve|loz  salta ...      chunk A = [.., |)   chunk B = [|, ..)
                  ^ corte a mitad de "veloz"
  A cuenta "veloz" completa (empezó en A) · B salta "loz" (empezó antes de B)  →  1 vez, nunca 0 ni 2
```

Como los chunks particionan el archivo, **cada palabra tiene exactamente un dueño**. La versión serial usa **la
misma función** con el libro entero como un solo chunk.

**Caso extra con acentos:** una `é` ocupa **2 bytes** en UTF-8 (`C3 A9`), y un corte de chunk puede caer *entre* ellos.
Entonces la letra empieza en el chunk anterior, así que el chunk nuevo salta ese segundo byte y el resto de esa palabra
(y el anterior la lee completa). UTF-8 permite esto sin ambigüedad: un byte de continuación nunca puede iniciar una letra.

**Cómo se verificó:** `tests/test_tokenizer.cpp` parte textos llenos de acentos, bytes inválidos y símbolos en **todos los
puntos de corte posibles** (y en chunks de tamaño 1 a 24) y exige que la suma de los trozos sea igual al conteo completo.
Además se probó que la prueba **sí detecta** el error: al romper a propósito el caso del corte entre los 2 bytes, falla.

### 5.4 Comunicación

Cada proceso (≠0) empaqueta `(libro, palabra, cuenta)` en un buffer binario; `MPI_Gather` junta los tamaños y
`MPI_Gatherv` los bytes. El volumen es pequeño (sólo palabras únicas, no el texto). El rank 0 **no serializa sus
propios conteos** (los conserva en memoria) y **suma** los parciales del mismo libro que llegan de varios
procesos antes de armar la matriz.

### 5.5 Medidas anti‑errores de MPI

* **Sin deadlocks:** toda decisión que cambia el flujo colectivo se toma con un valor que **todos** conocen
  (`Bcast`/`Allreduce`). Si falla una descarga/lectura, **todos** abortan juntos (código 3); nadie queda esperando.
* El rank 0 difunde los tamaños: todos usan **exactamente los mismos números** para planear.
* Se comprueba que **todos los procesos ven los mismos archivos** (si usas varios nodos, `--tmp` y los libros
  deben estar en un sistema de archivos compartido; el programa lo detecta y avisa).
* `Gatherv` usa contadores `int`: se valida que el total no pase de 2 GB. `sendbuf` nunca es `nullptr`.
* Una excepción C++ en un proceso llama a `MPI_Abort`. `MPI_Init/Finalize` en `main`.

### 5.6 Qué se mide

`T_paralelo` (`bow_mpi`, con `MPI_Wtime` desde una barrera común) incluye: **descarga + tamaños + conteo + comunicación
+ unir/matriz + escritura del CSV**. `T_serial` (`bow_serial`, con `steady_clock`) incluye lo mismo en un solo proceso.
Ninguno cuenta el arranque del programa ni la lectura de argumentos. Con URLs, cada programa descarga en su propia carpeta;
sin `--reusar-descargas` ambos parten de cero.

---

## 6. Resultados de prueba (importante leer)

> Los resultados de esta sección se obtuvieron con la versión anterior, en la que `bow_mpi` corría el serial al final.
> Para reportar resultados actuales, mide con los pasos de la sección 3.1.

Entorno de desarrollo: OpenMPI 4.1.6 en una máquina de **1 solo núcleo**, así que no puede mostrar aceleración de
CPU; sí valida corrección, balance y paralelismo de E/S.

**a) URLs (7 libros de ~340 KB en un servidor local con 0.6 s de latencia simulada por descarga)**

| q | T paralelo | T serial | Speed-up |
|--:|---:|---:|---:|
| 1 | 4.25 s | 4.24 s | 1.00× |
| 2 | 2.46 s | 4.24 s | 1.72× |
| 4 | 1.25 s | 4.24 s | 3.40× |
| 7 | 0.65 s | 4.25 s | 6.55× |
| 9 (> k) | 0.65 s | 4.24 s | 6.57× |

**b) Archivos locales, corpus sintético de ~3.7 MB (`make test`)**: todo el pipeline dura ~40 ms, y con 1 solo
núcleo el speed-up es ≈ 0.7–1.0× (no hay núcleos extra y el trabajo es menor que el costo de arrancar MPI). Con
varios núcleos y corpus grandes el conteo sí escala (el chunking existe para eso).

**c) Corrección:** prueba exhaustiva de bordes de chunk (todos los puntos de corte, UTF-8) y CSV paralelo = CSV serial
**byte a byte** en 11 escenarios (q=1, k>q, k=q, k<q, k=1, q=12, stopwords en+es, solo letras, chunks de ~1 KB); además
**exacto** contra una implementación independiente en Python con el mismo corpus (libros con acentos `é ñ ü œ`, bytes UTF‑8
inválidos, `×`, `¿`, `—`, archivo vacío, sólo separadores, palabra de 9 000 caracteres y `\r\n`).
Los **casos k < q** (k=1, q=4; k=2, q=5) reparten el conteo entre **todos** los procesos con balance 1.00–1.16.

### Limitaciones (para no llevarse sorpresas)

* **La descarga de un solo archivo no se puede partir** con este diseño: el libro i lo descarga un solo proceso.
  Con k < q el **conteo** usa todos los procesos, pero la **descarga** sólo a k de ellos; con k=1 el speed-up
  con URLs es ≈ 1× (la descarga domina). Partirla requeriría peticiones HTTP `Range` (no todos los servidores las aceptan).
* El speed-up > 1.2× con Gutenberg real viene principalmente de **descargar en paralelo** (k ≥ 2, q ≥ 2); no pude
  probar contra gutenberg.org desde mi entorno, **ejecuta la prueba final y calcula el speed-up (sección 3.1)**. La red
  varía entre corridas; repite si quedas cerca del umbral.
* Las descargas se reparten por `i mod q` (no por tamaño): libros de tamaños muy distintos pueden desbalancear la descarga.
* Varios nodos: hace falta sistema de archivos compartido para `--tmp` (y para los libros locales).
* **Codificación:** se asume **UTF-8** (lo que sirve Gutenberg en `cache/epub/.../pg<ID>.txt`). Un archivo antiguo en
  Latin‑1/Windows‑1252 perdería sus letras acentuadas (se tratan como separadores); conviértanlo antes con
  `iconv -f latin1 -t utf-8 entrada.txt > salida.txt`.
* **Alfabetos:** se reconocen las letras latinas del inglés, español, francés, portugués, alemán e italiano (`À–ÿ`, `Œ/œ`).
  Otras (griego, cirílico, `ł`, `č`, `ő`, ...) se tratan como separadores. Los acentos "descompuestos" (letra + marca
  combinante) tampoco; Gutenberg usa casi siempre letras precompuestas.
* `--sin-stopwords` usa una lista conjunta inglés+español: en un texto en inglés también quitaría palabras que coinciden
  con el español, como `sin` o `son`. Sin la opción no se elimina nada.

## 7. Decisiones respecto a la especificación del plan

| Plan | Implementado | Motivo |
|---|---|---|
| Asignación `task_index mod q` | Reparto **LPT** determinista | Mejor balance con chunks de distinto tamaño; mismo costo (sin comunicación) |
| Chunk mínimo 256 KB | **64 KB** (configurable) | Con 256 KB, libros de ~300 KB casi no se partían y quedaban procesos ociosos |
| Corte con cola al final | Corte **parejo** por libro | Sin chunks diminutos |
| Palabras `[a-z]+` | Letras **y dígitos** y **letras acentuadas UTF-8**, ≥ 2 letras; `--solo-letras` quita los dígitos | Libros en español y en inglés; coincide con el notebook (`CountVectorizer`) |
| Enviar y desempaquetar todo | Rank 0 conserva sus conteos | Menos serialización |
| CSV serial = CSV MPI | Cada programa escribe su CSV y se comparan **byte a byte** con `cmp` | Programas independientes y más simples |
| Preprocesar | `bow_prep` + `--sin-stopwords` | Descarga previa y limpieza de la licencia de Gutenberg |

## 8. Problemas frecuentes

* `curl/curl.h` no encontrado → `sudo apt install libcurl4-openssl-dev` (macOS: `brew install curl open-mpi`).
* OpenMPI *"not enough slots"* → usa `./run.sh` (agrega `--oversubscribe`).
* En contenedores como root → `mpirun --allow-run-as-root ...` (`run.sh` ya lo hace).
* `HTTP 403/429` de Gutenberg → demasiadas peticiones seguidas; espera unos minutos, o usa `bow_prep` una vez y trabaja con la carpeta local.
* Si cambia una URL de Gutenberg, abre la página del libro y usa `cache/epub/<ID>/pg<ID>.txt`.
