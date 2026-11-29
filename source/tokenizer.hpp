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
 * DEFINICIÓN DE PALABRA (texto en UTF-8; inglés, español, francés, portugués, alemán, italiano)
 *   - Una "letra" es:  a-z / A-Z (1 byte), dígitos 0-9 (1 byte, salvo con letters_only),
 *     o una letra latina con acento de 2 bytes en UTF-8: À-Ö Ø-ö ø-ÿ (incluye á é í ó ú ü ñ ç ß ...) y Œ/œ.
 *     (× y ÷ NO son letras.)
 *   - Se pasa a MINÚSCULA (A→a, É→é, Ñ→ñ, Œ→œ).
 *   - Palabra = secuencia máxima de letras. Se descartan palabras de 1 sola LETRA (no de 1 byte).
 *   - Cualquier otro byte (puntuación, espacios, comillas “ ” ’, guiones —, ¿ ¡, bytes inválidos)
 *     es SEPARADOR. Sólo hay que reconocer letras; todo lo demás corta la palabra solo.
 *
 * REGLA DE PROPIEDAD EN LOS BORDES (garantiza 0 palabras partidas o duplicadas):
 *   "Un chunk [s, e) es dueño de las palabras cuyo PRIMER byte está en [s, e)".
 *   - Al inicio: si la palabra en curso empezó en un chunk anterior (incluido el caso de que
 *     el corte caiga ENTRE los dos bytes de una letra acentuada), se descarta hasta el primer separador.
 *   - Al final: una palabra que empieza antes de e se lee COMPLETA aunque termine después
 *     (se leen bytes extra hasta el siguiente separador).
 *   Como los chunks particionan [0, n) y UTF-8 es autosincronizable (un byte de continuación nunca
 *   puede iniciar una letra), cada palabra tiene exactamente un dueño.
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
    bool remove_stopwords = false;  ///< quitar palabras vacías (inglés y español)
    bool letters_only     = false;  ///< sólo letras, sin dígitos (por defecto letras y dígitos, como el notebook)
};

using Table = std::array<unsigned char, 256>;

/**
 * Tabla de 256 entradas para los bytes ASCII: su versión en minúscula si es letra
 * (o dígito, según letters_only); 0 si es separador. Los bytes >= 128 (letras
 * acentuadas de 2 bytes) NO se resuelven aquí sino en letter_at().
 */
inline const Table& token_table(bool letters_only) {
    static const auto make = [](bool digits) {
        Table a{};
        if (digits)
            for (int c = '0'; c <= '9'; ++c) a[c] = static_cast<unsigned char>(c);
        for (int c = 'a'; c <= 'z'; ++c) a[c] = static_cast<unsigned char>(c);
        for (int c = 'A'; c <= 'Z'; ++c) a[c] = static_cast<unsigned char>(c - 'A' + 'a');
        return a;
    };
    static const Table with_digits  = make(true);
    static const Table only_letters = make(false);
    return letters_only ? only_letters : with_digits;
}

/**
 * Letras latinas de 2 bytes en UTF-8. `lead` es el primer byte y `b2` el segundo.
 * Devuelve el SEGUNDO byte de la letra en minúscula, o 0 si no es una letra.
 *   - 0xC3 0x80..0xBF  = U+00C0..U+00FF (À..ÿ), menos × (C3 97) y ÷ (C3 B7).
 *     Las mayúsculas U+00C0..U+00DE pasan a minúscula sumando 0x20 al segundo byte; ß (C3 9F) y
 *     las minúsculas se quedan igual.
 *   - 0xC5 0x92 / 0x93 = Œ / œ  (Œ pasa a œ).
 */
inline unsigned char latin_lower_second(unsigned char lead, unsigned char b2) {
    if (lead == 0xC3) {
        if (b2 < 0x80 || b2 > 0xBF) return 0;
        if (b2 == 0x97 || b2 == 0xB7) return 0;             // × ÷
        return b2 <= 0x9E ? static_cast<unsigned char>(b2 + 0x20) : b2;
    }
    if (lead == 0xC5 && (b2 == 0x92 || b2 == 0x93)) return 0x93;
    return 0;
}

/**
 * ¿Empieza una LETRA en la posición i? Devuelve su longitud en bytes (1 ó 2) y deja en
 * out[0..longitud) su forma en minúscula; devuelve 0 si en i no empieza una letra
 * (separador, byte de continuación suelto, secuencia UTF-8 inválida o truncada).
 */
inline int letter_at(const unsigned char* p, std::size_t i, std::size_t n, const Table& tbl,
                     unsigned char out[2]) {
    const unsigned char c = p[i];
    if (c < 0x80) {
        const unsigned char m = tbl[c];
        if (!m) return 0;
        out[0] = m;
        return 1;
    }
    if (i + 1 < n) {
        const unsigned char m2 = latin_lower_second(c, p[i + 1]);
        if (m2) { out[0] = c; out[1] = m2; return 2; }
    }
    return 0;
}

/// ¿Termina una letra exactamente justo antes de la posición i (es decir, cubre el byte i-1)?
inline bool letter_ends_at(const unsigned char* p, std::size_t i, std::size_t n, const Table& tbl) {
    unsigned char tmp[2];
    if (i >= 1 && p[i - 1] < 0x80 && tbl[p[i - 1]]) return true;
    if (i >= 2 && letter_at(p, i - 2, n, tbl, tmp) == 2) return true;
    return false;
}

/// Stopwords: inglés (lista de NLTK) y español (lista básica de uso común). Sólo con --sin-stopwords.
inline const std::unordered_set<std::string>& stopwords() {
    static const std::unordered_set<std::string> s = {
        // --- inglés ---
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
        "mightn","mustn","needn","shan","shouldn","wasn","weren","won","wouldn",
        // --- español ---
        "de","la","que","el","en","los","del","se","las","por","un","para","con","no","una","su",
        "al","lo","como","más","pero","sus","le","ya","este","sí","porque","esta","entre","cuando",
        "muy","sin","sobre","también","me","hasta","hay","donde","quien","desde","todo","nos",
        "durante","todos","uno","les","ni","contra","otros","ese","eso","ante","ellos","esto",
        "antes","algunos","qué","unos","yo","otro","otras","otra","él","tanto","esa","estos",
        "mucho","quienes","nada","muchos","cual","poco","ella","estar","estas","algunas","algo",
        "nosotros","mi","mis","tú","te","ti","tu","tus","ellas","nosotras","vosotros","vosotras",
        "os","mío","mía","míos","mías","tuyo","tuya","tuyos","tuyas","suyo","suya","suyos","suyas",
        "nuestro","nuestra","nuestros","nuestras","vuestro","vuestra","vuestros","vuestras","esos",
        "esas","es","son","ser","era","eran","fue","fueron","ha","han","había","habían","está",
        "están","estaba","estaban","soy","eres","somos","sido","tiene","tienen","tengo","aquí",
        "allí","ahí","así","aún","cada","cómo","cuál","dónde","quién","pues","sea","sean"};
    return s;
}

/**
 * Cuenta las palabras "propias" del chunk [s, e) dentro de un buffer en memoria.
 *
 * @param data,n   buffer completo (debe incluir hasta 2 bytes ANTES de s y los bytes DESPUÉS de e
 *                 necesarios para terminar la última palabra)
 * @param s,e      límites del chunk dentro del buffer (0 <= s <= e <= n)
 * @param counts   se ACUMULA aquí (permite sumar varios chunks del mismo libro)
 *
 * Un solo recorrido O(n), sin regex ni copias intermedias.
 */
inline void count_in_buffer(const char* data, std::size_t n, std::size_t s, std::size_t e,
                            const TokenOptions& o, Counts& counts) {
    const Table&         tbl = token_table(o.letters_only);
    const unsigned char* p   = reinterpret_cast<const unsigned char*>(data);
    std::size_t          i   = s;
    unsigned char        u[2];
    int                  L = 0;

    // Borde inicial: ¿la palabra en curso empezó en un chunk anterior? Entonces no es nuestra.
    //  (a) el corte cae ENTRE los 2 bytes de una letra: la letra empieza en s-1 y su palabra es del chunk previo;
    //  (b) justo antes de s termina una letra y en s sigue otra letra: la palabra continúa.
    if (s > 0) {
        const bool straddle = (p[s - 1] >= 0xC0 && letter_at(p, s - 1, n, tbl, u) == 2);
        if (straddle) i = s + 1;                                   // saltar el 2º byte de esa letra
        if (straddle || letter_ends_at(p, s, n, tbl))
            while (i < n && (L = letter_at(p, i, n, tbl, u)) > 0) i += static_cast<std::size_t>(L);
    }

    std::string tok;
    tok.reserve(64);
    while (i < e) {                                   // sólo palabras que EMPIEZAN antes de e
        L = letter_at(p, i, n, tbl, u);
        if (L == 0) { ++i; continue; }                // separador: avanzar
        tok.clear();
        std::size_t nletters = 0;
        do {                                          // leer la palabra completa (puede pasar de e)
            tok.push_back(static_cast<char>(u[0]));
            if (L == 2) tok.push_back(static_cast<char>(u[1]));
            ++nletters;
            i += static_cast<std::size_t>(L);
            L = (i < n) ? letter_at(p, i, n, tbl, u) : 0;
        } while (L > 0);
        if (nletters < 2) continue;                   // descartar palabras de 1 sola letra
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
 * sus palabras propias en `counts`. Lee ADEMÁS hasta 2 bytes antes de `start` (para saber si el
 * chunk arranca a mitad de palabra o de letra) y los bytes necesarios después de `end` para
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

    const Table&        tbl = token_table(o.letters_only);
    const std::uint64_t lo  = start >= 2 ? start - 2 : 0;
    std::uint64_t       hi  = end;
    buf.resize(static_cast<std::size_t>(hi - lo));
    bool ok = pread_full(fd, &buf[0], hi - lo, lo);
    // Extensión: mientras el buffer termine en una letra, o en el primer byte de una posible letra
    // de 2 bytes, seguir leyendo hasta un separador (o fin de archivo).
    while (ok && hi < file_size) {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(buf.data());
        const std::size_t    m = buf.size();
        if (!(letter_ends_at(p, m, m, tbl) || p[m - 1] >= 0xC0)) break;
        std::uint64_t add = std::min<std::uint64_t>(4096, file_size - hi);
        buf.resize(m + static_cast<std::size_t>(add));
        ok = pread_full(fd, &buf[m], add, hi);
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
