#include "stages.hpp"

#include "protocol.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

bool is_valid_numeric_token(const std::string& tok) {
    if (tok.empty()) {
        return false;
    }

    std::size_t i = 0;
    const std::size_t n = tok.size();

    if (tok[i] == '+' || tok[i] == '-') {
        ++i;
        if (i == n) {
            return false;
        }
    }

    auto is_digit = [](char c) {
        return c >= '0' && c <= '9';
    };

    if (is_digit(tok[i])) {
        while (i < n && is_digit(tok[i])) {
            ++i;
        }
        if (i < n && tok[i] == '.') {
            ++i;
            while (i < n && is_digit(tok[i])) {
                ++i;
            }
        }
    } else if (tok[i] == '.') {
        ++i;
        if (i == n || !is_digit(tok[i])) {
            return false;
        }
        while (i < n && is_digit(tok[i])) {
            ++i;
        }
    } else {
        return false;
    }

    if (i < n && (tok[i] == 'e' || tok[i] == 'E')) {
        ++i;
        if (i < n && (tok[i] == '+' || tok[i] == '-')) {
            ++i;
        }
        if (i == n || !is_digit(tok[i])) {
            return false;
        }
        while (i < n && is_digit(tok[i])) {
            ++i;
        }
    }

    return i == n;
}

bool parse_numeric_token(const std::string& tok, double& out) {
    if (!is_valid_numeric_token(tok)) {
        return false;
    }
    errno = 0;
    char* endptr = nullptr;
    double val = std::strtod(tok.c_str(), &endptr);
    if (errno == ERANGE || endptr != tok.c_str() + tok.size()) {
        return false;
    }
    if (!std::isfinite(val) || std::abs(val) > 1e100) {
        return false;
    }
    out = val;
    return true;
}

std::vector<double> repair_window(const double* vals, const std::uint8_t* mask, std::size_t w) {
    std::vector<double> out(vals, vals + w);

    for (std::size_t i = 0; i < w; ++i) {
        if (mask[i] == 0) {
            continue;
        }

        bool has_left = false;
        std::size_t left_idx = 0;
        for (std::size_t j = i; j > 0; --j) {
            if (mask[j - 1] == 0) {
                has_left = true;
                left_idx = j - 1;
                break;
            }
        }

        bool has_right = false;
        std::size_t right_idx = 0;
        for (std::size_t j = i + 1; j < w; ++j) {
            if (mask[j] == 0) {
                has_right = true;
                right_idx = j;
                break;
            }
        }

        if (has_left && has_right) {
            out[i] = 0.5 * (vals[left_idx] + vals[right_idx]);
        } else if (has_left) {
            out[i] = vals[left_idx];
        } else if (has_right) {
            out[i] = vals[right_idx];
        } else {
            out[i] = 0.0;
        }
    }

    return out;
}

bool wait_child(pid_t pid, int& status) {
    while (true) {
        pid_t r = ::waitpid(pid, &status, 0);
        if (r == pid) {
            return true;
        }
        if (r < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
}

} 

int run_stage1(int path_read_fd, int to_stage2_fd) {
    std::string input_path;
    if (!ipc::recv_input_path(path_read_fd, input_path)) {
        std::cerr << "Stage 1 error: failed to receive input path from main.\n";
        ::close(path_read_fd);
        ipc::send_error(to_stage2_fd, 1, "Stage 1 failed to receive input path");
        ::close(to_stage2_fd);
        return 1;
    }
    ::close(path_read_fd);

    std::ifstream infile(input_path);
    if (!infile.is_open()) {
        std::string msg = "Stage 1 error: cannot open input file: " + input_path;
        std::cerr << msg << "\n";
        ipc::send_error(to_stage2_fd, 1, msg);
        ::close(to_stage2_fd);
        return 1;
    }

    std::string line;
    std::size_t physical_line = 0;
    std::uint64_t sequence = 0;

    while (std::getline(infile, line)) {
        ++physical_line;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }

        std::vector<double> values;
        std::size_t pos = 0;
        const std::size_t len = line.size();

        while (pos < len) {
            while (pos < len && (line[pos] == ' ' || line[pos] == '\t')) {
                ++pos;
            }
            if (pos >= len) {
                break;
            }
            std::size_t start = pos;
            while (pos < len && line[pos] != ' ' && line[pos] != '\t') {
                ++pos;
            }

            if (values.size() >= ipc::MAX_SAMPLES_PER_ROW) {
                std::string msg = "Stage 1 error at line " + std::to_string(physical_line) +
                                  ": more than 100000 samples in a row";
                std::cerr << msg << "\n";
                ipc::send_error(to_stage2_fd, 1, msg);
                ::close(to_stage2_fd);
                return 1;
            }

            std::string tok = line.substr(start, pos - start);
            double val = 0.0;
            if (!parse_numeric_token(tok, val)) {
                std::string msg = "Stage 1 error at line " + std::to_string(physical_line) +
                                  ": invalid or out-of-range numeric token '" + tok + "'";
                std::cerr << msg << "\n";
                ipc::send_error(to_stage2_fd, 1, msg);
                ::close(to_stage2_fd);
                return 1;
            }
            values.push_back(val);
        }

        if (values.empty()) {
            continue;
        }

        const std::size_t n = values.size();
        std::vector<std::uint8_t> mask(n, 0);

        if (n >= 50) {
            std::vector<double> sorted = values;
            std::sort(sorted.begin(), sorted.end());

            const std::size_t lower_index = (n - 1) / 50;
            const std::size_t upper_index = (49 * (n - 1) + 49) / 50;
            const double lower_thresh = sorted[lower_index];
            const double upper_thresh = sorted[upper_index];

            for (std::size_t i = 0; i < n; ++i) {
                if (values[i] < lower_thresh || values[i] > upper_thresh) {
                    mask[i] = 1;
                }
            }
        }

        ipc::RowArrayMsg msg;
        msg.sequence = sequence;
        msg.values = std::move(values);
        msg.mask = std::move(mask);
        if (!ipc::send_row_array(to_stage2_fd, msg)) {
            std::cerr << "Stage 1 error: failed to send row " << sequence << " to Stage 2.\n";
            ::close(to_stage2_fd);
            return 1;
        }
        ++sequence;
    }

    if (infile.bad()) {
        std::string msg = "Stage 1 error: I/O error reading input file at line " +
                          std::to_string(physical_line);
        std::cerr << msg << "\n";
        ipc::send_error(to_stage2_fd, 1, msg);
        ::close(to_stage2_fd);
        return 1;
    }

    if (!ipc::send_done(to_stage2_fd, sequence)) {
        std::cerr << "Stage 1 error: failed to send DONE to Stage 2.\n";
        ::close(to_stage2_fd);
        return 1;
    }

    ::close(to_stage2_fd);
    return 0;
}

int run_stage2(int from_stage1_fd, int to_stage3_fd) {
    std::uint64_t received_rows = 0;

    while (true) {
        ipc::MsgType type{};
        std::vector<std::uint8_t> payload;
        if (!ipc::recv_frame(from_stage1_fd, type, payload)) {
            std::cerr << "Stage 2 error: premature EOF or corrupted frame from Stage 1.\n";
            ::close(from_stage1_fd);
            ipc::send_error(to_stage3_fd, 1, "Stage 2 premature EOF from Stage 1");
            ::close(to_stage3_fd);
            return 1;
        }

        if (type == ipc::MsgType::ERROR) {
            ipc::ErrorMsg err;
            if (ipc::decode_error(payload, err)) {
                ipc::send_error(to_stage3_fd, err.code, err.message);
            } else {
                ipc::send_error(to_stage3_fd, 1, "Stage 2 received malformed error from Stage 1");
            }
            ::close(from_stage1_fd);
            ::close(to_stage3_fd);
            return 1;
        }

        if (type == ipc::MsgType::DONE) {
            ipc::DoneMsg done;
            if (!ipc::decode_done(payload, done) || done.row_count != received_rows) {
                std::cerr << "Stage 2 error: row count mismatch on DONE.\n";
                ipc::send_error(to_stage3_fd, 1, "Stage 2 row count mismatch");
                ::close(from_stage1_fd);
                ::close(to_stage3_fd);
                return 1;
            }
            if (!ipc::send_done(to_stage3_fd, received_rows)) {
                std::cerr << "Stage 2 error: failed to send DONE to Stage 3.\n";
                ::close(from_stage1_fd);
                ::close(to_stage3_fd);
                return 1;
            }
            ::close(from_stage1_fd);
            ::close(to_stage3_fd);
            return 0;
        }

        if (type != ipc::MsgType::ROW_ARRAY) {
            std::cerr << "Stage 2 error: unexpected message type from Stage 1.\n";
            ipc::send_error(to_stage3_fd, 1, "Stage 2 unexpected message type");
            ::close(from_stage1_fd);
            ::close(to_stage3_fd);
            return 1;
        }

        ipc::RowArrayMsg msg;
        if (!ipc::decode_row_array(payload, msg) || msg.sequence != received_rows) {
            std::cerr << "Stage 2 error: invalid ROW_ARRAY payload or sequence mismatch.\n";
            ipc::send_error(to_stage3_fd, 1, "Stage 2 invalid ROW_ARRAY");
            ::close(from_stage1_fd);
            ::close(to_stage3_fd);
            return 1;
        }

        const auto minmax = std::minmax_element(msg.values.begin(), msg.values.end());
        const double a = *minmax.first;
        const double b = *minmax.second;

        if (a == b) {
            std::fill(msg.values.begin(), msg.values.end(), 0.0);
        } else {
            const double range = b - a;
            for (double& v : msg.values) {
                double y = (v - a) / range;
                if (!std::isfinite(y)) {
                    std::cerr << "Stage 2 error: non-finite normalized value.\n";
                    ipc::send_error(to_stage3_fd, 1, "Stage 2 non-finite normalized value");
                    ::close(from_stage1_fd);
                    ::close(to_stage3_fd);
                    return 1;
                }
                if (y < 0.0) {
                    if (y >= -1e-12) {
                        y = 0.0;
                    } else {
                        std::cerr << "Stage 2 error: normalized value below -1e-12.\n";
                        ipc::send_error(to_stage3_fd, 1, "Stage 2 normalization out of bounds");
                        ::close(from_stage1_fd);
                        ::close(to_stage3_fd);
                        return 1;
                    }
                } else if (y > 1.0) {
                    if (y <= 1.0 + 1e-12) {
                        y = 1.0;
                    } else {
                        std::cerr << "Stage 2 error: normalized value above 1 + 1e-12.\n";
                        ipc::send_error(to_stage3_fd, 1, "Stage 2 normalization out of bounds");
                        ::close(from_stage1_fd);
                        ::close(to_stage3_fd);
                        return 1;
                    }
                }
                if (y == 0.0) {
                    y = 0.0;
                }
                v = y;
            }
        }

        if (!ipc::send_row_array(to_stage3_fd, msg)) {
            std::cerr << "Stage 2 error: failed to send normalized row to Stage 3.\n";
            ::close(from_stage1_fd);
            ::close(to_stage3_fd);
            return 1;
        }

        ++received_rows;
    }
}

int run_stage3(int from_stage2_fd, int to_main_fd,
               std::size_t window_size, unsigned worker_limit) {
    if (window_size < 2 || window_size > 44100 || worker_limit < 1 || worker_limit > 4) {
        std::cerr << "Stage 3 error: invalid window_size or worker_limit.\n";
        ipc::send_error(to_main_fd, 1, "Stage 3 invalid configuration");
        ::close(from_stage2_fd);
        ::close(to_main_fd);
        return 1;
    }

    std::uint64_t received_rows = 0;

    while (true) {
        ipc::MsgType type{};
        std::vector<std::uint8_t> payload;
        if (!ipc::recv_frame(from_stage2_fd, type, payload)) {
            std::cerr << "Stage 3 error: premature EOF or corrupted frame from Stage 2.\n";
            ::close(from_stage2_fd);
            ipc::send_error(to_main_fd, 1, "Stage 3 premature EOF from Stage 2");
            ::close(to_main_fd);
            return 1;
        }

        if (type == ipc::MsgType::ERROR) {
            ipc::ErrorMsg err;
            if (ipc::decode_error(payload, err)) {
                ipc::send_error(to_main_fd, err.code, err.message);
            } else {
                ipc::send_error(to_main_fd, 1, "Stage 3 received malformed error from Stage 2");
            }
            ::close(from_stage2_fd);
            ::close(to_main_fd);
            return 1;
        }

        if (type == ipc::MsgType::DONE) {
            ipc::DoneMsg done;
            if (!ipc::decode_done(payload, done) || done.row_count != received_rows) {
                std::cerr << "Stage 3 error: row count mismatch on DONE.\n";
                ipc::send_error(to_main_fd, 1, "Stage 3 row count mismatch");
                ::close(from_stage2_fd);
                ::close(to_main_fd);
                return 1;
            }
            if (!ipc::send_done(to_main_fd, received_rows)) {
                std::cerr << "Stage 3 error: failed to send DONE to main.\n";
                ::close(from_stage2_fd);
                ::close(to_main_fd);
                return 1;
            }
            ::close(from_stage2_fd);
            ::close(to_main_fd);
            return 0;
        }

        if (type != ipc::MsgType::ROW_ARRAY) {
            std::cerr << "Stage 3 error: unexpected message type from Stage 2.\n";
            ipc::send_error(to_main_fd, 1, "Stage 3 unexpected message type");
            ::close(from_stage2_fd);
            ::close(to_main_fd);
            return 1;
        }

        ipc::RowArrayMsg msg;
        if (!ipc::decode_row_array(payload, msg) || msg.sequence != received_rows) {
            std::cerr << "Stage 3 error: invalid ROW_ARRAY payload or sequence mismatch.\n";
            ipc::send_error(to_main_fd, 1, "Stage 3 invalid ROW_ARRAY");
            ::close(from_stage2_fd);
            ::close(to_main_fd);
            return 1;
        }

        const std::size_t n = msg.values.size();
        const std::size_t chunk_count = n / window_size;

        ipc::RowResultMsg row_res;
        row_res.sequence = msg.sequence;
        row_res.chunk_count = static_cast<std::uint64_t>(chunk_count);
        row_res.window_size = static_cast<std::uint64_t>(window_size);
        row_res.values.resize(chunk_count * window_size);

        struct WorkerChild {
            pid_t pid;
            int read_fd;
            std::size_t chunk_id;
        };

        for (std::size_t batch_start = 0; batch_start < chunk_count;
             batch_start += static_cast<std::size_t>(worker_limit)) {
            const std::size_t batch_end =
                std::min(chunk_count, batch_start + static_cast<std::size_t>(worker_limit));

            std::vector<WorkerChild> children;
            children.reserve(batch_end - batch_start);
            bool spawn_ok = true;

            for (std::size_t chunk_id = batch_start; chunk_id < batch_end; ++chunk_id) {
                int wpipe[2];
                if (::pipe(wpipe) != 0) {
                    std::cerr << "Stage 3 error: pipe() failed for worker.\n";
                    spawn_ok = false;
                    break;
                }

                pid_t pid = ::fork();
                if (pid < 0) {
                    std::cerr << "Stage 3 error: fork() failed for worker.\n";
                    ::close(wpipe[0]);
                    ::close(wpipe[1]);
                    spawn_ok = false;
                    break;
                }

                if (pid == 0) {
                    ::close(wpipe[0]);
                    ::close(from_stage2_fd);
                    ::close(to_main_fd);
                    for (const auto& prev : children) {
                        ::close(prev.read_fd);
                    }

                    const std::size_t offset = chunk_id * window_size;
                    ipc::WorkerResultMsg wmsg;
                    wmsg.chunk_id = static_cast<std::uint64_t>(chunk_id);
                    wmsg.values = repair_window(msg.values.data() + offset,
                                                msg.mask.data() + offset, window_size);
                    bool ok = ipc::send_worker_result(wpipe[1], wmsg);
                    ::close(wpipe[1]);
                    _exit(ok ? 0 : 1);
                }

                ::close(wpipe[1]);
                children.push_back({pid, wpipe[0], chunk_id});
            }

            bool batch_ok = spawn_ok;
            for (const auto& c : children) {
                ipc::WorkerResultMsg wres;
                if (!ipc::recv_worker_result(c.read_fd, window_size, wres) ||
                    wres.chunk_id != static_cast<std::uint64_t>(c.chunk_id)) {
                    std::cerr << "Stage 3 error: failed to receive valid response from worker "
                              << c.chunk_id << ".\n";
                    batch_ok = false;
                } else if (batch_ok) {
                    std::copy(wres.values.begin(), wres.values.end(),
                              row_res.values.begin() +
                                  static_cast<std::ptrdiff_t>(c.chunk_id * window_size));
                }
                ::close(c.read_fd);
            }

            for (const auto& c : children) {
                int status = 0;
                if (!wait_child(c.pid, status) || !WIFEXITED(status) ||
                    WEXITSTATUS(status) != 0) {
                    std::cerr << "Stage 3 error: worker " << c.chunk_id
                              << " exited abnormally or failed.\n";
                    batch_ok = false;
                }
            }

            if (!batch_ok) {
                ipc::send_error(to_main_fd, 1, "Stage 3 worker execution failed");
                ::close(from_stage2_fd);
                ::close(to_main_fd);
                return 1;
            }
        }

        if (!ipc::send_row_result(to_main_fd, row_res)) {
            std::cerr << "Stage 3 error: failed to send row result to main.\n";
            ::close(from_stage2_fd);
            ::close(to_main_fd);
            return 1;
        }

        ++received_rows;
    }
}
