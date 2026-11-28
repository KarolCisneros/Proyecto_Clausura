/**
 * @file bow_mpi.cpp
 * @brief Versión PARALELA (MPI) de la Bolsa de Palabras + línea base serial + speed-up.
 *
 * Uso:  mpirun -np <q> ./bow_mpi <num_libros|todos> [lista.txt] [opciones]
 *       (o bien:  ./run.sh <q> <num_libros|todos> [lista.txt] [opciones])
 *
 * ARQUITECTURA: PARTICIÓN POR CHUNKS + REPARTO DETERMINISTA (sin maestro)
 * ----------------------------------------------------------------------
 *  Fase 0  Rank 0 interpreta argumentos y decide la fuente de los libros (lista de
 *          URLs, rutas, o carpeta local). El resultado se difunde con MPI_Bcast.
 *  Fase 1  DESCARGA (sólo si hay URLs): el libro i lo descarga el rank (i mod q) a una
 *          carpeta temporal compartida. Un MPI_Allreduce actúa de barrera y de
 *          acuerdo de errores.
 *  Fase 2  PLANIFICACIÓN: rank 0 obtiene el tamaño de cada archivo y lo difunde (así
 *          todos usan EXACTAMENTE los mismos números). Cada rank calcula, sin
 *          comunicar, la misma lista de chunks y el mismo reparto LPT.
 *  Fase 3  CONTEO LOCAL: cada rank lee SÓLO sus chunks (pread) y cuenta palabras
 *          con el tokenizador por rangos; acumula por libro en un unordered_map.
 *  Fase 4  Acuerdo global de errores (MPI_Allreduce) antes de cualquier Gather.
 *  Fase 5  MPI_Gather (tamaños) + MPI_Gatherv (bytes): los conteos parciales,
 *          empaquetados, viajan al rank 0.
 *  Fase 6  Rank 0: suma a sus propios conteos los parciales recibidos (SUMANDO los del
 *          mismo libro), construye la matriz y escribe el CSV.
 *  Fase 7  Línea base SERIAL en rank 0 (mientras los demás duermen sin gastar CPU),
 *          comparación byte a byte de ambos CSV y reporte del speed-up.
 *
 * Tiempo paralelo = desde una barrera común hasta que el CSV está escrito
 * (descarga + conteo + comunicación + matriz + CSV). Tiempo serial = lo mismo en
 * un solo proceso.
 *
 * REGLA DE ORO CONTRA DEADLOCKS: toda decisión que cambia el flujo de llamadas
 * colectivas se toma con un valor que TODOS conocen (Bcast/Allreduce). Ningún
 * proceso sale de run() por un error local: primero se acuerda globalmente.
 */
#include <mpi.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cstdio>

#include "serial_pipeline.hpp"

namespace {

using u64 = std::uint64_t;

/**
 * Barrera que NO consume CPU al esperar: MPI_Ibarrier + sondeo con dormidas de
 * 1 ms. (MPI_Barrier hace "busy-wait": mientras el rank 0 corre el baseline
 * serial, los demás girarían al 100 % robándole núcleos y falseando su tiempo.)
 */
void idle_barrier(MPI_Comm comm) {
    MPI_Request req;
    MPI_Ibarrier(comm, &req);
    int done = 0;
    while (!done) {
        MPI_Test(&req, &done, MPI_STATUS_IGNORE);
        if (!done) usleep(1000);
    }
}

/// "ruta/salida.csv" -> "ruta/salida_serial.csv"
std::string serial_csv_path(const std::string& csv) {
    bow::fs::path p(csv);
    return (p.parent_path() / (p.stem().string() + "_serial" + p.extension().string())).string();
}

/// Todo el programa. Devuelve el código de salida (idéntico en todos los procesos).
int run(int argc, char** argv, int rank, int size) {
    const MPI_Comm comm = MPI_COMM_WORLD;

    // ------------------------------------------------------------------
    // Fase 0: argumentos y fuente de libros (rank 0) -> difusión a todos.
    // ------------------------------------------------------------------
    bow::Job    job;
    std::string blob;
    int         status = 0;                       // 0 = ok, 2 = error de uso/entrada
    if (rank == 0) {
        std::string err;
        if (!bow::parse_args(argc, argv, job.opt, err)) {
            std::fprintf(stderr, "Error: %s\n", err.c_str());
            bow::print_usage(argv[0]);
            status = 2;
        } else if (!bow::resolve_inputs(job, err)) {
            std::fprintf(stderr, "Error: %s\n", err.c_str());
            status = 2;
        } else {
            blob = bow::serialize_job(job);
            if (blob.size() >= static_cast<std::size_t>(INT_MAX)) {
                std::fprintf(stderr, "Error: la lista de libros es demasiado grande\n");
                status = 2;
            }
        }
    }
    MPI_Bcast(&status, 1, MPI_INT, 0, comm);
    if (status != 0) return status;               // TODOS salen juntos

    int blen = static_cast<int>(blob.size());
    MPI_Bcast(&blen, 1, MPI_INT, 0, comm);
    if (rank != 0) blob.resize(static_cast<std::size_t>(blen));
    MPI_Bcast(&blob[0], blen, MPI_CHAR, 0, comm);
    if (rank != 0 && !bow::deserialize_job(blob, job)) {
        std::fprintf(stderr, "[proceso %d] error interno al leer la configuración\n", rank);
        MPI_Abort(comm, 1);
    }

    const int                k      = static_cast<int>(job.sources.size());
    const bool               remote = bow::any_remote(job);
    const std::string        par_dir = (bow::fs::path(job.opt.tmp_dir) / "par").string();
    const bow::TokenOptions  topt{job.opt.remove_stopwords, job.opt.letters_only};
    bow::CurlRuntime         curl_runtime;

    // ------------------------------------------------------------------
    // Inicio de la medición PARALELA (barrera común).
    // ------------------------------------------------------------------
    MPI_Barrier(comm);
    const double t_start = MPI_Wtime();

    std::vector<std::string> paths(static_cast<std::size_t>(k));
    for (int i = 0; i < k; ++i) paths[static_cast<std::size_t>(i)] = bow::book_path(job, par_dir, i);

    // ------------------------------------------------------------------
    // Fase 1: descarga cíclica (libro i -> rank i mod q).
    // ------------------------------------------------------------------
    double t_dl = 0.0;
    if (remote) {                                 // `remote` es igual en todos => colectivo seguro
        const double a = MPI_Wtime();
        int local_fail = 0;
        for (int i = rank; i < k; i += size) {
            const std::string& src = job.sources[static_cast<std::size_t>(i)];
            if (!bow::is_http(src)) continue;
            std::error_code ec;
            if (job.opt.reuse && bow::fs::exists(paths[static_cast<std::size_t>(i)], ec) &&
                bow::fs::file_size(paths[static_cast<std::size_t>(i)], ec) > 0)
                continue;
            std::string e;
            if (!bow::download_to_file(src, paths[static_cast<std::size_t>(i)], e)) {
                std::fprintf(stderr, "[proceso %d] libro %d (%s): %s\n", rank, i, src.c_str(), e.c_str());
                local_fail = 1;
                break;
            }
        }
        t_dl = MPI_Wtime() - a;
        int any_fail = 0;
        MPI_Allreduce(&local_fail, &any_fail, 1, MPI_INT, MPI_MAX, comm);   // barrera + acuerdo
        if (any_fail) {
            if (rank == 0) std::fprintf(stderr, "Abortando: falló la descarga de al menos un libro.\n");
            return 3;
        }
    }

    // ------------------------------------------------------------------
    // Fase 2: tamaños (rank 0 -> todos), plan de chunks y reparto LPT (local, idéntico).
    // ------------------------------------------------------------------
    std::vector<u64> sizes(static_cast<std::size_t>(k), 0);
    int sizes_ok = 1;
    if (rank == 0) {
        for (int i = 0; i < k; ++i) {
            std::error_code ec;
            auto n = bow::fs::file_size(paths[static_cast<std::size_t>(i)], ec);
            if (ec) {
                std::fprintf(stderr, "Error: no se pudo leer '%s': %s\n", paths[static_cast<std::size_t>(i)].c_str(),
                             ec.message().c_str());
                sizes_ok = 0;
                break;
            }
            sizes[static_cast<std::size_t>(i)] = n;
        }
    }
    MPI_Bcast(&sizes_ok, 1, MPI_INT, 0, comm);
    if (!sizes_ok) return 3;
    MPI_Bcast(sizes.data(), k, MPI_UINT64_T, 0, comm);

    // Comprobación de visibilidad: todos los procesos deben ver los mismos archivos
    // (si se corre en varios nodos hace falta un sistema de archivos compartido).
    int vis_fail = 0;
    if (rank != 0) {
        for (int i = 0; i < k; ++i) {
            std::error_code ec;
            auto n = bow::fs::file_size(paths[static_cast<std::size_t>(i)], ec);
            if (ec || n != sizes[static_cast<std::size_t>(i)]) { vis_fail = 1; break; }
        }
    }
    int any_vis_fail = 0;
    MPI_Allreduce(&vis_fail, &any_vis_fail, 1, MPI_INT, MPI_MAX, comm);
    if (any_vis_fail) {
        if (rank == 0)
            std::fprintf(stderr, "Error: algún proceso no ve los mismos archivos que el proceso 0. "
                                 "Si usas varios nodos, los libros y --tmp deben estar en un sistema de archivos compartido.\n");
        return 3;
    }

    const bow::ChunkPlan   plan  = bow::plan_chunks(sizes, size, job.opt.min_chunk, job.opt.chunks_per_proc);
    const std::vector<int> owner = bow::assign_lpt(plan.tasks, size);

    // ------------------------------------------------------------------
    // Fase 3: conteo local de MIS chunks.
    // ------------------------------------------------------------------
    std::vector<bow::Counts> local(static_cast<std::size_t>(k));   // conteos por libro (sólo mis chunks)
    std::string              buf;                                  // búfer de lectura reutilizable
    int                      local_fail = 0, my_tasks = 0;
    u64                      my_bytes = 0;
    double                   t_cnt = 0.0;
    for (std::size_t t = 0; t < plan.tasks.size(); ++t) {
        if (owner[t] != rank) continue;
        const bow::ChunkTask& tk = plan.tasks[t];
        const std::size_t     b  = static_cast<std::size_t>(tk.book);
        const double          a  = MPI_Wtime();
        std::string           e;
        if (!bow::count_file_range(paths[b], sizes[b], tk.start, tk.end, topt, local[b], buf, e)) {
            std::fprintf(stderr, "[proceso %d] %s\n", rank, e.c_str());
            local_fail = 1;
            break;
        }
        t_cnt += MPI_Wtime() - a;
        my_bytes += tk.size();
        ++my_tasks;
    }
    std::vector<char> sendbuf;
    sendbuf.reserve(1 << 16);                     // reserve>0 => data() nunca es nullptr
    // Optimización: el rank 0 CONSERVA sus conteos en memoria (no los serializa ni los
    // deserializa); sólo los demás procesos empaquetan y envían los suyos.
    if (rank != 0) {
        if (!local_fail)
            for (int b = 0; b < k; ++b)
                if (!local[static_cast<std::size_t>(b)].empty())
                    bow::pack_book(sendbuf, static_cast<std::uint32_t>(b), local[static_cast<std::size_t>(b)]);
        std::vector<bow::Counts>().swap(local);   // liberar memoria
    }

    // ------------------------------------------------------------------
    // Fase 4: acuerdo global de errores y de tamaño total (antes de Gatherv).
    // ------------------------------------------------------------------
    long long my_size = static_cast<long long>(sendbuf.size()), total = 0;
    int       any_fail = 0;
    MPI_Allreduce(&local_fail, &any_fail, 1, MPI_INT, MPI_MAX, comm);
    MPI_Allreduce(&my_size, &total, 1, MPI_LONG_LONG, MPI_SUM, comm);
    if (any_fail || total > static_cast<long long>(INT_MAX)) {
        if (rank == 0)
            std::fprintf(stderr, any_fail ? "Abortando: falló la lectura de algún libro.\n"
                                          : "Abortando: los datos parciales exceden 2 GB.\n");
        return 3;                                 // decisión idéntica en todos los procesos
    }

    // ------------------------------------------------------------------
    // Fase 5: Gather de tamaños + Gatherv de bytes hacia el rank 0.
    // ------------------------------------------------------------------
    const double t_comm0 = MPI_Wtime();
    const int    sendcount = static_cast<int>(my_size);
    std::vector<int>       counts, displs;
    std::vector<long long> stats;                 // por rank: {bytes de texto, nº de chunks}
    std::vector<char>      recv;
    const long long        mystats[2] = {static_cast<long long>(my_bytes), my_tasks};
    if (rank == 0) {
        counts.resize(static_cast<std::size_t>(size));
        displs.resize(static_cast<std::size_t>(size));
        stats.resize(static_cast<std::size_t>(size) * 2);
    }
    MPI_Gather(&sendcount, 1, MPI_INT, rank == 0 ? counts.data() : nullptr, 1, MPI_INT, 0, comm);
    MPI_Gather(mystats, 2, MPI_LONG_LONG, rank == 0 ? stats.data() : nullptr, 2, MPI_LONG_LONG, 0, comm);
    if (rank == 0) {
        int off = 0;
        for (int r = 0; r < size; ++r) { displs[static_cast<std::size_t>(r)] = off; off += counts[static_cast<std::size_t>(r)]; }
        recv.resize(static_cast<std::size_t>(off > 0 ? off : 1));
    }
    MPI_Gatherv(sendbuf.data(), sendcount, MPI_BYTE, rank == 0 ? recv.data() : nullptr,
                rank == 0 ? counts.data() : nullptr, rank == 0 ? displs.data() : nullptr, MPI_BYTE, 0, comm);
    std::vector<char>().swap(sendbuf);
    const double t_comm = MPI_Wtime() - t_comm0;

    // ------------------------------------------------------------------
    // Fase 6: ensamblado y CSV en rank 0. El estado se difunde para que nadie espere de más.
    // ------------------------------------------------------------------
    bow::Matrix par_matrix;
    double      t_asm = 0.0, t_csv = 0.0, t_par = 0.0;
    int         asm_ok = 1;
    const std::string par_csv = job.opt.out_path;
    if (rank == 0) {
        std::string err;
        double a = MPI_Wtime();
        std::vector<bow::Counts> books = std::move(local);   // conteos propios del rank 0 (tamaño k)
        if (!bow::unpack_books(recv.data(), static_cast<std::size_t>(total), books, err)) {
            std::fprintf(stderr, "Error al desempaquetar resultados: %s\n", err.c_str());
            asm_ok = 0;
        } else {
            std::vector<char>().swap(recv);
            par_matrix = bow::build_matrix(books);
            t_asm = MPI_Wtime() - a;
            a = MPI_Wtime();
            if (!bow::write_csv(par_matrix, par_csv, err)) {
                std::fprintf(stderr, "Error: %s\n", err.c_str());
                asm_ok = 0;
            }
            t_csv = MPI_Wtime() - a;
        }
        t_par = MPI_Wtime() - t_start;            // rank 0 termina el último => define el tiempo paralelo
    }
    MPI_Bcast(&asm_ok, 1, MPI_INT, 0, comm);
    if (!asm_ok) return 3;

    // Máximos por fase entre procesos (el más lento manda en paralelo).
    double mine[2] = {t_dl, t_cnt}, maxima[2] = {0, 0};
    MPI_Reduce(mine, maxima, 2, MPI_DOUBLE, MPI_MAX, 0, comm);

    // Limpieza de las descargas paralelas (fuera de la medición; todos ya terminaron de leer).
    if (rank == 0 && remote && !job.opt.reuse) bow::cleanup_dir(par_dir);

    // ------------------------------------------------------------------
    // Fase 7: línea base SERIAL en rank 0; los demás duermen.
    // ------------------------------------------------------------------
    bow::SerialResult ser;
    bool              ser_ok = false;
    std::string       ser_err;
    const std::string ser_csv = serial_csv_path(job.opt.out_path);
    if (rank == 0)
        ser_ok = bow::run_serial_pipeline(job, (bow::fs::path(job.opt.tmp_dir) / "ser").string(), ser_csv, ser, ser_err);
    idle_barrier(comm);

    if (rank != 0) return 0;

    // ------------------------------------------------------------------
    // Reporte (sólo rank 0).
    // ------------------------------------------------------------------
    long long max_bytes = 0, sum_bytes = 0;
    int       busy = 0;
    for (int r = 0; r < size; ++r) {
        const long long b = stats[static_cast<std::size_t>(r) * 2];
        max_bytes = std::max(max_bytes, b);
        sum_bytes += b;
        if (stats[static_cast<std::size_t>(r) * 2 + 1] > 0) ++busy;
    }
    std::printf("==================== BOLSA DE PALABRAS (MPI) ====================\n");
    std::printf("Fuente                : %s\n", job.origin.c_str());
    std::printf("Libros (k)            : %d%s\n", k, remote ? "  (descarga desde URLs)" : "  (archivos locales)");
    std::printf("Procesos (q)          : %d  (con trabajo de conteo: %d)\n", size, busy);
    std::printf("Corpus                : %.2f MB | chunk objetivo %.0f KB | %zu chunks\n",
                static_cast<double>(plan.total) / 1048576.0, static_cast<double>(plan.target) / 1024.0, plan.tasks.size());
    std::printf("Balance de carga      : máx/prom de bytes por proceso = %.3f (1.000 = perfecto)\n",
                sum_bytes > 0 ? static_cast<double>(max_bytes) * size / static_cast<double>(sum_bytes) : 1.0);
    std::printf("Matriz                : %zu filas x %zu columnas (vocabulario)\n", par_matrix.rows, par_matrix.vocab.size());
    std::printf("Preprocesamiento      : %s, %s\n", job.opt.letters_only ? "sólo letras" : "letras y dígitos",
                job.opt.remove_stopwords ? "sin stopwords" : "con stopwords");
    std::printf("CSV paralelo          : %s\n", par_csv.c_str());
    std::printf("-----------------------------------------------------------------\n");
    std::printf("PARALELO  total       : %.4f s\n", t_par);
    if (remote) std::printf("   descarga   (máx/proc): %.4f s\n", maxima[0]);
    std::printf("   conteo     (máx/proc): %.4f s\n", maxima[1]);
    std::printf("   comunicación (Gather): %.4f s\n", t_comm);
    std::printf("   unir + matriz        : %.4f s\n", t_asm);
    std::printf("   escritura CSV        : %.4f s\n", t_csv);
    int rc = 0;
    if (ser_ok) {
        std::printf("SERIAL    total       : %.4f s\n", ser.t_total);
        std::printf("   descarga %.4f | conteo %.4f | matriz %.4f | CSV %.4f\n", ser.t_download, ser.t_count,
                    ser.t_matrix, ser.t_csv);
        const bool same = bow::files_identical(par_csv, ser_csv);
        std::printf("-----------------------------------------------------------------\n");
        std::printf("CSV paralelo == CSV serial (byte a byte) : %s\n", same ? "IDÉNTICOS" : "¡DIFIEREN!");
        const double speedup = ser.t_total / t_par;
        std::printf("SPEED-UP  = T_serial / T_paralelo = %.4f / %.4f = %.2fx\n", ser.t_total, t_par, speedup);
        std::printf("Eficiencia = speed-up / q = %.1f %%\n", 100.0 * speedup / size);
        std::printf("Meta del proyecto (speed-up > 1.2x): %s\n", speedup > 1.2 ? "CUMPLIDA" : "NO cumplida");
        if (!same) rc = 5;
    } else {
        std::fprintf(stderr, "Aviso: falló la línea base serial (%s); no se calcula speed-up.\n", ser_err.c_str());
    }
    std::printf("=================================================================\n");
    return rc;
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
    } catch (const std::exception& ex) {
        // Una excepción en un solo proceso dejaría a los demás en un colectivo: abortar todo.
        std::fprintf(stderr, "[proceso %d] excepción: %s\n", rank, ex.what());
        MPI_Abort(MPI_COMM_WORLD, 1);
    }
    MPI_Finalize();
    return rc;
}
