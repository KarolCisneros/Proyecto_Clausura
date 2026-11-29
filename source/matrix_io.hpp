/**
 * @file matrix_io.hpp
 * @brief Matriz de Bolsa de Palabras, escritura del CSV y serialización binaria para MPI.
 *
 * Todo lo que ocurre DESPUÉS de contar: unir vocabularios, armar la matriz k x V,
 * escribirla a CSV y (para MPI) empaquetar/desempaquetar conteos parciales.
 * Lo comparten la versión serial y la paralela, de modo que el CSV resultante
 * es idéntico byte a byte.
 */
#ifndef BOW_MATRIX_IO_HPP
#define BOW_MATRIX_IO_HPP

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "tokenizer.hpp"

namespace bow {

/// Matriz de Bolsa de Palabras: filas = libros, columnas = vocabulario ordenado.
struct Matrix {
    std::vector<std::string>   vocab;  ///< palabras únicas, orden alfabético (columnas)
    std::size_t                rows = 0;
    std::vector<std::uint32_t> data;   ///< por filas: data[i * vocab.size() + j]
};

/**
 * A partir de los conteos de cada libro (books[i] = libro i) construye la matriz
 * densa. Vocabulario = unión de todas las palabras, ORDENADO alfabéticamente
 * (igual que CountVectorizer.get_feature_names_out()).
 * Costo: O(N) hashing + O(V log V) por el ordenamiento (N = entradas totales).
 */
inline Matrix build_matrix(const std::vector<Counts>& books) {
    std::size_t total_entries = 0;
    for (const auto& b : books) total_entries += b.size();

    // 1) Unión de palabras sin copiar strings (string_view sobre las claves).
    std::unordered_set<std::string_view> seen;
    seen.reserve(total_entries / 2 + 16);
    for (const auto& b : books)
        for (const auto& kv : b) seen.insert(std::string_view(kv.first));

    // 2) Orden alfabético = orden de columnas.
    std::vector<std::string_view> sorted(seen.begin(), seen.end());
    std::sort(sorted.begin(), sorted.end());

    // 3) palabra -> columna.
    std::unordered_map<std::string_view, std::size_t> col;
    col.reserve(sorted.size() * 2);
    for (std::size_t j = 0; j < sorted.size(); ++j) col.emplace(sorted[j], j);

    // 4) Llenado: la matriz inicia en ceros; sólo se escriben las entradas no nulas.
    Matrix m;
    m.rows = books.size();
    m.vocab.reserve(sorted.size());
    for (auto sv : sorted) m.vocab.emplace_back(sv);
    m.data.assign(m.rows * m.vocab.size(), 0u);
    for (std::size_t i = 0; i < books.size(); ++i)
        for (const auto& kv : books[i])
            m.data[i * m.vocab.size() + col.at(std::string_view(kv.first))] = kv.second;
    return m;
}

/**
 * Escribe el CSV: línea 1 = vocabulario (encabezado); luego una fila por libro,
 * en el orden de entrada. Las palabras sólo contienen letras/dígitos (UTF-8), así que no
 * requieren comillas ni escape. Búfer de escritura de 1 MB.
 */
inline bool write_csv(const Matrix& m, const std::string& path, std::string& err) {
    namespace fs = std::filesystem;
    fs::path parent = fs::path(path).parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        fs::create_directories(parent, ec);
        if (ec) { err = "no se pudo crear " + parent.string() + ": " + ec.message(); return false; }
    }
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) { err = "no se pudo abrir para escribir: " + path; return false; }
    std::setvbuf(f, nullptr, _IOFBF, 1 << 20);

    std::string line;
    line.reserve(m.vocab.size() * 8 + 16);
    for (std::size_t j = 0; j < m.vocab.size(); ++j) {      // encabezado
        if (j) line.push_back(',');
        line += m.vocab[j];
    }
    line.push_back('\n');
    std::fwrite(line.data(), 1, line.size(), f);

    char tmp[16];
    for (std::size_t i = 0; i < m.rows; ++i) {               // una fila por libro
        line.clear();
        const std::uint32_t* row = m.data.data() + i * m.vocab.size();
        for (std::size_t j = 0; j < m.vocab.size(); ++j) {
            if (j) line.push_back(',');
            auto r = std::to_chars(tmp, tmp + sizeof(tmp), row[j]);
            line.append(tmp, static_cast<std::size_t>(r.ptr - tmp));
        }
        line.push_back('\n');
        std::fwrite(line.data(), 1, line.size(), f);
    }
    bool ok = (std::fflush(f) == 0) && !std::ferror(f);
    ok = (std::fclose(f) == 0) && ok;
    if (!ok) err = "error de escritura en " + path;
    return ok;
}

/// Compara dos archivos byte a byte (para verificar CSV serial == CSV paralelo).
inline bool files_identical(const std::string& a, const std::string& b) {
    std::error_code ec;
    const auto sa = std::filesystem::file_size(a, ec);
    if (ec) return false;
    const auto sb = std::filesystem::file_size(b, ec);
    if (ec || sa != sb) return false;
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    if (!fa || !fb) return false;
    std::vector<char> x(1 << 20), y(1 << 20);
    while (fa && fb) {
        fa.read(x.data(), static_cast<std::streamsize>(x.size()));
        fb.read(y.data(), static_cast<std::streamsize>(y.size()));
        if (fa.gcount() != fb.gcount()) return false;
        if (std::memcmp(x.data(), y.data(), static_cast<std::size_t>(fa.gcount())) != 0) return false;
    }
    return true;
}

// ============================================================================
// Serialización binaria de conteos (para enviarlos por MPI_Gatherv)
// ============================================================================
// Formato de un libro:  u32 libro | u32 n_entradas | n x ( u32 len | bytes | u32 cuenta )
// Orden de bytes nativo: válido porque todos los procesos de una ejecución MPI
// corren en máquinas con la misma arquitectura.

inline void put_u32(std::vector<char>& buf, std::uint32_t v) {
    char tmp[4];
    std::memcpy(tmp, &v, 4);
    buf.insert(buf.end(), tmp, tmp + 4);
}

/// Agrega al buffer el conteo (parcial) del libro `book`.
inline void pack_book(std::vector<char>& buf, std::uint32_t book, const Counts& c) {
    put_u32(buf, book);
    put_u32(buf, static_cast<std::uint32_t>(c.size()));
    for (const auto& kv : c) {
        put_u32(buf, static_cast<std::uint32_t>(kv.first.size()));
        buf.insert(buf.end(), kv.first.begin(), kv.first.end());
        put_u32(buf, kv.second);
    }
}

/**
 * Recorre un buffer con N libros empaquetados y SUMA en books[libro]. Sumar (no
 * sobrescribir) es lo que combina los conteos parciales del mismo libro que
 * llegan de distintos procesos. Valida límites: un buffer corrupto devuelve
 * false, nunca lee fuera de rango.
 */
inline bool unpack_books(const char* data, std::size_t size, std::vector<Counts>& books,
                         std::string& err) {
    std::size_t off = 0;
    auto get_u32 = [&](std::uint32_t& v) -> bool {
        if (size - off < 4) return false;
        std::memcpy(&v, data + off, 4);
        off += 4;
        return true;
    };
    while (off < size) {
        std::uint32_t idx = 0, n = 0;
        if (!get_u32(idx) || !get_u32(n)) { err = "buffer truncado (cabecera)"; return false; }
        if (idx >= books.size())          { err = "índice de libro fuera de rango"; return false; }
        Counts& c = books[idx];
        for (std::uint32_t e = 0; e < n; ++e) {
            std::uint32_t len = 0, cnt = 0;
            if (!get_u32(len) || size - off < len) { err = "buffer truncado (palabra)"; return false; }
            std::string w(data + off, len);
            off += len;
            if (!get_u32(cnt))                     { err = "buffer truncado (cuenta)"; return false; }
            c[std::move(w)] += cnt;
        }
    }
    return true;
}

}  // namespace bow
#endif  // BOW_MATRIX_IO_HPP
