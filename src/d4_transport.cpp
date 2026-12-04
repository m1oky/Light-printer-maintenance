#include "d4_transport.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <thread>

namespace lpm {

/* ========================= UsbConnection ========================= */

UsbConnection::~UsbConnection() {
    close();
}

UsbConnection::UsbConnection(UsbConnection&& other) noexcept
    : handle_(other.handle_), path_(std::move(other.path_)) {
    other.handle_ = nullptr;
}

UsbConnection& UsbConnection::operator=(UsbConnection&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = other.handle_;
        path_ = std::move(other.path_);
        other.handle_ = nullptr;
    }
    return *this;
}

usb_status_t UsbConnection::open(const std::string& device_path) {
    close();
    usb_device_t* raw = nullptr;
    usb_status_t st = usb_open(device_path.c_str(), &raw);
    if (st == USB_OK) {
        handle_ = raw;
        path_ = device_path;
    }
    return st;
}

void UsbConnection::close() noexcept {
    if (handle_ != nullptr) {
        usb_close(handle_);
        handle_ = nullptr;
    }
    path_.clear();
}

bool UsbConnection::is_open() const noexcept {
    return usb_is_open(handle_);
}

/* ========================= D4Transport ========================= */

D4Transport::D4Transport(UsbConnection& connection)
    : conn_(connection) {}

D4Transport::~D4Transport() {
    close_session();
}

std::string D4Transport::current_time_hms() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) %
                    1000;
    std::tm local_tm{};
#ifdef _WIN32
    localtime_s(&local_tm, &t);
#else
    localtime_r(&t, &local_tm);
#endif
    std::ostringstream oss;
    oss << std::put_time(&local_tm, "%H:%M:%S")
        << '.' << std::setw(3) << std::setfill('0') << ms.count();
    return oss.str();
}

std::string D4Transport::format_hex(const std::vector<uint8_t>& data, size_t max_bytes) {
    std::ostringstream oss;
    const size_t limit = std::min(data.size(), max_bytes);
    for (size_t i = 0; i < limit; ++i) {
        if (i > 0) {
            oss << ' ';
        }
        oss << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
            << static_cast<unsigned>(data[i]);
    }
    if (data.size() > max_bytes) {
        oss << " ... (+" << std::dec << (data.size() - max_bytes) << "B)";
    }
    return oss.str();
}

void D4Transport::record_packet(
    PacketDirection dir,
    const std::string& label,
    const std::vector<uint8_t>& bytes
) {
    PacketLogEntry entry;
    entry.timestamp = current_time_hms();
    entry.dir = dir;
    entry.label = label;
    entry.bytes = bytes;
    packet_log_.push_back(std::move(entry));
    while (packet_log_.size() > max_log_entries_) {
        packet_log_.pop_front();
    }
}

std::vector<uint8_t> D4Transport::build_frame(
    uint8_t psid,
    uint8_t ssid,
    uint8_t credit,
    uint8_t control,
    const std::vector<uint8_t>& payload
) {
    const auto total_len = static_cast<uint16_t>(6u + payload.size());
    std::vector<uint8_t> frame;
    frame.reserve(total_len);
    frame.push_back(psid);
    frame.push_back(ssid);
    frame.push_back(static_cast<uint8_t>((total_len >> 8) & 0xFFu));
    frame.push_back(static_cast<uint8_t>(total_len & 0xFFu));
    frame.push_back(credit);
    frame.push_back(control);
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
}

bool D4Transport::send_raw_bytes(
    const std::vector<uint8_t>& bytes,
    const std::string& label,
    std::string& out_error
) {
    if (!conn_.is_open()) {
        out_error = "USB connection is not open.";
        return false;
    }

    record_packet(PacketDirection::Tx, label, bytes);

    size_t written = 0;
    usb_status_t st = usb_write_raw(
        conn_.raw_handle(),
        bytes.data(),
        bytes.size(),
        &written,
        write_timeout_ms_
    );
    if (st != USB_OK || written != bytes.size()) {
        out_error = std::string("USB write failed for ") + label + ": " + usb_status_to_string(st);
        return false;
    }
    return true;
}

bool D4Transport::read_next_frame(D4Frame& out_frame, uint32_t timeout_ms, std::string& out_error) {
    if (!conn_.is_open()) {
        out_error = "USB connection is not open.";
        return false;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

    while (true) {
        if (rx_stream_.size() >= 6) {
            const uint16_t frame_len = static_cast<uint16_t>(
                (static_cast<uint16_t>(rx_stream_[2]) << 8) | rx_stream_[3]
            );
            if (frame_len < 6) {
                /* Resync on malformed length */
                rx_stream_.clear();
                out_error = "Received malformed D4 frame (length < 6).";
                return false;
            }
            if (rx_stream_.size() >= frame_len) {
                std::vector<uint8_t> raw(rx_stream_.begin(), rx_stream_.begin() + frame_len);
                rx_stream_.erase(rx_stream_.begin(), rx_stream_.begin() + frame_len);

                out_frame.psid = raw[0];
                out_frame.ssid = raw[1];
                out_frame.total_length = frame_len;
                out_frame.credit = raw[4];
                out_frame.control = raw[5];
                out_frame.payload.assign(raw.begin() + 6, raw.end());

                std::ostringstream lbl;
                if (out_frame.is_control() && !out_frame.payload.empty()) {
                    lbl << "D4 Ctrl 0x" << std::uppercase << std::hex << std::setw(2)
                        << std::setfill('0') << static_cast<unsigned>(out_frame.payload[0]);
                } else {
                    lbl << "D4 Data [" << std::uppercase << std::hex << std::setw(2)
                        << std::setfill('0') << static_cast<unsigned>(out_frame.psid) << ":"
                        << std::setw(2) << static_cast<unsigned>(out_frame.ssid) << "]";
                }
                record_packet(PacketDirection::Rx, lbl.str(), raw);
                return true;
            }
        }

        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            out_error = "Timed out waiting for D4 frame.";
            return false;
        }
        const auto rem_ms = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count()
        );

        std::array<uint8_t, 1024> chunk{};
        size_t got = 0;
        usb_status_t st = usb_read_raw(
            conn_.raw_handle(),
            chunk.data(),
            chunk.size(),
            &got,
                        std::min<uint32_t>(rem_ms, 100)
        );
        if (st == USB_OK) {
            if (got > 0) {
                rx_stream_.insert(rx_stream_.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(got));
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(3));
            }
        } else if (st == USB_ERR_TIMEOUT) {
            continue;
        } else {
            out_error = std::string("USB read error: ") + usb_status_to_string(st);
            return false;
        }

    }
}

bool D4Transport::send_control_and_wait(
    const std::vector<uint8_t>& ctrl_payload,
    uint8_t expected_reply_cmd,
    const std::string& label,
    D4Frame& out_reply,
    std::string& out_error
) {
    /* Control channel frame: PSID=0x00, SSID=0x00, Credit=0x01, Control=0x00 */
    const std::vector<uint8_t> frame = build_frame(0x00, 0x00, 0x01, 0x00, ctrl_payload);
    if (!send_raw_bytes(frame, label, out_error)) {
        return false;
    }

    for (int attempt = 0; attempt < 8; ++attempt) {
        D4Frame rx{};
        if (!read_next_frame(rx, read_timeout_ms_, out_error)) {
            return false;
        }
        if (rx.is_control() && !rx.payload.empty()) {
            if (rx.payload[0] == expected_reply_cmd) {
                out_reply = std::move(rx);
                return true;
            }
            if (rx.payload[0] == 0x7F) {
                out_error = "Printer returned D4 Error frame (0x7F) for " + label;
                return false;
            }
        } else {
            /* Buffer any interleaved data frame rather than dropping it. */
            pending_data_frames_.push_back(std::move(rx));
        }
    }

    out_error = "Did not receive expected D4 reply for " + label;
    return false;
}

bool D4Transport::open_session(std::string& out_error, const std::string& service_name) {
    close_session();
    rx_stream_.clear();
    pending_data_frames_.clear();

    if (!conn_.is_open()) {
        out_error = "USB device is not open.";
        return false;
    }

    service_name_ = service_name;
    usb_drain_input(conn_.raw_handle(), 40);

    /*
     * Step 1: Enter IEEE 1284.4 Packet Mode (exact L4150 sequence):
     *   00 00 00 1B 01 + "@EJL 1284.4\n@EJL\n@EJL\n"
     *   (27-byte USB bulk payload = 54-byte USBPcap frame)
     */
    const std::string ejl = "@EJL 1284.4\n@EJL\n@EJL\n";
    std::vector<uint8_t> enter_d4 = { 0x00, 0x00, 0x00, 0x1B, 0x01 };
    enter_d4.insert(enter_d4.end(), ejl.begin(), ejl.end());

    if (!send_raw_bytes(enter_d4, "Enter D4 (@EJL 1284.4)", out_error)) {
        return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    usb_drain_input(conn_.raw_handle(), 40);

    /*
     * Step 2: D4 Init
     *   TX: 00 00 00 08 01 00 00 10
     *   RX: ... 80 00 10
     */
    D4Frame reply{};
    if (!send_control_and_wait({ 0x00, 0x10 }, 0x80, "D4 Init", reply, out_error)) {
        return false;
    }
    if (reply.payload.size() < 3 || reply.payload[1] != 0x00) {
        out_error = "D4 Init rejected by printer (result != 0x00).";
        return false;
    }
    d4_initialized_ = true;

    /*
     * Step 3: D4 GetSocketID for "EPSON-CTRL"
     *   TX: 00 00 00 11 01 00 09 + "EPSON-CTRL"
     *   RX: ... 89 00 <socket_id> (0x02 on L4150)
     */
    std::vector<uint8_t> gsid_payload;
    gsid_payload.reserve(1 + service_name_.size());
    gsid_payload.push_back(0x09);
    gsid_payload.insert(gsid_payload.end(), service_name_.begin(), service_name_.end());

    if (!send_control_and_wait(gsid_payload, 0x89, "D4 GetSocketID (" + service_name_ + ")", reply, out_error)) {
        close_session();
        return false;
    }
    if (reply.payload.size() < 3 || reply.payload[1] != 0x00) {
        out_error = "D4 GetSocketID failed for service " + service_name_;
        close_session();
        return false;
    }
    socket_id_ = reply.payload[2];

    /*
     * Step 4: D4 OpenChannel
     *   TX: 00 00 00 11 01 00 01 <sock> <sock> FF FF FF FF 00 00 00 00
     *   RX: ... 81 00 ...
     */
    const std::vector<uint8_t> open_payload = {
        0x01,
        socket_id_, socket_id_,
        0xFF, 0xFF,
        0xFF, 0xFF,
        0x00, 0x00,
        0x00, 0x00
    };
    if (!send_control_and_wait(open_payload, 0x81, "D4 OpenChannel", reply, out_error)) {
        close_session();
        return false;
    }
    if (reply.payload.size() < 2 || reply.payload[1] != 0x00) {
        out_error = "D4 OpenChannel failed (result != 0x00).";
        close_session();
        return false;
    }

    channel_open_ = true;
    return true;
}

bool D4Transport::exchange_credits(std::string& out_error) {
    D4Frame reply{};

    /*
     * CreditRequest: 00 00 00 0D 01 00 04 <sock> <sock> 00 01 FF FF
     */
    const std::vector<uint8_t> cred_req = {
        0x04,
        socket_id_, socket_id_,
        0x00, 0x01,
        0xFF, 0xFF
    };
    if (!send_control_and_wait(cred_req, 0x84, "D4 CreditRequest", reply, out_error)) {
        return false;
    }
    if (reply.payload.size() < 2 || reply.payload[1] != 0x00) {
        out_error = "D4 CreditRequest rejected by printer.";
        return false;
    }

    /*
     * Credit: 00 00 00 0B 01 00 03 <sock> <sock> 00 01
     */
    const std::vector<uint8_t> cred_grant = {
        0x03,
        socket_id_, socket_id_,
        0x00, 0x01
    };
    if (!send_control_and_wait(cred_grant, 0x83, "D4 Credit", reply, out_error)) {
        return false;
    }
    if (reply.payload.size() < 2 || reply.payload[1] != 0x00) {
        out_error = "D4 Credit grant rejected by printer.";
        return false;
    }

    return true;
}

bool D4Transport::transact_channel(
    const std::vector<uint8_t>& command_payload,
    std::vector<uint8_t>& out_response_payload,
    const std::string& tx_label,
    std::string& out_error
) {
    out_response_payload.clear();
    if (!conn_.is_open() || !channel_open_) {
        out_error = "D4 channel is not open.";
        return false;
    }

    /* Step 1: Exchange CreditRequest + Credit before transaction */
    if (!exchange_credits(out_error)) {
        return false;
    }

    /* Step 2: Send data frame on (socket_id_, socket_id_) with Credit=0x00, Control=0x00 */
    const std::vector<uint8_t> data_frame =
        build_frame(socket_id_, socket_id_, 0x00, 0x00, command_payload);
    if (!send_raw_bytes(data_frame, tx_label, out_error)) {
        return false;
    }

    /* Step 3: Receive data frame reply */
    if (!pending_data_frames_.empty()) {
        out_response_payload = std::move(pending_data_frames_.front().payload);
        pending_data_frames_.pop_front();
        return true;
    }

    for (int attempt = 0; attempt < 8; ++attempt) {
        D4Frame rx{};
        if (!read_next_frame(rx, read_timeout_ms_, out_error)) {
            return false;
        }
        if (rx.psid == socket_id_ && rx.ssid == socket_id_) {
            out_response_payload = std::move(rx.payload);
            return true;
        }
        /* Ignore unrelated control keep-alive frames and keep waiting for data */
    }

    out_error = "No D4 data response received for " + tx_label;
    return false;
}

void D4Transport::close_session() noexcept {
    if (!conn_.is_open()) {
        channel_open_ = false;
        d4_initialized_ = false;
        return;
    }

    std::string ignored_err;
    D4Frame ignored_reply{};
    const uint32_t prev_read_timeout = read_timeout_ms_;
    read_timeout_ms_ = 500;

    if (channel_open_) {
        /* CloseChannel: 00 00 00 09 01 00 02 <sock> <sock> */
        const std::vector<uint8_t> close_payload = { 0x02, socket_id_, socket_id_ };
        (void)send_control_and_wait(close_payload, 0x82, "D4 CloseChannel", ignored_reply, ignored_err);
        channel_open_ = false;
    }

    if (d4_initialized_) {
        /* Exit: 00 00 00 07 01 00 08 */
        const std::vector<uint8_t> exit_payload = { 0x08 };
        (void)send_control_and_wait(exit_payload, 0x88, "D4 Exit", ignored_reply, ignored_err);
        d4_initialized_ = false;
    }

    read_timeout_ms_ = prev_read_timeout;
    rx_stream_.clear();
    pending_data_frames_.clear();
}

} // namespace lpm