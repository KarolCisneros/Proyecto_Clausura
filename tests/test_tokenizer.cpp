/**
 * @file test_tokenizer.cpp
 * @brief Prueba EXHAUSTIVA de los bordes de chunk del tokenizador (incluye UTF-8).
 *
 * Para varios textos "difíciles" (letras acentuadas de 2 bytes, bytes inválidos, símbolos
 * como × ÷ — “ ” ¿ ¡, palabras de 1 letra, mayúsculas acentuadas, saltos \r\n, palabras largas)
 * se comprueba que:
 *    conteo([0,n)) == conteo([0,c)) + conteo([c,n))        para TODO punto de corte c
 *    conteo([0,n)) == suma de conteos de chunks de tamaño g  para g = 1..24
 * en las variantes por defecto, --solo-letras y --sin-stopwords. Esto incluye los cortes que caen
 * ENTRE los dos bytes de una letra como la "é". Además verifica casos de contenido conocido.
 */
#include <cstdio>
#include <fstream>

#include "../source/tokenizer.hpp"

using bow::Counts;
using bow::TokenOptions;

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { ++failures; std::printf("  FALLO: "); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static bool count_range(const std::string& path, std::uint64_t n, std::uint64_t s, std::uint64_t e,
                        const TokenOptions& o, Counts& c) {
    std::string buf, err;
    return bow::count_file_range(path, n, s, e, o, c, buf, err);
}

static void add(Counts& dst, const Counts& src) { for (const auto& kv : src) dst[kv.first] += kv.second; }

static void exhaustive(const std::string& name, const std::string& text, const TokenOptions& o) {
    const std::string path = "/tmp/bow_tok_test.txt";
    { std::ofstream f(path, std::ios::binary); f.write(text.data(), static_cast<std::streamsize>(text.size())); }
    const std::uint64_t n = text.size();
    Counts whole;
    count_range(path, n, 0, n, o, whole);

    int bad_cut = 0;
    for (std::uint64_t c = 0; c <= n; ++c) {            // 2 chunks: todos los puntos de corte
        Counts a, b;
        count_range(path, n, 0, c, o, a);
        count_range(path, n, c, n, o, b);
        add(a, b);
        if (a != whole) ++bad_cut;
    }
    CHECK(bad_cut == 0, "%s: %d cortes dobles no suman el total", name.c_str(), bad_cut);

    int bad_grid = 0;
    for (std::uint64_t g = 1; g <= 24; ++g) {            // muchos chunks de tamaño fijo
        Counts acc;
        for (std::uint64_t s = 0; s < n; s += g) count_range(path, n, s, std::min(n, s + g), o, acc);
        if (acc != whole) ++bad_grid;
    }
    CHECK(bad_grid == 0, "%s: %d tamaños de chunk no suman el total", name.c_str(), bad_grid);
    std::printf("  %-28s n=%-4llu palabras distintas=%-3zu cortes probados=%llu\n", name.c_str(),
                static_cast<unsigned long long>(n), whole.size(), static_cast<unsigned long long>(n + 1 + 24));
}

int main() {
    // Texto con todo tipo de trampas, escrito con bytes UTF-8 explícitos.
    const std::string tricky =
        "El se\xC3\xB1or dijo- hola, \xC3\x89l \xC3\xA9l caf\xC3\xA9 Caf\xC3\x89 \xC5\x92uvre \xC5\x93uvre "
        "\xC3\x9C" "ber \xC3\xBC" "ber stra\xC3\x9F" "e \xC3\xA0 la \xC3\xA7" "a va\r\n"
        "a\xC3\x97" "bc x\xC3\xB7yz \xC2\xBF" "qu\xC3\xA9? \xC2\xA1" "hola! \xE2\x80\x94 \xE2\x80\x9C" "cita\xE2\x80\x9D don't "
        "x1 99 a b c \xC3" " lonely \xE9" "bad \xC3(\xC3\xC3\xA9 ni\xC3\xB1" "o ni\xC3\xB1" "os \xC3\xB1" "\xC3\xB1" "\xC3\xB1"
        " zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz fin";
    TokenOptions def, letters, stop;
    letters.letters_only = true;
    stop.remove_stopwords = true;
    std::printf("Prueba exhaustiva de bordes de chunk:\n");
    exhaustive("texto trampa (defecto)", tricky, def);
    exhaustive("texto trampa (solo letras)", tricky, letters);
    exhaustive("texto trampa (stopwords)", tricky, stop);
    exhaustive("solo acentos pegados", std::string("\xC3\xA9\xC3\xA9\xC3\xA9 \xC3\xB1\xC3\xB1 \xC3\xA1\xC3\xA9\xC3\xAD\xC3\xB3\xC3\xBA"), def);
    exhaustive("termina en byte lider", std::string("hola \xC3"), def);
    exhaustive("empieza con continuacion", std::string("\xA9hola \xA9\xA9" "mundo"), def);

    // Casos de contenido conocido (defecto).
    const std::string path = "/tmp/bow_tok_test2.txt";
    const std::string known = "Se\xC3\xB1or SE\xC3\x91OR se\xC3\xB1or \xC3\x89l \xC3\xA9l a\xC3\x97" "bc \xC3\xB1 x";
    { std::ofstream f(path, std::ios::binary); f << known; }
    Counts c;
    count_range(path, known.size(), 0, known.size(), def, c);
    CHECK(c["se\xC3\xB1or"] == 3, "señor/SEÑOR/Señor deben ser la misma palabra (3), got %u", c["se\xC3\xB1or"]);
    CHECK(c["\xC3\xA9l"] == 2, "Él/él deben ser la misma palabra (2), got %u", c["\xC3\xA9l"]);
    CHECK(c.count("bc") == 1 && c["bc"] == 1, "× actúa de separador: 'a×bc' -> 'bc'");
    CHECK(c.count("\xC3\xB1") == 0, "una sola letra (ñ) se descarta");
    CHECK(c.count("a") == 0 && c.count("x") == 0, "letras sueltas se descartan");
    std::printf("Casos de contenido conocido: %s\n", failures ? "CON FALLOS" : "OK");

    std::printf(failures ? "\nRESULTADO: %d FALLO(S)\n" : "\nRESULTADO: TODO OK\n", failures);
    return failures ? 1 : 0;
}
