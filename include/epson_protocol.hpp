#pragma once

#include "d4_transport.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace lpm {

/* Known Epson L4150 EEPROM map (Read + Factory Waste Ink Reset) */
namespace l4150 {
    inline constexpr uint16_t kErrorLatchAddr      = 0x001C;
    inline constexpr uint16_t kServiceByteAddr     = 0x002F;
    inline constexpr uint16_t kMainWasteLoAddr     = 0x0030;
    inline constexpr uint16_t kMainWasteHiAddr     = 0x0031;
    inline constexpr uint16_t kPlatenPadLoAddr     = 0x0032;
    inline constexpr uint16_t kPlatenPadHiAddr     = 0x0033;
    inline constexpr uint16_t kMainWasteExtLoAddr  = 0x0034;
    inline constexpr uint16_t kMainWasteExtHiAddr  = 0x0035;
    inline constexpr uint16_t kMainMarkerAddr      = 0x0036;
    inline constexpr uint16_t kPlatenMarkerAddr    = 0x0037;
    inline constexpr uint16_t kSerialStartAddr     = 0x0644;
    inline constexpr uint16_t kSerialEndAddr       = 0x064D;
    inline constexpr uint16_t kMainWasteMaxPoints  = 10897;
    inline constexpr uint16_t kPlatenPadMaxPoints  = 2588;
    inline constexpr uint8_t  kFactoryResetMarker  = 0x5E;
} // namespace l4150

struct InkChannelLevel {
    std::string color_name;
    uint8_t percent = 0;
};

struct PrinterStatusST2 {
    bool ok = false;
    bool lpt_status_valid = false;
    uint8_t lpt_status = 0;

    bool has_state_code = false;
    uint8_t state_code = 0;
    std::string state_text;

    bool has_error_code = false;
    uint8_t error_code = 0;
    std::string error_text;
    bool maintenance_required = false;

    std::string serial_from_st2;
    std::vector<InkChannelLevel> ink_levels;
    std::vector<uint8_t> raw_payload;
    std::string raw_ascii;
    std::string error_message;
};

struct EepromReadResult {
    bool ok = false;
    uint16_t address = 0;
    uint8_t value = 0;
    std::vector<uint8_t> raw_response;
    std::string raw_ascii;
    std::string error_message;
};

struct EepromWriteResult {
    bool ok = false;
    uint16_t address = 0;
    uint8_t value = 0;
    std::vector<uint8_t> raw_response;
    std::string raw_ascii;
    std::string error_message;
};

struct WasteResetStepLog {
    std::string description;
    uint16_t address = 0;
    uint8_t value = 0;
    bool is_write = true;
    bool ok = false;
    std::string detail;
};

struct WasteResetReport {
    bool ok = false;
    std::string backup_file;
    std::vector<WasteResetStepLog> steps;
    std::string error_message;
};

struct L4150DashboardData {
    bool valid = false;
    std::string timestamp_utc;
    std::string model_name;
    std::string ieee1284_id;

    PrinterStatusST2 st2;

    bool serial_ok = false;
    std::string serial_number;

    bool main_waste_ok = false;
    uint8_t main_waste_lo = 0;
    uint8_t main_waste_hi = 0;
    uint16_t main_waste_points = 0;
    double main_waste_percent = 0.0;

    bool platen_pad_ok = false;
    uint8_t platen_pad_lo = 0;
    uint8_t platen_pad_hi = 0;
    uint16_t platen_pad_points = 0;
    double platen_pad_percent = 0.0;

    bool service_byte_ok = false;
    uint8_t service_byte_002f = 0;
};

struct EepromDump {
    uint16_t start_address = 0x0000;
    std::vector<uint8_t> data;
    std::vector<bool> valid_mask;
    std::string printer_model;
    std::string ieee1284_id;
    std::string timestamp_utc;

    [[nodiscard]] size_t size() const noexcept { return data.size(); }
    [[nodiscard]] size_t valid_count() const noexcept;
};

struct ByteDiff {
    uint16_t address = 0;
    uint8_t before_val = 0;
    uint8_t after_val = 0;
    int32_t delta = 0;
};

struct CounterCandidate {
    uint16_t address = 0;
    bool is_big_endian = false;
    uint16_t before_u16 = 0;
    uint16_t after_u16 = 0;
    int32_t delta = 0;
    double fill_percent = 0.0;
    std::string reason;
};

struct DumpDiffReport {
    std::vector<ByteDiff> byte_diffs;
    std::vector<CounterCandidate> counter_candidates;
};

/**
 * Diagnostic & Waste Ink Maintenance protocol layer for Epson L4150 over IEEE 1284.4 (D4).
 */
class EpsonL4150Diagnostics {
public:
    EpsonL4150Diagnostics(UsbConnection& conn, D4Transport& d4);

    [[nodiscard]] PrinterStatusST2 query_status_st2();

    [[nodiscard]] EepromReadResult read_eeprom_byte(uint16_t address);

    /**
     * Writes a single EEPROM byte using verified L4150 factory command (0x42):
     *   7C 7C 10 00 49 08 42 BD 21 <ADDR_LO> <ADDR_HI> <VAL> "Bsboujgp"
     * Verifies exact printer reply: "||:42:OK;\x0C"
     */
    [[nodiscard]] EepromWriteResult write_eeprom_byte_l4150(uint16_t address, uint8_t value);

    /**
     * Executes the exact 12-step factory Waste Ink Pad reset sequence for Epson L4150
     * (Main Pad + Platen Pad -> 0%, markers 0x0036/0x0037 = 0x5E, latch 0x001C = 0x00).
     * Automatically saves a pre-reset backup text file before writing.
     */
    using ResetProgressCallback = std::function<void(size_t step, size_t total, const std::string& label)>;

    [[nodiscard]] WasteResetReport reset_waste_ink_counters_l4150(
        bool reset_main_pad = true,
        bool reset_platen_pad = true,
        const ResetProgressCallback& on_progress = nullptr
    );

    using DashboardProgressCallback = std::function<void(size_t step, size_t total, const std::string& label)>;

    [[nodiscard]] L4150DashboardData read_l4150_dashboard(
        const std::string& model_name,
        const std::string& ieee1284_id,
        const DashboardProgressCallback& on_progress = nullptr
    );

    using ScanProgressCallback = std::function<void(uint16_t addr, size_t done, size_t total, bool ok)>;

    [[nodiscard]] EepromDump scan_eeprom_readonly(
        uint16_t start_address,
        uint16_t end_address,
        uint32_t inter_read_delay_ms,
        const std::string& printer_model,
        const std::string& ieee1284_id,
        const ScanProgressCallback& on_progress = nullptr
    );

    static bool save_dump_bin(const EepromDump& dump, const std::filesystem::path& path, std::string& err);
    static bool save_dump_txt(const EepromDump& dump, const std::filesystem::path& path, std::string& err);
    static std::optional<EepromDump> load_dump_bin(
        const std::filesystem::path& path,
        uint16_t base_address,
        std::string& err
    );

    [[nodiscard]] static DumpDiffReport diff_dumps(
        const EepromDump& before,
        const EepromDump& after,
        uint16_t nominal_waste_limit = l4150::kMainWasteMaxPoints
    );

    [[nodiscard]] static std::string current_utc_timestamp();
    [[nodiscard]] static std::string decode_state_code(uint8_t code);
    [[nodiscard]] static std::string decode_error_code(uint8_t code);

private:
    static bool parse_eeprom_ps_reply(
        const std::vector<uint8_t>& payload,
        uint16_t expected_addr,
        uint8_t& out_value
    );

    static bool parse_eeprom_write_ok(const std::vector<uint8_t>& payload);

    static std::string bytes_to_printable(const std::vector<uint8_t>& data);

    UsbConnection& conn_;
    D4Transport& d4_;
};

} // namespace lpm
