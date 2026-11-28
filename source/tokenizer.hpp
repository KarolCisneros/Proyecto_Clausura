/**
 * @file tokenizer.hpp
 * @brief Tokenización y conteo de palabras por RANGO DE BYTES (compartido por serial y MPI).
 *
 * Es la única pieza que "entiende" el texto. Tanto la versión serial como la
 * paralela la usan: la serial cuenta el libro como UN solo rango [0, n); la
 * paralela lo corta en chunks [s, e). Como la función es la misma, los
 * resultados son idénticos por construcción (siempre que los bordes estén bien
 * resueltos, que es lo delicado y está explicado abajo).
 *
 * Definición de palabra (equivalente a CountVectorizer de scikit-learn sobre texto ASCII):
 *   - minúsculas;
 *   - token = secuencia MÁXIMA de letras/dígitos ASCII [A-Za-z0-9]
 *     (o sólo letras [A-Za-z] con TokenOptions::letters_only);
 *   - se descartan tokens de 1 carácter;
 *   - cualquier otro byte (puntuación, espacios, bytes UTF-8 > 127) es separador.
 *
 * REGLA DE PROPIEDAD DE PALABRAS EN LOS BORDES (garantiza 0 palabras partidas o duplicadas):
 *   "Un chunk [s, e) es dueño de las palabras cuyo PRIMER byte está en [s, e)".
 *   - Al inicio: si s > 0 y el byte s-1 es de palabra, la palabra en curso empezó
 *     en un chunk anterior (que la completará): se descarta hasta el primer separador.
 *   - Al final: una palabra que empieza antes de e se lee COMPLETA aunque termine
 *     después de e (se leen unos bytes extra hasta el siguiente separador).
 *   Como los chunks particionan [0, n), cada palabra tiene exactamente un dueño.
 */
#ifndef BOW_TOKENIZER_HPP
#define BOW_TOKENIZER_HPP

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace bow {

/// Conteo de palabras: palabra -> número de apariciones.
using Counts = std::unordered_map<std::string, std::uint32_t>;

/// Opciones de preprocesamiento del texto.
struct TokenOptions {
    bool remove_stopwords = false;  ///< quitar palabras vacías del inglés (the, of, ...)
    bool letters_only     = false;  ///< sólo letras [a-z]+ (por defecto letras y dígitos, como el notebook)
};

/**
 * Tabla de 256 entradas: para cada byte, su versión en minúscula si pertenece a
 * una palabra; 0 si es separador. Una consulta de tabla por byte reemplaza a
 * isalnum()+tolower() (más rápido y sin depender del locale).
 */
inline const std::array<unsigned char, 256>& token_table(bool letters_only) {
    static const auto make = [](bool digits) {
        std::array<unsigned char, 256> a{};
        if (digits)
            for (int c = '0'; c <= '9'; ++c) a[c] = static_cast<unsigned char>(c);
        for (int c = 'a'; c <= 'z'; ++c) a[c] = static_cast<unsigned char>(c);
        for (int c = 'A'; c <= 'Z'; ++c) a[c] = static_cast<unsigned char>(c - 'A' + 'a');
        return a;
    };
    static const std::array<unsigned char, 256> with_digits = make(true);
    static const std::array<unsigned char, 256> only_letters = make(false);
    return letters_only ? only_letters : with_digits;
}

/// Stopwords del inglés (lista de NLTK). Sólo se usan con --sin-stopwords.
inline const std::unordered_set<std::string>& stopwords() {
    static const std::unordered_set<std::string> s = {
        "i","me","my","myself","we","our","ours","ourselves","you","your","yours","yourself",
        "yourselves","he","him","his","himself","she","her","hers","herself","it","its","itself",
        "they","them","their","theirs","themselves","what","which","who","whom","this","that",
        "these","those","am","is","are","was","were","be","been","being","have","has","had",
        "having","do","does","did","doing","an","the","and","but","if","or","because","as",
        "until","while","of","at","by","for","with","about","against","between","into","through",
        "during","before","after","above","below","to","from","up","down","in","out","on","off",
        "over","under","again","further","then","once","here","there","when","where","why","how",
        "all","any","both","each","few","more","most","other","some","such","no","nor","not",
        "only","own","same","so","than","too","very","can","will","just","don","should","now",
        "ll","re","ve","ain","aren","couldn","didn","doesn","hadn","hasn","haven","isn","ma",
        "mightn","mustn","needn","shan","shouldn","wasn","weren","won","wouldn"};
    return s;
}

/**
 * Cuenta las palabras "propias" del chunk [s, e) dentro de un buffer en memoria.
 *
 * @param data,n   buffer completo (puede incluir 1 byte ANTES de s y bytes DESPUÉS de e)
 * @param s,e      límites del chunk dentro del buffer (0 <= s <= e <= n)
 * @param counts   se ACUMULA aquí (permite sumar varios chunks del mismo libro)
 *
 * Un solo recorrido O(n), sin regex ni copias intermedias.
 */
inline void count_in_buffer(const char* data, std::size_t n, std::size_t s, std::size_t e,
                            const TokenOptions& o, Counts& counts) {
    const auto&          tbl = token_table(o.letters_only);
    const unsigned char* p   = reinterpret_cast<const unsigned char*>(data);
    std::size_t          i   = s;

    // Borde inicial: si el byte anterior es de palabra, la palabra en curso es del chunk previo.
    if (s > 0 && tbl[p[s - 1]])
        while (i < n && tbl[p[i]]) ++i;

    std::string tok;
    tok.reserve(64);
    while (i < e) {                                   // sólo palabras que EMPIEZAN antes de e
        if (!tbl[p[i]]) { ++i; continue; }            // separador: avanzar
        tok.clear();
        while (i < n && tbl[p[i]]) {                  // leer la palabra completa (puede pasar de e)
            tok.push_back(static_cast<char>(tbl[p[i]]));
            ++i;
        }
        if (tok.size() < 2) continue;                 // descartar 1 carácter
        if (o.remove_stopwords && stopwords().count(tok)) continue;
        ++counts[tok];                                // inserta con 0 si no existe, luego incrementa
    }
}

/// pread() que reintenta ante lecturas parciales y EINTR. false si falla o hay fin de archivo prematuro.
inline bool pread_full(int fd, char* dst, std::uint64_t len, std::uint64_t off) {
    while (len > 0) {
        ssize_t r = ::pread(fd, dst, static_cast<size_t>(len), static_cast<off_t>(off));
        if (r < 0) { if (errno == EINTR) continue; return false; }
        if (r == 0) return false;
        dst += r; off += static_cast<std::uint64_t>(r); len -= static_cast<std::uint64_t>(r);
    }
    return true;
}

/**
 * Lee del archivo `path` (de tamaño `file_size`) el rango [start, end) y cuenta
 * sus palabras propias en `counts`. Lee ADEMÁS 1 byte antes (para saber si
 * start cae a mitad de palabra) y los bytes necesarios después de `end` para
 * terminar la última palabra. `buf` es un búfer reutilizable (evita realocar).
 *
 * Con start = 0 y end = file_size es exactamente la versión serial.
 */
inline bool count_file_range(const std::string& path, std::uint64_t file_size, std::uint64_t start,
                             std::uint64_t end, const TokenOptions& o, Counts& counts,
                             std::string& buf, std::string& err) {
    if (end > file_size) end = file_size;
    if (start >= end) return true;                    // rango vacío (archivo vacío): nada que contar
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) { err = "no se pudo abrir " + path; return false; }

    const auto&         tbl = token_table(o.letters_only);
    const std::uint64_t lo  = start > 0 ? start - 1 : 0;
    std::uint64_t       hi  = end;
    bool                ok  = true;
    buf.resize(static_cast<std::size_t>(hi - lo));
    ok = pread_full(fd, &buf[0], hi - lo, lo);
    // Extensión: si el último byte es de palabra, seguir leyendo hasta un separador (o fin de archivo).
    while (ok && hi < file_size && tbl[static_cast<unsigned char>(buf.back())]) {
        std::uint64_t add = std::min<std::uint64_t>(4096, file_size - hi);
        buf.resize(buf.size() + static_cast<std::size_t>(add));
        ok = pread_full(fd, &buf[buf.size() - static_cast<std::size_t>(add)], add, hi);
        hi += add;
    }
    ::close(fd);
    if (!ok) { err = "error de lectura en " + path + " (¿el archivo cambió durante la ejecución?)"; return false; }

    count_in_buffer(buf.data(), buf.size(), static_cast<std::size_t>(start - lo),
                    static_cast<std::size_t>(end - lo), o, counts);
    return true;
}

}  // namespace bow
#endif  // BOW_TOKENIZER_HPP
