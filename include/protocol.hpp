#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ipc {

inline constexpr std::uint32_t PROTOCOL_MAGIC = 0x4F535032u;  // "OSP2"
inline constexpr std::size_t MAX_SAMPLES_PER_ROW = 100000u;
inline constexpr std::size_t MAX_PATH_BYTES = 1024u * 1024u;
inline constexpr std::size_t MAX_ERROR_BYTES = 4096u;
inline constexpr std::uint64_t MAX_PAYLOAD_SIZE = 16ull * 1024ull * 1024ull;

enum class MsgType : std::uint32_t {
    INPUT_PATH = 1,
    ROW_ARRAY = 2,
    WORKER_RESULT = 3,
    ROW_RESULT = 4,
    DONE = 5,
    ERROR = 6
};

struct MsgHeader {
    std::uint32_t magic;
    std::uint32_t type;
    std::uint64_t payload_size;
};

static_assert(sizeof(MsgHeader) == 16, "MsgHeader must be 16 bytes with no padding");

struct RowArrayMsg {
    std::uint64_t sequence = 0;
    std::vector<double> values;
    std::vector<std::uint8_t> mask; 
};

struct WorkerResultMsg {
    std::uint64_t chunk_id = 0;
    std::vector<double> values;
};

struct RowResultMsg {
    std::uint64_t sequence = 0;
    std::uint64_t chunk_count = 0;
    std::uint64_t window_size = 0;
    std::vector<double> values; 
};

struct DoneMsg {
    std::uint64_t row_count = 0;
};

struct ErrorMsg {
    std::int32_t code = 1;
    std::string message;
};

bool write_all(int fd, const void* buf, std::size_t len);
bool read_exact(int fd, void* buf, std::size_t len);

bool send_frame(int fd, MsgType type, const std::vector<std::uint8_t>& payload);
bool recv_frame(int fd, MsgType& out_type, std::vector<std::uint8_t>& out_payload);

bool send_input_path(int fd, const std::string& path);
bool send_row_array(int fd, const RowArrayMsg& msg);
bool send_worker_result(int fd, const WorkerResultMsg& msg);
bool send_row_result(int fd, const RowResultMsg& msg);
bool send_done(int fd, std::uint64_t row_count);
bool send_error(int fd, std::int32_t code, const std::string& message);

bool recv_input_path(int fd, std::string& out_path);
bool recv_worker_result(int fd, std::size_t expected_window_size, WorkerResultMsg& out);

bool decode_row_array(const std::vector<std::uint8_t>& payload, RowArrayMsg& out);
bool decode_row_result(const std::vector<std::uint8_t>& payload, RowResultMsg& out);
bool decode_done(const std::vector<std::uint8_t>& payload, DoneMsg& out);
bool decode_error(const std::vector<std::uint8_t>& payload, ErrorMsg& out);

}
