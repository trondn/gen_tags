#include <getopt.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

static std::vector<std::string_view> split(std::string_view s,
                                           const char delim) {
    std::vector<std::string_view> result;
    while (true) {
        const auto m = s.find(delim);
        if (m == std::string_view::npos) {
            break;
        }

        result.emplace_back(s.data(), m);
        s.remove_prefix(m + 1);
    }
    if (!s.empty()) {
        result.emplace_back(s);
    }
    return result;
}

struct Entry {
    Entry(const std::string_view v,
          const std::string_view n,
          const std::string_view s)
        : version(v), name(n), sha1(s) {
    }

    std::string version;
    std::string name;
    std::string sha1;
};

std::unordered_map<std::string, std::vector<Entry>> repos;

std::filesystem::path dir;
std::string user = "trond";

const std::unordered_set<std::string> include = {"tlm",
                                                 "subjson",
                                                 "phosphor",
                                                 "sigar",
                                                 "platform",
                                                 "kv_engine",
                                                 "couchstore"};

struct FileStreamDeleter {
    void operator()(FILE* fp) const {
        fclose(fp);
    }
};

using unique_file_stream_ptr = std::unique_ptr<FILE, FileStreamDeleter>;

std::string loadFile(const std::filesystem::path& path) {
    const unique_file_stream_ptr fp(fopen(path.string().c_str(), "rb"));
    if (!fp) {
        throw std::system_error(
                errno,
                std::system_category(),
                std::format("Failed to open {}", path.string()));
    }

    const auto size = std::filesystem::file_size(path);
    std::string content;
    content.resize(size);

    const auto nbytes =
            fread(content.data(), sizeof(char), content.size(), fp.get());
    if (static_cast<std::uintmax_t>(nbytes) != size) {
        throw std::system_error(
                errno, std::system_category(), "Failed to read from file");
    }
    return content;
}

void process() {
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.is_regular_file()) {
            auto version = entry.path().filename().stem().string();
            if (version.empty() || !std::isdigit(version.front()) ||
                std::stoi(version) < 7) {
                continue;
            }

            auto content = loadFile(entry.path());
            for (auto& line : split(content, '\n')) {
                // Skip lines without "project" or "name=", and skip nested
                // projects (with "path=")
                if (!line.contains("project") || !line.contains("name=") ||
                    line.contains("path=")) {
                    continue;
                }

                auto tokens = split(line, ' ');
                std::string_view name{};
                std::string_view revision{};
                for (const auto& token : tokens) {
                    if (token.starts_with("name=")) {
                        const auto eq_pos = token.find('=');
                        name = token.substr(eq_pos + 2); // skip '="'
                        name.remove_suffix(1); // remove trailing '"'
                    } else if (token.starts_with("revision=")) {
                        const auto eq_pos = token.find('=');
                        revision = token.substr(eq_pos + 2); // skip '="'
                        revision.remove_suffix(1); // remove trailing '"'
                    }
                }

                if (name.empty() || revision.empty()) {
                    continue;
                }

                std::string nm(name);
                if (!include.contains(nm)) {
                    continue;
                }

                repos[nm].emplace_back(version, name, revision);
            }
        }
    }
}

int main(const int argc, char** argv) {
    if (const auto* home = getenv("HOME")) {
        dir = home;
        dir += "/compile/couchbase/manifest/released/couchbase-server";
    }

    static const option long_options[] = {
            {.name = "user",
             .has_arg = required_argument,
             .flag = nullptr,
             .val = 'u'},
            {.name = "manifest",
             .has_arg = required_argument,
             .flag = nullptr,
             .val = 'm'},
            {.name = "help",
             .has_arg = no_argument,
             .flag = nullptr,
             .val = 'h'},
            {.name = nullptr, .has_arg = 0, .flag = nullptr, .val = 0}};

    int opt;
    int option_index = 0;
    int exit_code = EXIT_FAILURE;
    while ((opt = getopt_long(
                    argc, argv, "u:m:h", long_options, &option_index)) != -1) {
        switch (opt) {
        case 'u':
            user = optarg;
            break;
        case 'm':
            dir = std::string(optarg) + "/released/couchbase-server";
            break;
        case 'h':
            exit_code = EXIT_SUCCESS;
            [[fallthrough]];
        default:
            std::println("Usage: {} [--user USER] [--manifest PATH]", argv[0]);
            std::println(R"(

The program generate git tags for the released versions found in the
manifest files. It looks for manifest files in the specified directory
(defaulting to $HOME/compile/couchbase/manifest/released/couchbase-server)
and processes them to extract project names, versions, and revisions.
It then generates a bash script that creates git tags for the specified
projects if they don't already exist, and suggests pushing the tags to the
remote repository.

By default it'll push with the following command:

    git push --tags ssh://{}@review.couchbase.org:29418/<project>

Another user may be provided with the --user option.

The manifest directory can be specified with the --manifest option which
should point to the root of the manifest repository.

To tag all repositories and push the patches make sure you've sync'd
the manifest repository your local repository:

    trond@ok:~/compile/trunk$ gen_tags | bash

)", user);
            return exit_code;
        }
    }

    if (dir.empty()) {
        std::println(
                "Manifest directory not specified. Use --manifest PATH or set "
                "HOME environment variable.");
        return EXIT_FAILURE;
    }

    if (!std::filesystem::exists(dir) || !std::filesystem::is_directory(dir)) {
        std::println(
                "Manifest directory {} does not exist or is not a directory.",
                dir.string());
        return EXIT_FAILURE;
    }

    process();
    std::println("#! /bin/bash");
    for (const auto& [project, entries] : repos) {
        std::println(R"(echo Inspect {})", project);
        std::println(R"(cd {})", project);
        std::println(R"(tags_created=false)");
        for (auto& entry : entries) {
            std::print(R"X(
if [ ! $(git tag -l "v{}") ]
then
     echo creating tag v{}
     git tag -a "v{}" -m "{} release ({})" {}
     tags_created=true
fi
)X",
                       entry.version,
                       entry.version,
                       entry.version,
                       entry.version,
                       entry.name,
                       entry.sha1);
        }
        std::println(R"X(if [ "$tags_created" = true ]
then
    git push --tags ssh://{}@review.couchbase.org:29418/{}
fi
cd ..
)X",
                     user,
                     project);
    }

    return 0;
}
