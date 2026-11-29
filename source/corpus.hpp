/**
 * @file corpus.hpp
 * @brief Entrada del corpus: argumentos, lista de URLs o carpeta local, descarga,
 *        tamaños y PLAN DE CHUNKS (partición del trabajo entre procesos).
 *
 * Contiene todo lo que ocurre ANTES de contar palabras:
 *   1. parse_args:      interpreta la línea de comandos.
 *   2. resolve_inputs:  decide de dónde salen los libros (ver abajo).
 *   3. download_to_file: descarga una URL a un archivo local (libcurl).
 *   4. plan_chunks:     corta cada libro en chunks de tamaño parejo.
 *   5. assign_lpt:      reparte los chunks entre q procesos (balanceo determinista).
 *
 * DE DÓNDE SALEN LOS LIBROS (orden de prioridad)
 *   a) --carpeta <dir>            -> todos los *.txt de esa carpeta (orden alfabético).
 *   b) <lista.txt> (argumento)    -> una entrada por línea: URL http(s) o ruta local.
 *   c) sin lista ni carpeta       -> data/urls.txt si existe y tiene entradas;
 *      si no, se buscan los *.txt de la carpeta local por defecto data/libros/.
 *   Si la lista dada está vacía, también se cae a la carpeta por defecto.
 */
#ifndef BOW_CORPUS_HPP
#define BOW_CORPUS_HPP

#include <curl/curl.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <queue>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace bow {

namespace fs = std::filesystem;

constexpr const char* kDefaultList   = "data/urls.txt";   ///< lista de URLs por defecto
constexpr const char* kDefaultFolder = "data/libros";     ///< carpeta local por defecto

/// Reloj monótono en segundos (std::chrono::steady_clock).
inline double now_sec() {
    using clk = std::chrono::steady_clock;
    return std::chrono::duration<double>(clk::now().time_since_epoch()).count();
}

// ============================================================================
// 1. Opciones y argumentos
// ============================================================================

struct Options {
    int         k                = 0;        ///< número de libros a usar
    bool        all_books        = false;    ///< "todos": usar todos los disponibles
    std::string list_path;                   ///< lista de URLs/rutas (vacío = no dada)
    std::string folder;                      ///< carpeta con .txt (vacío = no dada)
    std::string out_path         = "output/bag_of_words.csv";
    std::string tmp_dir          = "tmp_libros";   ///< dónde se guardan las descargas
    bool        reuse            = false;    ///< reutilizar descargas existentes
    bool        remove_stopwords = false;
    bool        letters_only     = false;
    std::uint64_t min_chunk      = 64 * 1024;   ///< tamaño mínimo de chunk (bytes)
    int         chunks_per_proc  = 4;        ///< ~chunks por proceso (balanceo)
};

/// Entrada ya resuelta: qué libros procesar y de dónde salieron.
struct Job {
    Options                  opt;
    std::vector<std::string> sources;   ///< i-ésimo libro: URL http(s) o ruta local ABSOLUTA
    std::string              origin;    ///< descripción legible de la fuente (para el reporte)
};

inline bool is_http(const std::string& s) {
    return s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0;
}

inline void print_usage(const char* prog) {
    std::fprintf(stderr,
        "Uso: %s <num_libros|todos> [lista.txt] [opciones]\n"
        "  num_libros|todos  k: cuántos libros usar (los primeros k), o 'todos'\n"
        "  lista.txt         una URL (http/https) o ruta local por línea; '#' = comentario.\n"
        "                    Si se omite: data/urls.txt; si no existe/está vacío: *.txt de data/libros/\n"
        "Opciones:\n"
        "  --carpeta DIR        usar todos los *.txt de DIR (ignora la lista)\n"
        "  -o, --salida RUTA    CSV de salida (defecto: output/bag_of_words.csv;\n"
        "                       en bow_serial: output/bag_of_words_serial.csv)\n"
        "  --tmp DIR            carpeta de descargas temporales (defecto: tmp_libros)\n"
        "  --reusar-descargas   no volver a descargar archivos ya presentes en --tmp\n"
        "  --sin-stopwords      elimina palabras vacías del inglés y del español (the, of, de, la, ...)\n"
        "  --solo-letras        palabras sólo con letras, sin dígitos (defecto: letras y dígitos)\n"
        "  --chunk-kb N         tamaño MÍNIMO de chunk en KB (defecto: 64)\n"
        "  --chunks-por-proc N  chunks objetivo por proceso, granularidad del balanceo (defecto: 4)\n",
        prog);
}

/// Lee argv. Devuelve false (y llena `err`) si hay algún problema.
inline bool parse_args(int argc, char** argv, Options& o, std::string& err) {
    std::vector<std::string> pos;
    auto need = [&](int i, const std::string& flag) -> bool {
        if (i + 1 >= argc) { err = "falta el valor de " + flag; return false; }
        return true;
    };
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-o" || a == "--salida")      { if (!need(i, a)) return false; o.out_path = argv[++i]; }
        else if (a == "--carpeta")             { if (!need(i, a)) return false; o.folder = argv[++i]; }
        else if (a == "--tmp")                 { if (!need(i, a)) return false; o.tmp_dir = argv[++i]; }
        else if (a == "--chunk-kb") {
            if (!need(i, a)) return false;
            char* end = nullptr;
            long v = std::strtol(argv[++i], &end, 10);
            if (*end != '\0' || v < 1 || v > (1L << 20)) { err = "--chunk-kb debe ser un entero entre 1 y 1048576"; return false; }
            o.min_chunk = static_cast<std::uint64_t>(v) * 1024;
        }
        else if (a == "--chunks-por-proc") {
            if (!need(i, a)) return false;
            char* end = nullptr;
            long v = std::strtol(argv[++i], &end, 10);
            if (*end != '\0' || v < 1 || v > 100000) { err = "--chunks-por-proc debe ser un entero entre 1 y 100000"; return false; }
            o.chunks_per_proc = static_cast<int>(v);
        }
        else if (a == "--reusar-descargas")    o.reuse = true;
        else if (a == "--sin-stopwords")       o.remove_stopwords = true;
        else if (a == "--solo-letras")         o.letters_only = true;
        else if (a.size() > 1 && a[0] == '-')  { err = "opción desconocida: " + a; return false; }
        else                                   pos.push_back(a);
    }
    if (pos.empty() || pos.size() > 2) {
        err = "se esperan 1 o 2 argumentos posicionales: <num_libros|todos> [lista.txt]";
        return false;
    }
    if (pos[0] == "todos" || pos[0] == "all") {
        o.all_books = true;
    } else {
        char* end = nullptr;
        errno = 0;
        long v = std::strtol(pos[0].c_str(), &end, 10);
        if (errno != 0 || *end != '\0' || v <= 0 || v > 100000000L) {
            err = "num_libros debe ser un entero positivo o 'todos' (recibido: '" + pos[0] + "')";
            return false;
        }
        o.k = static_cast<int>(v);
    }
    if (pos.size() == 2) o.list_path = pos[1];
    // Rutas absolutas: todos los procesos MPI deben referirse a los mismos archivos.
    o.out_path = fs::absolute(o.out_path).string();
    o.tmp_dir  = fs::absolute(o.tmp_dir).string();
    return true;
}

// ============================================================================
// 2. Resolución de la entrada (URLs / rutas / carpeta local)
// ============================================================================

inline std::string trim(const std::string& s) {
    const char* ws = " \t\r\n\f\v";
    std::size_t b = s.find_first_not_of(ws);
    if (b == std::string::npos) return "";
    return s.substr(b, s.find_last_not_of(ws) - b + 1);
}

/// Lee una lista (una entrada por línea; ignora vacías, líneas '#...' y comentarios finales ' # ...'). Rutas locales relativas
/// se buscan primero respecto al directorio actual y luego respecto a la carpeta de la lista.
inline bool read_list(const std::string& path, std::vector<std::string>& out, std::string& err) {
    std::ifstream in(path);
    if (!in) { err = "no se pudo abrir la lista: " + path; return false; }
    const fs::path list_dir = fs::absolute(path).parent_path();
    std::string line;
    while (std::getline(in, line)) {
        // Comentario al final de la línea: un '#' precedido de espacio/tab ("url   # nota").
        for (std::size_t c = 1; c < line.size(); ++c)
            if (line[c] == '#' && (line[c - 1] == ' ' || line[c - 1] == '\t')) { line.resize(c); break; }
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        if (is_http(line)) { out.push_back(line); continue; }
        if (line.rfind("file://", 0) == 0) line = line.substr(7);
        std::error_code ec;
        fs::path p(line), chosen;
        if (fs::exists(p, ec))                       chosen = fs::absolute(p);
        else if (fs::exists(list_dir / p, ec))       chosen = fs::absolute(list_dir / p);
        else { err = "la lista '" + path + "' menciona un archivo que no existe: " + line; return false; }
        out.push_back(chosen.string());
    }
    return true;
}

/// Todos los *.txt (no recursivo) de una carpeta, en orden alfabético.
inline bool scan_folder(const std::string& dir, std::vector<std::string>& out, std::string& err) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) { err = "la carpeta no existe: " + dir; return false; }
    std::vector<std::string> files;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file(ec)) continue;
        std::string ext = e.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
        if (ext == ".txt") files.push_back(fs::absolute(e.path()).string());
    }
    std::sort(files.begin(), files.end());
    out.insert(out.end(), files.begin(), files.end());
    return true;
}

/// Decide la fuente de libros (ver el comentario del archivo) y recorta a k.
inline bool resolve_inputs(Job& job, std::string& err) {
    const Options& o = job.opt;
    std::vector<std::string> src;
    std::string origin;

    if (!o.folder.empty()) {                                   // (a) carpeta explícita
        if (!scan_folder(o.folder, src, err)) return false;
        origin = "carpeta local: " + fs::absolute(o.folder).string();
    } else if (!o.list_path.empty()) {                         // (b) lista explícita
        if (!read_list(o.list_path, src, err)) return false;
        origin = "lista: " + fs::absolute(o.list_path).string();
        if (src.empty()) origin.clear();                       // lista vacía -> carpeta por defecto
    } else {                                                   // (c) lista por defecto
        std::error_code ec;
        if (fs::exists(kDefaultList, ec)) {
            std::string e2;
            if (read_list(kDefaultList, src, e2) && !src.empty()) origin = std::string("lista: ") + fs::absolute(kDefaultList).string();
            else src.clear();
        }
    }
    if (src.empty()) {                                         // sin URLs: carpeta local por defecto
        std::string dir = o.folder.empty() ? kDefaultFolder : o.folder;
        if (!scan_folder(dir, src, err)) {
            err = "no hay lista de URLs utilizable y " + err;
            return false;
        }
        origin = "carpeta local (sin lista de URLs): " + fs::absolute(dir).string();
    }
    if (src.empty()) { err = "no se encontró ningún libro (.txt) ni URLs"; return false; }

    if (o.all_books) job.opt.k = static_cast<int>(src.size());
    if (static_cast<int>(src.size()) < job.opt.k) {
        err = "se pidieron " + std::to_string(job.opt.k) + " libros pero sólo hay " +
              std::to_string(src.size()) + " disponibles en la fuente (" + origin + ")";
        return false;
    }
    src.resize(static_cast<std::size_t>(job.opt.k));
    job.sources = std::move(src);
    job.origin  = origin;
    return true;
}

/// Serializa el Job a texto (para MPI_Bcast): los procesos != 0 no leen archivos de configuración.
inline std::string serialize_job(const Job& j) {
    std::ostringstream o;
    o << (j.opt.remove_stopwords ? 1 : 0) << ' ' << (j.opt.letters_only ? 1 : 0) << ' '
      << (j.opt.reuse ? 1 : 0) << ' ' << j.opt.min_chunk << ' ' << j.opt.chunks_per_proc << ' '
      << j.sources.size() << '\n'
      << j.opt.out_path << '\n' << j.opt.tmp_dir << '\n' << j.origin << '\n';
    for (const auto& s : j.sources) o << s << '\n';
    return o.str();
}

inline bool deserialize_job(const std::string& blob, Job& j) {
    std::istringstream in(blob);
    int sw = 0, lo = 0, re = 0;
    std::size_t n = 0;
    if (!(in >> sw >> lo >> re >> j.opt.min_chunk >> j.opt.chunks_per_proc >> n)) return false;
    j.opt.remove_stopwords = sw != 0;
    j.opt.letters_only     = lo != 0;
    j.opt.reuse            = re != 0;
    std::string rest;
    std::getline(in, rest);
    std::getline(in, j.opt.out_path);
    std::getline(in, j.opt.tmp_dir);
    std::getline(in, j.origin);
    j.sources.clear();
    for (std::size_t i = 0; i < n; ++i) {
        std::string s;
        if (!std::getline(in, s)) return false;
        j.sources.push_back(s);
    }
    j.opt.k = static_cast<int>(n);
    return true;
}

// ============================================================================
// 3. Descarga (libcurl)
// ============================================================================

/// RAII: curl_global_init/cleanup una vez por proceso.
struct CurlRuntime {
    CurlRuntime()  { curl_global_init(CURL_GLOBAL_DEFAULT); }
    ~CurlRuntime() { curl_global_cleanup(); }
    CurlRuntime(const CurlRuntime&)            = delete;
    CurlRuntime& operator=(const CurlRuntime&) = delete;
};

/**
 * Descarga `url` al archivo `path` (en streaming a disco: no carga el libro en
 * memoria). Escribe a "<path>.part" y renombra al terminar, así nunca queda un
 * archivo a medias con el nombre final. Reintenta 3 veces (espera creciente) ante
 * errores de red, HTTP 5xx o 429; falla de inmediato ante otros 4xx (p. ej. 404).
 */
inline bool download_to_file(const std::string& url, const std::string& path, std::string& err) {
    constexpr int kMaxAttempts = 3;
    const std::string part = path + ".part";
    std::error_code   ec;
    fs::create_directories(fs::path(path).parent_path(), ec);

    for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
        std::FILE* f = std::fopen(part.c_str(), "wb");
        if (!f) { err = "no se pudo escribir " + part; return false; }
        CURL* h = curl_easy_init();
        if (!h) { std::fclose(f); err = "curl_easy_init falló"; return false; }
        curl_easy_setopt(h, CURLOPT_URL, url.c_str());
        curl_easy_setopt(h, CURLOPT_WRITEDATA, f);                 // escritura directa con fwrite
        curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);           // gutenberg.org redirige a veces
        curl_easy_setopt(h, CURLOPT_MAXREDIRS, 10L);
        curl_easy_setopt(h, CURLOPT_FAILONERROR, 1L);              // HTTP >= 400 => error
        curl_easy_setopt(h, CURLOPT_USERAGENT, "bolsa-palabras-mpi/2.0 (proyecto academico)");
        curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, "");          // gzip/deflate si el servidor lo ofrece
        curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(h, CURLOPT_TIMEOUT, 300L);
        curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);                 // seguro con hilos internos de curl/MPI
        CURLcode rc   = curl_easy_perform(h);
        long     code = 0;
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
        curl_easy_cleanup(h);
        const bool closed = (std::fclose(f) == 0);

        if (rc == CURLE_OK && closed) {
            fs::rename(part, path, ec);
            if (ec) { err = "no se pudo renombrar " + part + ": " + ec.message(); return false; }
            return true;
        }
        fs::remove(part, ec);
        err = (rc == CURLE_HTTP_RETURNED_ERROR) ? "HTTP " + std::to_string(code)
                                                : std::string(curl_easy_strerror(rc));
        const bool retryable = (rc != CURLE_HTTP_RETURNED_ERROR) || code >= 500 || code == 429;
        if (!retryable || attempt == kMaxAttempts) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(500 * attempt));
    }
    return false;
}

/// Ruta local donde se guarda el libro i descargado: <dir>/book_000042.txt
inline std::string downloaded_path(const std::string& dir, int i) {
    char name[32];
    std::snprintf(name, sizeof(name), "book_%06d.txt", i);
    return (fs::path(dir) / name).string();
}

/// Ruta local con la que se lee el libro i (descargada si es URL; la propia si es archivo local).
inline std::string book_path(const Job& job, const std::string& dir, int i) {
    const std::string& s = job.sources[static_cast<std::size_t>(i)];
    return is_http(s) ? downloaded_path(dir, i) : s;
}

inline bool any_remote(const Job& job) {
    return std::any_of(job.sources.begin(), job.sources.end(), [](const std::string& s) { return is_http(s); });
}

/// Borra una carpeta temporal (silencioso) y luego su padre si quedó vacío.
inline void cleanup_dir(const std::string& dir) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::remove(fs::path(dir).parent_path(), ec);   // sólo borra si está vacío
}

// ============================================================================
// 4-5. Plan de chunks y reparto entre procesos
// ============================================================================

/// Una tarea: contar las palabras que EMPIEZAN en [start, end) del libro `book`.
struct ChunkTask {
    int           book;
    std::uint64_t start, end;
    std::uint64_t size() const { return end - start; }
};

struct ChunkPlan {
    std::vector<ChunkTask> tasks;
    std::uint64_t          target = 0;   ///< tamaño objetivo de chunk usado
    std::uint64_t          total  = 0;   ///< bytes totales del corpus
};

/**
 * Corta cada libro en chunks. Tamaño objetivo:
 *      chunk = clamp( ceil(Total / (P * q)),  mínimo, 32 MB )      P = chunks_per_proc (4)
 * es decir, ~P chunks por proceso (suficiente granularidad para balancear), pero
 * sin chunks menores al mínimo (no fragmentar libros chicos) ni mayores a 32 MB
 * (acota memoria). Dentro de cada libro el corte es PAREJO (no queda una "cola"
 * diminuta): n bytes -> ceil(n/chunk) trozos de igual tamaño (±1 byte).
 * Libros vacíos no generan tareas (su fila queda en ceros).
 */
inline ChunkPlan plan_chunks(const std::vector<std::uint64_t>& sizes, int q, std::uint64_t min_chunk,
                             int per_proc) {
    constexpr std::uint64_t kCap = 32ull << 20;
    ChunkPlan p;
    for (auto s : sizes) p.total += s;
    const std::uint64_t slots = static_cast<std::uint64_t>(per_proc) * static_cast<std::uint64_t>(q);
    std::uint64_t       want  = (p.total + slots - 1) / slots;
    p.target = std::max<std::uint64_t>(std::max(min_chunk, want), 1);
    if (p.target > kCap && min_chunk <= kCap) p.target = kCap;

    for (std::size_t i = 0; i < sizes.size(); ++i) {
        const std::uint64_t n = sizes[i];
        if (n == 0) continue;
        const std::uint64_t nchunks = (n + p.target - 1) / p.target;
        const std::uint64_t len     = (n + nchunks - 1) / nchunks;
        for (std::uint64_t s = 0; s < n; s += len)
            p.tasks.push_back({static_cast<int>(i), s, std::min(n, s + len)});
    }
    return p;
}

/**
 * Reparto LPT ("longest processing time first"): se recorren las tareas de la
 * más grande a la más chica y cada una se asigna al proceso con menos bytes
 * acumulados. Es DETERMINISTA (empates: menor índice/rango), por lo que TODOS los
 * procesos calculan la misma tabla localmente: no hace falta un maestro ni
 * mensajes para repartir el trabajo. Garantiza una carga máxima <= 4/3 del óptimo.
 * Devuelve owner[t] = proceso que ejecuta la tarea t.
 */
inline std::vector<int> assign_lpt(const std::vector<ChunkTask>& tasks, int q) {
    std::vector<std::size_t> order(tasks.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) { return tasks[a].size() > tasks[b].size(); });

    using Load = std::pair<std::uint64_t, int>;                 // (bytes acumulados, rango)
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
