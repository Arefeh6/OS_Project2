#include <cerrno>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

int main() {
    int shared_before_fork = 10;

    std::cout << "[Before fork] pid=" << ::getpid()
              << " value=" << shared_before_fork << "\n";

    pid_t pid = ::fork();
    if (pid < 0) {
        std::cerr << "fork() failed\n";
        return 1;
    }

    if (pid == 0) {
        shared_before_fork = 99;
        std::cout << "[Child]       pid=" << ::getpid()
                  << " modified value=" << shared_before_fork << "\n";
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
