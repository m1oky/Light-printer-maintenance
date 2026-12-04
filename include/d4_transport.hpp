#pragma once

#include "usb_transport.h"

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace lpm {

enum class PacketDirection {
    Tx,
    Rx
};

struct PacketLogEntry {
    std::string timestamp;
    PacketDirection dir = PacketDirection::Tx;
    std::string label;
    std::vector<uint8_t> bytes;
};

struct D4Frame {
    uint8_t psid = 0;
    uint8_t ssid = 0;
    uint16_t total_length = 0;
    uint8_t credit = 0;
    uint8_t control = 0;
    std::vector<uint8_t> payload;

    [[nodiscard]] bool is_control() const noexcept { return psid == 0x00 && ssid == 0x00; }
};

/**
 * RAII wrapper over the pure-C usb_device_t handle.
 */
class UsbConnection {
public:
    UsbConnection() = default;
    ~UsbConnection();

    UsbConnection(const UsbConnection&) = delete;
    UsbConnection& operator=(const UsbConnection&) = delete;

    UsbConnection(UsbConnection&& other) noexcept;
    UsbConnection& operator=(UsbConnection&& other) noexcept;

    [[nodiscard]] usb_status_t open(const std::string& device_path);
    void close() noexcept;
    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] usb_device_t* raw_handle() const noexcept { return handle_; }
    [[nodiscard]] const std::string& device_path() const noexcept { return path_; }

private:
    usb_device_t* handle_ = nullptr;
    std::string path_;
};

/**
 * Exact IEEE 1284.4 (Epson D4) packet multiplexing transport layer
 * tuned to the Epson L4150 wire specification.
 */
class D4Transport {
public:
    explicit D4Transport(UsbConnection& connection);
    ~D4Transport();

    D4Transport(const D4Transport&) = delete;
    D4Transport& operator=(const D4Transport&) = delete;

    /**
     * Full Epson L4150 D4 handshake:
     *   1. Enter Packet Mode: 00 00 00 1B 01 + "@EJL 1284.4\n@EJL\n@EJL\n"
     *   2. Init             : 00 00 00 08 01 00 00 10  (expects 80 00 10)
     *   3. GetSocketID      : 00 00 00 11 01 00 09 + "EPSON-CTRL" (expects 89 00 <sock>)
     *   4. OpenChannel      : 00 00 00 11 01 00 01 <sock> <sock> FF FF FF FF 00 00 00 00
     */
    [[nodiscard]] bool open_session(std::string& out_error, const std::string& service_name = "EPSON-CTRL");

    /**
     * Graceful D4 shutdown:
     *   1. CloseChannel : 00 00 00 09 01 00 02 <sock> <sock>
     *   2. Exit         : 00 00 00 07 01 00 08
     */
    void close_session() noexcept;

    /**
     * Performs per-request CreditRequest + Credit exchange, sends a D4 data frame
     * on the active channel, and reads back the printer's data frame payload.
     */
    [[nodiscard]] bool transact_channel(
        const std::vector<uint8_t>& command_payload,
        std::vector<uint8_t>& out_response_payload,
        const std::string& tx_label,
        std::string& out_error
    );

    [[nodiscard]] bool is_d4_initialized() const noexcept { return d4_initialized_; }
    [[nodiscard]] bool is_channel_open() const noexcept { return channel_open_; }
    [[nodiscard]] uint8_t socket_id() const noexcept { return socket_id_; }
    [[nodiscard]] const std::string& service_name() const noexcept { return service_name_; }

    void set_io_timeouts(uint32_t write_ms, uint32_t read_ms) noexcept {
        write_timeout_ms_ = write_ms;
        read_timeout_ms_ = read_ms;
    }

    [[nodiscard]] const std::deque<PacketLogEntry>& packet_log() const noexcept { return packet_log_; }
    void clear_packet_log() noexcept { packet_log_.clear(); }
    void set_max_log_entries(size_t max_entries) noexcept { max_log_entries_ = max_entries; }

    [[nodiscard]] static std::string format_hex(const std::vector<uint8_t>& data, size_t max_bytes = 64);

private:
    static std::vector<uint8_t> build_frame(
        uint8_t psid,
        uint8_t ssid,
        uint8_t credit,
        uint8_t control,
        const std::vector<uint8_t>& payload
    );

    bool send_raw_bytes(const std::vector<uint8_t>& bytes, const std::string& label, std::string& out_error);
    bool read_next_frame(D4Frame& out_frame, uint32_t timeout_ms, std::string& out_error);
    bool send_control_and_wait(
        const std::vector<uint8_t>& ctrl_payload,
        uint8_t expected_reply_cmd,
        const std::string& label,
        D4Frame& out_reply,
        std::string& out_error
    );
    bool exchange_credits(std::string& out_error);

    void record_packet(PacketDirection dir, const std::string& label, const std::vector<uint8_t>& bytes);
    static std::string current_time_hms();

    UsbConnection& conn_;
    bool d4_initialized_ = false;
    bool channel_open_ = false;
    uint8_t socket_id_ = 0x02;
    std::string service_name_ = "EPSON-CTRL";

    uint32_t write_timeout_ms_ = 1500;
    uint32_t read_timeout_ms_ = 2000;

    std::vector<uint8_t> rx_stream_;
    std::deque<D4Frame> pending_data_frames_;

    std::deque<PacketLogEntry> packet_log_;
    size_t max_log_entries_ = 80;
};

} // namespace lpm