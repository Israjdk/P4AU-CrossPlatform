// Dump the decrypted exefs modules (main, sdk, subsdk*) of a game NSP/XCI into a directory — the inputs of
// `python -m recomp`. Nothing else is imported: the same GameImage parse run_import uses, only the exefs map.
//   nxexefs <out dir> <prod.keys> [title.keys] <x.nsp|x.xci>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "nxgame.h"

int main(int argc, char** argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: nxexefs <out dir> <prod.keys> [title.keys] <x.nsp|x.xci>\n");
        return 2;
    }
    std::vector<nxi::InputFile> in;
    for (int i = 2; i < argc; i++) {
#ifdef _WIN32
        int fd = _open(argv[i], _O_RDONLY | _O_BINARY);
#else
        int fd = open(argv[i], O_RDONLY);
#endif
        if (fd < 0) {
            fprintf(stderr, "cannot open %s\n", argv[i]);
            return 2;
        }
        const char* s = strrchr(argv[i], '/');
        in.push_back({s ? s + 1 : argv[i], fd});
    }
    std::string err;
    auto g = nxi::GameImage::open(in, 0, err);
    if (!g) {
        fprintf(stderr, "open failed: %s\n", err.c_str());
        return 1;
    }
    std::error_code ec;
    std::filesystem::create_directories(argv[1], ec);
    for (auto& [n, v] : g->exefs()) {
        std::ofstream f(std::filesystem::path(argv[1]) / n, std::ios::binary);
        f.write(reinterpret_cast<const char*>(v.data()), std::streamsize(v.size()));
        printf("  exefs/%s: %zu bytes\n", n.c_str(), v.size());
    }
    for (auto& i : in) {
#ifdef _WIN32
        _close(i.fd);
#else
        close(i.fd);
#endif
    }
    return 0;
}
