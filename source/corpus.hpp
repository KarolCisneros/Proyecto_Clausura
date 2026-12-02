/**
 * @file corpus.hpp
 * @brief Lo que pasa ANTES de contar: argumentos, lista de libros, descarga y reparto del trabajo.
 *
 * Lo usan bow_serial.cpp y bow_mpi.cpp. Contenido, en orden:
 *   1. Constantes: dónde están los libros, dónde se escribe el CSV, tamaños de chunk.
 *   2. parse_args / print_usage : lee los 3 argumentos de consola.
 *   3. load_sources            : arma la lista de libros (URLs o archivos .txt locales).
 *   4. download_to_file        : descarga una URL a un archivo (libcurl).
 *   5. book_path / cleanup_dir : rutas de los libros y limpieza de descargas temporales.
 *   6. plan_chunks / assign_lpt: corta los libros en chunks y los reparte entre procesos.
 */
#ifndef BOW_CORPUS_HPP
#define BOW_CORPUS_HPP

#include <curl/curl.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <queue>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "tokenizer.hpp"

namespace bow {

namespace fs = std::filesystem;

// ============================================================================
// 1. Constantes (rutas relativas a la carpeta del proyecto; run.sh entra a ella)
// ============================================================================

constexpr const char* kUrlsFile    = "data/urls.txt";               ///< lista de URLs (fuente "urls")
constexpr const char* kBooksDir    = "data/libros";                 ///< carpeta con .txt (fuente "local")
constexpr const char* kTmpDir      = "tmp_libros";                  ///< descargas temporales (se borran al terminar)
constexpr const char* kOutParallel = "output/bag_of_words.csv";     ///< CSV que escribe la versión paralela
constexpr const char* kOutSerial   = "output/bag_of_words_serial.csv";  ///< CSV que escribe la versión serial

// Tamaño de los chunks (se pueden cambiar al compilar con -DBOW_MIN_CHUNK=... -DBOW_CHUNKS_PER_PROC=...).
#ifndef BOW_MIN_CHUNK
#define BOW_MIN_CHUNK (64 * 1024)     // un chunk nunca es menor a 64 KB (no fragmentar libros chicos)
#endif
#ifndef BOW_CHUNKS_PER_PROC
#define BOW_CHUNKS_PER_PROC 4         // ~4 chunks por proceso: suficiente para balancear la carga
#endif

/// Reloj monótono en segundos (para medir tiempos).
inline double now_sec() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ============================================================================
// 2. Argumentos de consola:  <fuente> <incluir_numeros> <incluir_stopwords>
// ============================================================================

struct Options {
    bool urls      = false;   ///< true: libros desde data/urls.txt; false: desde data/libros/*.txt
    bool numbers   = true;    ///< incluir números como palabras
    bool stopwords = true;    ///< incluir palabras vacías (the, of, de, la, ...)
};

/// Muestra SÓLO el orden y el nombre de los argumentos (se usa cuando alguno viene mal).
inline void print_usage(const char* command) {
    std::fprintf(stderr,
        "Uso: %s <fuente> <incluir_numeros> <incluir_stopwords>\n"
        "  fuente             urls | local\n"
        "  incluir_numeros    si | no\n"
        "  incluir_stopwords  si | no\n",
        command);
}

/// Lee los 3 argumentos. Devuelve false si falta alguno o tiene un valor inválido.
inline bool parse_args(int argc, char** argv, Options& o) {
    if (argc != 4) return false;
    const std::string source = argv[1], numbers = argv[2], stop = argv[3];
    if (source != "urls" && source != "local") return false;
    if ((numbers != "si" && numbers != "no") || (stop != "si" && stop != "no")) return false;
    o.urls      = (source == "urls");
    o.numbers   = (numbers == "si");
    o.stopwords = (stop == "si");
    return true;
}

/// Convierte las opciones de consola en las opciones del tokenizador (ver tokenizer.hpp).
inline TokenOptions token_options(const Options& o) {
    return TokenOptions{/*remove_stopwords=*/!o.stopwords, /*letters_only=*/!o.numbers};
}

// ============================================================================
// 3. Lista de libros
// ============================================================================

/**
 * Llena `sources` con los libros a procesar, en orden (la fila i del CSV = el libro i):
 *   - urls : cada línea de data/urls.txt (se ignoran líneas vacías y comentarios con '#');
 *   - local: cada archivo .txt de data/libros/ en orden alfabético.
 * Devuelve false (y un mensaje en `err`) si no hay nada que procesar.
 */
inline bool load_sources(const Options& o, std::vector<std::string>& sources, std::string& err) {
    sources.clear();
    if (o.urls) {
        std::ifstream in(kUrlsFile);
        if (!in) { err = std::string("no se pudo abrir ") + kUrlsFile; return false; }
        std::string line;
        while (in >> line) {                                   // 1ª palabra de cada línea = la URL
            if (line[0] == '#') { std::getline(in, line); continue; }   // comentario: saltar la línea
            if (line.rfind("http", 0) != 0) { err = "no es una URL: " + line; return false; }
            sources.push_back(line);
            std::getline(in, line);                            // ignorar comentarios al final de la línea
        }
    } else {
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(kBooksDir, ec))
            if (e.is_regular_file(ec) && e.path().extension() == ".txt") sources.push_back(e.path().string());
        std::sort(sources.begin(), sources.end());
    }
    if (sources.empty()) {
        err = std::string("no hay libros en ") + (o.urls ? kUrlsFile : kBooksDir);
        return false;
    }
    return true;
}

// ============================================================================
// 4. Descarga (libcurl)
// ============================================================================

/// Inicializa y cierra libcurl (una vez por proceso). Basta con declarar un objeto al inicio de main.
struct CurlRuntime {
    CurlRuntime()  { curl_global_init(CURL_GLOBAL_DEFAULT); }
    ~CurlRuntime() { curl_global_cleanup(); }
};

/**
 * Descarga `url` al archivo `path` (directo a disco). Escribe a "<path>.part" y renombra al terminar,
 * así nunca queda un archivo a medias. Reintenta 3 veces ante errores de red o del servidor.
 */
inline bool download_to_file(const std::string& url, const std::string& path, std::string& err) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string part = path + ".part";
    for (int attempt = 1; attempt <= 3; ++attempt) {
        std::FILE* f = std::fopen(part.c_str(), "wb");
        if (!f) { err = "no se pudo escribir " + part; return false; }
        CURL* h = curl_easy_init();
        if (!h) { std::fclose(f); err = "no se pudo iniciar libcurl"; return false; }
        curl_easy_setopt(h, CURLOPT_URL, url.c_str());
        curl_easy_setopt(h, CURLOPT_WRITEDATA, f);
        curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);       // Gutenberg a veces redirige
        curl_easy_setopt(h, CURLOPT_FAILONERROR, 1L);          // HTTP >= 400 cuenta como error
        curl_easy_setopt(h, CURLOPT_USERAGENT, "bolsa-palabras-mpi/2.0 (proyecto academico)");
        curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(h, CURLOPT_TIMEOUT, 300L);
        curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);             // seguro con hilos internos de curl/MPI
        const CURLcode rc = curl_easy_perform(h);
        curl_easy_cleanup(h);
        const bool closed = (std::fclose(f) == 0);
        if (rc == CURLE_OK && closed) {
            fs::rename(part, path, ec);
            if (ec) err = ec.message();
            return !ec;
        }
        fs::remove(part, ec);
        err = curl_easy_strerror(rc);
        if (rc == CURLE_HTTP_RETURNED_ERROR) break;            // 404, 403...: reintentar no sirve
        std::this_thread::sleep_for(std::chrono::milliseconds(500 * attempt));
    }
    return false;
}

// ============================================================================
// 5. Rutas de los libros y limpieza
// ============================================================================

/// Dónde se lee el libro i: el archivo descargado (modo urls) o el propio archivo local (modo local).
inline std::string book_path(const Options& o, const std::vector<std::string>& sources,
                             const std::string& download_dir, int i) {
    if (!o.urls) return sources[static_cast<std::size_t>(i)];
    char name[32];
    std::snprintf(name, sizeof(name), "book_%06d.txt", i);
    return (fs::path(download_dir) / name).string();
}

/// Borra la carpeta de descargas de una ejecución (y la carpeta tmp_libros si queda vacía).
inline void cleanup_dir(const std::string& dir) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::remove(fs::path(dir).parent_path(), ec);
}

// ============================================================================
// 6. Chunks y reparto entre procesos
// ============================================================================

/// Una tarea: contar las palabras que EMPIEZAN en [start, end) del libro `book`.
struct ChunkTask {
    int           book;
    std::uint64_t start, end;
    std::uint64_t size() const { return end - start; }
};

/**
 * Corta cada libro en chunks de tamaño parejo. Tamaño objetivo:
 *      ceil( bytes_totales / (BOW_CHUNKS_PER_PROC * q) ),  nunca menor a BOW_MIN_CHUNK ni mayor a 32 MB.
 * Un libro de n bytes se divide en ceil(n/objetivo) trozos iguales (±1 byte). Libros vacíos no generan tareas.
 */
inline std::vector<ChunkTask> plan_chunks(const std::vector<std::uint64_t>& sizes, int q) {
    std::uint64_t total = 0;
    for (auto s : sizes) total += s;
    const std::uint64_t slots  = static_cast<std::uint64_t>(BOW_CHUNKS_PER_PROC) * static_cast<std::uint64_t>(q);
    std::uint64_t       target = std::max<std::uint64_t>((total + slots - 1) / slots, BOW_MIN_CHUNK);
    target = std::min<std::uint64_t>(target, 32ull << 20);

    std::vector<ChunkTask> tasks;
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        const std::uint64_t n = sizes[i];
        if (n == 0) continue;
        const std::uint64_t pieces = (n + target - 1) / target;
        const std::uint64_t len    = (n + pieces - 1) / pieces;
        for (std::uint64_t s = 0; s < n; s += len)
            tasks.push_back({static_cast<int>(i), s, std::min(n, s + len)});
    }
    return tasks;
}

/**
 * Reparte los chunks entre los q procesos (método LPT): de la tarea más grande a la más chica,
 * cada una va al proceso con menos bytes acumulados. Es DETERMINISTA: todos los procesos calculan la
 * misma tabla sin comunicarse. Devuelve owner[t] = proceso que ejecuta la tarea t.
 */
inline std::vector<int> assign_lpt(const std::vector<ChunkTask>& tasks, int q) {
    std::vector<std::size_t> order(tasks.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) { return tasks[a].size() > tasks[b].size(); });

    using Load = std::pair<std::uint64_t, int>;                // (bytes acumulados, proceso)
    std::priority_queue<Load, std::vector<Load>, std::greater<Load>> heap;
    for (int r = 0; r < q; ++r) heap.push({0, r});

    std::vector<int> owner(tasks.size(), 0);
    for (std::size_t t : order) {
        Load l = heap.top();
        heap.pop();
        owner[t] = l.second;
        heap.push({l.first + tasks[t].size(), l.second});
    }
    return owner;
}

}  // namespace bow
#endif  // BOW_CORPUS_HPP
