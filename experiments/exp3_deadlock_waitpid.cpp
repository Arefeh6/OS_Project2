#include <cerrno>
#include <iostream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>


int main(int argc, char* argv[]) {
    bool wait_first = true;
    if (argc >= 2 && std::string(argv[1]) == "drain_first") {
        wait_first = false;
    }

    constexpr std::size_t PAYLOAD_BYTES = 256 * 1024;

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

    if (wait_first) {
        std::cout << "[Parent] Calling waitpid() BEFORE draining 256 KB pipe (expect deadlock)...\n"
                  << std::flush;
        int status = 0;
        ::waitpid(pid, &status, 0);
        ::close(fds[0]);
        return 0;
    }

    std::size_t total = 0;
    char buf[4096];
    while (true) {
        ssize_t n = ::read(fds[0], buf, sizeof(buf));
        if (n > 0) {
            total += static_cast<std::size_t>(n);
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            std::cerr << "[Parent] read() failed\n";
            ::close(fds[0]);
            return 1;
        }
    }
    ::close(fds[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

    std::cout << "[Parent] Drained " << total << " bytes, then reaped child cleanly.\n";
    return (total == PAYLOAD_BYTES && WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : 1;
}
