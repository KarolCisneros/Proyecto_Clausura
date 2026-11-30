/**
 * @file bow_serial.cpp
 * @brief Versión SERIAL (un solo proceso, sin MPI): es la línea base del speed-up.
 *
 * Uso:  ./bow_serial <fuente> <incluir_numeros> <incluir_stopwords>
 *       fuente = urls | local        incluir_numeros = si | no        incluir_stopwords = si | no
 *
 * Qué hace, en orden:
 *   1. arma la lista de libros (data/urls.txt o los .txt de data/libros/);
 *   2. si son URLs, las descarga una por una;
 *   3. cuenta las palabras de cada libro completo (el mismo conteo por rangos de tokenizer.hpp,
 *      con el libro entero como un solo chunk);
 *   4. arma la matriz libros x vocabulario y la escribe en output/bag_of_words_serial.csv.
 * Imprime una sola línea con el tiempo total. Con bow_mpi comparte tokenizador, matriz y CSV, por eso su
 * resultado es idéntico al paralelo y el speed-up es justo:   speed-up = tiempo serial / tiempo paralelo.
 */
#include <cstdio>

#include "corpus.hpp"
#include "matrix_io.hpp"
#include "tokenizer.hpp"

namespace {

/// Procesa todos los libros y escribe el CSV; deja en `seconds` lo que tardó (sin contar la limpieza final).
/// Devuelve false (y un mensaje en `err`) si algo falla.
bool run_serial(const bow::Options& opt, const std::vector<std::string>& sources, double& seconds,
                std::string& err) {
    const double t0 = bow::now_sec();
    const std::string download_dir = std::string(bow::kTmpDir) + "/serial";
    const bow::TokenOptions topt = bow::token_options(opt);
    std::vector<bow::Counts> books(sources.size());
    std::string buf;

    for (std::size_t i = 0; i < sources.size(); ++i) {
        const std::string path = bow::book_path(opt, sources, download_dir, static_cast<int>(i));
        if (opt.urls && !bow::download_to_file(sources[i], path, err)) {          // 2) descargar
            err = sources[i] + ": " + err;
            return false;
        }
        std::error_code ec;
        const std::uint64_t n = bow::fs::file_size(path, ec);
        if (ec) { err = "no se pudo leer " + path; return false; }
        if (!bow::count_file_range(path, n, 0, n, topt, books[i], buf, err)) return false;   // 3) contar
    }
    const bow::Matrix matrix = bow::build_matrix(books);                         // 4) matriz
    if (!bow::write_csv(matrix, bow::kOutSerial, err)) return false;             //    y CSV
    seconds = bow::now_sec() - t0;
    if (opt.urls) bow::cleanup_dir(download_dir);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    bow::Options opt;
    if (!bow::parse_args(argc, argv, opt)) { bow::print_usage("bow_serial"); return 2; }

    std::vector<std::string> sources;
    std::string err;
    if (!bow::load_sources(opt, sources, err)) { std::fprintf(stderr, "Error: %s\n", err.c_str()); return 2; }

    bow::CurlRuntime curl;
    double seconds = 0;
    if (!run_serial(opt, sources, seconds, err)) { std::fprintf(stderr, "Error: %s\n", err.c_str()); return 3; }
    std::printf("Tiempo serial   : %.4f s\n", seconds);
    return 0;
}
