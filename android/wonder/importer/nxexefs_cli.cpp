// Dump the decrypted exefs modules (main, sdk, subsdk*) of a game NSP/XCI into a directory — the inputs of
// `python -m recomp`. Nothing else is imported: the same GameImage parse run_import uses, only the exefs map.
//   nxexefs <out dir> <prod.keys> [title.keys] <x.nsp|x.xci>
#include <fcntl.h>
#include <unistd.h>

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
        int fd = open(argv[i], O_RDONLY);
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
    for (auto& i : in) close(i.fd);
    return 0;
}
