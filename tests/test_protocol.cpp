#include "protocol.hpp"

#include <csignal>
#include <cstdint>
#include <iostream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::cerr << "CHECK failed at line " << __LINE__ << ": " #cond "\n"; \
            return 1;                                                            \
        }                                                                        \
    } while (false)

int test_input_path() {
    int fds[2];
    CHECK(::pipe(fds) == 0);

    std::string sent = "/tmp/some folder/input.txt";
    CHECK(ipc::send_input_path(fds[1], sent));
    ::close(fds[1]);

    std::string received;
    CHECK(ipc::recv_input_path(fds[0], received));
    CHECK(received == sent);
    ::close(fds[0]);
    return 0;
}

int test_large_row_array_across_fork() {
    int fds[2];
    CHECK(::pipe(fds) == 0);

    constexpr std::size_t N = 100000;
    pid_t pid = ::fork();
    CHECK(pid >= 0);

    if (pid == 0) {
        ::close(fds[0]);
        ipc::RowArrayMsg msg;
        msg.sequence = 42;
        msg.values.resize(N);
        msg.mask.resize(N);
        for (std::size_t i = 0; i < N; ++i) {
            msg.values[i] = static_cast<double>(i) * 0.125 - 500.0;
            msg.mask[i] = static_cast<std::uint8_t>(i % 2);
        }
        bool ok = ipc::send_row_array(fds[1], msg);
        ::close(fds[1]);
        _exit(ok ? 0 : 1);
    }

    ::close(fds[1]);
    ipc::MsgType type{};
    std::vector<std::uint8_t> payload;
    CHECK(ipc::recv_frame(fds[0], type, payload));
    CHECK(type == ipc::MsgType::ROW_ARRAY);

    ipc::RowArrayMsg decoded;
    CHECK(ipc::decode_row_array(payload, decoded));
    CHECK(decoded.sequence == 42);
    CHECK(decoded.values.size() == N);
    CHECK(decoded.mask.size() == N);
    for (std::size_t i = 0; i < N; ++i) {
        CHECK(decoded.values[i] == static_cast<double>(i) * 0.125 - 500.0);
        CHECK(decoded.mask[i] == static_cast<std::uint8_t>(i % 2));
    }

    ::close(fds[0]);
    int status = 0;
    CHECK(::waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return 0;
}

int test_worker_and_row_result() {
    int fds[2];
    CHECK(::pipe(fds) == 0);

    pid_t pid = ::fork();
    CHECK(pid >= 0);

    if (pid == 0) {
        ::close(fds[0]);
        ipc::WorkerResultMsg wmsg;
        wmsg.chunk_id = 3;
        wmsg.values.assign(44100, 0.75);
        bool ok = ipc::send_worker_result(fds[1], wmsg);
        ::close(fds[1]);
        _exit(ok ? 0 : 1);
    }

    ::close(fds[1]);
    ipc::WorkerResultMsg wout;
    CHECK(ipc::recv_worker_result(fds[0], 44100, wout));
    CHECK(wout.chunk_id == 3);
    CHECK(wout.values.size() == 44100);
    CHECK(wout.values[0] == 0.75);
    CHECK(wout.values[44099] == 0.75);
    ::close(fds[0]);

    int status = 0;
    CHECK(::waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    // Also test RowResultMsg (including 0 chunks), DONE, and ERROR in one pipe.
    int fds2[2];
    CHECK(::pipe(fds2) == 0);

    ipc::RowResultMsg r0{0, 0, 4, {}};
    ipc::RowResultMsg r1{1, 2, 4, {0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8}};
    CHECK(ipc::send_row_result(fds2[1], r0));
    CHECK(ipc::send_row_result(fds2[1], r1));
    CHECK(ipc::send_done(fds2[1], 2));
    CHECK(ipc::send_error(fds2[1], 7, "sample error"));
    ::close(fds2[1]);

    ipc::MsgType t{};
    std::vector<std::uint8_t> p;

    CHECK(ipc::recv_frame(fds2[0], t, p) && t == ipc::MsgType::ROW_RESULT);
    ipc::RowResultMsg r0_out;
    CHECK(ipc::decode_row_result(p, r0_out));
    CHECK(r0_out.sequence == 0 && r0_out.chunk_count == 0 && r0_out.values.empty());

    CHECK(ipc::recv_frame(fds2[0], t, p) && t == ipc::MsgType::ROW_RESULT);
    ipc::RowResultMsg r1_out;
    CHECK(ipc::decode_row_result(p, r1_out));
    CHECK(r1_out.sequence == 1 && r1_out.chunk_count == 2 && r1_out.window_size == 4);
    CHECK(r1_out.values.size() == 8 && r1_out.values[7] == 0.8);

    CHECK(ipc::recv_frame(fds2[0], t, p) && t == ipc::MsgType::DONE);
    ipc::DoneMsg done_out;
    CHECK(ipc::decode_done(p, done_out) && done_out.row_count == 2);

    CHECK(ipc::recv_frame(fds2[0], t, p) && t == ipc::MsgType::ERROR);
    ipc::ErrorMsg err_out;
    CHECK(ipc::decode_error(p, err_out) && err_out.code == 7 && err_out.message == "sample error");

    ::close(fds2[0]);
    return 0;
}

int test_error_cases() {
    // 1. Premature EOF (truncated header/payload)
    int fds[2];
    CHECK(::pipe(fds) == 0);
    ipc::MsgHeader hdr{ipc::PROTOCOL_MAGIC, static_cast<std::uint32_t>(ipc::MsgType::DONE), 8};
    CHECK(ipc::write_all(fds[1], &hdr, sizeof(hdr)));
    std::uint32_t half_payload = 123;
    CHECK(ipc::write_all(fds[1], &half_payload, sizeof(half_payload)));
    ::close(fds[1]);

    ipc::MsgType t{};
    std::vector<std::uint8_t> p;
    CHECK(!ipc::recv_frame(fds[0], t, p));
    ::close(fds[0]);

    // 2. Oversized payload_size rejected before allocation
    int fds2[2];
    CHECK(::pipe(fds2) == 0);
    ipc::MsgHeader bad_hdr{ipc::PROTOCOL_MAGIC, static_cast<std::uint32_t>(ipc::MsgType::ROW_ARRAY),
                           ipc::MAX_PAYLOAD_SIZE + 1};
    CHECK(ipc::write_all(fds2[1], &bad_hdr, sizeof(bad_hdr)));
    ::close(fds2[1]);
    CHECK(!ipc::recv_frame(fds2[0], t, p));
    ::close(fds2[0]);

    // 3. Invalid mask value (not 0 or 1) rejected
    int fds3[2];
    CHECK(::pipe(fds3) == 0);
    ipc::RowArrayMsg bad_mask;
    bad_mask.sequence = 0;
    bad_mask.values = {1.0, 2.0};
    bad_mask.mask = {0, 2};
    CHECK(ipc::send_row_array(fds3[1], bad_mask));
    ::close(fds3[1]);
    CHECK(ipc::recv_frame(fds3[0], t, p));
    ipc::RowArrayMsg decoded;
    CHECK(!ipc::decode_row_array(p, decoded));
    ::close(fds3[0]);

    // 4. Reader closed early (EPIPE handled without crashing)
    int fds4[2];
    CHECK(::pipe(fds4) == 0);
    ::close(fds4[0]);
    CHECK(!ipc::send_input_path(fds4[1], "test.txt"));
    ::close(fds4[1]);

    return 0;
}

int main() {
    std::signal(SIGPIPE, SIG_IGN);

    if (test_input_path() != 0) return 1;
    if (test_large_row_array_across_fork() != 0) return 1;
    if (test_worker_and_row_result() != 0) return 1;
    if (test_error_cases() != 0) return 1;

    std::cout << "All protocol tests passed!\n";
    return 0;
}
