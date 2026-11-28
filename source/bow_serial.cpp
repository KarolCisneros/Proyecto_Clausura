/**
 * @file bow_serial.cpp
 * @brief Versión SERIAL independiente de la Bolsa de Palabras.
 *
 * Uso:  ./bow_serial <num_libros|todos> [lista.txt] [opciones]
 *       (ver --ayuda / print_usage en corpus.hpp; mismas opciones que bow_mpi)
 *
 * Descarga (o lee de carpeta local) los libros, cuenta palabras, arma la matriz
 * y escribe el CSV, midiendo cada etapa. Toda la lógica vive en los .hpp.
 * (bow_mpi ya incluye esta misma versión serial internamente como línea base
 * para imprimir el speed-up automáticamente.)
 */
#include <cstdio>

#include "serial_pipeline.hpp"

int main(int argc, char** argv) {
    bow::Job    job;
    std::string err;
    if (!bow::parse_args(argc, argv, job.opt, err)) {
        std::fprintf(stderr, "Error: %s\n", err.c_str());
        bow::print_usage(argv[0]);
        return 2;
    }
    if (!bow::resolve_inputs(job, err)) {
        std::fprintf(stderr, "Error: %s\n", err.c_str());
        return 2;
    }

    bow::CurlRuntime       curl_runtime;
    bow::SerialResult      r;
    const std::string      work_dir = (bow::fs::path(job.opt.tmp_dir) / "serial").string();
    if (!bow::run_serial_pipeline(job, work_dir, job.opt.out_path, r, err)) {
        std::fprintf(stderr, "Error: %s\n", err.c_str());
        return 3;
    }
    std::printf("==================== BOLSA DE PALABRAS (SERIAL) ====================\n");
    std::printf("Fuente                : %s\n", job.origin.c_str());
    std::printf("Libros (k)            : %d\n", job.opt.k);
    std::printf("Matriz                : %zu filas x %zu columnas (vocabulario)\n", r.matrix.rows, r.matrix.vocab.size());
    std::printf("CSV                   : %s\n", job.opt.out_path.c_str());
    std::printf("TIEMPO SERIAL total   : %.4f s\n", r.t_total);
    std::printf("   descarga %.4f | conteo %.4f | matriz %.4f | CSV %.4f\n", r.t_download, r.t_count,
                r.t_matrix, r.t_csv);
    return 0;
}
