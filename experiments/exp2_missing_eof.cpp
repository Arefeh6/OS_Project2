// Experiment 2: a leftover write end prevents EOF on a pipe.
//
// Usage: ./exp2_missing_eof [leak|fixed]   (default: leak)
//
// The hang-prone "leak" mode is contained by an in-program timeout:
// alarm() raises SIGALRM after TIMEOUT_SEC seconds, and because the handler is
// installed WITHOUT SA_RESTART, the blocked read() returns -1 with EINTR.
// The program then reports the missing EOF and exits cleanly (no external
// `timeout` command needed, no hang, child reaped).

#include <cerrno>
#include <csignal>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

namespace {

constexpr unsigned TIMEOUT_SEC = 2;
volatile sig_atomic_t g_timed_out = 0;

void on_alarm(int) { g_timed_out = 1; }

bool install_alarm_handler() {
    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_alarm;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;  // no SA_RESTART: blocking syscalls fail with EINTR
    return ::sigaction(SIGALRM, &sa, nullptr) == 0;
}

}  // namespace

int main(int argc, char* argv[]) {
    bool leak_write_end = true;
    if (argc >= 2 && std::string(argv[1]) == "fixed") {
        leak_write_end = false;
    }

    if (!install_alarm_handler()) {
        std::cerr << "sigaction() failed\n";
        return 1;
    }

    int fds[2];
    if (::pipe(fds) != 0) {
        std::cerr << "pipe() failed\n";
        return 1;
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        std::cerr << "fork() failed\n";
        return 1;
    }

    if (pid == 0) {
        ::close(fds[0]);
        const char* msg = "hello";
        const std::size_t msg_len = std::strlen(msg);
        const ssize_t nw = ::write(fds[1], msg, msg_len);
        ::close(fds[1]);
        _exit(nw == static_cast<ssize_t>(msg_len) ? 0 : 1);
    }

    if (!leak_write_end) {
        ::close(fds[1]);
        std::cout << "[Parent] fixed mode: closed my copy of the write end.\n" << std::flush;
    } else {
        std::cout << "[Parent] leak mode: keeping extra write fd=" << fds[1]
                  << " open; read() should block waiting for EOF...\n"
                  << std::flush;
    }

    ::alarm(TIMEOUT_SEC);

    bool got_eof = false;
    char buf[64];
    while (true) {
        ssize_t n = ::read(fds[0], buf, sizeof(buf));
        if (n > 0) {
            std::cout << "[Parent] Read " << n << " bytes.\n" << std::flush;
        } else if (n == 0) {
            got_eof = true;
            std::cout << "[Parent] Received EOF cleanly.\n";
            break;
        } else if (errno == EINTR && g_timed_out) {
            std::cout << "[Parent] TIMEOUT after " << TIMEOUT_SEC
                      << "s: no EOF, because a write end (mine) is still open.\n";
            break;
        } else if (errno != EINTR) {
            std::cerr << "[Parent] read() error\n";
            break;
        }
    }
    ::alarm(0);

    ::close(fds[0]);
    if (leak_write_end) {
        ::close(fds[1]);
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

    // Exit status documents the observation: 0 = EOF seen, 2 = EOF missing (timed out).
    return got_eof ? 0 : 2;
}
