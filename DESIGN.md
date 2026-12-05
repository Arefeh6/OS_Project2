# System Design (DESIGN.md)

## 1. Process Tree & Communication Channels
`main` creates four unnamed, unidirectional pipes before the first `fork()` and spawns three direct sibling children (`Stage 1`, `Stage 2`, `Stage 3`). Workers are forked exclusively by `Stage 3`, and each worker replies over its own private pipe:

```text
main
 ├── Stage 1: Input parsing, validation, percentile outlier detection
 ├── Stage 2: Row-wide Min–Max normalization
 └── Stage 3: Windowing (K = n / W), worker scheduling & chunk ordering
      ├── Worker 0 (window 0) ──(private pipe)──▶ Stage 3
      └── Worker j (window j) ──(private pipe)──▶ Stage 3
```

## 2. File Descriptor Table
Each process closes all unused pipe ends immediately after `fork()` so that `EOF` propagates reliably and unrelated `write` ends never leak:

| Process | Kept Open FDs | Closed Immediately |
|---|---|---|
| `main` | `p_main_s1[1]`, `p_s3_main[0]` | `p_main_s1[0]`, all of `p_s1_s2`, all of `p_s2_s3`, `p_s3_main[1]` |
| `Stage 1` | `p_main_s1[0]`, `p_s1_s2[1]` | `p_main_s1[1]`, `p_s1_s2[0]`, all of `p_s2_s3`, all of `p_s3_main` |
| `Stage 2` | `p_s1_s2[0]`, `p_s2_s3[1]` | all of `p_main_s1`, `p_s1_s2[1]`, `p_s2_s3[0]`, all of `p_s3_main` |
| `Stage 3` | `p_s2_s3[0]`, `p_s3_main[1]`, active batch `wpipe[0]` | all of `p_main_s1`, all of `p_s1_s2`, `p_s2_s3[1]`, `p_s3_main[0]`, `wpipe[1]` |
| `Worker j` | Private `wpipe[1]` only | `wpipe[0]`, `p_s2_s3[0]`, `p_s3_main[1]`, earlier siblings' `wpipe[0]` |

The temporary output file (`output.txt.tmp.<pid>`) is opened in `main` **after** all three stages are forked so its FD is never inherited by child processes.

## 3. Communication Protocol
Because POSIX pipes are unstructured byte streams without message boundaries, IPC uses a **length-prefixed binary framing protocol** (`include/protocol.hpp`, `src/protocol.cpp`).

* **Frame Layout:** Fixed 16-byte `MsgHeader` (`uint32_t magic = 0x4F535032`, `uint32_t type`, `uint64_t payload_size`) followed by `payload_size` raw payload bytes.
* **Why Binary over Text:** Transferring `100,000` `double` values in binary (~800 KB) avoids repeated float-to-text formatting/parsing overhead and precision drift, while explicit payload lengths make framing exact.
* **Sending Input Path (`main -> Stage 1`):** `main` sends an `INPUT_PATH` frame (`uint64_t len` + path bytes) over `p_main_s1[1]` and immediately closes `p_main_s1[1]`.
* **Message Types:**
  * `INPUT_PATH (1)`: Path length and content (`main -> Stage 1`).
  * `ROW_ARRAY (2)`: `sequence`, sample count `n`, `double` values, and `0/1` outlier mask (`Stage 1 -> 2`, `Stage 2 -> 3`).
  * `WORKER_RESULT (3)`: `chunk_id`, sample count `W`, and repaired `double` values (`Worker -> Stage 3`).
  * `ROW_RESULT (4)`: `sequence`, `chunk_count`, `window_size`, and ordered repaired chunks (`Stage 3 -> main`).
  * `DONE (5)`: Total non-empty `row_count` (`uint64_t`) confirming stream completeness.
  * `ERROR (6)`: Error code (`int32_t`) and short error message.
* **Reliability & Validation:** `write_all` and `read_exact` loop over partial `read`/`write` calls and retry on `EINTR`. Receivers validate `magic`, `MsgType`, `payload_size <= 16 MB` prior to allocation, `n <= 100000`, `0/1` mask values, finite doubles, and reject premature `EOF` before `DONE`.

## 4. Worker Concurrency (`C`), Ordering & Safe Error Recovery
* **Batch Scheduling & Deadlock Prevention:** For `K = n / W` complete windows, `Stage 3` spawns batches of up to `C` workers concurrently. Because a default window (`W = 44100`) produces ~352 KB—larger than the Linux ~64 KB pipe buffer—`Stage 3` drains every worker's private pipe in the batch **before** calling `waitpid()` on all workers in that batch, preventing both pipe-buffer deadlock and zombie processes.
* **Output Ordering:** Workers tag responses with `chunk_id`, and `Stage 3` places each response at `chunk_id * W`; `main` verifies sequential `ROW` indices before writing `ROW` and `CHUNK` records.
* **Error Handling & Atomic Output:** `SIGPIPE` is set to `SIG_IGN` so broken pipes surface as `EPIPE`. On any parse/range error (reporting physical line number), worker failure, premature `EOF`, or non-zero stage exit, `main` deletes `output.txt.tmp.<pid>` and leaves any prior `output.txt` untouched. `rename()` to `output.txt` occurs only after a valid `DONE` and successful `waitpid()` on all three stages.
