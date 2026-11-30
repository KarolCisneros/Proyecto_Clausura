/**
 * @file bow_mpi.cpp
 * @brief Versión PARALELA (MPI) de la Bolsa de Palabras.
 *
 * Uso:  mpirun -np <procesos> ./bow_mpi <fuente> <incluir_numeros> <incluir_stopwords>
 *       (lo más cómodo es  ./run.sh <procesos> <fuente> <incluir_numeros> <incluir_stopwords>,
 *        que además corre el serial e imprime el speed-up)
 *
 * IDEA: cada libro se corta en "chunks" (trozos de bytes parejos) y los chunks se reparten entre los
 * procesos, así todos trabajan aunque haya pocos libros o de tamaños muy distintos.
 *
 * Pasos (cada uno es una función o un bloque marcado en run()):
 *   1. todos los procesos leen los argumentos y arman la misma lista de libros;
 *   2. si son URLs: el proceso (i mod q) descarga el libro i;
 *   3. el proceso 0 mide los archivos y avisa los tamaños; todos calculan los mismos chunks y el mismo reparto;
 *   4. cada proceso cuenta las palabras de SUS chunks (tokenizer.hpp);
 *   5. los procesos mandan sus conteos al proceso 0 (MPI_Gather + MPI_Gatherv);
 *   6. el proceso 0 junta los conteos, arma la matriz y escribe output/bag_of_words.csv.
 * Imprime (sólo el proceso 0) el tiempo paralelo y si algún libro se repartió entre varios procesos.
 *
 * Contra bloqueos (deadlocks): antes de cada paso colectivo TODOS los procesos acuerdan con all_ok()
 * si hubo un error; si lo hubo, todos salen juntos y ninguno queda esperando a otro.
 */
#include <mpi.h>

#include <climits>
#include <cstdio>

#include "corpus.hpp"
#include "matrix_io.hpp"
#include "tokenizer.hpp"

namespace {

using u64 = std::uint64_t;

/// Acuerdo global: devuelve true sólo si TODOS los procesos dijeron `ok`. (Es una llamada colectiva.)
bool all_ok(bool ok) {
    int mine = ok ? 1 : 0, all = 0;
    MPI_Allreduce(&mine, &all, 1, MPI_INT, MPI_MIN, MPI_COMM_WORLD);
    return all == 1;
}

/// Paso 2: el proceso `rank` descarga los libros i con i % size == rank (reparto cíclico).
bool download_my_books(const std::vector<std::string>& sources, const std::vector<std::string>& paths,
                       int rank, int size) {
    for (std::size_t i = static_cast<std::size_t>(rank); i < sources.size(); i += static_cast<std::size_t>(size)) {
        std::string err;
        if (!bow::download_to_file(sources[i], paths[i], err)) {
            std::fprintf(stderr, "[proceso %d] %s: %s\n", rank, sources[i].c_str(), err.c_str());
            return false;
        }
    }
    return true;
}

/// Paso 3 (sólo proceso 0): tamaño en bytes de cada libro. false si algún archivo no se puede leer.
bool measure_books(const std::vector<std::string>& paths, std::vector<u64>& sizes) {
    for (std::size_t i = 0; i < paths.size(); ++i) {
        std::error_code ec;
        sizes[i] = bow::fs::file_size(paths[i], ec);
        if (ec) { std::fprintf(stderr, "Error: no se pudo leer %s\n", paths[i].c_str()); return false; }
    }
    return true;
}

/// Paso 3: comprueba que este proceso ve los mismos archivos (mismos tamaños) que el proceso 0.
bool sees_same_files(const std::vector<std::string>& paths, const std::vector<u64>& sizes) {
    for (std::size_t i = 0; i < paths.size(); ++i) {
        std::error_code ec;
        if (bow::fs::file_size(paths[i], ec) != sizes[i] || ec) return false;
    }
    return true;
}

/// Paso 4: cuenta las palabras de los chunks que le tocan a este proceso; `local[libro]` acumula los conteos.
bool count_my_chunks(const std::vector<bow::ChunkTask>& tasks, const std::vector<int>& owner, int rank,
                     const std::vector<std::string>& paths, const std::vector<u64>& sizes,
                     const bow::TokenOptions& topt, std::vector<bow::Counts>& local) {
    std::string buf, err;
    for (std::size_t t = 0; t < tasks.size(); ++t) {
        if (owner[t] != rank) continue;
        const std::size_t book = static_cast<std::size_t>(tasks[t].book);
        if (!bow::count_file_range(paths[book], sizes[book], tasks[t].start, tasks[t].end, topt, local[book], buf, err)) {
            std::fprintf(stderr, "[proceso %d] %s\n", rank, err.c_str());
            return false;
        }
    }
    return true;
}

/// Cuántos libros tienen chunks en más de un proceso (es decir, "se compartieron" entre procesos).
int count_shared_books(const std::vector<bow::ChunkTask>& tasks, const std::vector<int>& owner, int k) {
    std::vector<int> first_owner(static_cast<std::size_t>(k), -1);
    std::vector<char> shared(static_cast<std::size_t>(k), 0);
    for (std::size_t t = 0; t < tasks.size(); ++t) {
        int& f = first_owner[static_cast<std::size_t>(tasks[t].book)];
        if (f < 0) f = owner[t];
        else if (f != owner[t]) shared[static_cast<std::size_t>(tasks[t].book)] = 1;
    }
    return static_cast<int>(std::count(shared.begin(), shared.end(), 1));
}

/// Todo el programa. Devuelve el código de salida (el mismo en todos los procesos).
int run(int argc, char** argv, int rank, int size) {
    // ---- 1. Argumentos y lista de libros (todos los procesos, con el mismo resultado) ----
    bow::Options opt;
    if (!bow::parse_args(argc, argv, opt)) {            // mismos argumentos en todos: nadie llegó a un colectivo
        if (rank == 0) bow::print_usage("mpirun -np <procesos> bow_mpi");
        return 2;
    }
    std::vector<std::string> sources;
    std::string err;
    const bool listed = bow::load_sources(opt, sources, err);
    if (!all_ok(listed)) {
        if (rank == 0) std::fprintf(stderr, "Error: %s\n", listed ? "algún proceso no pudo leer la lista de libros" : err.c_str());
        return 2;
    }
    const int k = static_cast<int>(sources.size());
    const std::string download_dir = std::string(bow::kTmpDir) + "/par";
    std::vector<std::string> paths(sources.size());
    for (int i = 0; i < k; ++i) paths[static_cast<std::size_t>(i)] = bow::book_path(opt, sources, download_dir, i);
    const bow::TokenOptions topt = bow::token_options(opt);
    bow::CurlRuntime curl;

    MPI_Barrier(MPI_COMM_WORLD);                        // todos arrancan juntos: empieza el cronómetro
    const double t_start = MPI_Wtime();

    // ---- 2. Descarga (sólo fuente "urls") ----
    if (opt.urls && !all_ok(download_my_books(sources, paths, rank, size))) {
        if (rank == 0) std::fprintf(stderr, "Error: falló la descarga de algún libro\n");
        return 3;
    }

    // ---- 3. Tamaños, chunks y reparto: el proceso 0 mide y avisa; todos calculan lo mismo ----
    std::vector<u64> sizes(sources.size(), 0);
    int sizes_ok = (rank == 0) ? measure_books(paths, sizes) : 1;
    MPI_Bcast(&sizes_ok, 1, MPI_INT, 0, MPI_COMM_WORLD);
    if (!sizes_ok) return 3;
    MPI_Bcast(sizes.data(), k, MPI_UINT64_T, 0, MPI_COMM_WORLD);
    if (!all_ok(sees_same_files(paths, sizes))) {
        if (rank == 0) std::fprintf(stderr, "Error: algún proceso no ve los mismos archivos (¿sistema de archivos no compartido?)\n");
        return 3;
    }
    const std::vector<bow::ChunkTask> tasks = bow::plan_chunks(sizes, size);
    const std::vector<int>            owner = bow::assign_lpt(tasks, size);

    // ---- 4. Conteo de mis chunks ----
    std::vector<bow::Counts> local(sources.size());
    if (!all_ok(count_my_chunks(tasks, owner, rank, paths, sizes, topt, local))) {
        if (rank == 0) std::fprintf(stderr, "Error: falló la lectura de algún libro\n");
        return 3;
    }

    // ---- 5. Envío de conteos al proceso 0 (el proceso 0 conserva los suyos sin empaquetarlos) ----
    const double t_comb0 = MPI_Wtime();
    std::vector<char> sendbuf;
    sendbuf.reserve(1 << 16);                           // así data() nunca es nullptr
    if (rank != 0)
        for (std::size_t b = 0; b < local.size(); ++b)
            if (!local[b].empty()) bow::pack_book(sendbuf, static_cast<std::uint32_t>(b), local[b]);

    long long mine = static_cast<long long>(sendbuf.size()), total = 0;
    MPI_Allreduce(&mine, &total, 1, MPI_LONG_LONG, MPI_SUM, MPI_COMM_WORLD);
    if (total > INT_MAX) {                              // MPI_Gatherv usa contadores int
        if (rank == 0) std::fprintf(stderr, "Error: los conteos parciales pasan de 2 GB\n");
        return 3;
    }
    const int        sendcount = static_cast<int>(mine);
    std::vector<int> counts(rank == 0 ? static_cast<std::size_t>(size) : 0), displs(counts.size());
    MPI_Gather(&sendcount, 1, MPI_INT, counts.data(), 1, MPI_INT, 0, MPI_COMM_WORLD);
    std::vector<char> recv;
    if (rank == 0) {
        int off = 0;
        for (std::size_t r = 0; r < counts.size(); ++r) { displs[r] = off; off += counts[r]; }
        recv.resize(static_cast<std::size_t>(off) + 1);
    }
    MPI_Gatherv(sendbuf.data(), sendcount, MPI_BYTE, recv.data(), counts.data(), displs.data(), MPI_BYTE, 0,
                MPI_COMM_WORLD);

    // ---- 6. El proceso 0 suma los conteos parciales, arma la matriz y escribe el CSV ----
    bool ok = true;
    double t_combine = 0, t_total = 0;
    if (rank == 0) {
        std::vector<bow::Counts> books = std::move(local);              // empieza con los conteos del proceso 0
        ok = bow::unpack_books(recv.data(), static_cast<std::size_t>(total), books, err);   // + los de los demás
        t_combine = MPI_Wtime() - t_comb0;
        if (ok) ok = bow::write_csv(bow::build_matrix(books), bow::kOutParallel, err);
        if (!ok) std::fprintf(stderr, "Error: %s\n", err.c_str());
        t_total = MPI_Wtime() - t_start;
    }
    if (!all_ok(ok)) return 3;

    if (rank == 0) {
        if (opt.urls) bow::cleanup_dir(download_dir);
        std::printf("Tiempo paralelo : %.4f s  (%d procesos)\n", t_total, size);
        const int shared = count_shared_books(tasks, owner, k);
        if (shared == 0) std::printf("Libros compartidos entre procesos: ninguno\n");
        else std::printf("Libros compartidos entre procesos: %d de %d | reunir y sumar conteos parciales: %.4f s\n",
                         shared, k, t_combine);
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    MPI_Init(&argc, &argv);
    int rank = 0, size = 1;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &size);
    int rc = 0;
    try {
        rc = run(argc, argv, rank, size);
    } catch (const std::exception& ex) {            // una excepción en un solo proceso dejaría a los demás esperando
        std::fprintf(stderr, "[proceso %d] excepción: %s\n", rank, ex.what());
        MPI_Abort(MPI_COMM_WORLD, 1);
    }
    MPI_Finalize();
    return rc;
}
