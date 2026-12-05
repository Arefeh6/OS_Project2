#include "protocol.hpp"
#include "stages.hpp"

#include <cctype>
#include <cerrno>
#include <clocale>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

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

void close_pipe(int fds[2]) {
    if (fds[0] >= 0) {
        ::close(fds[0]);
        fds[0] = -1;
    }
    if (fds[1] >= 0) {
        ::close(fds[1]);
        fds[1] = -1;
    }
}

bool wait_stage(pid_t pid, const char* name) {
    if (pid <= 0) {
        return false;
    }
    int status = 0;
    while (true) {
        pid_t r = ::waitpid(pid, &status, 0);
        if (r == pid) {
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                return true;
            }
            std::cerr << "Main error: " << name << " exited with non-zero status.\n";
            return false;
        }
        if (r < 0 && errno == EINTR) {
            continue;
        }
        std::cerr << "Main error: waitpid failed for " << name << ".\n";
        return false;
    }
}

bool write_row_output(std::FILE* out, const ipc::RowResultMsg& row) {
    if (std::fprintf(out, "ROW %llu %llu\n",
                     static_cast<unsigned long long>(row.sequence),
                     static_cast<unsigned long long>(row.chunk_count)) < 0) {
        return false;
    }

    const std::size_t w = static_cast<std::size_t>(row.window_size);
    for (std::uint64_t c = 0; c < row.chunk_count; ++c) {
        if (std::fprintf(out, "CHUNK %llu", static_cast<unsigned long long>(c)) < 0) {
            return false;
        }
        const std::size_t base = static_cast<std::size_t>(c) * w;
        for (std::size_t i = 0; i < w; ++i) {
            double val = row.values[base + i];
            if (val == 0.0) {
                val = 0.0;
            }
            if (std::fprintf(out, " %.6f", val) < 0) {
                return false;
            }
        }
        if (std::fputc('\n', out) == EOF) {
            return false;
        }
    }
    return true;
}

} 

int main(int argc, char* argv[]) {
    std::setlocale(LC_ALL, "C");
    std::signal(SIGPIPE, SIG_IGN);

    Config cfg;
    if (!parse_args(argc, argv, cfg)) {
        return 1;
    }

    int p_main_s1[2] = {-1, -1};
    int p_s1_s2[2] = {-1, -1};
    int p_s2_s3[2] = {-1, -1};
    int p_s3_main[2] = {-1, -1};

    if (::pipe(p_main_s1) != 0 || ::pipe(p_s1_s2) != 0 ||
        ::pipe(p_s2_s3) != 0 || ::pipe(p_s3_main) != 0) {
        std::cerr << "Main error: failed to create pipes.\n";
        close_pipe(p_main_s1);
        close_pipe(p_s1_s2);
        close_pipe(p_s2_s3);
        close_pipe(p_s3_main);
        return 1;
    }

    pid_t pid_s1 = ::fork();
    if (pid_s1 < 0) {
        std::cerr << "Main error: fork failed for Stage 1.\n";
        close_pipe(p_main_s1);
        close_pipe(p_s1_s2);
        close_pipe(p_s2_s3);
        close_pipe(p_s3_main);
        return 1;
    }
    if (pid_s1 == 0) {
        ::close(p_main_s1[1]);
        ::close(p_s1_s2[0]);
        close_pipe(p_s2_s3);
        close_pipe(p_s3_main);
        int rc = run_stage1(p_main_s1[0], p_s1_s2[1]);
        _exit(rc);
    }

    pid_t pid_s2 = ::fork();
    if (pid_s2 < 0) {
        std::cerr << "Main error: fork failed for Stage 2.\n";
        close_pipe(p_main_s1);
        close_pipe(p_s1_s2);
        close_pipe(p_s2_s3);
        close_pipe(p_s3_main);
        wait_stage(pid_s1, "Stage 1");
        return 1;
    }
    if (pid_s2 == 0) {
        close_pipe(p_main_s1);
        ::close(p_s1_s2[1]);
        ::close(p_s2_s3[0]);
        close_pipe(p_s3_main);
        int rc = run_stage2(p_s1_s2[0], p_s2_s3[1]);
        _exit(rc);
    }

    pid_t pid_s3 = ::fork();
    if (pid_s3 < 0) {
        std::cerr << "Main error: fork failed for Stage 3.\n";
        close_pipe(p_main_s1);
        close_pipe(p_s1_s2);
        close_pipe(p_s2_s3);
        close_pipe(p_s3_main);
        wait_stage(pid_s1, "Stage 1");
        wait_stage(pid_s2, "Stage 2");
        return 1;
    }
    if (pid_s3 == 0) {
        close_pipe(p_main_s1);
        close_pipe(p_s1_s2);
        ::close(p_s2_s3[1]);
        ::close(p_s3_main[0]);
        int rc = run_stage3(p_s2_s3[0], p_s3_main[1], cfg.window_size, cfg.worker_limit);
        _exit(rc);
    }

    ::close(p_main_s1[0]);
    close_pipe(p_s1_s2);
    close_pipe(p_s2_s3);
    ::close(p_s3_main[1]);

    const std::string tmp_path =
        "output.txt.tmp." + std::to_string(static_cast<long>(::getpid()));
    std::FILE* out = std::fopen(tmp_path.c_str(), "wb");
    if (out == nullptr) {
        std::cerr << "Main error: failed to create temporary output file.\n";
        ::close(p_main_s1[1]);
        ::close(p_s3_main[0]);
        wait_stage(pid_s1, "Stage 1");
        wait_stage(pid_s2, "Stage 2");
        wait_stage(pid_s3, "Stage 3");
        return 1;
    }

    bool pipeline_ok = ipc::send_input_path(p_main_s1[1], cfg.input_path);
    if (!pipeline_ok) {
        std::cerr << "Main error: failed to send input path to Stage 1.\n";
    }
    ::close(p_main_s1[1]);

    std::uint64_t expected_seq = 0;
    bool got_done = false;

    while (pipeline_ok) {
        ipc::MsgType type{};
        std::vector<std::uint8_t> payload;
        if (!ipc::recv_frame(p_s3_main[0], type, payload)) {
            std::cerr << "Main error: premature EOF or corrupted frame from Stage 3.\n";
            pipeline_ok = false;
            break;
        }

        if (type == ipc::MsgType::ROW_RESULT) {
            ipc::RowResultMsg row;
            if (!ipc::decode_row_result(payload, row) ||
                row.sequence != expected_seq ||
                row.window_size != static_cast<std::uint64_t>(cfg.window_size)) {
                std::cerr << "Main error: invalid ROW_RESULT or sequence mismatch.\n";
                pipeline_ok = false;
                break;
            }
            if (!write_row_output(out, row)) {
                std::cerr << "Main error: failed to write to temporary output file.\n";
                pipeline_ok = false;
                break;
            }
            ++expected_seq;
        } else if (type == ipc::MsgType::DONE) {
            ipc::DoneMsg done;
            if (!ipc::decode_done(payload, done) || done.row_count != expected_seq) {
                std::cerr << "Main error: row count mismatch on DONE message.\n";
                pipeline_ok = false;
            } else {
                got_done = true;
            }
            break;
        } else if (type == ipc::MsgType::ERROR) {
            ipc::ErrorMsg err;
            if (ipc::decode_error(payload, err)) {
                std::cerr << "Pipeline error (" << err.code << "): " << err.message << "\n";
            } else {
                std::cerr << "Pipeline error: malformed error message.\n";
            }
            pipeline_ok = false;
            break;
        } else {
            std::cerr << "Main error: unexpected message type from Stage 3.\n";
            pipeline_ok = false;
            break;
        }
    }

    ::close(p_s3_main[0]);

    if (std::fflush(out) != 0 || std::ferror(out) != 0) {
        std::cerr << "Main error: failed flushing temporary output file.\n";
        pipeline_ok = false;
    }
    if (std::fclose(out) != 0) {
        std::cerr << "Main error: failed closing temporary output file.\n";
        pipeline_ok = false;
    }

    const bool s1_ok = wait_stage(pid_s1, "Stage 1");
    const bool s2_ok = wait_stage(pid_s2, "Stage 2");
    const bool s3_ok = wait_stage(pid_s3, "Stage 3");

    if (pipeline_ok && got_done && s1_ok && s2_ok && s3_ok) {
        if (std::rename(tmp_path.c_str(), "output.txt") != 0) {
            std::cerr << "Main error: failed to rename temporary file to output.txt.\n";
            std::remove(tmp_path.c_str());
            return 1;
        }
        return 0;
    }

    std::remove(tmp_path.c_str());
    return 1;
}
