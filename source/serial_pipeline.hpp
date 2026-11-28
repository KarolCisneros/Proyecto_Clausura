/**
 * @file serial_pipeline.hpp
 * @brief Pipeline SERIAL completo (línea base del speed-up).
 *
 * Etapas (todas se miden): descarga (si hay URLs) -> tamaños -> conteo ->
 * matriz -> escritura del CSV. Usa exactamente el mismo tokenizador por rangos
 * (count_file_range con el libro entero como UN solo chunk [0, n)), el mismo
 * constructor de matriz y el mismo escritor de CSV que la versión MPI.
 */
#ifndef BOW_SERIAL_PIPELINE_HPP
#define BOW_SERIAL_PIPELINE_HPP

#include "corpus.hpp"
#include "matrix_io.hpp"
#include "tokenizer.hpp"

namespace bow {

struct SerialResult {
    Matrix matrix;
    double t_download = 0, t_count = 0, t_matrix = 0, t_csv = 0, t_total = 0;
};

/**
 * @param work_dir  carpeta para las descargas de ESTA ejecución (distinta de la paralela)
 * @param csv_path  dónde escribir el CSV
 * Se asume que CurlRuntime ya fue creado por el llamador si hay URLs.
 */
inline bool run_serial_pipeline(const Job& job, const std::string& work_dir, const std::string& csv_path,
                                SerialResult& r, std::string& err) {
    const double t0 = now_sec();
    const int    k  = static_cast<int>(job.sources.size());
    const bool   remote = any_remote(job);

    // 1) Descarga secuencial de los libros que son URL.
    double a = now_sec();
    std::vector<std::string> paths(static_cast<std::size_t>(k));
    for (int i = 0; i < k; ++i) {
        paths[static_cast<std::size_t>(i)] = book_path(job, work_dir, i);
        if (!is_http(job.sources[static_cast<std::size_t>(i)])) continue;
        std::error_code ec;
        if (job.opt.reuse && fs::exists(paths[static_cast<std::size_t>(i)], ec) &&
            fs::file_size(paths[static_cast<std::size_t>(i)], ec) > 0)
            continue;
        std::string e;
        if (!download_to_file(job.sources[static_cast<std::size_t>(i)], paths[static_cast<std::size_t>(i)], e)) {
            err = "libro " + std::to_string(i) + " (" + job.sources[static_cast<std::size_t>(i)] + "): " + e;
            return false;
        }
    }
    r.t_download = now_sec() - a;

    // 2) Conteo: cada libro completo = un chunk [0, n).
    TokenOptions        topt{job.opt.remove_stopwords, job.opt.letters_only};
    std::vector<Counts> books(static_cast<std::size_t>(k));
    std::string         buf;
    a = now_sec();
    for (int i = 0; i < k; ++i) {
        std::error_code ec;
        const std::uint64_t n = fs::file_size(paths[static_cast<std::size_t>(i)], ec);
        if (ec) { err = "no se pudo leer " + paths[static_cast<std::size_t>(i)] + ": " + ec.message(); return false; }
        std::string e;
        if (!count_file_range(paths[static_cast<std::size_t>(i)], n, 0, n, topt, books[static_cast<std::size_t>(i)], buf, e)) {
            err = e;
            return false;
        }
    }
    r.t_count = now_sec() - a;

    // 3) Matriz y 4) CSV.
    a = now_sec();
    r.matrix  = build_matrix(books);
    r.t_matrix = now_sec() - a;
    a = now_sec();
    if (!write_csv(r.matrix, csv_path, err)) return false;
    r.t_csv   = now_sec() - a;
    r.t_total = now_sec() - t0;

    if (remote && !job.opt.reuse) cleanup_dir(work_dir);   // limpieza fuera de la medición
    return true;
}

}  // namespace bow
#endif  // BOW_SERIAL_PIPELINE_HPP
