#include <cerrno>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

int main() {
    int shared_before_fork = 10;

    // Flush BEFORE fork(): otherwise the buffered line is copied into the
    // child's stdio buffer too and could be printed twice.
    std::cout << "[Before fork] pid=" << ::getpid()
              << " value=" << shared_before_fork << "\n" << std::flush;

    pid_t pid = ::fork();
    if (pid < 0) {
        std::cerr << "fork() failed\n";
        return 1;
    }

    if (pid == 0) {
        shared_before_fork = 99;
        std::cout << "[Child]       pid=" << ::getpid()
                  << " modified value=" << shared_before_fork << "\n";
        // _exit() does not flush stdio buffers; without this flush the line is
        // lost whenever stdout is a pipe or file (it is not line-buffered then).
        std::cout.flush();
        _exit(0);
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            std::cerr << "waitpid() failed\n";
            return 1;
        }
    }

    std::cout << "[Parent]      pid=" << ::getpid()
              << " observed value=" << shared_before_fork << "\n";
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : 1;
}
