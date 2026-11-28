/**
 * @file bow_prep.cpp
 * @brief Preprocesamiento de libros: descarga una lista de URLs a una carpeta local y,
 *        opcionalmente, limpia el texto de Project Gutenberg.
 *
 * Uso:  ./bow_prep <lista.txt> <carpeta_destino> [--limpiar] [--forzar]
 *
 *   lista.txt   una URL (o ruta local) por línea; '#' = comentario.
 *   --limpiar   elimina la cabecera y el pie de licencia de Gutenberg: conserva sólo el
 *               texto entre "*** START OF ..." y "*** END OF ..." (si no hay marcas, deja el
 *               texto intacto). Así la bolsa de palabras no cuenta "project gutenberg license...".
 *   --forzar    vuelve a descargar aunque el archivo ya exista.
 *
 * Los archivos quedan como  NNN_<nombre>.txt  (NNN = posición en la lista), de modo que el
 * ORDEN ALFABÉTICO de la carpeta es el orden de la lista. Después se usa sin internet:
 *      ./run.sh 4 todos --carpeta <carpeta_destino>
 */
#include <cstdio>
#include <fstream>
#include <iterator>

#include "corpus.hpp"

namespace {

/// Quita cabecera/pie de licencia de Gutenberg. Devuelve el texto sin cambios si no hay marcas.
std::string strip_gutenberg(const std::string& t) {
    std::size_t begin = 0, end = t.size();
    std::size_t s = t.find("*** START OF");
    if (s == std::string::npos) s = t.find("***START OF");
    if (s != std::string::npos) {
        std::size_t nl = t.find('\n', s);
        begin = (nl == std::string::npos) ? s : nl + 1;
    }
    std::size_t e = t.rfind("*** END OF");
    if (e == std::string::npos) e = t.rfind("***END OF");
    if (e != std::string::npos && e > begin) end = e;
    return t.substr(begin, end - begin);
}

/// Nombre de archivo seguro a partir de una URL/ruta: último segmento, sólo [A-Za-z0-9._-].
std::string safe_name(const std::string& src) {
    std::string base = src.substr(src.find_last_of('/') == std::string::npos ? 0 : src.find_last_of('/') + 1);
    for (char& c : base)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-')) c = '_';
    if (base.empty()) base = "libro";
    if (base.size() < 4 || base.substr(base.size() - 4) != ".txt") base += ".txt";
    return base;
}

}  // namespace

int main(int argc, char** argv) {
    bool clean = false, force = false;
    std::vector<std::string> pos;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--limpiar") clean = true;
        else if (a == "--forzar") force = true;
        else pos.push_back(a);
    }
    if (pos.size() != 2) {
        std::fprintf(stderr, "Uso: %s <lista.txt> <carpeta_destino> [--limpiar] [--forzar]\n", argv[0]);
        return 2;
    }
    std::vector<std::string> sources;
    std::string              err;
    if (!bow::read_list(pos[0], sources, err) || sources.empty()) {
        std::fprintf(stderr, "Error: %s\n", err.empty() ? "la lista está vacía" : err.c_str());
        return 2;
    }
    std::error_code ec;
    bow::fs::create_directories(pos[1], ec);
    if (ec) { std::fprintf(stderr, "Error: no se pudo crear %s\n", pos[1].c_str()); return 2; }

    bow::CurlRuntime curl_runtime;
    int ok = 0, fail = 0;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        char prefix[32];
        std::snprintf(prefix, sizeof(prefix), "%03zu_", i + 1);
        const std::string dest = (bow::fs::path(pos[1]) / (std::string(prefix) + safe_name(sources[i]))).string();

        if (!force && bow::fs::exists(dest, ec) && bow::fs::file_size(dest, ec) > 0) {
            std::printf("[%3zu/%zu] ya existe, se omite: %s\n", i + 1, sources.size(), dest.c_str());
            ++ok;
            continue;
        }
        std::string e;
        bool got = bow::is_http(sources[i]) ? bow::download_to_file(sources[i], dest, e)
                                            : (bow::fs::copy_file(sources[i], dest, bow::fs::copy_options::overwrite_existing, ec), !ec);
        if (!got) {
            std::fprintf(stderr, "[%3zu/%zu] FALLÓ %s: %s\n", i + 1, sources.size(), sources[i].c_str(),
                         e.empty() ? ec.message().c_str() : e.c_str());
            ++fail;
            continue;
        }
        if (clean) {
            std::ifstream in(dest, std::ios::binary);
            std::string   text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            in.close();
            std::string cleaned = strip_gutenberg(text);
            std::ofstream out(dest, std::ios::binary | std::ios::trunc);
            out.write(cleaned.data(), static_cast<std::streamsize>(cleaned.size()));
        }
        std::printf("[%3zu/%zu] ok: %s (%ju bytes)\n", i + 1, sources.size(), dest.c_str(),
                    static_cast<std::uintmax_t>(bow::fs::file_size(dest, ec)));
        ++ok;
    }
    std::printf("Listo: %d correctos, %d con error. Carpeta: %s\n", ok, fail, pos[1].c_str());
    return fail ? 3 : 0;
}
