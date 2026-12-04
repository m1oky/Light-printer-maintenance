#include "epson_protocol.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <thread>

namespace lpm {

namespace {

bool parse_hex_nibble(char c, uint8_t& out) {
    if (c >= '0' && c <= '9') {
        out = static_cast<uint8_t>(c - '0');
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        out = static_cast<uint8_t>(c - 'a' + 10);
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        out = static_cast<uint8_t>(c - 'A' + 10);
        return true;
    }
    return false;
}

bool parse_hex_byte(char hi, char lo, uint8_t& out) {
    uint8_t h = 0;
    uint8_t l = 0;
    if (!parse_hex_nibble(hi, h) || !parse_hex_nibble(lo, l)) {
        return false;
    }
    out = static_cast<uint8_t>((h << 4) | l);
    return true;
}

std::string decode_ink_color_id(uint8_t id) {
    switch (id) {
        case 0x00: return "Black (BK)";
        case 0x01: return "Cyan (C)";
        case 0x02: return "Magenta (M)";
        case 0x03: return "Yellow (Y)";
        case 0x04: return "Light Cyan (LC)";
        case 0x05: return "Light Magenta (LM)";
        default: {
            std::ostringstream oss;
            oss << "Ink #0x" << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
                << static_cast<unsigned>(id);
            return oss.str();
        }
    }
}

bool is_valid_serial_string(const std::string& s) {
    if (s.size() < 8 || s.size() > 16) {
        return false;
    }
    for (unsigned char c : s) {
        if (!std::isalnum(c)) {
            return false;
        }
    }
    return true;
}

} // namespace

size_t EepromDump::valid_count() const noexcept {
    size_t n = 0;
    for (bool ok : valid_mask) {
        if (ok) {
            ++n;
        }
    }
    return n;
}

EpsonL4150Diagnostics::EpsonL4150Diagnostics(UsbConnection& conn, D4Transport& d4)
    : conn_(conn), d4_(d4) {}

std::string EpsonL4150Diagnostics::bytes_to_printable(const std::vector<uint8_t>& data) {
    std::string out;
    out.reserve(data.size());
    for (uint8_t b : data) {
        if (b == '\r' || b == '\n' || b == '\t' || (b >= 0x20 && b <= 0x7E)) {
            out.push_back(static_cast<char>(b));
        } else {
            out.push_back('.');
        }
    }
    return out;
}

std::string EpsonL4150Diagnostics::current_utc_timestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm utc_tm{};
#ifdef _WIN32
    gmtime_s(&utc_tm, &t);
#else
    gmtime_r(&t, &utc_tm);
#endif
    std::ostringstream oss;
    oss << std::put_time(&utc_tm, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

std::string EpsonL4150Diagnostics::decode_state_code(uint8_t code) {
    switch (code) {
        case 0x00: return "Error / Fault";
        case 0x01: return "Self-Test";
        case 0x02: return "Busy / Printing";
        case 0x03: return "Waiting";
        case 0x04: return "Idle / Ready";
        case 0x05: return "Paused";
        case 0x07: return "Cleaning Printhead";
        case 0x08: return "Factory / Initial Ink Charge";
        case 0x0A: return "Shutting Down";
        default: {
            std::ostringstream oss;
            oss << "Unknown (0x" << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
                << static_cast<unsigned>(code) << ")";
            return oss.str();
        }
    }
}

std::string EpsonL4150Diagnostics::decode_error_code(uint8_t code) {
    switch (code) {
        case 0x00: return "No Error";
        case 0x01: return "Fatal Error";
        case 0x02: return "Other Interface Selected";
        case 0x03: return "Cover Open";
        case 0x04: return "Paper Jam";
        case 0x05: return "Ink Out";
        case 0x06: return "Paper Out";
        case 0x0B: return "Double Feed";
        case 0x10: return "Maintenance Request (Waste Ink Pad Full)";
        case 0x11: return "Wait / Cooling";
        case 0x1A: return "Ink Cartridge / Tank Error";
        case 0x25: return "Cover Open (Scanner Unit)";
        case 0x2A: return "Card / Feed Error";
        default: {
            std::ostringstream oss;
            oss << "Error 0x" << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
                << static_cast<unsigned>(code);
            return oss.str();
        }
    }
}

PrinterStatusST2 EpsonL4150Diagnostics::query_status_st2() {
    PrinterStatusST2 st;

    if (conn_.is_open()) {
        uint8_t lpt = 0;
        if (usb_get_lpt_status(conn_.raw_handle(), &lpt) == USB_OK) {
            st.lpt_status = lpt;
            st.lpt_status_valid = true;
        }
    }

    const std::vector<uint8_t> cmd_st2 = { 0x73, 0x74, 0x01, 0x00, 0x01 };
    std::string err;
    if (!d4_.transact_channel(cmd_st2, st.raw_payload, "ST2 Status (st 01 00 01)", err)) {
        st.error_message = err;
        return st;
    }

    st.raw_ascii = bytes_to_printable(st.raw_payload);

    const size_t marker = st.raw_ascii.find("@BDC ST2");
    if (marker != std::string::npos) {
        size_t crlf = st.raw_ascii.find("\r\n", marker);
        if (crlf != std::string::npos && crlf + 4 <= st.raw_payload.size()) {
            const uint16_t body_len = static_cast<uint16_t>(
                st.raw_payload[crlf + 2] | (static_cast<uint16_t>(st.raw_payload[crlf + 3]) << 8)
            );
            const size_t body_start = crlf + 4;
            const size_t body_end = std::min(st.raw_payload.size(), body_start + static_cast<size_t>(body_len));

            size_t pos = body_start;
            while (pos + 2 <= body_end) {
                const uint8_t tag = st.raw_payload[pos];
                const uint8_t tlen = st.raw_payload[pos + 1];
                pos += 2;
                if (pos + tlen > body_end) {
                    break;
                }

                if (tag == 0x01 && tlen >= 1) {
                    st.has_state_code = true;
                    st.state_code = st.raw_payload[pos];
                    st.state_text = decode_state_code(st.state_code);
                } else if (tag == 0x02 && tlen >= 1) {
                    st.has_error_code = true;
                    st.error_code = st.raw_payload[pos];
                    st.error_text = decode_error_code(st.error_code);
                    if (st.error_code == 0x10) {
                        st.maintenance_required = true;
                    }
                } else if (tag == 0x0F && tlen >= 4) {
                    const uint8_t stride = st.raw_payload[pos];
                    if (stride >= 3) {
                        for (size_t k = 1; k + stride <= tlen; k += stride) {
                            InkChannelLevel lvl;
                            lvl.color_name = decode_ink_color_id(st.raw_payload[pos + k]);
                            lvl.percent = st.raw_payload[pos + k + 2];
                            if (lvl.percent <= 100) {
                                st.ink_levels.push_back(std::move(lvl));
                            }
                        }
                    }
                } else if ((tag == 0x13 || tag == 0x10 || tag == 0x18) && tlen >= 8 && tlen <= 20) {
                    std::string candidate;
                    for (size_t k = 0; k < tlen; ++k) {
                        const uint8_t c = st.raw_payload[pos + k];
                        if (c == 0x00) {
                            break;
                        }
                        candidate.push_back(static_cast<char>(c));
                    }
                    if (st.serial_from_st2.empty() && is_valid_serial_string(candidate)) {
                        st.serial_from_st2 = candidate;
                    }
                }

                pos += tlen;
            }
            st.ok = true;
        }
    } else if (!st.raw_payload.empty()) {
        st.ok = true;
        st.state_text = "Raw reply received";
    } else {
        st.error_message = "Empty response to ST2 status request.";
    }

    return st;
}

bool EpsonL4150Diagnostics::parse_eeprom_ps_reply(
    const std::vector<uint8_t>& payload,
    uint16_t expected_addr,
    uint8_t& out_value
) {
    if (payload.empty()) {
        return false;
    }

    const std::string ascii = bytes_to_printable(payload);
    const size_t ee_pos = ascii.find("EE:");
    if (ee_pos == std::string::npos) {
        return false;
    }

    size_t p = ee_pos + 3;
    while (p < ascii.size() && ascii[p] == ' ') {
        ++p;
    }

    std::string hex_str;
    while (p < ascii.size() && ascii[p] != ';' && ascii[p] != '\r' && ascii[p] != '\n' && ascii[p] != '\f') {
        if (std::isxdigit(static_cast<unsigned char>(ascii[p]))) {
            hex_str.push_back(ascii[p]);
        }
        ++p;
    }

    if (hex_str.size() == 6) {
        uint8_t hi = 0;
        uint8_t lo = 0;
        uint8_t val = 0;
        if (parse_hex_byte(hex_str[0], hex_str[1], hi) &&
            parse_hex_byte(hex_str[2], hex_str[3], lo) &&
            parse_hex_byte(hex_str[4], hex_str[5], val)) {
            const uint16_t resp_addr = static_cast<uint16_t>((static_cast<uint16_t>(hi) << 8) | lo);
            if (resp_addr == expected_addr) {
                out_value = val;
                return true;
            }
            const uint16_t resp_addr_le = static_cast<uint16_t>((static_cast<uint16_t>(lo) << 8) | hi);
            if (resp_addr_le == expected_addr) {
                out_value = val;
                return true;
            }
        }
    } else if (hex_str.size() >= 4) {
        uint8_t val = 0;
        const size_t n = hex_str.size();
        if (parse_hex_byte(hex_str[n - 2], hex_str[n - 1], val)) {
            out_value = val;
            return true;
        }
    }

    return false;
}

bool EpsonL4150Diagnostics::parse_eeprom_write_ok(const std::vector<uint8_t>& payload) {
    if (payload.empty()) {
        return false;
    }
    const std::string ascii = bytes_to_printable(payload);
    /* Verified factory acknowledgement: "||:42:OK;\x0C" */
    return ascii.find("||:42:OK;") != std::string::npos ||
           ascii.find(":42:OK") != std::string::npos;
}

EepromReadResult EpsonL4150Diagnostics::read_eeprom_byte(uint16_t address) {
    EepromReadResult res;
    res.address = address;

    const uint8_t addr_lo = static_cast<uint8_t>(address & 0xFFu);
    const uint8_t addr_hi = static_cast<uint8_t>((address >> 8) & 0xFFu);

    const std::vector<uint8_t> cmd_ee = {
        0x7C, 0x7C,
        0x07, 0x00,
        0x49, 0x08, 0x41, 0xBE, 0xA0,
        addr_lo, addr_hi
    };

    std::ostringstream lbl;
    lbl << "EEPROM Read || [0x" << std::uppercase << std::hex << std::setw(4)
        << std::setfill('0') << address << "]";

    std::string err;
    if (!d4_.transact_channel(cmd_ee, res.raw_response, lbl.str(), err)) {
        res.error_message = err;
        return res;
    }

    res.raw_ascii = bytes_to_printable(res.raw_response);

    uint8_t val = 0;
    if (!parse_eeprom_ps_reply(res.raw_response, address, val)) {
        res.error_message = "Unexpected EEPROM reply: " + res.raw_ascii;
        return res;
    }

    res.ok = true;
    res.value = val;
    return res;
}

EepromWriteResult EpsonL4150Diagnostics::write_eeprom_byte_l4150(uint16_t address, uint8_t value) {
    EepromWriteResult res;
    res.address = address;
    res.value = value;

    const uint8_t addr_lo = static_cast<uint8_t>(address & 0xFFu);
    const uint8_t addr_hi = static_cast<uint8_t>((address >> 8) & 0xFFu);

    /*
     * Exact L4150 EEPROM Write ("||" opcode 0x42) payload captured from hardware:
     *   7C 7C 10 00 | 49 08 42 BD 21 | <ADDR_LO> <ADDR_HI> <VAL> | 42 73 62 6F 75 6A 67 70 ("Bsboujgp")
     */
    const std::vector<uint8_t> cmd_wr = {
        0x7C, 0x7C,
        0x10, 0x00,
        0x49, 0x08, 0x42, 0xBD, 0x21,
        addr_lo, addr_hi,
        value,
        0x42, 0x73, 0x62, 0x6F, 0x75, 0x6A, 0x67, 0x70
    };

    std::ostringstream lbl;
    lbl << "EEPROM Write || [0x" << std::uppercase << std::hex << std::setw(4)
        << std::setfill('0') << address << " = 0x" << std::setw(2)
        << static_cast<unsigned>(value) << "]";

    std::string err;
    if (!d4_.transact_channel(cmd_wr, res.raw_response, lbl.str(), err)) {
        res.error_message = err;
        return res;
    }

    res.raw_ascii = bytes_to_printable(res.raw_response);
    if (!parse_eeprom_write_ok(res.raw_response)) {
        res.error_message = "Unexpected write reply: " + res.raw_ascii;
        return res;
    }

    res.ok = true;
    return res;
}

WasteResetReport EpsonL4150Diagnostics::reset_waste_ink_counters_l4150(
    bool reset_main_pad,
    bool reset_platen_pad,
    const ResetProgressCallback& on_progress
) {
    WasteResetReport report;
    if (!reset_main_pad && !reset_platen_pad) {
        report.error_message = "Не выбран ни один счетчик для сброса.";
        return report;
    }

    /* Step 0: Pre-flight ST2 status check + automatic backup of critical counter region */
    const std::array<uint16_t, 10> backup_addrs = {
        0x001C, 0x002F, 0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037
    };

    const size_t total_steps =
        1u + (reset_main_pad ? 6u : 0u) + (reset_platen_pad ? 4u : 0u) + 1u;
    size_t cur_step = 0;

    auto notify = [&](const std::string& msg) {
        ++cur_step;
        if (on_progress) {
            on_progress(std::min(cur_step, total_steps), total_steps, msg);
        }
    };

    notify("Чтение статуса ST2 и сохранение резервной копии ячеек...");
    (void)query_status_st2();

    report.backup_file = "l4150_pre_reset_backup.txt";
    {
        std::ofstream ofs(report.backup_file, std::ios::app);
        if (ofs) {
            ofs << "=== Pre-Reset EEPROM Snapshot (" << current_utc_timestamp() << ") ===\n";
            for (uint16_t a : backup_addrs) {
                auto r = read_eeprom_byte(a);
                ofs << "  0x" << std::uppercase << std::hex << std::setw(4) << std::setfill('0') << a << " = ";
                if (r.ok) {
                    ofs << "0x" << std::setw(2) << static_cast<unsigned>(r.value) << "\n";
                } else {
                    ofs << "ERR (" << r.error_message << ")\n";
                }
            }
            ofs << "\n";
        }
    }

    auto exec_write = [&](uint16_t addr, uint8_t val, const std::string& desc) -> bool {
        notify(desc);
        auto wr = write_eeprom_byte_l4150(addr, val);
        WasteResetStepLog log_entry;
        log_entry.description = desc;
        log_entry.address = addr;
        log_entry.value = val;
        log_entry.is_write = true;
        log_entry.ok = wr.ok;
        log_entry.detail = wr.ok ? "||:42:OK;" : wr.error_message;
        report.steps.push_back(std::move(log_entry));
        if (!wr.ok) {
            report.error_message = desc + " -> " + wr.error_message;
            return false;
        }
        return true;
    };

    auto sync_service_002f = [&](const std::string& desc) -> bool {
        notify(desc);
        auto rd = read_eeprom_byte(l4150::kServiceByteAddr);
        if (!rd.ok) {
            report.error_message = "Не удалось прочитать служебный байт 0x002F: " + rd.error_message;
            return false;
        }
        auto wr = write_eeprom_byte_l4150(l4150::kServiceByteAddr, rd.value);
        WasteResetStepLog log_entry;
        log_entry.description = desc;
        log_entry.address = l4150::kServiceByteAddr;
        log_entry.value = rd.value;
        log_entry.is_write = true;
        log_entry.ok = wr.ok;
        log_entry.detail = wr.ok ? "||:42:OK;" : wr.error_message;
        report.steps.push_back(std::move(log_entry));
        if (!wr.ok) {
            report.error_message = desc + " -> " + wr.error_message;
            return false;
        }
        return true;
    };

    /* Exact factory sequence for Main Waste Ink Pad */
    if (reset_main_pad) {
        if (!exec_write(l4150::kMainWasteLoAddr,    0x00, "Обнуление Main Pad LO (0x0030 = 0x00)")) return report;
        if (!exec_write(l4150::kMainWasteHiAddr,    0x00, "Обнуление Main Pad HI (0x0031 = 0x00)")) return report;
        if (!sync_service_002f("Синхронизация служебного байта (0x002F)")) return report;
        if (!exec_write(l4150::kMainWasteExtLoAddr, 0x00, "Обнуление доп. регистра Main LO (0x0034 = 0x00)")) return report;
        if (!exec_write(l4150::kMainWasteExtHiAddr, 0x00, "Обнуление доп. регистра Main HI (0x0035 = 0x00)")) return report;
        if (!exec_write(l4150::kMainMarkerAddr, l4150::kFactoryResetMarker,
                        "Запись контрольного маркера Main Pad (0x0036 = 0x5E)")) return report;
    }

    /* Exact factory sequence for Platen Pad */
    if (reset_platen_pad) {
        if (!exec_write(l4150::kPlatenPadLoAddr, 0x00, "Обнуление Platen Pad LO (0x0032 = 0x00)")) return report;
        if (!exec_write(l4150::kPlatenPadHiAddr, 0x00, "Обнуление Platen Pad HI (0x0033 = 0x00)")) return report;
        if (!sync_service_002f("Синхронизация служебного байта (0x002F)")) return report;
        if (!exec_write(l4150::kPlatenMarkerAddr, l4150::kFactoryResetMarker,
                        "Запись контрольного маркера Platen Pad (0x0037 = 0x5E)")) return report;
    }

    /* Final step: clear Maintenance Request error latch (0x001C = 0x00) */
    if (!exec_write(l4150::kErrorLatchAddr, 0x00, "Снятие флага блокировки памперса (0x001C = 0x00)")) {
        return report;
    }

    report.ok = true;
    return report;
}

L4150DashboardData EpsonL4150Diagnostics::read_l4150_dashboard(
    const std::string& model_name,
    const std::string& ieee1284_id,
    const DashboardProgressCallback& on_progress
) {
    L4150DashboardData dash;
    dash.timestamp_utc = current_utc_timestamp();
    dash.model_name = model_name;
    dash.ieee1284_id = ieee1284_id;

    constexpr size_t kTotalSteps = 16;
    size_t step = 0;
    auto notify = [&](const std::string& text) {
        ++step;
        if (on_progress) {
            on_progress(step, kTotalSteps, text);
        }
    };

    notify("Запрос бинарного статуса @BDC ST2...");
    dash.st2 = query_status_st2();

    notify("Чтение служебного байта 0x002F...");
    {
        auto r = read_eeprom_byte(l4150::kServiceByteAddr);
        if (r.ok) {
            dash.service_byte_ok = true;
            dash.service_byte_002f = r.value;
        }
    }

    notify("Чтение Main Waste Ink Counter (0x0030)...");
    auto mw_lo = read_eeprom_byte(l4150::kMainWasteLoAddr);
    notify("Чтение Main Waste Ink Counter (0x0031)...");
    auto mw_hi = read_eeprom_byte(l4150::kMainWasteHiAddr);
    if (mw_lo.ok && mw_hi.ok) {
        dash.main_waste_ok = true;
        dash.main_waste_lo = mw_lo.value;
        dash.main_waste_hi = mw_hi.value;
        dash.main_waste_points = static_cast<uint16_t>(
            mw_lo.value | (static_cast<uint16_t>(mw_hi.value) << 8)
        );
        dash.main_waste_percent =
            100.0 * static_cast<double>(dash.main_waste_points) /
            static_cast<double>(l4150::kMainWasteMaxPoints);
    }

    notify("Чтение Platen Pad Counter (0x0032)...");
    auto pp_lo = read_eeprom_byte(l4150::kPlatenPadLoAddr);
    notify("Чтение Platen Pad Counter (0x0033)...");
    auto pp_hi = read_eeprom_byte(l4150::kPlatenPadHiAddr);
    if (pp_lo.ok && pp_hi.ok) {
        dash.platen_pad_ok = true;
        dash.platen_pad_lo = pp_lo.value;
        dash.platen_pad_hi = pp_hi.value;
        dash.platen_pad_points = static_cast<uint16_t>(
            pp_lo.value | (static_cast<uint16_t>(pp_hi.value) << 8)
        );
        dash.platen_pad_percent =
            100.0 * static_cast<double>(dash.platen_pad_points) /
            static_cast<double>(l4150::kPlatenPadMaxPoints);
    }

    std::string sn;
    sn.reserve(10);
    bool all_sn_ok = true;
    for (uint16_t addr = l4150::kSerialStartAddr; addr <= l4150::kSerialEndAddr; ++addr) {
        std::ostringstream msg;
        msg << "Чтение серийного номера (0x" << std::uppercase << std::hex << std::setw(4)
            << std::setfill('0') << addr << ")...";
        notify(msg.str());
        auto r = read_eeprom_byte(addr);
        if (r.ok) {
            sn.push_back((r.value >= 0x20 && r.value <= 0x7E) ? static_cast<char>(r.value) : '.');
        } else {
            all_sn_ok = false;
            sn.push_back('?');
        }
    }
    dash.serial_ok = all_sn_ok;
    dash.serial_number = sn;

    dash.valid = dash.st2.ok || dash.main_waste_ok || dash.platen_pad_ok || dash.serial_ok;
    return dash;
}

EepromDump EpsonL4150Diagnostics::scan_eeprom_readonly(
    uint16_t start_address,
    uint16_t end_address,
    uint32_t inter_read_delay_ms,
    const std::string& printer_model,
    const std::string& ieee1284_id,
    const ScanProgressCallback& on_progress
) {
    if (end_address < start_address) {
        std::swap(start_address, end_address);
    }

    const size_t total = static_cast<size_t>(end_address) - static_cast<size_t>(start_address) + 1u;
    EepromDump dump;
    dump.start_address = start_address;
    dump.data.assign(total, 0x00);
    dump.valid_mask.assign(total, false);
    dump.printer_model = printer_model;
    dump.ieee1284_id = ieee1284_id;
    dump.timestamp_utc = current_utc_timestamp();

    for (size_t i = 0; i < total; ++i) {
        const auto addr = static_cast<uint16_t>(start_address + i);
        const auto r = read_eeprom_byte(addr);
        if (r.ok) {
            dump.data[i] = r.value;
            dump.valid_mask[i] = true;
        }
        if (on_progress) {
            on_progress(addr, i + 1, total, r.ok);
        }
        if (inter_read_delay_ms > 0 && i + 1 < total) {
            std::this_thread::sleep_for(std::chrono::milliseconds(inter_read_delay_ms));
        }
    }

    return dump;
}

bool EpsonL4150Diagnostics::save_dump_bin(
    const EepromDump& dump,
    const std::filesystem::path& path,
    std::string& err
) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        err = "Failed to open binary file for writing: " + path.string();
        return false;
    }
    if (!dump.data.empty()) {
        ofs.write(
            reinterpret_cast<const char*>(dump.data.data()),
            static_cast<std::streamsize>(dump.data.size())
        );
    }
    if (!ofs.good()) {
        err = "I/O error while writing binary dump: " + path.string();
        return false;
    }
    return true;
}

bool EpsonL4150Diagnostics::save_dump_txt(
    const EepromDump& dump,
    const std::filesystem::path& path,
    std::string& err
) {
    std::ofstream ofs(path, std::ios::trunc);
    if (!ofs) {
        err = "Failed to open text dump file for writing: " + path.string();
        return false;
    }

    ofs << "=== Light Printer Maintenance v2.1 — EEPROM Backup (D4) ===\n";
    ofs << "Timestamp (UTC) : " << (dump.timestamp_utc.empty() ? current_utc_timestamp() : dump.timestamp_utc) << "\n";
    ofs << "Printer Model   : " << (dump.printer_model.empty() ? "Epson L4150" : dump.printer_model) << "\n";
    ofs << "IEEE-1284 ID    : " << (dump.ieee1284_id.empty() ? "N/A" : dump.ieee1284_id) << "\n";
    ofs << "Start Address   : 0x" << std::uppercase << std::hex << std::setw(4) << std::setfill('0')
        << dump.start_address << "\n";
    ofs << "Length          : " << std::dec << dump.data.size() << " bytes ("
        << dump.valid_count() << " valid)\n";
    ofs << "===========================================================\n\n";
    ofs << "ADDR   00 01 02 03 04 05 06 07  08 09 0A 0B 0C 0D 0E 0F  | ASCII\n";
    ofs << "----------------------------------------------------------------------------\n";

    for (size_t row = 0; row < dump.data.size(); row += 16) {
        const auto row_addr = static_cast<uint16_t>(dump.start_address + row);
        ofs << "0x" << std::uppercase << std::hex << std::setw(4) << std::setfill('0') << row_addr << " ";

        std::string ascii_col;
        for (size_t col = 0; col < 16; ++col) {
            if (col == 8) {
                ofs << " ";
            }
            const size_t idx = row + col;
            if (idx < dump.data.size()) {
                const bool valid = (idx < dump.valid_mask.size()) ? dump.valid_mask[idx] : true;
                if (valid) {
                    const uint8_t b = dump.data[idx];
                    ofs << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
                        << static_cast<unsigned>(b) << " ";
                    ascii_col.push_back((b >= 0x20 && b <= 0x7E) ? static_cast<char>(b) : '.');
                } else {
                    ofs << "?? ";
                    ascii_col.push_back('?');
                }
            } else {
                ofs << "   ";
                ascii_col.push_back(' ');
            }
        }
        ofs << " | " << ascii_col << "\n";
    }

    if (!ofs.good()) {
        err = "I/O error while writing text dump: " + path.string();
        return false;
    }
    return true;
}

std::optional<EepromDump> EpsonL4150Diagnostics::load_dump_bin(
    const std::filesystem::path& path,
    uint16_t base_address,
    std::string& err
) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        err = "Cannot open binary dump file: " + path.string();
        return std::nullopt;
    }
    const std::streamsize size = ifs.tellg();
    if (size <= 0 || size > 65536) {
        err = "Invalid EEPROM dump size (expected 1..65536 bytes).";
        return std::nullopt;
    }
    ifs.seekg(0, std::ios::beg);

    EepromDump dump;
    dump.start_address = base_address;
    dump.data.resize(static_cast<size_t>(size));
    dump.valid_mask.assign(static_cast<size_t>(size), true);

    if (!ifs.read(reinterpret_cast<char*>(dump.data.data()), size)) {
        err = "Failed to read binary dump bytes from: " + path.string();
        return std::nullopt;
    }
    return dump;
}

DumpDiffReport EpsonL4150Diagnostics::diff_dumps(
    const EepromDump& before,
    const EepromDump& after,
    uint16_t nominal_waste_limit
) {
    DumpDiffReport report;
    const size_t common_len = std::min(before.data.size(), after.data.size());
    const uint16_t base = before.start_address;

    for (size_t i = 0; i < common_len; ++i) {
        const bool ok_b = (i < before.valid_mask.size()) ? before.valid_mask[i] : true;
        const bool ok_a = (i < after.valid_mask.size()) ? after.valid_mask[i] : true;
        if (!ok_b || !ok_a) {
            continue;
        }
        if (before.data[i] != after.data[i]) {
            ByteDiff d;
            d.address = static_cast<uint16_t>(base + i);
            d.before_val = before.data[i];
            d.after_val = after.data[i];
            d.delta = static_cast<int32_t>(after.data[i]) - static_cast<int32_t>(before.data[i]);
            report.byte_diffs.push_back(d);
        }
    }

    for (size_t i = 0; i + 1 < common_len; ++i) {
        const bool changed = (before.data[i] != after.data[i]) || (before.data[i + 1] != after.data[i + 1]);
        if (!changed) {
            continue;
        }

        const uint16_t b_le = static_cast<uint16_t>(before.data[i] | (static_cast<uint16_t>(before.data[i + 1]) << 8));
        const uint16_t a_le = static_cast<uint16_t>(after.data[i] | (static_cast<uint16_t>(after.data[i + 1]) << 8));
        const int32_t delta_le = static_cast<int32_t>(a_le) - static_cast<int32_t>(b_le);

        if (delta_le > 0 && delta_le <= 1000 && a_le <= static_cast<uint32_t>(nominal_waste_limit) * 2u) {
            CounterCandidate c;
            c.address = static_cast<uint16_t>(base + i);
            c.is_big_endian = false;
            c.before_u16 = b_le;
            c.after_u16 = a_le;
            c.delta = delta_le;
            c.fill_percent = (nominal_waste_limit > 0)
                                 ? (100.0 * static_cast<double>(a_le) / static_cast<double>(nominal_waste_limit))
                                 : 0.0;
            c.reason = "Monotonic increment (16-bit LE)";
            report.counter_candidates.push_back(std::move(c));
        }
    }

    return report;
}

} // namespace lpm
