#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "d4_transport.hpp"
#include "epson_protocol.hpp"
#include "usb_transport.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

/* ========================= ANSI Color Palette ========================= */
namespace ansi {
    inline constexpr const char* Reset      = "\x1b[0m";
    inline constexpr const char* Bold       = "\x1b[1m";
    inline constexpr const char* Dim        = "\x1b[2m";
    inline constexpr const char* Red        = "\x1b[31m";
    inline constexpr const char* Green      = "\x1b[32m";
    inline constexpr const char* Yellow     = "\x1b[33m";
    inline constexpr const char* Blue       = "\x1b[34m";
    inline constexpr const char* Magenta    = "\x1b[35m";
    inline constexpr const char* Cyan       = "\x1b[36m";
    inline constexpr const char* White      = "\x1b[37m";
    inline constexpr const char* BrightRed  = "\x1b[91m";
    inline constexpr const char* BrightGrn  = "\x1b[92m";
    inline constexpr const char* BrightYel  = "\x1b[93m";
    inline constexpr const char* BrightMag  = "\x1b[95m";
    inline constexpr const char* BrightCyn  = "\x1b[96m";
    inline constexpr const char* ClearScr   = "\x1b[2J\x1b[H";
} // namespace ansi

constexpr size_t kBoxWidth = 84;

void init_windows_console() {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut != INVALID_HANDLE_VALUE && hOut != nullptr) {
        DWORD mode = 0;
        if (GetConsoleMode(hOut, &mode)) {
            mode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
            SetConsoleMode(hOut, mode);
        }
    }
}

/* Counts visible UTF-8 codepoints while skipping ANSI SGR escape sequences. */
size_t visible_utf8_width(const std::string& s) {
    size_t width = 0;
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '\x1b' && i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && s[i] != 'm') {
                ++i;
            }
            if (i < s.size()) {
                ++i;
            }
            continue;
        }
        const auto ch = static_cast<unsigned char>(s[i]);
        if ((ch & 0xC0u) != 0x80u) {
            ++width;
        }
        ++i;
    }
    return width;
}

std::string repeat_str(const std::string& unit, size_t count) {
    std::string out;
    out.reserve(unit.size() * count);
    for (size_t i = 0; i < count; ++i) {
        out += unit;
    }
    return out;
}

void print_box_top(const std::string& title = "") {
    std::cout << ansi::BrightCyn << "╔";
    if (title.empty()) {
        std::cout << repeat_str("═", kBoxWidth - 2);
    } else {
        const std::string decorated = " " + title + " ";
        const size_t tlen = visible_utf8_width(decorated);
        const size_t inner = kBoxWidth - 2;
        if (tlen + 2 >= inner) {
            std::cout << decorated;
        } else {
            const size_t left = 2;
            const size_t right = inner - left - tlen;
            std::cout << repeat_str("═", left)
                      << ansi::Bold << ansi::White << decorated << ansi::Reset << ansi::BrightCyn
                      << repeat_str("═", right);
        }
    }
    std::cout << "╗" << ansi::Reset << "\n";
}

void print_box_sep(const std::string& title = "") {
    std::cout << ansi::BrightCyn << "╠";
    if (title.empty()) {
        std::cout << repeat_str("═", kBoxWidth - 2);
    } else {
        const std::string decorated = " " + title + " ";
        const size_t tlen = visible_utf8_width(decorated);
        const size_t inner = kBoxWidth - 2;
        const size_t left = 2;
        const size_t right = (inner > left + tlen) ? (inner - left - tlen) : 0;
        std::cout << repeat_str("═", left)
                  << ansi::Bold << ansi::BrightYel << decorated << ansi::Reset << ansi::BrightCyn
                  << repeat_str("═", right);
    }
    std::cout << "╣" << ansi::Reset << "\n";
}

void print_box_bottom() {
    std::cout << ansi::BrightCyn << "╚" << repeat_str("═", kBoxWidth - 2) << "╝" << ansi::Reset << "\n";
}

void print_box_line(const std::string& content) {
    const size_t inner = kBoxWidth - 4;
    const size_t vis = visible_utf8_width(content);
    const size_t pad = (vis < inner) ? (inner - vis) : 0;
    std::cout << ansi::BrightCyn << "║ " << ansi::Reset
              << content
              << std::string(pad, ' ')
              << ansi::BrightCyn << " ║" << ansi::Reset << "\n";
}

std::string render_progress_bar(double percent, size_t bar_width = 28) {
    const double clamped = std::clamp(percent, 0.0, 100.0);
    const auto filled = static_cast<size_t>((clamped / 100.0) * static_cast<double>(bar_width) + 0.5);
    const size_t empty = (bar_width > filled) ? (bar_width - filled) : 0;

    const char* color = ansi::BrightGrn;
    if (percent >= 90.0) {
        color = ansi::BrightRed;
    } else if (percent >= 70.0) {
        color = ansi::BrightYel;
    }

    std::ostringstream oss;
    oss << "[" << color << repeat_str("█", filled) << ansi::Dim << repeat_str("░", empty)
        << ansi::Reset << "] " << color << ansi::Bold << std::fixed << std::setprecision(2)
        << std::setw(6) << percent << "%" << ansi::Reset;
    return oss.str();
}

std::string hex_u16(uint16_t v) {
    std::ostringstream oss;
    oss << "0x" << std::uppercase << std::hex << std::setw(4) << std::setfill('0') << v;
    return oss.str();
}

std::string hex_u8(uint8_t v) {
    std::ostringstream oss;
    oss << "0x" << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
        << static_cast<unsigned>(v);
    return oss.str();
}

bool parse_hex_u16(const std::string& s, uint16_t& out) {
    try {
        size_t idx = 0;
        unsigned long val = std::stoul(s, &idx, 16);
        if (idx != s.size() || val > 0xFFFFul) {
            return false;
        }
        out = static_cast<uint16_t>(val);
        return true;
    } catch (...) {
        return false;
    }
}

std::string prompt_line(const std::string& prompt) {
    std::cout << ansi::BrightCyn << prompt << ansi::Reset << std::flush;
    std::string line;
    std::getline(std::cin, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.pop_back();
    }
    return line;
}

std::vector<usb_device_info_t> enumerate_epson_printers() {
    std::array<usb_device_info_t, USB_MAX_DEVICES> buf{};
    size_t count = 0;
    usb_status_t st = usb_enumerate_printers(USB_EPSON_VID, buf.data(), buf.size(), &count);
    std::vector<usb_device_info_t> res;
    if (st == USB_OK || st == USB_ERR_BUFFER_TOO_SMALL) {
        const size_t n = std::min(count, buf.size());
        res.assign(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(n));
    }
    return res;
}

void print_hex_log_window(const lpm::D4Transport& d4, size_t max_rows = 8) {
    print_box_sep("HEX-лог пакетов D4 (последние обмены)");
    const auto& log = d4.packet_log();
    if (log.empty()) {
        print_box_line(std::string(ansi::Dim) + "(пакетов пока нет — выполните подключение или диагностику)" + ansi::Reset);
        return;
    }

    const size_t start = (log.size() > max_rows) ? (log.size() - max_rows) : 0;
    for (size_t i = start; i < log.size(); ++i) {
        const auto& e = log[i];
        const bool is_tx = (e.dir == lpm::PacketDirection::Tx);
        std::ostringstream line;
        line << ansi::Dim << e.timestamp << " " << ansi::Reset
             << (is_tx ? (std::string(ansi::BrightYel) + "TX -> ") : (std::string(ansi::BrightGrn) + "RX <- "))
             << ansi::Reset << ansi::Bold << e.label << ansi::Reset;
        print_box_line(line.str());

        std::string hex = lpm::D4Transport::format_hex(e.bytes, 24);
        print_box_line(std::string("   ") + ansi::Dim + hex + ansi::Reset);
    }
}

void render_header_status(
    const lpm::UsbConnection& conn,
    const lpm::D4Transport& d4,
    const usb_device_info_t& info,
    bool has_info
) {
    print_box_top("LIGHT PRINTER MAINTENANCE v2.1 — EPSON L4150 (DIAGNOSTICS + RESET)");

    std::ostringstream badges;
    badges << ansi::BrightMag << ansi::Bold << "[FACTORY RESET READY]" << ansi::Reset << "  ";
    if (conn.is_open()) {
        badges << ansi::BrightGrn << "[USB CONNECTED]" << ansi::Reset << "  ";
    } else {
        badges << ansi::BrightRed << "[USB DISCONNECTED]" << ansi::Reset << "  ";
    }
    if (d4.is_channel_open()) {
        badges << ansi::BrightCyn << "[D4 OPEN: " << d4.service_name() << " @ "
               << hex_u8(d4.socket_id()) << "]" << ansi::Reset;
    } else {
        badges << ansi::Yellow << "[D4 CLOSED]" << ansi::Reset;
    }
    print_box_line(badges.str());

    if (has_info && conn.is_open()) {
        std::ostringstream dev_line;
        dev_line << "Принтер: " << ansi::Bold << info.model_name << ansi::Reset
                 << "  (VID " << hex_u16(info.vid) << " / PID " << hex_u16(info.pid) << ")";
        print_box_line(dev_line.str());
    } else {
        print_box_line(std::string(ansi::Dim) + "Принтер не подключен. Выберите пункт [1] для подключения и D4-рукопожатия." + ansi::Reset);
    }
}

void render_dashboard_panel(const lpm::L4150DashboardData& dash) {
    print_box_top("ДАШБОРД: СОСТОЯНИЕ ПРИНТЕРА EPSON L4150");

    std::ostringstream model_row;
    model_row << "Модель       : " << ansi::Bold << dash.model_name << ansi::Reset
              << "   |   Время (UTC): " << ansi::Dim << dash.timestamp_utc << ansi::Reset;
    print_box_line(model_row.str());

    std::ostringstream sn_row;
    sn_row << "Серийный №   : " << ansi::BrightCyn << ansi::Bold
           << (dash.serial_ok ? dash.serial_number : (dash.serial_number + " (частично)"))
           << ansi::Reset << ansi::Dim << "  [EEPROM 0x0644..0x064D]" << ansi::Reset;
    print_box_line(sn_row.str());

    if (dash.st2.ok) {
        std::ostringstream st_row;
        st_row << "Статус ST2   : " << ansi::Bold
               << (dash.st2.has_state_code ? (dash.st2.state_text + " (" + hex_u8(dash.st2.state_code) + ")") : "OK")
               << ansi::Reset;
        if (dash.st2.has_error_code) {
            const char* err_col = (dash.st2.error_code == 0x00) ? ansi::BrightGrn : ansi::BrightRed;
            st_row << "  |  Ошибка: " << err_col << ansi::Bold
                   << dash.st2.error_text << " (" << hex_u8(dash.st2.error_code) << ")" << ansi::Reset;
        }
        print_box_line(st_row.str());

        if (dash.st2.maintenance_required) {
            print_box_line(
                std::string(ansi::BrightRed) + ansi::Bold +
                "  [!] АКТИВЕН ФЛАГ 0x10: MAINTENANCE REQUEST (ТРЕБУЕТСЯ ОБСЛУЖИВАНИЕ ПАМПЕРСА)" +
                ansi::Reset
            );
        }
    } else {
        print_box_line(
            std::string("Статус ST2   : ") + ansi::Yellow + "Нет ответа (" + dash.st2.error_message + ")" + ansi::Reset
        );
    }

    print_box_sep("Счетчики отработки и служебная память EEPROM");

    if (dash.main_waste_ok) {
        std::ostringstream mw_row;
        mw_row << "Main Waste Pad [0x0030..31]: "
               << render_progress_bar(dash.main_waste_percent, 24);
        print_box_line(mw_row.str());

        std::ostringstream mw_det;
        mw_det << "   Значение: " << ansi::Bold << dash.main_waste_points << ansi::Reset
               << " / " << lpm::l4150::kMainWasteMaxPoints << " пт  "
               << ansi::Dim << "(LE bytes: " << hex_u8(dash.main_waste_lo) << " "
               << hex_u8(dash.main_waste_hi) << ")" << ansi::Reset;
        print_box_line(mw_det.str());
    } else {
        print_box_line(std::string("Main Waste Pad [0x0030..31]: ") + ansi::BrightRed + "Ошибка чтения" + ansi::Reset);
    }

    if (dash.platen_pad_ok) {
        std::ostringstream pp_row;
        pp_row << "Platen Pad     [0x0032..33]: "
               << render_progress_bar(dash.platen_pad_percent, 24);
        print_box_line(pp_row.str());

        std::ostringstream pp_det;
        pp_det << "   Значение: " << ansi::Bold << dash.platen_pad_points << ansi::Reset
               << " / " << lpm::l4150::kPlatenPadMaxPoints << " пт  "
               << ansi::Dim << "(LE bytes: " << hex_u8(dash.platen_pad_lo) << " "
               << hex_u8(dash.platen_pad_hi) << ")" << ansi::Reset;
        print_box_line(pp_det.str());
    } else {
        print_box_line(std::string("Platen Pad     [0x0032..33]: ") + ansi::BrightRed + "Ошибка чтения" + ansi::Reset);
    }

    if (dash.service_byte_ok) {
        std::bitset<8> bits(dash.service_byte_002f);
        std::ostringstream sb_row;
        sb_row << "Служебный байт [0x002F]    : " << ansi::BrightYel << ansi::Bold
               << hex_u8(dash.service_byte_002f) << ansi::Reset
               << "  (dec: " << static_cast<unsigned>(dash.service_byte_002f)
               << ", bin: " << bits.to_string() << ")";
        print_box_line(sb_row.str());
    } else {
        print_box_line(std::string("Служебный байт [0x002F]    : ") + ansi::BrightRed + "Ошибка чтения" + ansi::Reset);
    }

    if (!dash.st2.ink_levels.empty()) {
        print_box_sep("Уровень чернил (из @BDC ST2)");
        for (const auto& ink : dash.st2.ink_levels) {
            std::ostringstream ik;
            ik << std::left << std::setw(18) << ink.color_name << ": "
               << render_progress_bar(static_cast<double>(ink.percent), 20);
            print_box_line(ik.str());
        }
    }

    print_box_bottom();
}

void render_reset_report(const lpm::WasteResetReport& rep) {
    print_box_top("ОТЧЕТ О СБРОСЕ СЧЕТЧИКОВ ПАМПЕРСА EPSON L4150 (FACTORY 0x42)");

    if (!rep.backup_file.empty()) {
        print_box_line(
            std::string("Предварительный бэкап сохранен: ") + ansi::BrightCyn + rep.backup_file + ansi::Reset
        );
    }

    print_box_sep("Журнал выполненных шагов EEPROM");
    for (size_t i = 0; i < rep.steps.size(); ++i) {
        const auto& st = rep.steps[i];
        std::ostringstream row;
        row << "[" << std::setw(2) << (i + 1) << "] "
            << (st.ok ? (std::string(ansi::BrightGrn) + "OK  " + ansi::Reset)
                      : (std::string(ansi::BrightRed) + "ERR " + ansi::Reset))
            << (st.is_write ? "WRITE " : "READ  ")
            << hex_u16(st.address) << " = " << hex_u8(st.value)
            << "  " << ansi::Dim << st.description << ansi::Reset;
        print_box_line(row.str());
    }

    print_box_sep("Результат");
    if (rep.ok) {
        print_box_line(
            std::string(ansi::BrightGrn) + ansi::Bold +
            "СБРОС УСПЕШНО ВЫПОЛНЕН ДО 0.00%! (||:42:OK; на всех шагах)" + ansi::Reset
        );
        print_box_line(
            std::string(ansi::BrightYel) +
            "ВАЖНО: Выключите принтер кнопкой на корпусе на 3 секунды и включите снова!" + ansi::Reset
        );
    } else {
        print_box_line(
            std::string(ansi::BrightRed) + ansi::Bold + "ОШИБКА СБРОСА: " + rep.error_message + ansi::Reset
        );
    }
    print_box_bottom();
}

void print_printers_table(const std::vector<usb_device_info_t>& list) {
    print_box_top("ОБНАРУЖЕННЫЕ USB-ПРИНТЕРЫ EPSON (VID 0x04B8)");
    if (list.empty()) {
        print_box_line(std::string(ansi::BrightRed) + "Принтеры Epson не найдены. Проверьте USB-кабель и питание." + ansi::Reset);
        print_box_bottom();
        return;
    }
    for (size_t i = 0; i < list.size(); ++i) {
        const auto& d = list[i];
        std::ostringstream head;
        head << "[" << i << "] " << ansi::Bold << d.model_name << ansi::Reset;
        if (d.is_l4150_match) {
            head << " " << ansi::BrightGrn << "[L4150]" << ansi::Reset;
        }
        if (d.supports_d4) {
            head << " " << ansi::BrightCyn << "[D4]" << ansi::Reset;
        }
        print_box_line(head.str());

        std::ostringstream ids;
        ids << "    VID: " << hex_u16(d.vid) << "  PID: " << hex_u16(d.pid);
        print_box_line(ids.str());

        if (d.ieee1284_id[0] != '\0') {
            std::string id_str = d.ieee1284_id;
            if (id_str.size() > 72) {
                id_str = id_str.substr(0, 69) + "...";
            }
            print_box_line(std::string("    1284: ") + ansi::Dim + id_str + ansi::Reset);
        }
    }
    print_box_bottom();
}

void print_diff_report(const lpm::DumpDiffReport& rep) {
    print_box_top("СРАВНЕНИЕ ДАМПОВ EEPROM (READ-ONLY DIFF)");
    if (rep.byte_diffs.empty()) {
        print_box_line(std::string(ansi::BrightGrn) + "Различий между дампами не найдено." + ansi::Reset);
        print_box_bottom();
        return;
    }

    print_box_line("ADDR     BEFORE   AFTER    DELTA");
    for (const auto& d : rep.byte_diffs) {
        std::ostringstream row;
        row << hex_u16(d.address) << "   " << hex_u8(d.before_val) << "     "
            << ansi::BrightYel << hex_u8(d.after_val) << ansi::Reset << "     "
            << std::showpos << d.delta << std::noshowpos;
        print_box_line(row.str());
    }

    if (!rep.counter_candidates.empty()) {
        print_box_sep("Кандидаты 16-bit LE счетчиков");
        for (const auto& c : rep.counter_candidates) {
            std::ostringstream row;
            row << hex_u16(c.address) << " (LE): " << c.before_u16 << " -> " << ansi::BrightGrn
                << c.after_u16 << ansi::Reset << " (+" << c.delta << ", ~" << std::fixed
                << std::setprecision(2) << c.fill_percent << "%)";
            print_box_line(row.str());
        }
    }
    print_box_bottom();
}

void print_cli_help() {
    std::cout
        << "Light Printer Maintenance v2.1 — Epson L4150 D4 Diagnostics & Waste Ink Reset\n\n"
        << "Usage:\n"
        << "  light_printer_maintenance.exe                          Interactive ANSI TUI\n"
        << "  light_printer_maintenance.exe --list                   List connected Epson USB printers\n"
        << "  light_printer_maintenance.exe --dashboard              Full L4150 dashboard (ST2 + counters + SN)\n"
        << "  light_printer_maintenance.exe --status                 Query binary @BDC ST2 status over D4\n"
        << "  light_printer_maintenance.exe --reset-waste            Reset L4150 Main + Platen counters to 0%\n"
        << "  light_printer_maintenance.exe --dump <S> <E> <PREFIX>  Read-Only EEPROM dump [S..E] (hex)\n"
        << "  light_printer_maintenance.exe --diff <A.bin> <B.bin>   Compare two binary EEPROM backups\n";
}

int run_cli_mode(int argc, char* argv[]) {
    const std::string cmd = argv[1];
    if (cmd == "--help" || cmd == "-h") {
        print_cli_help();
        return 0;
    }
    if (cmd == "--list") {
        print_printers_table(enumerate_epson_printers());
        return 0;
    }
    if (cmd == "--diff") {
        if (argc < 4) {
            std::cerr << "Error: specify two .bin files for --diff.\n";
            return 1;
        }
        std::string err;
        auto a = lpm::EpsonL4150Diagnostics::load_dump_bin(argv[2], 0x0000, err);
        if (!a) {
            std::cerr << err << "\n";
            return 1;
        }
        auto b = lpm::EpsonL4150Diagnostics::load_dump_bin(argv[3], 0x0000, err);
        if (!b) {
            std::cerr << err << "\n";
            return 1;
        }
        print_diff_report(lpm::EpsonL4150Diagnostics::diff_dumps(*a, *b));
        return 0;
    }

    usb_device_info_t info{};
    usb_status_t fst = usb_find_epson_l4150(&info);
    if (fst != USB_OK) {
        std::cerr << "Epson L4150 not found: " << usb_status_to_string(fst) << "\n";
        return 1;
    }

    lpm::UsbConnection conn;
    usb_status_t ost = conn.open(info.device_path);
    if (ost != USB_OK) {
        std::cerr << "Failed to open USB handle: " << usb_status_to_string(ost) << "\n";
        return 1;
    }

    lpm::D4Transport d4(conn);
    std::string d4_err;
    if (!d4.open_session(d4_err)) {
        std::cerr << "D4 handshake failed: " << d4_err << "\n";
        return 2;
    }

    lpm::EpsonL4150Diagnostics diag(conn, d4);

    if (cmd == "--status") {
        auto st = diag.query_status_st2();
        std::cout << "ST2 OK: " << (st.ok ? "yes" : "no") << "\n";
        if (st.has_state_code) {
            std::cout << "State : " << st.state_text << " (" << hex_u8(st.state_code) << ")\n";
        }
        if (st.has_error_code) {
            std::cout << "Error : " << st.error_text << " (" << hex_u8(st.error_code) << ")\n";
        }
        std::cout << "RAW   : " << lpm::D4Transport::format_hex(st.raw_payload, 64) << "\n";
        d4.close_session();
        return st.ok ? 0 : 2;
    }

    if (cmd == "--dashboard") {
        auto dash = diag.read_l4150_dashboard(info.model_name, info.ieee1284_id);
        render_dashboard_panel(dash);
        d4.close_session();
        return dash.valid ? 0 : 2;
    }

    if (cmd == "--reset-waste") {
        if (!info.is_l4150_match) {
            std::cerr << "Refusing factory reset: connected printer is not an Epson L4150 Series!\n";
            d4.close_session();
            return 3;
        }
        std::cout << "WARNING: Factory Waste Ink Counter Reset for " << info.model_name << "\n";
        const std::string confirm = prompt_line("Type RESET to confirm: ");
        if (confirm != "RESET") {
            std::cout << "Aborted.\n";
            d4.close_session();
            return 0;
        }
        auto rep = diag.reset_waste_ink_counters_l4150(
            true, true,
            [](size_t step, size_t total, const std::string& label) {
                std::cout << "[" << step << "/" << total << "] " << label << "\n";
            }
        );
        render_reset_report(rep);
        d4.close_session();
        return rep.ok ? 0 : 2;
    }

    if (cmd == "--dump") {
        if (argc < 5) {
            std::cerr << "Usage: --dump <start_hex> <end_hex> <prefix>\n";
            d4.close_session();
            return 1;
        }
        uint16_t start_addr = 0;
        uint16_t end_addr = 0;
        if (!parse_hex_u16(argv[2], start_addr) || !parse_hex_u16(argv[3], end_addr)) {
            std::cerr << "Invalid hex address.\n";
            d4.close_session();
            return 1;
        }
        const std::string prefix = argv[4];
        auto dump = diag.scan_eeprom_readonly(
            start_addr, end_addr, 10, info.model_name, info.ieee1284_id,
            [](uint16_t addr, size_t done, size_t total, bool ok) {
                if (done % 8 == 0 || done == total) {
                    std::cout << "\rRead-Only EEPROM: " << done << "/" << total
                              << " (" << hex_u16(addr) << " " << (ok ? "OK" : "ERR") << ")   " << std::flush;
                }
            }
        );
        std::cout << "\n";
        std::string err;
        lpm::EpsonL4150Diagnostics::save_dump_bin(dump, prefix + ".bin", err);
        lpm::EpsonL4150Diagnostics::save_dump_txt(dump, prefix + ".txt", err);
        std::cout << "Saved " << prefix << ".bin and " << prefix << ".txt ("
                  << dump.valid_count() << "/" << dump.size() << " valid bytes).\n";
        d4.close_session();
        return 0;
    }

    std::cerr << "Unknown command: " << cmd << "\n";
    d4.close_session();
    return 1;
}

} // namespace

int main(int argc, char* argv[]) {
    init_windows_console();

    if (argc > 1) {
        return run_cli_mode(argc, argv);
    }

    lpm::UsbConnection conn;
    lpm::D4Transport d4(conn);
    lpm::EpsonL4150Diagnostics diag(conn, d4);

    usb_device_info_t active_info{};
    bool has_active_info = false;
    bool has_dashboard = false;
    lpm::L4150DashboardData last_dashboard{};
    std::string status_banner;

    while (true) {
        std::cout << ansi::ClearScr;
        render_header_status(conn, d4, active_info, has_active_info);

        if (!status_banner.empty()) {
            print_box_sep("Последнее событие");
            print_box_line(status_banner);
        }

        print_box_sep("Главное меню (Диагностика + Сброс памперса)");
        print_box_line("  [1] Подключиться к Epson L4150 и открыть D4-канал (EPSON-CTRL)");
        print_box_line("  [2] Дашборд «Состояние принтера L4150» (ST2 + SN + счетчики + 0x002F)");
        print_box_line("  [3] Запросить бинарный статус @BDC ST2");
        print_box_line("  [4] Прочитать одну ячейку EEPROM по адресу (|| Read-Only)");
        print_box_line("  [5] Снять Read-Only дамп диапазона EEPROM (.bin + .txt)");
        print_box_line("  [6] Сравнить два дампа EEPROM (.bin ДО и ПОСЛЕ)");
        print_box_line("  [7] Показать список USB-принтеров Epson (VID 0x04B8)");
        print_box_line("  [8] Очистить HEX-лог пакетов");
        print_box_line("  [9] Корректно закрыть D4-сессию (CloseChannel + Exit) и отключиться");
        print_box_line(
            std::string("  [") + ansi::BrightMag + ansi::Bold + "R" + ansi::Reset + "] " +
            ansi::BrightMag + ansi::Bold + "СБРОСИТЬ ПАМПЕРС ДО 0% (Main + Platen Pad Factory Reset)" + ansi::Reset
        );
        print_box_line("  [0] Выход");

        print_hex_log_window(d4, 6);
        print_box_bottom();

        if (has_dashboard) {
            std::cout << "\n";
            render_dashboard_panel(last_dashboard);
        }

        const std::string choice = prompt_line("\nВыбор [0-9, R]: ");

        if (choice == "0") {
            d4.close_session();
            conn.close();
            std::cout << ansi::BrightGrn << "D4-сессия закрыта. Завершение работы.\n" << ansi::Reset;
            break;
        } else if (choice == "1") {
            auto list = enumerate_epson_printers();
            if (list.empty()) {
                status_banner = std::string(ansi::BrightRed) + "Принтер Epson (VID 0x04B8) не найден по USB." + ansi::Reset;
                continue;
            }
            size_t selected = 0;
            for (size_t i = 0; i < list.size(); ++i) {
                if (list[i].is_l4150_match) {
                    selected = i;
                    break;
                }
            }
            if (list.size() > 1) {
                print_printers_table(list);
                std::string s = prompt_line("Выберите индекс принтера (Enter = " + std::to_string(selected) + "): ");
                if (!s.empty()) {
                    try {
                        size_t idx = std::stoul(s);
                        if (idx < list.size()) {
                            selected = idx;
                        }
                    } catch (...) {}
                }
            }

            d4.close_session();
            usb_status_t ost = conn.open(list[selected].device_path);
            if (ost != USB_OK) {
                status_banner = std::string(ansi::BrightRed) + "Ошибка открытия USB: " + usb_status_to_string(ost) + ansi::Reset;
                continue;
            }

            active_info = list[selected];
            has_active_info = true;

            std::string err;
            if (d4.open_session(err, "EPSON-CTRL")) {
                status_banner = std::string(ansi::BrightGrn) + "Рукопожатие D4 выполнено! Канал EPSON-CTRL открыт на сокете " +
                                hex_u8(d4.socket_id()) + ansi::Reset;
            } else {
                status_banner = std::string(ansi::BrightRed) + "Ошибка D4-рукопожатия: " + err + ansi::Reset;
            }
        } else if (choice == "2") {
            if (!d4.is_channel_open()) {
                status_banner = std::string(ansi::Yellow) + "Сначала подключитесь к принтеру (пункт [1])." + ansi::Reset;
                continue;
            }
            std::cout << "\n";
            last_dashboard = diag.read_l4150_dashboard(
                has_active_info ? active_info.model_name : "Epson L4150",
                has_active_info ? active_info.ieee1284_id : "",
                [](size_t step, size_t total, const std::string& label) {
                    const double pct = 100.0 * static_cast<double>(step) / static_cast<double>(total);
                    std::cout << "\r  " << render_progress_bar(pct, 20) << "  " << label << "          " << std::flush;
                }
            );
            std::cout << "\n";
            has_dashboard = true;
            status_banner = std::string(ansi::BrightGrn) + "Дашборд Epson L4150 обновлен." + ansi::Reset;
        } else if (choice == "3") {
            if (!d4.is_channel_open()) {
                status_banner = std::string(ansi::Yellow) + "Сначала подключитесь к принтеру (пункт [1])." + ansi::Reset;
                continue;
            }
            auto st = diag.query_status_st2();
            if (st.ok) {
                std::ostringstream oss;
                oss << ansi::BrightGrn << "ST2 OK" << ansi::Reset << " | State: "
                    << (st.has_state_code ? (st.state_text + " (" + hex_u8(st.state_code) + ")") : "N/A");
                if (st.has_error_code) {
                    oss << " | Error: " << st.error_text << " (" << hex_u8(st.error_code) << ")";
                }
                status_banner = oss.str();
            } else {
                status_banner = std::string(ansi::BrightRed) + "Ошибка ST2: " + st.error_message + ansi::Reset;
            }
        } else if (choice == "4") {
            if (!d4.is_channel_open()) {
                status_banner = std::string(ansi::Yellow) + "Сначала подключитесь к принтеру (пункт [1])." + ansi::Reset;
                continue;
            }
            const std::string addr_s = prompt_line("Введите адрес EEPROM в HEX (например, 0030): ");
            uint16_t addr = 0;
            if (!parse_hex_u16(addr_s, addr)) {
                status_banner = std::string(ansi::BrightRed) + "Некорректный HEX-адрес." + ansi::Reset;
                continue;
            }
            auto r = diag.read_eeprom_byte(addr);
            if (r.ok) {
                std::ostringstream oss;
                oss << ansi::BrightGrn << "EEPROM[" << hex_u16(r.address) << "] = " << hex_u8(r.value)
                    << ansi::Reset << " (dec: " << static_cast<unsigned>(r.value)
                    << ", char: '" << ((r.value >= 0x20 && r.value <= 0x7E) ? static_cast<char>(r.value) : '.') << "')";
                status_banner = oss.str();
            } else {
                status_banner = std::string(ansi::BrightRed) + "Ошибка чтения " + hex_u16(addr) + ": " + r.error_message + ansi::Reset;
            }
        } else if (choice == "5") {
            if (!d4.is_channel_open()) {
                status_banner = std::string(ansi::Yellow) + "Сначала подключитесь к принтеру (пункт [1])." + ansi::Reset;
                continue;
            }
            const std::string s_str = prompt_line("Начальный адрес HEX (Enter = 0000): ");
            const std::string e_str = prompt_line("Конечный адрес HEX  (Enter = 00FF): ");
            const std::string pref = prompt_line("Префикс имени файла (Enter = l4150_eeprom): ");

            uint16_t start_addr = 0x0000;
            uint16_t end_addr = 0x00FF;
            if (!s_str.empty() && !parse_hex_u16(s_str, start_addr)) {
                status_banner = std::string(ansi::BrightRed) + "Некорректный начальный адрес." + ansi::Reset;
                continue;
            }
            if (!e_str.empty() && !parse_hex_u16(e_str, end_addr)) {
                status_banner = std::string(ansi::BrightRed) + "Некорректный конечный адрес." + ansi::Reset;
                continue;
            }
            const std::string out_prefix = pref.empty() ? "l4150_eeprom" : pref;

            std::cout << "\n";
            auto dump = diag.scan_eeprom_readonly(
                start_addr, end_addr, 10,
                has_active_info ? active_info.model_name : "Epson L4150",
                has_active_info ? active_info.ieee1284_id : "",
                [](uint16_t addr, size_t done, size_t total, bool ok) {
                    if (done % 4 == 0 || done == total) {
                        const double pct = 100.0 * static_cast<double>(done) / static_cast<double>(total);
                        std::cout << "\r  " << render_progress_bar(pct, 24)
                                  << "  " << hex_u16(addr) << " (" << (ok ? "OK" : "ERR") << ")   " << std::flush;
                    }
                }
            );
            std::cout << "\n";

            std::string err_bin;
            std::string err_txt;
            const bool ok_bin = lpm::EpsonL4150Diagnostics::save_dump_bin(dump, out_prefix + ".bin", err_bin);
            const bool ok_txt = lpm::EpsonL4150Diagnostics::save_dump_txt(dump, out_prefix + ".txt", err_txt);
            if (ok_bin && ok_txt) {
                status_banner = std::string(ansi::BrightGrn) + "Дамп сохранен: " + out_prefix + ".bin / .txt (" +
                                std::to_string(dump.valid_count()) + "/" + std::to_string(dump.size()) + " байт)" + ansi::Reset;
            } else {
                status_banner = std::string(ansi::BrightRed) + "Ошибка сохранения: " + err_bin + " " + err_txt + ansi::Reset;
            }
        } else if (choice == "6") {
            const std::string path_a = prompt_line("Путь к дампу ДО (.bin): ");
            const std::string path_b = prompt_line("Путь к дампу ПОСЛЕ (.bin): ");
            const std::string base_s = prompt_line("Базовый адрес HEX (Enter = 0000): ");
            uint16_t base = 0x0000;
            if (!base_s.empty() && !parse_hex_u16(base_s, base)) {
                status_banner = std::string(ansi::BrightRed) + "Некорректный базовый адрес." + ansi::Reset;
                continue;
            }
            std::string err;
            auto a = lpm::EpsonL4150Diagnostics::load_dump_bin(path_a, base, err);
            if (!a) {
                status_banner = std::string(ansi::BrightRed) + err + ansi::Reset;
                continue;
            }
            auto b = lpm::EpsonL4150Diagnostics::load_dump_bin(path_b, base, err);
            if (!b) {
                status_banner = std::string(ansi::BrightRed) + err + ansi::Reset;
                continue;
            }
            std::cout << "\n";
            print_diff_report(lpm::EpsonL4150Diagnostics::diff_dumps(*a, *b));
            prompt_line("\nНажмите Enter для возврата в меню...");
            status_banner = std::string(ansi::BrightCyn) + "Сравнение дампов завершено." + ansi::Reset;
        } else if (choice == "7") {
            std::cout << "\n";
            print_printers_table(enumerate_epson_printers());
            prompt_line("\nНажмите Enter для возврата в меню...");
        } else if (choice == "8") {
            d4.clear_packet_log();
            status_banner = std::string(ansi::BrightCyn) + "HEX-лог пакетов очищен." + ansi::Reset;
        } else if (choice == "9") {
            d4.close_session();
            conn.close();
            has_dashboard = false;
            status_banner = std::string(ansi::BrightYel) + "Отправлены CloseChannel + Exit; USB-хэндл закрыт." + ansi::Reset;
        } else if (choice == "r" || choice == "R") {
            if (!d4.is_channel_open()) {
                status_banner = std::string(ansi::Yellow) + "Сначала подключитесь к принтеру (пункт [1])." + ansi::Reset;
                continue;
            }
            if (has_active_info && !active_info.is_l4150_match) {
                status_banner = std::string(ansi::BrightRed) +
                                "БЛОКИРОВКА БЕЗОПАСНОСТИ: подключенный принтер не является Epson L4150!" + ansi::Reset;
                continue;
            }

            std::cout << "\n";
            print_box_top("ПОДТВЕРЖДЕНИЕ ЗАВОДСКОГО СБРОСА СЧЕТЧИКОВ L4150");
            print_box_line("Будут обнулены в 0.00% следующие регистры EEPROM:");
            print_box_line("  • Main Waste Pad [0x0030..0x0031, 0x0034..0x0035] + маркер 0x0036 = 0x5E");
            print_box_line("  • Platen Pad     [0x0032..0x0033]                 + маркер 0x0037 = 0x5E");
            print_box_line("  • Снятие флага блокировки ошибки 0x001C = 0x00");
            print_box_line(std::string(ansi::BrightCyn) + "Перед записью автоматически сохранится бэкап текущих значений." + ansi::Reset);
            print_box_bottom();

            const std::string mode_sel = prompt_line(
                "Режим сброса: [1] Оба счетчика (Main + Platen, Enter по умолч.)  [2] Только Main  [3] Только Platen: "
            );
            bool do_main = true;
            bool do_platen = true;
            if (mode_sel == "2") {
                do_main = true;
                do_platen = false;
            } else if (mode_sel == "3") {
                do_main = false;
                do_platen = true;
            }

            const std::string confirm = prompt_line("Введите слово RESET заглавными буквами для запуска (или Enter для отмены): ");
            if (confirm != "RESET") {
                status_banner = std::string(ansi::Yellow) + "Сброс отменен пользователем." + ansi::Reset;
                continue;
            }

            std::cout << "\n";
            auto rep = diag.reset_waste_ink_counters_l4150(
                do_main,
                do_platen,
                [](size_t step, size_t total, const std::string& label) {
                    const double pct = 100.0 * static_cast<double>(step) / static_cast<double>(total);
                    std::cout << "\r  " << render_progress_bar(pct, 24) << "  " << label << "               " << std::flush;
                }
            );
            std::cout << "\n\n";
            render_reset_report(rep);

            if (rep.ok) {
                last_dashboard = diag.read_l4150_dashboard(
                    has_active_info ? active_info.model_name : "Epson L4150",
                    has_active_info ? active_info.ieee1284_id : ""
                );
                has_dashboard = true;
                status_banner = std::string(ansi::BrightGrn) +
                                "Сброс памперса выполнен до 0%! Перезапустите принтер кнопкой питания." + ansi::Reset;
            } else {
                status_banner = std::string(ansi::BrightRed) + "Ошибка при сбросе: " + rep.error_message + ansi::Reset;
            }
            prompt_line("\nНажмите Enter для возврата в главное меню...");
        } else {
            status_banner = std::string(ansi::Yellow) + "Неизвестный пункт меню." + ansi::Reset;
        }
    }

    return 0;
}
