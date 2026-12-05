# Learning Report & OS Experiments (LEARNING.md)

## Experiment 1: Memory Isolation After `fork()` (`experiments/exp1_fork_memory.cpp`)
* **Prediction:** Because `fork()` gives parent and child separate virtual address spaces (using Copy-on-Write), modifying a variable inside the child should not affect the value seen by the parent.
* **Observation:** Before `fork()`, the program printed `10`. The child updated the variable to `99` and printed `99`, whereas after `waitpid()` the parent still printed `10`.
* **Explanation:** `fork()` duplicates the process address space logically rather than sharing writable memory pages. Any write in the child triggers Copy-on-Write onto a private physical page, proving why IPC mechanisms such as pipes are required to pass data back to the parent.

## Experiment 2: Missing `EOF` From an Open Write End (`experiments/exp2_missing_eof.cpp`)
* **Prediction:** Even after the child writes its data and closes its write descriptor, if the parent keeps a duplicate write descriptor of the same pipe open, `read()` in the parent will never receive `EOF` and will block indefinitely.
* **Observation:** In `leak` mode, the parent read the `5` bytes `"hello"` and then blocked in `read()` until `timeout 2s` terminated it with exit status `124`. In `fixed` mode (closing the unused write FD in the parent), `read()` returned `0` (`EOF`) immediately and the program exited cleanly.
* **Explanation:** The kernel delivers `EOF` (`read() == 0`) on a pipe only when **zero** open write descriptors remain across all processes.

## Experiment 3: Large Pipe Payload & `waitpid()` Ordering (`experiments/exp3_deadlock_waitpid.cpp`)
* **Prediction:** Because Linux pipe buffers have finite capacity (~64 KB), writing `256 KB` from a child while the parent calls `waitpid()` before draining the pipe will cause a deadlock.
* **Observation:** In `wait_first` mode, the parent hung in `waitpid()` and the child hung in `write()` until `timeout 2s` killed it (exit status `124`). In `drain_first` mode, the parent read all `262144` bytes first, observed `EOF`, and then reaped the child cleanly with exit `0`.
* **Explanation:** A child writing more than the pipe capacity sleeps in `write()` until the reader drains space; therefore `Stage 3` must drain worker pipes before calling `waitpid()`.

---

## AI Usage & Verification
An AI assistant (Antigravity / Gemini) was used as a step-by-step guide to understand POSIX process/pipe semantics, design the binary IPC framing protocol, structure `Stage 1–3` and worker batching, write the three OS experiments, and build the automated test suite.
All generated code and design decisions—specifically FD closing tables, `EINTR`/`partial I/O` loops, token regex/range checks, and `read`-before-`waitpid` ordering—were reviewed and compiled in WSL under `g++ -std=c++17 -Wall -Wextra -Wpedantic` with zero warnings.
Correctness was verified by running `tests/test_protocol.cpp`, comparing End-to-End outputs across all eight mandatory test groups and `input.txt` against an independent Python reference implementation (`tests/run_tests.py`, tolerance `1e-6`) under `timeout`, and running all three experiments in WSL.
