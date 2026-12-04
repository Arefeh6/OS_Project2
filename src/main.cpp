#include "stages.hpp"

#include <cctype>
#include <cstddef>
#include <iostream>
#include <string>

struct Config {
    std::string input_path;
    std::size_t window_size = 44100;
    unsigned worker_limit = 4;
};

bool parse_strict_uint(const char* str, unsigned long min_val, unsigned long max_val,
                       unsigned long& out) {
    if (str == nullptr || str[0] == '\0') {
        return false;
    }

    unsigned long val = 0;
    for (std::size_t i = 0; str[i] != '\0'; ++i) {
        unsigned char ch = static_cast<unsigned char>(str[i]);
        if (!std::isdigit(ch)) {
            return false;
        }
        unsigned long digit = static_cast<unsigned long>(ch - '0');
        if (digit > max_val || val > (max_val - digit) / 10) {
            return false;
        }
        val = val * 10 + digit;
    }

    if (val < min_val || val > max_val) {
        return false;
    }

    out = val;
    return true;
}

bool parse_args(int argc, char* argv[], Config& cfg) {
    if (argc < 2 || argc > 4) {
        std::cerr << "Usage: " << (argc > 0 ? argv[0] : "./os_project2")
                  << " <input_path> [window_size] [worker_limit]\n";
        return false;
    }

    cfg.input_path = argv[1];
    if (cfg.input_path.empty()) {
        std::cerr << "Error: input_path cannot be empty.\n";
        return false;
    }

    if (argc >= 3) {
        unsigned long w_val = 0;
        if (!parse_strict_uint(argv[2], 2, 44100, w_val)) {
            std::cerr << "Error: window_size W must be an integer in [2, 44100].\n";
            return false;
        }
        cfg.window_size = static_cast<std::size_t>(w_val);
    }

    if (argc == 4) {
        unsigned long c_val = 0;
        if (!parse_strict_uint(argv[3], 1, 4, c_val)) {
            std::cerr << "Error: worker_limit C must be an integer in [1, 4].\n";
            return false;
        }
        cfg.worker_limit = static_cast<unsigned>(c_val);
    }

    return true;
}

int main(int argc, char* argv[]) {
    Config cfg;
    if (!parse_args(argc, argv, cfg)) {
        return 1;
    }

    std::cerr << "Parsed config -> path=\"" << cfg.input_path
              << "\", W=" << cfg.window_size
              << ", C=" << cfg.worker_limit << "\n";
    return 0;
}