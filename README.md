# OS Project 2: A Second of City Sound

A multi-process C++17 pipeline (Linux/POSIX) that reads and validates numeric audio-like time-series rows, flags statistical outliers, performs Min–Max normalization, and repairs flagged samples per complete window using concurrent worker processes over unnamed pipes (`fork`, `pipe`, `read`, `write`, `close`, `waitpid`, `_exit`).

## Build
```bash
make
```
Remove build artifacts:
```bash
make clean
```

## Run
```bash
./os_project2 <input_path> [W] [C]
```

| Argument | Required | Default | Valid Range | Description |
|---|---|---|---|---|
| `<input_path>` | Yes | — | Non-empty path | Path to the input text file |
| `W` | No | `44100` | `2` to `44100` (positive decimal integer) | Complete window size |
| `C` | No | `4` | `1` to `4` (positive decimal integer) | Maximum un-reaped concurrent workers |

Examples:
```bash
./os_project2 ../input.txt
./os_project2 ../input.txt 10000 2
```
On complete success across all stages, results are atomically published to `output.txt` in the current working directory. Error and diagnostic messages are written strictly to `stderr`.

## Test
Run protocol unit tests and the automated End-to-End suite (verified against an independent Python reference implementation under `timeout`):
```bash
make test
```

## Constraints & Limitations
* Targets Linux with `g++` (`-std=c++17`).
* Each non-empty input row supports `1` to `100,000` C-locale finite numbers (`|x| <= 1e100`) in decimal or scientific notation; overflow/underflow or malformed tokens fail with the physical line number on `stderr`.
* External uncatchable failures (such as external `SIGKILL` or power loss) are outside the mandatory test scope.
