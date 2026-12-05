#include "protocol.hpp"

#include <cerrno>
#include <cmath>
#include <cstring>
#include <unistd.h>

namespace ipc {

namespace {

template <typename T>
void append_pod(std::vector<std::uint8_t>& buf, const T& val) {
    const auto* raw = reinterpret_cast<const std::uint8_t*>(&val);
    buf.insert(buf.end(), raw, raw + sizeof(T));
}

void append_bytes(std::vector<std::uint8_t>& buf, const void* data, std::size_t len) {
    if (len == 0) {
        return;
    }
    const auto* raw = static_cast<const std::uint8_t*>(data);
    buf.insert(buf.end(), raw, raw + len);
}

template <typename T>
bool read_pod(const std::vector<std::uint8_t>& buf, std::size_t& offset, T& out) {
    if (offset > buf.size() || sizeof(T) > buf.size() - offset) {
        return false;
    }
    std::memcpy(&out, buf.data() + offset, sizeof(T));
    offset += sizeof(T);
    return true;
}

bool read_bytes(const std::vector<std::uint8_t>& buf, std::size_t& offset, void* out,
                std::size_t len) {
    if (offset > buf.size() || len > buf.size() - offset) {
        return false;
    }
    if (len > 0) {
        std::memcpy(out, buf.data() + offset, len);
        offset += len;
    }
    return true;
}

bool is_valid_msg_type(std::uint32_t raw_type) {
    return raw_type >= static_cast<std::uint32_t>(MsgType::INPUT_PATH) &&
           raw_type <= static_cast<std::uint32_t>(MsgType::ERROR);
}

} 

bool write_all(int fd, const void* buf, std::size_t len) {
    const auto* ptr = static_cast<const std::uint8_t*>(buf);
    std::size_t written = 0;

    while (written < len) {
        ssize_t n = ::write(fd, ptr + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        written += static_cast<std::size_t>(n);
    }
    return true;
}

bool read_exact(int fd, void* buf, std::size_t len) {
    auto* ptr = static_cast<std::uint8_t*>(buf);
    std::size_t total = 0;

    while (total < len) {
        ssize_t n = ::read(fd, ptr + total, len - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
        
            return false;
        }
        total += static_cast<std::size_t>(n);
    }
    return true;
}

bool send_frame(int fd, MsgType type, const std::vector<std::uint8_t>& payload) {
    if (static_cast<std::uint64_t>(payload.size()) > MAX_PAYLOAD_SIZE) {
        return false;
    }

    MsgHeader hdr{};
    hdr.magic = PROTOCOL_MAGIC;
    hdr.type = static_cast<std::uint32_t>(type);
    hdr.payload_size = static_cast<std::uint64_t>(payload.size());

    if (!write_all(fd, &hdr, sizeof(hdr))) {
        return false;
    }
    if (!payload.empty() && !write_all(fd, payload.data(), payload.size())) {
        return false;
    }
    return true;
}

bool recv_frame(int fd, MsgType& out_type, std::vector<std::uint8_t>& out_payload) {
    MsgHeader hdr{};
    if (!read_exact(fd, &hdr, sizeof(hdr))) {
        return false;
    }

    if (hdr.magic != PROTOCOL_MAGIC || !is_valid_msg_type(hdr.type)) {
        return false;
    }
    if (hdr.payload_size > MAX_PAYLOAD_SIZE) {
        return false;
    }

    std::size_t size = static_cast<std::size_t>(hdr.payload_size);
    out_payload.resize(size);
    if (size > 0 && !read_exact(fd, out_payload.data(), size)) {
        return false;
    }

    out_type = static_cast<MsgType>(hdr.type);
    return true;
}

bool send_input_path(int fd, const std::string& path) {
    if (path.empty() || path.size() > MAX_PATH_BYTES) {
        return false;
    }

    std::vector<std::uint8_t> payload;
    payload.reserve(sizeof(std::uint64_t) + path.size());
    std::uint64_t len = static_cast<std::uint64_t>(path.size());
    append_pod(payload, len);
    append_bytes(payload, path.data(), path.size());
    return send_frame(fd, MsgType::INPUT_PATH, payload);
}

bool recv_input_path(int fd, std::string& out_path) {
    MsgType type{};
    std::vector<std::uint8_t> payload;
    if (!recv_frame(fd, type, payload) || type != MsgType::INPUT_PATH) {
        return false;
    }

    std::size_t offset = 0;
    std::uint64_t len64 = 0;
    if (!read_pod(payload, offset, len64)) {
        return false;
    }
    if (len64 == 0 || len64 > MAX_PATH_BYTES) {
        return false;
    }

    std::size_t len = static_cast<std::size_t>(len64);
    if (len != payload.size() - offset) {
        return false;
    }

    out_path.assign(reinterpret_cast<const char*>(payload.data() + offset), len);
    return true;
}

bool send_row_array(int fd, const RowArrayMsg& msg) {
    std::size_t n = msg.values.size();
    if (n == 0 || n > MAX_SAMPLES_PER_ROW || msg.mask.size() != n) {
        return false;
    }

    std::vector<std::uint8_t> payload;
    payload.reserve(2 * sizeof(std::uint64_t) + n * (sizeof(double) + sizeof(std::uint8_t)));
    std::uint64_t count = static_cast<std::uint64_t>(n);
    append_pod(payload, msg.sequence);
    append_pod(payload, count);
    append_bytes(payload, msg.values.data(), n * sizeof(double));
    append_bytes(payload, msg.mask.data(), n * sizeof(std::uint8_t));
    return send_frame(fd, MsgType::ROW_ARRAY, payload);
}

bool decode_row_array(const std::vector<std::uint8_t>& payload, RowArrayMsg& out) {
    std::size_t offset = 0;
    std::uint64_t seq = 0;
    std::uint64_t count64 = 0;
    if (!read_pod(payload, offset, seq) || !read_pod(payload, offset, count64)) {
        return false;
    }
    if (count64 == 0 || count64 > MAX_SAMPLES_PER_ROW) {
        return false;
    }

    std::size_t n = static_cast<std::size_t>(count64);
    std::size_t expected_remaining = n * sizeof(double) + n * sizeof(std::uint8_t);
    if (payload.size() - offset != expected_remaining) {
        return false;
    }

    out.sequence = seq;
    out.values.resize(n);
    out.mask.resize(n);
    if (!read_bytes(payload, offset, out.values.data(), n * sizeof(double)) ||
        !read_bytes(payload, offset, out.mask.data(), n * sizeof(std::uint8_t))) {
        return false;
    }

    for (std::size_t i = 0; i < n; ++i) {
        if (!std::isfinite(out.values[i])) {
            return false;
        }
        if (out.mask[i] != 0 && out.mask[i] != 1) {
            return false;
        }
    }
    return true;
}

bool send_worker_result(int fd, const WorkerResultMsg& msg) {
    std::size_t n = msg.values.size();
    if (n < 2 || n > 44100) {
        return false;
    }

    std::vector<std::uint8_t> payload;
    payload.reserve(2 * sizeof(std::uint64_t) + n * sizeof(double));
    std::uint64_t count = static_cast<std::uint64_t>(n);
    append_pod(payload, msg.chunk_id);
    append_pod(payload, count);
    append_bytes(payload, msg.values.data(), n * sizeof(double));
    return send_frame(fd, MsgType::WORKER_RESULT, payload);
}

bool recv_worker_result(int fd, std::size_t expected_window_size, WorkerResultMsg& out) {
    MsgType type{};
    std::vector<std::uint8_t> payload;
    if (!recv_frame(fd, type, payload) || type != MsgType::WORKER_RESULT) {
        return false;
    }

    std::size_t offset = 0;
    std::uint64_t chunk_id = 0;
    std::uint64_t count64 = 0;
    if (!read_pod(payload, offset, chunk_id) || !read_pod(payload, offset, count64)) {
        return false;
    }
    if (count64 != static_cast<std::uint64_t>(expected_window_size)) {
        return false;
    }

    std::size_t n = static_cast<std::size_t>(count64);
    if (payload.size() - offset != n * sizeof(double)) {
        return false;
    }

    out.chunk_id = chunk_id;
    out.values.resize(n);
    if (!read_bytes(payload, offset, out.values.data(), n * sizeof(double))) {
        return false;
    }
    for (double v : out.values) {
        if (!std::isfinite(v)) {
            return false;
        }
    }
    return true;
}

bool send_row_result(int fd, const RowResultMsg& msg) {
    if (msg.window_size < 2 || msg.window_size > 44100) {
        return false;
    }
    if (msg.chunk_count > MAX_SAMPLES_PER_ROW / msg.window_size) {
        return false;
    }
    std::size_t total = static_cast<std::size_t>(msg.chunk_count * msg.window_size);
    if (msg.values.size() != total) {
        return false;
    }

    std::vector<std::uint8_t> payload;
    payload.reserve(3 * sizeof(std::uint64_t) + total * sizeof(double));
    append_pod(payload, msg.sequence);
    append_pod(payload, msg.chunk_count);
    append_pod(payload, msg.window_size);
    append_bytes(payload, msg.values.data(), total * sizeof(double));
    return send_frame(fd, MsgType::ROW_RESULT, payload);
}

bool decode_row_result(const std::vector<std::uint8_t>& payload, RowResultMsg& out) {
    std::size_t offset = 0;
    std::uint64_t seq = 0;
    std::uint64_t chunk_count = 0;
    std::uint64_t window_size = 0;
    if (!read_pod(payload, offset, seq) ||
        !read_pod(payload, offset, chunk_count) ||
        !read_pod(payload, offset, window_size)) {
        return false;
    }

    if (window_size < 2 || window_size > 44100) {
        return false;
    }
    if (chunk_count > MAX_SAMPLES_PER_ROW / window_size) {
        return false;
    }

    std::size_t total = static_cast<std::size_t>(chunk_count * window_size);
    if (payload.size() - offset != total * sizeof(double)) {
        return false;
    }

    out.sequence = seq;
    out.chunk_count = chunk_count;
    out.window_size = window_size;
    out.values.resize(total);
    if (!read_bytes(payload, offset, out.values.data(), total * sizeof(double))) {
        return false;
    }
    for (double v : out.values) {
        if (!std::isfinite(v)) {
            return false;
        }
    }
    return true;
}

bool send_done(int fd, std::uint64_t row_count) {
    std::vector<std::uint8_t> payload;
    payload.reserve(sizeof(std::uint64_t));
    append_pod(payload, row_count);
    return send_frame(fd, MsgType::DONE, payload);
}

bool decode_done(const std::vector<std::uint8_t>& payload, DoneMsg& out) {
    std::size_t offset = 0;
    if (!read_pod(payload, offset, out.row_count)) {
        return false;
    }
    return offset == payload.size();
}

bool send_error(int fd, std::int32_t code, const std::string& message) {
    std::string trimmed = message;
    if (trimmed.size() > MAX_ERROR_BYTES) {
        trimmed.resize(MAX_ERROR_BYTES);
    }
    std::vector<std::uint8_t> payload;
    payload.reserve(sizeof(std::int32_t) + sizeof(std::uint32_t) + trimmed.size());
    std::uint32_t len = static_cast<std::uint32_t>(trimmed.size());
    append_pod(payload, code);
    append_pod(payload, len);
    append_bytes(payload, trimmed.data(), trimmed.size());
    return send_frame(fd, MsgType::ERROR, payload);
}

bool decode_error(const std::vector<std::uint8_t>& payload, ErrorMsg& out) {
    std::size_t offset = 0;
    std::int32_t code = 0;
    std::uint32_t len = 0;
    if (!read_pod(payload, offset, code) || !read_pod(payload, offset, len)) {
        return false;
    }
    if (len > MAX_ERROR_BYTES || len != payload.size() - offset) {
        return false;
    }
    out.code = code;
    out.message.assign(reinterpret_cast<const char*>(payload.data() + offset), len);
    return true;
}

} 
