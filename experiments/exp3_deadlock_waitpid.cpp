// Experiment 3: waitpid() before draining a large pipe response deadlocks.
//
// Usage: ./exp3_deadlock_waitpid [wait_first|drain_first]   (default: wait_first)
//
// The child writes 256 KB (more than the ~64 KB Linux pipe capacity).
// In "wait_first" mode the parent calls waitpid() before reading: the child
// blocks in write() and the parent blocks in waitpid() -> deadlock.
// The deadlock is contained by an in-program timeout: alarm() + a SIGALRM
// handler installed WITHOUT SA_RESTART makes waitpid() return EINTR. The
// parent then reports the deadlock, recovers by draining the pipe (which
// unblocks the child), and reaps the child, so no hang and no zombie remain.

#include <cerrno>
#include <csignal>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr unsigned TIMEOUT_SEC = 2;
constexpr std::size_t PAYLOAD_BYTES = 256 * 1024;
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

// Reads until EOF; returns false on a real read error.
bool drain(int fd, std::size_t& total) {
    char buf[4096];
    while (true) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n > 0) {
            total += static_cast<std::size_t>(n);
        } else if (n == 0) {
            return true;
        } else if (errno != EINTR) {
            return false;
        }
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    bool wait_first = true;
    if (argc >= 2 && std::string(argv[1]) == "drain_first") {
        wait_first = false;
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
        std::vector<char> data(PAYLOAD_BYTES, 'A');
        std::size_t written = 0;
        while (written < data.size()) {
            ssize_t n = ::write(fds[1], data.data() + written, data.size() - written);
            if (n < 0) {
                if (errno == EINTR) continue;
                _exit(1);
            }
            written += static_cast<std::size_t>(n);
        }
        ::close(fds[1]);
        _exit(0);
    }

    ::close(fds[1]);

    int status = 0;
    std::size_t total = 0;
    bool deadlocked = false;

    if (wait_first) {
        std::cout << "[Parent] wait_first: calling waitpid() BEFORE draining the 256 KB pipe...\n"
                  << std::flush;
        ::alarm(TIMEOUT_SEC);
        pid_t r = ::waitpid(pid, &status, 0);
        ::alarm(0);
        if (r < 0 && errno == EINTR && g_timed_out) {
            deadlocked = true;
            std::cout << "[Parent] TIMEOUT after " << TIMEOUT_SEC
                      << "s: deadlock (child stuck in write(), parent stuck in waitpid()).\n"
                      << "[Parent] Recovering: draining the pipe so the child can finish...\n"
                      << std::flush;
        } else {
            std::cout << "[Parent] waitpid() returned without deadlock (unexpected).\n";
        }
        if (!drain(fds[0], total)) {
            std::cerr << "[Parent] read() failed\n";
        }
        if (deadlocked) {
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        }
        ::close(fds[0]);
        std::cout << "[Parent] Drained " << total << " bytes after recovery; child reaped.\n";
        // Exit status documents the observation: 2 = deadlock observed.
        return deadlocked ? 2 : 1;
    }

    std::cout << "[Parent] drain_first: reading the whole pipe before waitpid()...\n" << std::flush;
    if (!drain(fds[0], total)) {
        std::cerr << "[Parent] read() failed\n";
        ::close(fds[0]);
        return 1;
    }
    ::close(fds[0]);
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

    std::cout << "[Parent] Drained " << total << " bytes, then reaped child cleanly.\n";
    return (total == PAYLOAD_BYTES && WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : 1;
}
