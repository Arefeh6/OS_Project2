#include <cerrno>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>


int main(int argc, char* argv[]) {
    bool leak_write_end = true;
    if (argc >= 2 && std::string(argv[1]) == "fixed") {
        leak_write_end = false;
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
    } else {
        std::cout << "[Parent] Intentionally keeping extra write fd=" << fds[1]
                  << " open; read() will block waiting for EOF...\n"
                  << std::flush;
    }

    char buf[64];
    ssize_t n = 0;
    while (true) {
        n = ::read(fds[0], buf, sizeof(buf));
        if (n > 0) {
            std::cout << "[Parent] Read " << n << " bytes.\n" << std::flush;
        } else if (n == 0) {
            std::cout << "[Parent] Received EOF cleanly!\n";
            break;
        } else if (errno != EINTR) {
            std::cerr << "[Parent] read() error\n";
            break;
        }
    }

    ::close(fds[0]);
    if (leak_write_end) {
        ::close(fds[1]);
    }

    int status = 0;
    ::waitpid(pid, &status, 0);
    return 0;
}
