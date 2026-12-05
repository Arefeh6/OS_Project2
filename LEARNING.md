# Learning Report & OS Experiments (LEARNING.md)

## Experiment 1: Memory Isolation After `fork()` (`experiments/exp1_fork_memory.cpp`)
* **Prediction:** Because `fork()` gives parent and child separate virtual address spaces (using Copy-on-Write), modifying a variable inside the child should not affect the value seen by the parent.
* **Observation:** Before `fork()`, the program printed `10`. The child updated the variable to `99` and printed `99`, whereas after `waitpid()` the parent still printed `10`. (The child flushes `std::cout` before `_exit()`, which does not flush stdio buffers.)
* **Explanation:** `fork()` duplicates the process address space logically rather than sharing writable memory pages. Any write in the child triggers Copy-on-Write onto a private physical page, proving why IPC mechanisms such as pipes are required to pass data back to the parent.

## Experiment 2: Missing `EOF` From an Open Write End (`experiments/exp2_missing_eof.cpp`)
* **Prediction:** Even after the child writes its data and closes its write descriptor, if the parent keeps a duplicate write descriptor of the same pipe open, `read()` in the parent will never receive `EOF` and will block indefinitely.
* **Observation:** In `leak` mode, the parent read the `5` bytes `"hello"` and then blocked in `read()` until the program's own 2 s `alarm()` interrupted it (`EINTR`); it reported the missing `EOF` and exited with status `2`. In `fixed` mode (closing the unused write FD in the parent), `read()` returned `0` (`EOF`) immediately and the program exited cleanly.
* **Explanation:** The kernel delivers `EOF` (`read() == 0`) on a pipe only when **zero** open write descriptors remain across all processes.

## Experiment 3: Large Pipe Payload & `waitpid()` Ordering (`experiments/exp3_deadlock_waitpid.cpp`)
* **Prediction:** Because Linux pipe buffers have finite capacity (~64 KB), writing `256 KB` from a child while the parent calls `waitpid()` before draining the pipe will cause a deadlock.
* **Observation:** In `wait_first` mode, the parent hung in `waitpid()` and the child hung in `write()` until the program's own 2 s `alarm()` interrupted `waitpid()` (`EINTR`); it reported the deadlock, drained the pipe, reaped the child and exited with status `2`. In `drain_first` mode, the parent read all `262144` bytes first, observed `EOF`, and then reaped the child cleanly with exit `0`.
* **Explanation:** A child writing more than the pipe capacity sleeps in `write()` until the reader drains space; therefore `Stage 3` must drain worker pipes before calling `waitpid()`.

---

## AI Usage & Verification
* Tool: an AI assistant (Antigravity / Gemini) was used as a step-by-step guide to POSIX process/pipe semantics.
* It helped design the binary IPC framing protocol, `Stage 1–3`, worker batching, the three experiments and the test suite.
* A second assistant (Claude) reviewed the project against the statement; it added the in-program experiment timeouts and the process-level checks of test groups 4, 6 and 8.
* Every suggestion was reviewed against the statement: FD closing table, `EINTR`/partial I/O loops, token regex and range checks, `read`-before-`waitpid` ordering.
* The code compiles in WSL with `g++ -std=c++17 -Wall -Wextra -Wpedantic` and no warnings.
* Correctness is verified by `make test`: protocol unit tests and End-to-End comparison with an independent Python reference (tolerance `1e-6`) under `timeout`.
* Worker count, the `C` limit, real concurrency and cleanup are checked by observing the real process tree in `/proc` during the tests.
* The three experiments were run and their output compared with the predictions above.
