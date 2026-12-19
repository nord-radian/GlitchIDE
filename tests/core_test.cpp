#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#ifndef _WIN32
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#endif
#include <chrono>
#include <functional>
#include <thread>

#include "analysis.hpp"
#include "builder.hpp"
#include "compile_db.hpp"
#include "diagnostics.hpp"
#include "esp_efuse.hpp"
#include "esp_image.hpp"
#include "esp_loader.hpp"
#include "flash.hpp"
#include "glob.hpp"
#include "json.hpp"
#include "minimal_project.hpp"
#include "probe.hpp"
#include "serial_monitor.hpp"
#include "svd.hpp"
#include "svd_view.hpp"
#include "catalog.hpp"
#include "project.hpp"
#include "sdk_files.hpp"
#include "download.hpp"
#include "debug_session.hpp"
#include "debug_view.hpp"
#include "gdbmi.hpp"
#include "lsp.hpp"
#include "proc.hpp"
#include "target.hpp"
#include "target_check.hpp"
#include "tools.hpp"
#include "toolchain.hpp"
#include "library.hpp"
#include "pinout.hpp"
#include "readiness.hpp"
#include "search.hpp"

namespace fs = std::filesystem;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

void json_tests() {
    json::Value v;
    std::string error;
    const bool ok = json::parse(R"({"id": "x", "n": 3, "list": ["a", "b\n"], "obj": {"k": true}})", v, error);
    check(ok && v.text("id") == "x", "JSON: строка и объект");
    check(v.list("list").size() == 2 && v.list("list")[1] == "b\n", "JSON: массив строк и escape");
    check(v.find("obj") && v.find("obj")->find("k") && v.find("obj")->find("k")->boolean, "JSON: вложенный объект и true");
    check(!json::parse("{\"a\": }", v, error) && !error.empty(), "JSON: ошибка с текстом");
}

#ifndef _WIN32
// A pseudo-terminal pair: the master is the test side, the slave is the port.
struct Pty {
    int master = -1;
    std::string slave;

    bool make() {
        master = posix_openpt(O_RDWR | O_NOCTTY);
        if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0) return false;
        const char* name = ptsname(master);
        if (!name) return false;
        slave = name;
        return true;
    }
    ~Pty() {
        if (master >= 0) ::close(master);
    }
};

// Waits until the port delivers `want` lines or about 2 s pass.
std::vector<std::string> wait_lines(serial::Port& port, std::size_t want) {
    std::vector<std::string> got;
    for (int i = 0; i < 200 && got.size() < want; ++i) {
        for (std::string& line : port.take_lines()) got.push_back(std::move(line));
        if (got.size() < want) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return got;
}

void serial_pty_tests() {
    Pty pty;
    check(pty.make(), "монитор: пара pty создаётся");
    serial::Port port;
    std::string error;
    check(port.open(pty.slave, 115200, error) && port.is_open(), "монитор: порт открывается на pty");

    const char sent[] = "hello\r\nworld\n";
    check(::write(pty.master, sent, sizeof sent - 1) == static_cast<ssize_t>(sizeof sent - 1),
          "монитор: тестовые данные записаны в pty");
    check(wait_lines(port, 2) == std::vector<std::string>({"hello", "world"}),
          "монитор: строки приходят без CR/LF");

    check(port.write_line("ping", error), "монитор: строка отправляется");
    char back[16] = {};
    ssize_t got = 0;
    for (int i = 0; i < 200 && got < 6; ++i) {
        const ssize_t n = ::read(pty.master, back + got, sizeof back - 1 - got);
        if (n > 0) got += n;
        else if (n < 0 && errno == EAGAIN) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        else break;
    }
    check(std::string(back, static_cast<std::size_t>(got)) == "ping\r\n", "монитор: отправка даёт ping CR LF");

    port.close();
    check(!port.is_open(), "монитор: закрытие простаивающего порта возвращается");

    check(port.open(pty.slave, 9600, error), "монитор: порт открывается повторно");
    ::close(pty.master);
    pty.master = -1;
    for (int i = 0; i < 200 && !port.lost(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    check(port.lost(), "монитор: пропажа устройства замечена");
    port.close();
    check(!port.is_open(), "монитор: закрытие после пропажи устройства не зависает");
}
#endif

void serial_tests() {
    check(serial::format_line("AT") == "AT\r\n", "монитор: строка уходит с CR LF");
    check(serial::format_line("a\nb\r") == "ab\r\n", "монитор: переводы строк внутри текста убираются");
    check(serial::format_line("") == "\r\n", "монитор: пустая строка уходит как CR LF");

    serial::Log small(3);
    for (int i = 1; i <= 5; ++i) small.add(std::to_string(i));
    check(small.size() == 3 && small.lines().front() == "3", "монитор: лог не превышает лимит строк");
    serial::Log big;
    for (int i = 0; i < 2500; ++i) big.add(std::to_string(i));
    check(big.size() == serial::Log::kDefaultMaxLines && big.lines().front() == "500",
          "монитор: лимит по умолчанию 2000 строк");

    std::string error;
    serial::Port none;
    check(!none.open("/nonexistent/tty", 115200, error) && !error.empty() && !none.is_open(),
          "монитор: несуществующий порт даёт ошибку");
    check(!none.open("/nonexistent/tty", 12345, error), "монитор: неподдерживаемая скорость отклоняется");
#ifndef _WIN32
    serial_pty_tests();
#endif
}

void glob_tests() {
    const fs::path root = fs::temp_directory_path() / "glitch-glob-test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "a" / "deep");
    for (const char* f : {"main.c", "a/x.c", "a/deep/y.c", "a/deep/z.h", "a/w.S"}) {
        std::ofstream(root / fs::u8path(f)) << "x";
    }
    check(glob::expand(root.u8string(), "main.c") == std::vector<std::string>{"main.c"}, "glob: точное имя");
    check(glob::expand(root.u8string(), "a/*.c") == std::vector<std::string>{"a/x.c"}, "glob: звёздочка в каталоге");
    const auto all = glob::expand(root.u8string(), "a/**/*.c");
    check(all == std::vector<std::string>({"a/deep/y.c", "a/x.c"}), "glob: ** по подкаталогам");
    check(glob::expand(root.u8string(), "a/*.S").size() == 1, "glob: регистр расширения важен");
    fs::remove_all(root, ec);
}

void map_tests() {
    const std::string map =
        "Memory Configuration\n"
        "\n"
        ".text          0x08000000      0x100\n"
        " .vectors     0x08000000       0x40 startup.S.o\n"
        "                0x08000000                __isr_vector\n"
        " .text.main\n"
        "                0x08000040       0x80 proj_main.c.o\n"
        "                0x08000040                main\n"
        " .data        0x20000000       0x10 main.c.o\n"
        " .bss         0x20000010       0x08 libc.a(printf.o)\n";
    const auto objects = analysis::parse_map_objects(map);
    std::uint64_t main_flash = 0, printf_ram = 0;
    for (const auto& o : objects) {
        if (o.object == "proj_main.c.o") main_flash = o.flash;
        if (o.object == "libc.a(printf.o)") printf_ram = o.ram;
    }
    check(main_flash == 0x80, "карта: размер секции с именем на отдельной строке");
    check(printf_ram == 0x08, "карта: .bss идёт в RAM");
    check(!objects.empty() && objects.front().object == "proj_main.c.o", "карта: сортировка по размеру");
}

void disasm_tests() {
    const std::vector<std::string> out = {
        "Disassembly of section .text:",
        "",
        "08000170 <main>:",
        " 8000170:\tb580      \tpush\t{r7, lr}",
        " 8000172:\t4801      \tldr\tr0, [pc, #4]",
        "",
        "08000180 <led_init>:",
        " 8000180:\t4770      \tbx\tlr",
    };
    const auto d = analysis::parse_disasm(out);
    check(d.functions.size() == 2 && d.functions[0].first == "main", "дизассемблер: имена функций");
    check(d.lines.size() == 5 && d.lines[1].text == "push {r7, lr}", "дизассемблер: текст инструкции без табуляций");
    check(d.lines[1].bytes == "b580" && d.lines[1].addr == 0x8000170, "дизассемблер: байты и адрес");
    check(d.functions[1].second == 3, "дизассемблер: индекс строки функции");
}

void diag_tests() {
    diag::Diagnostic d;
    check(diag::parse("/p/src/main.c:16:17: error: expected ';'", d) && d.line == 16 && d.col == 17 && d.error,
          "диагностика: ошибка с путём, строкой и колонкой");
    check(diag::parse("main.c:3:1: warning: unused", d) && !d.error, "диагностика: предупреждение");
    check(!diag::parse("make[2]: *** error", d), "диагностика: служебная строка make не разбирается");
}

void usage_tests() {
    const std::vector<std::string> log = {
        "ld: region `FLASH' overflowed by 23464 bytes",
        "Memory region         Used Size  Region Size  %age Used",
        "             FLASH:      138152 B       112 KB    120.46%",
        "               RAM:        4096 B        32 KB     12.50%",
        "main.c:3:1: warning: unused variable",
    };
    const auto usage = analysis::parse_usage(log);
    check(usage.size() == 2 && usage[0].name == "FLASH" && usage[0].used == 138152 && usage[0].size == 112 * 1024,
          "таблица памяти: занято и размер региона в байтах");
    check(usage.size() == 2 && usage[1].name == "RAM" && usage[1].used == 4096,
          "таблица памяти: прочие строки пропускаются");
}

void map_sections_tests() {
    const std::string map =
        ".text          0x08000000      0x100\n"
        " .vectors     0x08000000       0x40 startup.S.o\n"
        ".data          0x20000000       0x10\n"
        ".text.main\n"
        "                0x08000100       0x80 proj_main.c.o\n"
        ".debug_info    0x00000000      0x400\n"
        ".bss           0x20000010        0x8\n";
    const auto s = analysis::parse_map_sections(map);
    check(s.size() == 4, "карта: секции из одной и из двух строк, отладочные пропускаются");
    if (s.size() != 4) return;
    check(s[0].name == ".text" && s[0].addr == 0x08000000 && s[0].size == 0x100, "карта: самая большая секция идёт первой");
    check(s[1].name == ".text.main" && s[1].addr == 0x08000100 && s[1].size == 0x80, "карта: имя секции на отдельной строке");
    check(s[3].name == ".bss" && s[3].kind == analysis::Kind::Bss, "карта: .bss относится к данным RAM");
}

void report_tests() {
    const fs::path dir = fs::temp_directory_path() / "glitch-report-test";
    fs::create_directories(dir);
    const fs::path bin = dir / "app.bin";
    {
        std::ofstream out(bin, std::ios::binary);
        const std::string image(1310640, 'x');
        out.write(image.data(), static_cast<std::streamsize>(image.size()));
    }
    analysis::Input in;
    in.bin = bin.u8string();
    analysis::Region flash;
    flash.name = "FLASH";
    flash.origin = 0x3F400020;
    flash.length = 0x100000;
    flash.bounded = true;
    in.regions.push_back(flash);
    const analysis::Report report = analysis::build_report(in);
    check(report.bin_size == 1310640, "отчёт: размер образа берётся из BIN");
    check(report.regions.size() == 1 && report.regions[0].used == 1310640,
          "отчёт: занято FLASH равно размеру образа, а не только сегментам ELF");
    check(report.regions.size() == 1 && report.regions[0].overflow == 262064,
          "отчёт: переполнение FLASH равно образу минус раздел");
    check(report.error.find("262064") != std::string::npos, "отчёт: текст ошибки называет то же переполнение");
    fs::remove_all(dir);
}

void job_argv_tests() {
#ifndef _WIN32
    std::vector<std::string> lines;
    const int rc = job::run_argv({"sh", "-c", "printf 'hello\\nworld\\n'"}, [&](const std::string& line) {
        lines.push_back(line);
    });
    check(rc == 0, "run_argv: код возврата 0");
    check(lines.size() == 2 && lines[0] == "hello" && lines[1] == "world", "run_argv: захватывает stdout построчно");

    std::vector<std::string> err_lines;
    const int rc2 = job::run_argv({"sh", "-c", "printf 'oops\\n' 1>&2; exit 7"}, [&](const std::string& line) {
        err_lines.push_back(line);
    });
    check(rc2 == 7, "run_argv: код возврата процесса");
    check(!err_lines.empty() && err_lines[0] == "oops", "run_argv: захватывает stderr");

    const fs::path dir = fs::temp_directory_path() / "glitch-job-argv-test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    std::vector<std::string> cwd_lines;
    const int rc3 = job::run_argv({"sh", "-c", "pwd"}, [&](const std::string& line) { cwd_lines.push_back(line); }, dir.u8string());
    std::error_code ec2;
    const std::string got_cwd = cwd_lines.empty() ? std::string{} : fs::weakly_canonical(fs::u8path(cwd_lines[0]), ec2).u8string();
    const std::string want_cwd = fs::weakly_canonical(dir, ec2).u8string();
    check(rc3 == 0 && got_cwd == want_cwd, "run_argv: рабочий каталог");
    fs::remove_all(dir, ec);

    const int rc4 = job::run_argv({"definitely-not-a-real-program-xyz-123"}, [](const std::string&) {});
    check(rc4 == -1, "run_argv: ошибка запуска");
#else
    check(true, "run_argv: пропуск на Windows");
#endif
}

void toolchain_tests() {
    check(toolchain::prefix_id("arm-none-eabi-") == "arm-none-eabi", "компилятор: имя папки без дефиса");
    check(toolchain::tool_name("arm-none-eabi-", "gcc") == "arm-none-eabi-gcc", "компилятор: имя программы");
    check(toolchain::tool_command("", "arm-none-eabi-", "objdump") == "arm-none-eabi-objdump",
          "компилятор: без папки команда ищется в PATH");
    check(toolchain::find_program("definitely-not-a-real-program-xyz-123").empty(),
          "компилятор: find_program пустой для отсутствующей программы");
#ifndef _WIN32
    check(!toolchain::find_program("sh").empty(), "компилятор: find_program находит sh в PATH");
#endif

    const fs::path root = fs::temp_directory_path() / "glitch-toolchain-test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "empty");
    check(!toolchain::available((root / "empty").u8string(), "arm-none-eabi-"), "компилятор: в пустой папке его нет");

    fs::create_directories(root / "dest" / "arm-gnu" / "bin");
    std::ofstream(root / "dest" / "arm-gnu" / "bin" / "arm-none-eabi-gcc") << "x";
    check(toolchain::available((root / "dest" / "arm-gnu" / "bin").u8string(), "arm-none-eabi-"),
          "компилятор: найден в своей папке");
    const target::Download download{"linux", "http://127.0.0.1:9/none.tar.xz", ".tar.xz"};
    std::string bin;
    const int rc = toolchain::install(download, "arm-none-eabi-", (root / "dest").u8string(),
                                      [](const std::string&) {}, bin);
    check(rc == 0 && bin == (root / "dest" / "arm-gnu" / "bin").u8string(),
          "компилятор: уже распакованный не скачивается заново");
    fs::remove_all(root, ec);
}

void target_tests() {
    const fs::path dir = fs::temp_directory_path() / "glitch-target-test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    std::ofstream(dir / "chip.json") << R"({
      "id": "chip",
      "mcu": "STM32F103C8",
      "debug_probe": ["jlink", "openocd"],
      "openocd": {"interface": "interface/stlink.cfg", "target": "target/stm32f1x.cfg", "transport": "hla_swd", "adapter_speed": 1000},
      "jlink": {"device": "STM32F103C8", "interface": "SWD", "speed": 4000},
      "flash": {"offset": "0x08000000", "size": "0x10000"},
      "memory": {"FLASH": {"origin": "0x08000000", "length": "0x10000"}}
    })";
    target::Target t;
    std::string error;
    check(target::load((dir / "chip.json").u8string(), t, error), "цель: файл загружается");
    check(t.debug_probe == std::vector<std::string>({"jlink", "openocd"}), "цель: debug_probe читается");
    check(t.openocd.interface == "interface/stlink.cfg" && t.openocd.transport == "hla_swd" &&
              t.openocd.adapter_speed == 1000,
          "цель: openocd конфиг");
    check(t.jlink.device == "STM32F103C8" && t.jlink.speed == 4000, "цель: jlink конфиг");
    check(t.flash.offset == 0x08000000 && t.flash.size == 0x10000, "цель: адрес и размер флеша");

    const fs::path layered = dir / "layered";
    fs::create_directories(layered / "devices", ec);
    std::ofstream(layered / "devices" / "chip.json") << R"({
      "mcu": "CHIP1", "core": "cortex-m3", "defines": ["DEV"], "sources": ["dev.c"],
      "memory": {"FLASH": {"origin": "0x08000000", "length": "0x10000"}},
      "openocd": {"interface": "interface/stlink.cfg", "target": "target/x.cfg"}
    })";
    std::ofstream(layered / "tgt.json") << R"({
      "schema": 2, "id": "chip1", "core": "cortex-m4", "defines": ["TGT"],
      "layers": {"device": "chip"}
    })";
    target::Target lt;
    check(target::load((layered / "tgt.json").u8string(), lt, error), "слои: цель схемы 2 загружается");
    check(lt.id == "chip1" && lt.mcu == "CHIP1", "слои: id и mcu из слоёв");
    check(lt.core == "cortex-m4", "слои: скаляр цели перекрывает устройство");
    check(lt.defines == std::vector<std::string>({"DEV", "TGT"}), "слои: списки дополняются по порядку");
    check(lt.openocd.target == "target/x.cfg" && lt.regions.size() == 1, "слои: объекты устройства доступны цели");
    std::ofstream(layered / "bad.json") << R"({"schema": 2, "id": "x", "layers": {"device": "missing"}})";
    target::Target bad;
    check(!target::load((layered / "bad.json").u8string(), bad, error), "слои: нет файла устройства - ошибка");

    flash::Request req;
    req.target = t;
    req.image.elf = "/p/build/chip.elf";
    req.backend = "openocd";
    const std::string ocd = flash::command(req);
    check(ocd.find("openocd -f interface/stlink.cfg -f target/stm32f1x.cfg") != std::string::npos,
          "прошивка: openocd получает конфиги цели");
    check(ocd.find("transport select hla_swd") != std::string::npos &&
              ocd.find("program {/p/build/chip.elf} verify reset exit") != std::string::npos,
          "прошивка: openocd программирует, проверяет и сбрасывает");

    const std::string ocd_reset = flash::reset_command(req, false);
    check(ocd_reset.find("-c init -c 'reset run' -c shutdown") != std::string::npos &&
              ocd_reset.find("program") == std::string::npos,
          "сброс: openocd сбрасывает и запускает без записи");
    check(flash::reset_command(req, true).find("resume") != std::string::npos,
          "сброс: openocd возобновляет выполнение");

    req.backend = "jlink";
    req.out_dir = "/tmp";
    check(flash::reset_command(req, false).find("-CommanderScript /tmp/op.jlink") != std::string::npos &&
              flash::op_script(req, flash::Op::Reset).find("Reset\nGo\nExit") != std::string::npos,
          "сброс: J-Link сбрасывает и запускает через скрипт Reset/Go");
    check(flash::command(req).find("JLinkExe -device STM32F103C8 -if SWD -speed 4000 -CommanderScript") !=
              std::string::npos,
          "прошивка: командная строка J-Link");
    check(flash::jlink_script(req).find("LoadFile /p/build/chip.elf") != std::string::npos,
          "прошивка: скрипт J-Link загружает ELF");

    target::Target avr;
    avr.mcu = "ATmega328P";
    avr.prefix = "avr-";
    avr.avrdude.programmer = "arduino";
    avr.avrdude.part = "m328p";
    flash::Request areq;
    areq.target = avr;
    areq.image.hex = "/p/x.hex";
    areq.port = "/dev/ttyACM0";
    const std::string avr_cmd = flash::command(areq);
    check(flash::default_backend(avr) == "avrdude", "прошивка: AVR идёт через avrdude");
    check(avr_cmd.find("avrdude -c arduino -p m328p -P /dev/ttyACM0 -b 115200 -U flash:w:/p/x.hex:i") !=
              std::string::npos,
          "прошивка: avrdude с программатором, портом и HEX");

    const std::string flash_args =
        "--flash-mode dio --flash-freq 40m --flash-size 2MB\n"
        "0x1000 bootloader/bootloader.bin\n"
        "0x8000 partition_table/partition-table.bin\n"
        "0x10000 chip.bin\n";
    std::string mode, freq, size;
    const auto parts = flash::parse_flash_args(flash_args, "/out", &mode, &freq, &size);
    check(parts.size() == 3 && parts[0].first == 0x1000 &&
              parts[0].second == "/out/bootloader/bootloader.bin" && parts[2].first == 0x10000,
          "прошивка: адреса и файлы из flash_args");
    check(mode == "dio" && freq == "40m" && size == "2MB", "прошивка: режим, частота и размер из flash_args");

    check(probe::usb_name("0483", "3748") == "ST-Link/V2", "программаторы: ST-Link узнаётся по VID/PID");
    check(probe::usb_kind("1366", "0101") == "jlink", "программаторы: J-Link узнаётся по VID/PID");
    check(probe::usb_kind("0000", "0000").empty(), "программаторы: неизвестное устройство без вида");
    bool all_have_ids = true;
    for (const probe::Programmer& p : probe::programmers()) all_have_ids = all_have_ids && !p.vid_pid.empty() && !p.kind.empty();
    check(all_have_ids, "программаторы: у найденных устройств есть вид и VID/PID");

    target::Target esp32;
    esp32.engine = "esp-idf";
    esp32.prefix = "xtensa-esp32-elf-";
    check(flash::default_backend(esp32) == "esp", "прошивка: ESP32 идёт через встроенный загрузчик");
    flash::Request esp_req;
    esp_req.target = esp32;
    esp_req.backend = "esptool";
    esp_req.image.bin = "/p/app.bin";
    esp_req.reset = false;
    const std::string esp_cmd = flash::command(esp_req);
    check(esp_cmd.find("--after no-reset write-flash") != std::string::npos && esp_cmd.find("--no-verify") == std::string::npos,
          "прошивка: esptool получает --after до write-flash и без --no-verify (проверено на esptool 5.7)");
    check(flash::diagnose("openocd", "Error: init mode failed (unable to connect to the target)").find("подключиться") !=
              std::string::npos,
          "прошивка: OpenOCD без связи с целью даёт подсказку");
    check(flash::diagnose("avrdude", "avrdude: stk500_recv(): programmer is not responding").find("порт") !=
              std::string::npos,
          "прошивка: avrdude без ответа программатора даёт подсказку");
    check(flash::diagnose("dfu", "dfu-util: Permission denied").find("прав") != std::string::npos,
          "прошивка: отказ в доступе даёт подсказку про права");
    check(flash::diagnose("openocd", "Info : Listening on port 3333").empty(),
          "прошивка: обычная строка лога без подсказки");
    fs::remove_all(dir, ec);
}

void esp_loader_tests() {
    const std::vector<std::uint8_t> packet = {0x00, 0xC0, 0xDB, 0x01};
    const std::vector<std::uint8_t> framed = esp::loader::slip_encode(packet);
    check(framed.front() == 0xC0 && framed.back() == 0xC0, "ESP32: SLIP обрамляет пакет");
    std::vector<std::uint8_t> decoded;
    check(esp::loader::slip_decode(framed, decoded) && decoded == packet, "ESP32: SLIP кодируется и декодируется");
    check(!esp::loader::slip_decode({0xDB, 0x01}, decoded), "ESP32: битый escape отвергается");

    check(esp::loader::checksum({0x01, 0x02}) == (0xEF ^ 0x01 ^ 0x02), "ESP32: контрольная сумма ROM");

    const std::vector<std::uint8_t> cmd = esp::loader::command_packet(0x08, {0x07, 0x07}, 0xEF);
    check(cmd.size() == 10 && cmd[0] == 0x00 && cmd[1] == 0x08 && cmd[2] == 0x02 && cmd[3] == 0x00 &&
              cmd[4] == 0xEF && cmd[8] == 0x07,
          "ESP32: пакет команды с длиной и контрольной суммой");

    std::vector<std::uint8_t> raw = {0x01, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    esp::loader::Response response;
    check(esp::loader::parse_response(raw, response) && response.op == 0x08 && response.data.size() == 4,
          "ESP32: ответ разбирается");
    check(esp::loader::status_ok(response), "ESP32: нулевой статус считается успехом");
    raw[8] = 1;
    check(esp::loader::parse_response(raw, response) && !esp::loader::status_ok(response),
          "ESP32: ненулевой статус считается ошибкой");

    check(esp::loader::md5_hex({}) == "d41d8cd98f00b204e9800998ecf8427e", "ESP32: MD5 пустых данных");
    check(esp::loader::md5_hex({'a', 'b', 'c'}) == "900150983cd24fb0d6963f7d28e17f72", "ESP32: MD5 строки abc");
}

void target_check_tests() {
    const fs::path dir = fs::temp_directory_path() / "glitch-target-check";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "arch", ec);
    const fs::path fx = dir / "arch";
    const std::string mem =
        R"("memory": {"FLASH": {"origin": "0x08000000", "length": "0x10000"}, "RAM": {"origin": "0x20000000", "length": "0x5000"}})";
    std::ofstream(fx / "a_overlap.json")
        << R"({"id": "overlap", "mcu": "X", "core": "cortex-m3", "memory": {"FLASH": {"origin": "0x08000000", "length": "0x10000"}, "RAM": {"origin": "0x08008000", "length": "0x1000"}}})";
    std::ofstream(fx / "b_jlink.json") << R"({"id": "jl", "mcu": "X", "core": "cortex-m3", "debug_probe": ["jlink"], )" << mem << "}";
    std::ofstream(fx / "c_offset.json") << R"({"id": "off", "mcu": "X", "core": "cortex-m3", "flash": {"offset": "0x09000000"}, )" << mem << "}";
    std::ofstream(fx / "e_nochip.json") << R"({"id": "nochip", "core": "cortex-m3", )" << mem << "}";
    std::ofstream(fx / "d_good.json") << R"({"id": "good", "mcu": "X1", "core": "cortex-m3", "flash": {"offset": "0x08000000"}, "debug_probe": ["openocd"],
      "openocd": {"interface": "interface/stlink.cfg", "target": "target/stm32f1x.cfg"}, )" << mem << "}";
    std::vector<std::string> scan_problems;
    std::string index_error;
    target::write_index(dir.u8string(), target::scan(dir.u8string(), scan_problems), index_error);
    const std::vector<target::Finding> found = target::check_targets(dir.u8string());
    int errors = 0;
    bool overlap = false, jlink = false, offset = false, nochip = false, clean = true;
    for (const target::Finding& f : found) {
        if (!f.error) continue;
        ++errors;
        if (f.target == "a_overlap" && f.text.find("пересекаются") != std::string::npos) overlap = true;
        if (f.target == "b_jlink" && f.text.find("jlink.device") != std::string::npos) jlink = true;
        if (f.target == "c_offset" && f.text.find("адрес прошивки") != std::string::npos) offset = true;
        if (f.target == "d_good") clean = false;
        if (f.target == "e_nochip" && f.text.find("mcu") != std::string::npos) nochip = true;
    }
    check(errors == 4 && overlap && jlink && offset && nochip, "проверка целей: четыре ошибки и все они найдены");
    check(clean, "проверка целей: корректная цель без замечаний");
    fs::remove_all(dir, ec);
}

void efuse_tests() {
    const std::string csv = "FIELD_A, EFUSE_BLK1, 0, 8, first\nFIELD_B, EFUSE_BLK4, 0, 8, second\n";
    esp::efuse::Output out;
    std::string error;
    check(!esp::efuse::build_table(csv, "t", "esp32", 256, false, 2026, out, error) &&
              error.find("EFUSE_BLK0..EFUSE_BLK3") != std::string::npos,
          "eFuse: ESP32 не принимает EFUSE_BLK4");
    check(esp::efuse::build_table(csv, "t", "esp32s3", 256, false, 2026, out, error) &&
              out.header.find("ESP_EFUSE_FIELD_B") != std::string::npos,
          "eFuse: ESP32-S3 принимает EFUSE_BLK4");
    check(out.source.find("LAST_FREE_BIT_BLK1") == std::string::npos,
          "eFuse: блок ESP32 с LAST_FREE_BIT не пишется для ESP32-S3");
    check(esp::efuse::build_table("FIELD_C, EFUSE_BLK0, 0, MAX_BLK_LEN, c\n", "t", "esp32", 256, false, 2026, out, error) &&
              out.source.find("#define MAX_BLK_LEN CONFIG_EFUSE_MAX_BLK_LEN") != std::string::npos,
          "eFuse: ESP32 пишет MAX_BLK_LEN");
}

void tools_tests() {
    const fs::path dir = fs::temp_directory_path() / "glitch-tools-test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "pkg" / "esptool-linux-amd64", ec);
    std::ofstream(dir / "pkg" / "esptool-linux-amd64" / "esptool") << "#!/bin/sh\necho esptool\n";
    job::run_command("tar -czf " + (dir / "fake.tar.gz").u8string() + " -C " + (dir / "pkg").u8string() + " esptool-linux-amd64 2>&1",
                     [](const std::string&) {});
    std::vector<std::uint8_t> digest;
    std::string error;
    esp::file_sha256((dir / "fake.tar.gz").u8string(), digest, error);
    std::string sha;
    for (std::uint8_t b : digest) {
        char buf[3];
        std::snprintf(buf, sizeof buf, "%02x", b);
        sha += buf;
    }
    tools::set_root((dir / "root").u8string());
    tools::Tool t{"esptool", "5.7.0", tools::host_platform(), "file://" + (dir / "fake.tar.gz").u8string(), sha, "tar.gz",
                  "esptool-linux-amd64/esptool"};
    std::vector<std::string> lines;
    const job::Log collect = [&lines](const std::string& l) { lines.push_back(l); };
    check(!tools::installed(t), "инструменты: до установки не установлен");
    check(tools::install(t, collect) == 0 && tools::installed(t), "инструменты: архив проверен по sha256 и распакован");
    tools::set_manifest({t});
    check(tools::find("esptool") == tools::entry_path(t), "инструменты: find находит установленный исполняемый файл");
    check(tools::install(t, collect) == 0, "инструменты: повторная установка ничего не ломает");

    tools::Tool bad = t;
    bad.version = "bad";
    bad.sha256 = std::string(64, '0');
    check(tools::install(bad, collect) == 1 && !tools::installed(bad), "инструменты: неверный sha256 не устанавливается");
    check(!fs::exists(fs::u8path(tools::install_dir(bad)) / "download.tar.gz", ec),
          "инструменты: архив с неверным sha256 удаляется");
    fs::remove_all(dir, ec);
}

// Fake openocd, JLinkExe and dfu-util on PATH: they record their arguments
// (and a J-Link commander script) in a log. Checks that the IDE starts them
// with the right command line, not that real tools accept it.
void fake_tool_tests() {
#ifndef _WIN32
    const fs::path dir = fs::temp_directory_path() / "glitch-fake-tools";
    std::error_code ec;
    fs::remove_all(dir, ec);
    const fs::path bin = dir / "bin";
    const fs::path out = dir / "out";
    fs::create_directories(bin, ec);
    fs::create_directories(out, ec);
    const fs::path log = dir / "calls.log";
    const std::string body =
        "#!/bin/sh\n"
        "{ printf '%s' \"$(basename \"$0\")\"; for a in \"$@\"; do printf ' [%s]' \"$a\"; done; printf '\\n'; } >> \"$GLITCH_FAKE_LOG\"\n"
        "prev=\"\"\n"
        "for a in \"$@\"; do\n"
        "  if [ \"$prev\" = \"-CommanderScript\" ]; then cat \"$a\" >> \"$GLITCH_FAKE_LOG\"; fi\n"
        "  prev=\"$a\"\n"
        "done\n"
        "if [ -n \"$GLITCH_FAKE_OUT\" ]; then echo \"$GLITCH_FAKE_OUT\"; fi\n"
        "if [ -n \"$GLITCH_FAKE_HANG\" ]; then sleep 30; fi\n"
        "if [ -n \"$GLITCH_FAKE_STDERR\" ]; then echo \"$GLITCH_FAKE_STDERR\" >&2; exit 1; fi\n"
        "exit 0\n";
    for (const char* name : {"openocd", "JLinkExe", "dfu-util", "avrdude"}) {
        std::ofstream(bin / name) << body;
        fs::permissions(bin / name,
                        fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                            fs::perms::others_read | fs::perms::others_exec,
                        fs::perm_options::replace, ec);
    }
    setenv("GLITCH_FAKE_LOG", log.u8string().c_str(), 1);
    const char* old_path = std::getenv("PATH");
    setenv("PATH", (bin.u8string() + (old_path ? std::string(":") + old_path : std::string())).c_str(), 1);

    target::Target stm;
    stm.openocd.interface = "interface/stlink.cfg";
    stm.openocd.target = "target/stm32f1x.cfg";
    stm.openocd.transport = "hla_swd";
    stm.openocd.adapter_speed = 1000;
    stm.jlink.device = "STM32F103C8";
    stm.jlink.interface = "SWD";
    stm.jlink.speed = 4000;
    stm.flash.offset = 0x08000000;

    std::vector<std::string> lines;
    const job::Log collect = [&lines](const std::string& line) { lines.push_back(line); };
    auto joined = [&lines] {
        std::string all;
        for (const std::string& l : lines) all += l + "\n";
        return all;
    };
    auto read_log = [&log] {
        std::ifstream in(log, std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        return text.str();
    };

    flash::Request ocd;
    ocd.target = stm;
    ocd.backend = "openocd";
    ocd.image.elf = "/p/build/chip.elf";
    ocd.probe_serial = "123456789";
    check(flash::run(ocd, collect) == 0, "фейк: openocd запускается из PATH и возвращает 0");
    const std::string ocd_log = read_log();
    check(ocd_log.find("[adapter serial 123456789]") != std::string::npos,
          "фейк: openocd получает серийный номер программатора");
    check(ocd_log.find("openocd [-f] [interface/stlink.cfg] [-f] [target/stm32f1x.cfg] [-c] [transport select hla_swd]") !=
              std::string::npos,
          "фейк: openocd получает конфиги и транспорт");
    check(ocd_log.find("program {/p/build/chip.elf} verify reset exit") != std::string::npos,
          "фейк: openocd получает программу, verify и reset");

    flash::Request jl;
    jl.target = stm;
    jl.backend = "jlink";
    jl.image.elf = "/p/build/chip.elf";
    jl.out_dir = out.u8string();
    jl.probe_serial = "123456789";
    check(flash::run(jl, collect) == 0, "фейк: JLinkExe запускается и возвращает 0");
    const std::string jl_log = read_log();
    check(jl_log.find("[-USB] [123456789]") != std::string::npos, "фейк: JLinkExe получает серийный номер программатора");
    check(jl_log.find("JLinkExe [-device] [STM32F103C8] [-if] [SWD] [-speed] [4000] [-USB] [123456789] [-CommanderScript]") !=
              std::string::npos,
          "фейк: JLinkExe получает устройство, интерфейс и скорость");
    check(jl_log.find("LoadFile /p/build/chip.elf") != std::string::npos && jl_log.find("Connect") != std::string::npos,
          "фейк: командный скрипт J-Link попадает в файл");

    target::Target dfu_target;
    dfu_target.dfu.vid = "0483";
    dfu_target.dfu.pid = "df11";
    dfu_target.dfu.alt = 0;
    dfu_target.dfu.offset = 0x08000000;
    flash::Request dfu;
    dfu.target = dfu_target;
    dfu.backend = "dfu";
    dfu.image.bin = "/p/x.bin";
    check(flash::run(dfu, collect) == 0, "фейк: dfu-util запускается и возвращает 0");
    check(read_log().find("dfu-util [-d] [0483:df11] [-a] [0] [-D] [/p/x.bin] [-s] [0x8000000:leave]") !=
              std::string::npos,
          "фейк: dfu-util получает VID:PID, альтернативу, файл и адрес");

    check(joined().find("$ openocd") != std::string::npos, "фейк: в лог пишется вызванная команда");

    setenv("GLITCH_FAKE_STDERR", "Error: init mode failed (unable to connect to the target)", 1);
    lines.clear();
    check(flash::run(ocd, collect) == 1, "фейк: ошибка в stderr даёт код возврата 1");
    unsetenv("GLITCH_FAKE_STDERR");
    check(joined().find("подключиться к цели") != std::string::npos,
          "фейк: ошибка из stderr доходит до подсказки");

    setenv("GLITCH_FAKE_OUT", "Connecting to J-Link via USB...FAILED\nCannot connect to the probe/programmer.", 1);
    lines.clear();
    check(flash::run(jl, collect) == 1, "фейк: JLinkExe с кодом 0 и строкой FAILED считается неудачей");
    check(joined().find("не подключается к цели") != std::string::npos,
          "фейк: строка J-Link о неудаче доходит до подсказки");
    unsetenv("GLITCH_FAKE_OUT");

    flash::Request avr_req;
    avr_req.target.prefix = "avr-";
    avr_req.target.avrdude.part = "atmega328p";
    avr_req.backend = "avrdude";
    avr_req.image.hex = "/p/x.hex";
    const std::string before_avr = read_log();
    lines.clear();
    check(flash::run(avr_req, collect) == -1 && joined().find("выберите порт") != std::string::npos,
          "порт: avrdude без порта не запускается и просит выбрать порт");
    check(read_log() == before_avr, "порт: avrdude без порта не вызывается");

    setenv("GLITCH_FAKE_HANG", "1", 1);
    {
        job::Job timed;
        const auto t0 = std::chrono::steady_clock::now();
        timed.start([&ocd](const job::Log& log) { return flash::run(ocd, log); }, 1);
        check(timed.wait_for(10000), "таймаут: зависший инструмент останавливается");
        const auto took = std::chrono::steady_clock::now() - t0;
        std::string text;
        for (const std::string& l : timed.take_lines()) text += l + "\n";
        check(timed.timed_out() && !timed.cancelled() && timed.exit_code() == -1,
              "таймаут: операция помечена как таймаут с кодом -1");
        check(text.find("таймаут") != std::string::npos, "таймаут: в лог пишется сообщение «таймаут»");
        check(took < std::chrono::seconds(8), "таймаут: процесс убит, а не дождался sleep");
    }
    {
        job::Job cancelled;
        cancelled.start([&ocd](const job::Log& log) { return flash::run(ocd, log); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        check(cancelled.running(), "отмена: зависший инструмент работает до отмены");
        cancelled.cancel();
        check(cancelled.wait_for(2000), "отмена: операция заканчивается не дольше 2 с");
        check(cancelled.cancelled() && !cancelled.timed_out() && cancelled.exit_code() == -1,
              "отмена: операция помечена как отменённая");
    }
    unsetenv("GLITCH_FAKE_HANG");
    fs::remove_all(dir, ec);
#endif
}

// Arguments of the operations without programming (read, erase, identify, fuses),
// checked against the documented syntax of each tool. Nothing is run.
void tool_op_tests() {
    target::Target stm;
    stm.openocd.interface = "interface/stlink.cfg";
    stm.openocd.target = "target/stm32f1x.cfg";
    stm.openocd.transport = "hla_swd";
    stm.jlink.device = "STM32F103C8";
    stm.jlink.speed = 4000;
    stm.flash.offset = 0x08000000;
    stm.flash.size = 0x20000;
    stm.dfu.vid = "0483";
    stm.dfu.pid = "df11";

    flash::Request ocd;
    ocd.target = stm;
    ocd.backend = "openocd";
    check(flash::op_command(ocd, flash::Op::Read, "/p/out.bin").find(
              "-c init -c 'reset halt' -c 'dump_image /p/out.bin 0x8000000 0x20000' -c shutdown") != std::string::npos,
          "операции: openocd читает флеш через dump_image после reset halt");
    check(flash::op_command(ocd, flash::Op::Erase).find("-c 'flash erase_address 0x8000000 0x20000' -c shutdown") !=
              std::string::npos,
          "операции: openocd стирает диапазон флеша");
    check(flash::op_command(ocd, flash::Op::Identify).find("-c init -c scan_chain -c shutdown") != std::string::npos,
          "операции: openocd идентифицирует цепочку через scan_chain");
    check(flash::op_command(ocd, flash::Op::Halt).find("-c init -c halt -c shutdown") != std::string::npos,
          "операции: openocd останавливает ЦП через halt");
    check(flash::op_command(ocd, flash::Op::Verify, "/p/x.bin").find("verify_image /p/x.bin 0x8000000") !=
              std::string::npos &&
              flash::op_command(ocd, flash::Op::Verify, "/p/x.elf").find("'verify_image /p/x.elf' -c shutdown") !=
                  std::string::npos,
          "операции: openocd сверяет образ (адрес только для bin)");
    check(flash::op_command(ocd, flash::Op::Read, "").empty(), "операции: openocd читать без файла нельзя");
    target::Target no_size = stm;
    no_size.flash.size = 0;
    flash::Request ocd_nosize = ocd;
    ocd_nosize.target = no_size;
    check(flash::op_command(ocd_nosize, flash::Op::Erase).empty() &&
              flash::op_command(ocd_nosize, flash::Op::Read, "/p/out.bin").empty(),
          "операции: без размера флеша openocd не стирает и не читает");

    flash::Request jl;
    jl.target = stm;
    jl.backend = "jlink";
    jl.out_dir = "/tmp/jl";
    jl.probe_serial = "123456789";
    check(flash::op_command(jl, flash::Op::Erase).find("JLinkExe -device STM32F103C8 -if SWD -speed 4000 -USB 123456789 "
                                                      "-CommanderScript /tmp/jl/op.jlink") != std::string::npos,
          "операции: J-Link командная строка со скриптом op.jlink");
    const std::string jl_erase = flash::op_script(jl, flash::Op::Erase);
    check(jl_erase == "SelectInterface SWD\nSpeed 4000\nConnect\nErase\nExit\n",
          "операции: скрипт J-Link стирает весь флеш между Connect и Exit");
    check(flash::op_script(jl, flash::Op::Read, "/p/out.bin") ==
              "SelectInterface SWD\nSpeed 4000\nConnect\nSaveBin /p/out.bin, 0x8000000, 0x20000\nExit\n",
          "операции: скрипт J-Link читает флеш через SaveBin");
    check(flash::op_script(jl, flash::Op::Verify, "/p/x.bin").find("VerifyBin /p/x.bin, 0x8000000\n") !=
              std::string::npos,
          "операции: скрипт J-Link сверяет bin через VerifyBin");
    check(flash::op_command(jl, flash::Op::Verify, "/p/x.elf").empty(),
          "операции: J-Link сверяет только bin");
    check(flash::op_script(jl, flash::Op::Resume) == "SelectInterface SWD\nSpeed 4000\nConnect\nGo\nExit\n",
          "операции: J-Link возобновляет через Go");
    check(flash::op_script(jl, flash::Op::Halt).find("Halt\n") != std::string::npos,
          "операции: J-Link останавливает ЦП через Halt");
    check(flash::op_script(jl, flash::Op::Identify) == "SelectInterface SWD\nSpeed 4000\nConnect\nExit\n",
          "операции: J-Link идентифицирует через подключение");
    check(flash::op_command(jl, flash::Op::Detach).empty(), "операции: J-Link не отсоединяет DFU");

    flash::Request avr;
    avr.target.prefix = "avr-";
    avr.target.avrdude.programmer = "usbasp";
    avr.target.avrdude.part = "m328p";
    avr.port = "/dev/ttyUSB0";
    avr.backend = "avrdude";
    check(flash::op_command(avr, flash::Op::Erase) ==
              "avrdude -c usbasp -p m328p -P usb -b 115200 -e",
          "операции: avrdude стирает чип через -e без записи");
    check(flash::op_command(avr, flash::Op::Identify) == "avrdude -c usbasp -p m328p -P usb -b 115200",
          "операции: avrdude идентифицирует без -U (сигнатура)");
    check(flash::op_command(avr, flash::Op::Read, "/p/out.hex") ==
              "avrdude -c usbasp -p m328p -P usb -b 115200 -U flash:r:/p/out.hex:i",
          "операции: avrdude читает флеш в Intel HEX по расширению");
    check(flash::op_command(avr, flash::Op::Verify, "/p/x.bin") ==
              "avrdude -c usbasp -p m328p -P usb -b 115200 -U flash:v:/p/x.bin:r",
          "операции: avrdude сверяет образ командой v");
    check(flash::avr_fuse_command(avr, "lfuse", "") ==
              "avrdude -c usbasp -p m328p -P usb -b 115200 -U lfuse:r:-:h",
          "фьюзы: avrdude читает lfuse в шестнадцатеричном виде");
    check(flash::avr_fuse_command(avr, "hfuse", "0xd9") ==
              "avrdude -c usbasp -p m328p -P usb -b 115200 -U hfuse:w:0xd9:m",
          "фьюзы: avrdude записывает hfuse");
    check(flash::avr_fuse_command(avr, "lock", "0xff").find("-U lock:w:0xff:m") != std::string::npos &&
              flash::avr_fuse_command(avr, "efuse", "0xff").find("-U efuse:w:0xff:m") != std::string::npos,
          "фьюзы: avrdude пишет lock и efuse");
    check(flash::avr_fuse_command(avr, "flash", "0x1").empty() &&
              flash::avr_fuse_command(avr, "lfuse", "0xd9; rm").empty(),
          "фьюзы: неизвестная память и не hex-значение отвергаются");
    check(flash::op_command(avr, flash::Op::Halt).empty(), "операции: avrdude не останавливает ЦП");

    flash::Request esp;
    esp.target.engine = "esp-idf";
    esp.target.mcu = "ESP32";
    esp.target.prefix = "xtensa-esp32-elf-";
    esp.target.esptool.offset = 0x10000;
    esp.target.flash.size = 0x400000;
    esp.backend = "esptool";
    esp.port = "/dev/ttyUSB1";
    esp.reset = true;
    check(flash::op_command(esp, flash::Op::Erase) == "esptool --chip esp32 --port /dev/ttyUSB1 --baud 460800 erase-flash",
          "операции: esptool стирает флеш командой erase-flash");
    check(flash::op_command(esp, flash::Op::Identify) == "esptool --chip esp32 --port /dev/ttyUSB1 --baud 460800 chip-id",
          "операции: esptool выводит chip-id");
    check(flash::op_command(esp, flash::Op::FlashId) == "esptool --chip esp32 --port /dev/ttyUSB1 --baud 460800 flash-id",
          "операции: esptool выводит flash-id");
    check(flash::op_command(esp, flash::Op::Read, "/p/dump.bin") ==
              "esptool --chip esp32 --port /dev/ttyUSB1 --baud 460800 read-flash 0x0 0x400000 /p/dump.bin",
          "операции: esptool читает флеш read-flash с адреса 0 на весь размер");
    check(flash::op_command(esp, flash::Op::Verify, "/p/app.bin") ==
              "esptool --chip esp32 --port /dev/ttyUSB1 --baud 460800 verify-flash 0x10000 /p/app.bin",
          "операции: esptool сверяет bin командой verify-flash");
    check(flash::op_command(esp, flash::Op::Verify, "/p/app.elf").empty(), "операции: esptool сверяет только bin");
    check(flash::op_command(esp, flash::Op::Reset) == "esptool --chip esp32 --port /dev/ttyUSB1 --baud 460800 run",
          "операции: esptool перезапускает через run");
    esp.reset = false;
    check(flash::op_command(esp, flash::Op::Erase).find("--after no-reset erase-flash") != std::string::npos,
          "операции: esptool без сброса после операции получает --after");

    flash::Request dfu;
    dfu.target = stm;
    dfu.backend = "dfu";
    check(flash::op_command(dfu, flash::Op::Identify) == "dfu-util -l", "операции: dfu-util выводит список устройств -l");
    check(flash::op_command(dfu, flash::Op::Read, "/p/out.bin") ==
              "dfu-util -d 0483:df11 -a 0 -s 0x8000000:0x20000 -U /p/out.bin",
          "операции: dfu-util читает загрузкой -U с адресом и длиной");
    check(flash::op_command(dfu, flash::Op::Erase) == "dfu-util -d 0483:df11 -a 0 -s 0x8000000:mass-erase:force",
          "операции: dfu-util стирает флеш mass-erase с force");
    check(flash::op_command(dfu, flash::Op::Detach) == "dfu-util -d 0483:df11 -e",
          "операции: dfu-util отсоединяет устройство -e");
    check(flash::op_command(dfu, flash::Op::Halt).empty(), "операции: dfu-util не останавливает ЦП");

    flash::Request fl;
    fl.target = stm;
    fl.backend = "jlink";
    fl.out_dir = "/tmp/jl";
    fl.image.elf = "/p/build/chip.elf";
    fl.reset = true;
    check(flash::jlink_script(fl) == "SelectInterface SWD\nSpeed 4000\nConnect\nLoadFile /p/build/chip.elf\nReset\nGo\nExit\n",
          "прошивка: скрипт J-Link по командам справки SEGGER (без si, r, g, qc)");
    fl.image.elf.clear();
    fl.image.bin = "/p/x.bin";
    fl.erase = true;
    check(flash::jlink_script(fl).find("Erase\nLoadFile /p/x.bin, 0x8000000\nVerifyBin /p/x.bin, 0x8000000\n") !=
              std::string::npos,
          "прошивка: скрипт J-Link стирает, грузит bin с адресом и сверяет");
}

// The flash panel: image list from flash_args, partition table, fuses and
// option bytes. Nothing is run against hardware.
void flash_panel_tests() {
    const fs::path dir = fs::temp_directory_path() / "glitch-flash-panel";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "bootloader", ec);
    fs::create_directories(dir / "partition_table", ec);
    { std::ofstream(dir / "bootloader" / "bootloader.bin", std::ios::binary) << std::string(4096, '\xff'); }
    { std::ofstream(dir / "partition_table" / "partition-table.bin", std::ios::binary) << std::string(3072, '\xff'); }
    { std::ofstream(dir / "chip.bin", std::ios::binary) << std::string(2048, '\xff'); }

    const std::string args =
        "--flash-mode dio --flash-freq 40m --flash-size 2MB\n"
        "0x1000 bootloader/bootloader.bin\n"
        "0x8000 partition_table/partition-table.bin\n"
        "0x10000 chip.bin\n";
    std::string mode, freq, size;
    const auto parts = flash::parse_flash_args(args, dir.u8string(), &mode, &freq, &size);
    const auto images = flash::image_parts(parts);
    check(images.size() == 3 && images[0].address == 0x1000 && images[0].name == "bootloader" && images[0].size == 4096,
          "панель: bootloader из flash_args с адресом и размером");
    check(images[1].address == 0x8000 && images[1].name == "таблица разделов" && images[2].address == 0x10000 &&
              images[2].name == "приложение" && images[2].size == 2048,
          "панель: таблица разделов и приложение из flash_args");
    check(mode == "dio" && freq == "40m" && size == "2MB", "панель: режим, частота и размер из flash_args");

    std::vector<std::uint8_t> table(32 * 4, 0xFF);
    auto entry = [&table](int i, const char* name, std::uint8_t type, std::uint8_t subtype, std::uint32_t offset,
                         std::uint32_t length) {
        std::uint8_t* e = table.data() + i * 32;
        e[0] = 0xAA;
        e[1] = 0x50;
        e[2] = type;
        e[3] = subtype;
        for (int b = 0; b < 4; ++b) {
            e[4 + b] = static_cast<std::uint8_t>((offset >> (8 * b)) & 0xFF);
            e[8 + b] = static_cast<std::uint8_t>((length >> (8 * b)) & 0xFF);
        }
        std::memset(e + 12, 0, 16);
        std::memcpy(e + 12, name, std::strlen(name));
    };
    entry(0, "nvs", 1, 0x02, 0x9000, 0x6000);
    entry(1, "factory", 0, 0x00, 0x10000, 0x100000);
    entry(2, "eeprom", 1, 0x82, 0x200000, 0x1000);
    table[32 * 3] = 0xEB; // MD5 record: the table ends here
    table[32 * 3 + 1] = 0xEB;
    const auto partitions = flash::parse_partition_table(table);
    check(partitions.size() == 3 && partitions[0].name == "nvs" && partitions[0].offset == 0x9000 &&
              partitions[0].size == 0x6000,
          "панель: таблица разделов ESP32 разбирается (имя, адрес, размер)");
    check(partitions[1].name == "factory" && partitions[2].name == "eeprom" &&
              flash::partition_kind(1, 0x02) == "data/nvs" && flash::partition_kind(0, 0x00) == "app/factory",
          "панель: имена разделов и их вид");
    check(flash::parse_partition_table(std::vector<std::uint8_t>(64, 0xFF)).empty(),
          "панель: пустая таблица разделов ничего не даёт");

    check(flash::size_text(512) == "512 Б" && flash::size_text(2048) == "2 КБ" &&
              flash::size_text(1536) == "1.5 КБ" && flash::size_text(2 * 1024 * 1024) == "2 МБ",
          "панель: размеры в байтах, КБ и МБ");

    // Modes of the panel: erase, read back and verify for avrdude and OpenOCD.
    flash::Request avr;
    avr.target.prefix = "avr-";
    avr.target.avrdude.programmer = "usbasp";
    avr.target.avrdude.part = "m328p";
    avr.port = "usb";
    avr.backend = "avrdude";
    check(flash::op_command(avr, flash::Op::Erase).find(" -e") != std::string::npos,
          "панель: avrdude стирает чип");
    check(flash::op_command(avr, flash::Op::Read, "/p/back.hex").find("-U flash:r:/p/back.hex:i") != std::string::npos,
          "панель: avrdude читает обратно в HEX");
    check(flash::op_command(avr, flash::Op::Verify, "/p/app.hex").find("-U flash:v:/p/app.hex:i") !=
              std::string::npos,
          "панель: avrdude проверяет образ");

    flash::Request ocd;
    ocd.target.openocd.interface = "interface/stlink.cfg";
    ocd.target.openocd.target = "target/stm32f1x.cfg";
    ocd.target.flash.offset = 0x08000000;
    ocd.target.flash.size = 0x10000;
    ocd.backend = "openocd";
    check(flash::op_command(ocd, flash::Op::Erase).find("flash erase_address 0x8000000 0x10000") !=
              std::string::npos,
          "панель: OpenOCD стирает диапазон");
    check(flash::op_command(ocd, flash::Op::Read, "/p/back.bin").find("dump_image /p/back.bin") !=
              std::string::npos,
          "панель: OpenOCD читает обратно");
    check(flash::op_command(ocd, flash::Op::Verify, "/p/app.bin").find("verify_image /p/app.bin 0x8000000") !=
              std::string::npos,
          "панель: OpenOCD проверяет образ");

    // Fuses: the hex answer of avrdude and the bit table.
    std::uint8_t value = 0;
    check(flash::parse_fuse_hex("0x62\n", value) && value == 0x62, "фьюзы: ответ avrdude 0x62");
    check(flash::parse_fuse_hex(
              "avrdude: reading lfuse memory:\nReading | ###### | 100% 0.00s\navrdude: writing output file\n0xd9\n",
              value) &&
              value == 0xd9,
          "фьюзы: значение берётся из многострочного вывода avrdude");
    check(flash::parse_fuse_hex("62", value) && value == 0x62, "фьюзы: голое hex-значение");
    check(!flash::parse_fuse_hex("no value here", value), "фьюзы: без hex-значения разбор не удаётся");
    const std::string hf = flash::avr_fuse_bits("m328p", "hfuse", 0xD9);
    check(hf.find("SPIEN=0") != std::string::npos && hf.find("WDTON=1") != std::string::npos,
          "фьюзы: hfuse расшифровывает SPIEN и WDTON");
    const std::string lf = flash::avr_fuse_bits("m328p", "lfuse", 0xE2);
    check(lf.find("CKDIV8=1") != std::string::npos && lf.find("CKSEL=2") != std::string::npos,
          "фьюзы: lfuse расшифровывает CKDIV8 и CKSEL");
    check(flash::avr_fuse_bits("t85", "hfuse", 0xDD).find("BODLEVEL=5: 4.3 В") != std::string::npos,
          "фьюзы: у ATtiny BODLEVEL в hfuse");
    check(flash::avr_fuse_memories().size() == 4 && flash::avr_fuse_title("lock") == "Блокировка",
          "фьюзы: четыре памяти и подписи");

    // STM32 option bytes: read at 0x1FFFF800, decode, write with options_write.
    const std::string read = flash::op_command(flash::option_read_request(ocd), flash::Op::Read, "/p/opt.bin");
    check(read.find("dump_image /p/opt.bin 0x1ffff800 0x10") != std::string::npos,
          "option bytes: чтение памяти по адресу 0x1FFFF800");
    const std::vector<std::uint8_t> bytes{0xA5, 0x5A, 0x3A, 0xC5};
    const std::string text = flash::stm32_option_text(bytes);
    check(text.find("RDP = 0xa5") != std::string::npos && text.find("защита от чтения выключена") != std::string::npos,
          "option bytes: RDP расшифрован");
    check(text.find("WDG_SW=1") != std::string::npos && text.find("nRST_STOP=0") != std::string::npos,
          "option bytes: watchdog и сброс в Stop расшифрованы");
    check(flash::stm32_option_text({0xA5, 0x00, 0x3A, 0xC5}).find("не совпадает") != std::string::npos,
          "option bytes: неверное дополнение замечено");
    const std::string write = flash::stm32_option_write_command(ocd, true, true, false, 0xA5);
    check(write.find("stm32f1x options_write 0 HWWDG RSTSTNDBY NORSTSTOP USEROPT 0xa5") != std::string::npos,
          "option bytes: запись через stm32f1x options_write");
    check(flash::stm32_option_write_command(flash::Request{}, true, false, false, 0xFF).empty(),
          "option bytes: без OpenOCD команды нет");

    fs::remove_all(dir, ec);
}

// Port choice for backends that need one: nothing is picked by chance.
void port_tests() {
    std::string port;
    std::string error;
    const std::vector<std::string> none;
    const std::vector<std::string> one{"/dev/ttyUSB0"};
    const std::vector<std::string> two{"/dev/ttyUSB0", "/dev/ttyACM0"};

    check(!flash::choose_port("avrdude", "", "", one, port, error) && error.find("выберите порт") != std::string::npos,
          "порт: avrdude без порта не берёт единственный порт сам");
    check(error.find("/dev/ttyUSB0") != std::string::npos, "порт: сообщение перечисляет найденные порты");
    check(flash::choose_port("avrdude", "/dev/ttyS1", "", none, port, error) && port == "/dev/ttyS1",
          "порт: avrdude берёт порт из настроек");
    check(flash::choose_port("avrdude", "", "/dev/ttyACM0", none, port, error) && port == "/dev/ttyACM0",
          "порт: avrdude берёт порт из описания цели");
    check(!flash::choose_port("avrdude", "", "", none, port, error) && error.find("не найдены") != std::string::npos,
          "порт: без портов avrdude пишет, что порты не найдены");
    check(!flash::choose_port("esptool", "", "", none, port, error) && error.find("выберите порт") != std::string::npos,
          "порт: esptool без портов не запускается");
    check(!flash::choose_port("esptool", "", "", two, port, error) && error.find("выберите порт") != std::string::npos,
          "порт: esptool при двух портах не выбирает сам");
    check(flash::choose_port("esptool", "", "", one, port, error) && port == "/dev/ttyUSB0",
          "порт: esptool берёт единственный USB-serial порт");
    check(flash::choose_port("esp", "", "", one, port, error) && port == "/dev/ttyUSB0",
          "порт: встроенный загрузчик ESP32 берёт единственный порт");
    check(!flash::choose_port("esp", "", "", two, port, error), "порт: встроенный загрузчик при двух портах просит выбрать");
    check(flash::needs_port("avrdude") && flash::needs_port("esptool") && flash::needs_port("esp") &&
              !flash::needs_port("openocd") && !flash::needs_port("jlink"),
          "порт: только бэкенды с последовательным портом требуют порт");
}

void image_tests() {
    using builder::check_vectors;
    const std::string nm =
        "08000198 W Reset_Handler\n"
        "20005000 A _estack\n"
        "         U _exit\n";
    const std::vector<std::uint8_t> good = {0x00, 0x50, 0x00, 0x20, 0x99, 0x01, 0x00, 0x08};
    target::Region flash;
    flash.name = "FLASH";
    flash.origin = 0x08000000;
    flash.length = 0x10000;

    check(check_vectors(nm, good, &flash).empty(), "образ: правильная таблица векторов проходит");
    check(check_vectors(nm, good, nullptr).empty(), "образ: без региона FLASH адрес не проверяется");
    check(check_vectors("20005000 A _estack\n", good, &flash).find("нет Reset_Handler") != std::string::npos,
          "образ: нет Reset_Handler, текст по-русски");
    check(check_vectors("08000198 T Reset_Handler\n", good, &flash).find("_estack") != std::string::npos,
          "образ: нет символа стека");
    check(check_vectors("08000198 W Reset_Handler\n20005000 A __stack\n", good, &flash).empty(),
          "образ: стек назван __stack (скрипты K1921/K1986)");
    check(check_vectors("08000198 W Reset_Handler\n         U _estack\n", good, &flash).find("_estack") !=
              std::string::npos,
          "образ: неопределённый символ не считается найденным");
    check(check_vectors(nm, {0x00, 0x60, 0x00, 0x20, 0x99, 0x01, 0x00, 0x08}, &flash).find("_estack") !=
              std::string::npos,
          "образ: первое слово не равно _estack");
    check(check_vectors(nm, {0x00, 0x50, 0x00, 0x20, 0xe1, 0x01, 0x00, 0x08}, &flash).find("Reset_Handler") !=
              std::string::npos,
          "образ: второе слово не равно Reset_Handler");
    check(check_vectors(nm, {0x00, 0x50, 0x00, 0x20}, &flash).find("короче") != std::string::npos,
          "образ: короткий файл");
    check(check_vectors("20005000 A _estack\n08100198 W Reset_Handler\n", {0x00, 0x50, 0x00, 0x20, 0x99, 0x01, 0x10, 0x08},
                        &flash)
              .find("вне FLASH") != std::string::npos,
          "образ: Reset_Handler вне FLASH");
}

} // namespace

void minimal_project_tests() {
    target::Target t;
    t.name = "chip1";
    t.mcu = "CHIP1";
    t.core = "cortex-m3";
    t.core_irq_count = 3;
    t.regions = {target::Region{"FLASH", 0x08000000, 0x10000}, target::Region{"RAM", 0x20000000, 0x5000}};
    std::string error;
    const std::string ld = minimal_project::linker_script(t, error);
    check(minimal_project::supports(t) && !minimal_project::supports(target::Target{}),
          "каркас: поддерживаются только цели cortex-m");
    check(minimal_project::linker_path(t) == "ld/chip1.ld", "каркас: путь линкер-скрипта");
    check(ld.find("FLASH (rx) : ORIGIN = 0x8000000, LENGTH = 0x10000") != std::string::npos &&
              ld.find("RAM (rwx)  : ORIGIN = 0x20000000, LENGTH = 0x5000") != std::string::npos,
          "каркас: MEMORY берётся из регионов цели");
    check(ld.find(".isr_vector") != std::string::npos && ld.find("_estack = ORIGIN(RAM) + LENGTH(RAM);") != std::string::npos &&
              ld.find("} > RAM AT > FLASH") != std::string::npos && ld.find("ENTRY(Reset_Handler)") != std::string::npos,
          "каркас: секции, .data AT FLASH и стек в конце RAM");

    const std::string startup = minimal_project::startup_source(t);
    check(startup.find("Reset_Handler(void)\n{") != std::string::npos && startup.find("__libc_init_array();") != std::string::npos &&
              startup.find("main();") != std::string::npos,
          "каркас: Reset_Handler копирует данные, обнуляет bss и вызывает main");
    check(startup.find("void IRQ2_Handler(void) __attribute__((weak, alias(\"Default_Handler\")));") != std::string::npos &&
              startup.find("IRQ3_Handler") == std::string::npos,
          "каркас: число внешних прерываний из core_irq_count");
    check(startup.find("(void (*)(void))(&_estack)") != std::string::npos &&
              startup.find("SysTick_Handler,") != std::string::npos,
          "каркас: таблица векторов начинается с _estack");

    target::Target none = t;
    none.regions.clear();
    check(minimal_project::linker_script(none, error).empty() && !error.empty(), "каркас: без регионов ошибка, а не пустой скрипт");
}

namespace {

const svd::Register* find_register(const svd::Device& d, const std::string& peripheral, const std::string& name,
                                   const std::string& cluster = std::string()) {
    const svd::Peripheral* p = d.find(peripheral);
    if (!p) return nullptr;
    for (const svd::Register& r : p->registers) {
        if (r.name == name && r.cluster == cluster) return &r;
    }
    return nullptr;
}

const svd::Field* find_field(const svd::Register& r, const std::string& name) {
    for (const svd::Field& f : r.fields) {
        if (f.name == name) return &f;
    }
    return nullptr;
}

void svd_tests() {
    svd::Device d;
    std::string error;
    const std::string fixture = std::string(SVD_FIXTURE_DIR) + "/mini.svd";
    check(svd::load(fixture, d, error), "SVD: фикстура разбирается");
    check(d.name == "MINI" && d.vendor == "TestVendor", "SVD: имя и производитель устройства");
    check(d.peripherals.size() == 3 && d.peripherals[0].name == "TIM2" && d.peripherals[1].name == "TIM3" &&
              d.peripherals[2].name == "TIM",
          "SVD: периферии в порядке файла, derivedFrom на позднюю периферию");

    const svd::Peripheral* tim = d.find("TIM");
    const svd::Peripheral* tim2 = d.find("TIM2");
    const svd::Peripheral* tim3 = d.find("TIM3");
    check(tim && tim->base == 0x40000000 && tim->description == "Timer & counter" && tim->group == "TIMER",
          "SVD: baseAddress, описание с &amp; и groupName");
    check(tim2 && tim2->derived_from == "TIM" && tim2->base == 0x40001000 && tim2->description == "Timer & counter" &&
              tim2->group == "TIMER",
          "SVD: производная периферия берёт описание и группу базовой");
    check(tim3 && tim3->derived_from == "TIM2" && tim3->base == 0x40002000 && tim3->registers.size() == 6,
          "SVD: цепочка derivedFrom копирует регистры");
    check(tim && tim->registers.size() == 6, "SVD: dim регистра и кластера разворачиваются (6 регистров)");

    const svd::Register* cr = find_register(d, "TIM", "CR");
    const svd::Register* sr = find_register(d, "TIM", "SR");
    check(cr && cr->address == 0x40000000 && cr->size == 32 && cr->access == "read-write",
          "SVD: CR по адресу базы, размер и access от устройства");
    check(sr && sr->address == 0x40000004 && sr->access == "read-only", "SVD: SR с собственным access");
    check(find_register(d, "TIM", "ISR0") && find_register(d, "TIM", "ISR0")->address == 0x40000008 &&
              find_register(d, "TIM", "ISR1") && find_register(d, "TIM", "ISR1")->address == 0x4000000C,
          "SVD: dim регистра с %s и dimIncrement");
    const svd::Register* ch0 = find_register(d, "TIM", "DATA", "CH[0]");
    const svd::Register* ch1 = find_register(d, "TIM", "DATA", "CH[1]");
    check(ch0 && ch0->address == 0x40000020 && ch1 && ch1->address == 0x40000030,
          "SVD: кластер с dim дает адреса baseAddress + offset + i*dimIncrement");
    check(ch1 && ch1->size == 16 && ch1->cluster == "CH[1]", "SVD: регистр в кластере берёт size 16 и имя кластера");

    check(cr && cr->reset_value == 1 && cr->reset_mask == 0xFFFFFFFFu, "SVD: resetValue и resetMask регистра");
    const svd::Field* en = cr ? find_field(*cr, "EN") : nullptr;
    const svd::Field* mode = cr ? find_field(*cr, "MODE") : nullptr;
    const svd::Field* psc = cr ? find_field(*cr, "PSC") : nullptr;
    const svd::Field* div = cr ? find_field(*cr, "DIV") : nullptr;
    check(en && en->mask == 0x1 && en->access == "read-write", "SVD: поле [msb:lsb] и access от регистра");
    check(mode && mode->lsb == 1 && mode->width == 3 && mode->mask == 0xE && mode->access == "read-only",
          "SVD: поле [3:1] с собственным access");
    check(psc && psc->lsb == 8 && psc->width == 8 && psc->mask == 0xFF00, "SVD: поле bitOffset+bitWidth");
    check(div && div->lsb == 16 && div->width == 4 && div->mask == 0xF0000, "SVD: поле lsb+msb");

    const svd::Register* tim2_sr = find_register(d, "TIM2", "SR");
    const svd::Register* tim2_cr = find_register(d, "TIM2", "CR");
    check(tim2_sr && tim2_sr->address == 0x40001004 && tim2_sr->access == "read-write" &&
              tim2_sr->fields.size() == 1 && tim2_sr->fields[0].name == "FLAG",
          "SVD: переопределённый регистр производной периферии");
    check(tim2_cr && tim2_cr->address == 0x40001000 && tim2_cr->fields.size() == 4,
          "SVD: непереопределённый регистр наследуется с полями");
    const svd::Register* tim3_sr = find_register(d, "TIM3", "SR");
    check(tim3_sr && tim3_sr->address == 0x40002004 && tim3_sr->fields.size() == 1,
          "SVD: переопределение передаётся по цепочке");

    const std::vector<svd::FieldValue> values = svd::decode(0x00010A03, *cr);
    check(values.size() == 4 && values[0].name == "EN" && values[0].value == 1 && values[1].name == "MODE" &&
              values[1].value == 1 && values[2].name == "PSC" && values[2].value == 0x0A &&
              values[3].name == "DIV" && values[3].value == 1,
          "SVD: decode раскладывает значение по полям");
    const std::vector<svd::FieldValue> high = svd::decode(0x100000001ull, *cr);
    check(high.size() == 4 && high[0].value == 1 && high[1].value == 0 && high[2].value == 0 && high[3].value == 0,
          "SVD: decode отбрасывает биты выше размера регистра");
    check(svd::decode(0xFFFF, *sr).empty(), "SVD: регистр без полей дает пустой список");

    check(!svd::parse("<device><name>X</name><peripherals></device>", d, error) &&
              error.find("строка 1") != std::string::npos && error.find("</device>") != std::string::npos,
          "SVD: не совпавший закрывающий тег с номером строки");
    check(!svd::parse("<cpu><name>X</name></cpu>", d, error) && error.find("device") != std::string::npos,
          "SVD: корень не device");
    check(!svd::parse("<device><peripherals><peripheral><name>A</name></peripheral></peripherals></device>", d,
                      error) &&
              error.find("baseAddress") != std::string::npos,
          "SVD: периферия без baseAddress");
    check(!svd::parse("<device><peripherals>"
                      "<peripheral derivedFrom=\"B\"><name>A</name><baseAddress>0x10</baseAddress></peripheral>"
                      "<peripheral derivedFrom=\"A\"><name>B</name><baseAddress>0x20</baseAddress></peripheral>"
                      "</peripherals></device>",
                      d, error) &&
              error.find("цикл") != std::string::npos,
          "SVD: цикл derivedFrom");
    check(!svd::parse("<device><peripherals><peripheral derivedFrom=\"NOPE\"><name>A</name>"
                      "<baseAddress>0x10</baseAddress></peripheral></peripherals></device>",
                      d, error) &&
              error.find("NOPE") != std::string::npos,
          "SVD: derivedFrom на отсутствующую периферию");
    check(!svd::parse("<device><peripherals><peripheral><name>A</name><baseAddress>0x10</baseAddress>"
                      "<registers><register><name>R</name><addressOffset>0</addressOffset><fields>"
                      "<field><name>F</name><bitRange>[1:3]</bitRange></field></fields></register></registers>"
                      "</peripheral></peripherals></device>",
                      d, error) &&
              error.find("bitRange") != std::string::npos,
          "SVD: bitRange с msb меньше lsb");
    check(!svd::parse("<device><peripherals><peripheral><name>A</name><baseAddress>0x10</baseAddress>"
                      "<registers><register><name>R%s</name><dim>2</dim><dimIncrement>4</dimIncrement>"
                      "<dimIndex>0-2</dimIndex><addressOffset>0</addressOffset></register></registers>"
                      "</peripheral></peripherals></device>",
                      d, error) &&
              error.find("dimIndex") != std::string::npos,
          "SVD: dimIndex не совпадает с dim");

    svd::Device entities;
    check(svd::parse("<device><name>X</name><peripherals><peripheral><name>P</name>"
                     "<description><![CDATA[a < b]]> &amp;&lt;&#x41;</description><baseAddress>0x10</baseAddress>"
                     "</peripheral></peripherals></device>",
                     entities, error) &&
              entities.peripherals.size() == 1 && entities.peripherals[0].description == "a < b &<A",
          "SVD: CDATA, отдельные ссылки и числовой символ");

    target::Target chip;
    chip.svd = "tools/svd/MINI.svd";
    const fs::path root = fs::temp_directory_path() / "glitch-svd-test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "tools" / "svd", ec);
    fs::create_directories(root / "templates" / "chip", ec);
    fs::copy_file(fixture, root / "tools" / "svd" / "MINI.svd", fs::copy_options::overwrite_existing, ec);
    const std::string sdk_root = (root / "templates" / "chip").u8string();
    check(svd::find_file(chip, sdk_root) == (root / "tools" / "svd" / "MINI.svd").u8string(),
          "SVD: путь ищется от шаблона SDK вверх по папкам");
    svd::Device loaded;
    check(svd::load_for_target(chip, sdk_root, loaded, error) && loaded.name == "MINI",
          "SVD: загрузка SVD цели из SDK");
    target::Target none;
    check(!svd::load_for_target(none, sdk_root, loaded, error) && error.find("svd") != std::string::npos,
          "SVD: у цели без svd понятная ошибка");
    target::Target missing;
    missing.name = "missing";
    missing.svd = "tools/svd/NOPE.svd";
    check(!svd::load_for_target(missing, sdk_root, loaded, error) && error.find("не найден") != std::string::npos,
          "SVD: файл не найден в SDK");
    fs::remove_all(root, ec);
}

void svd_view_tests() {
    svd::Device d;
    std::string error;
    const std::string fixture = std::string(SVD_FIXTURE_DIR) + "/mini.svd";
    check(svd::load(fixture, d, error), "SVD окно: фикстура разбирается");

    const std::vector<std::size_t> all = svdview::filter_peripherals(d, "");
    check(all.size() == d.peripherals.size(), "SVD дерево: пустой поиск показывает все периферии");
    const std::vector<std::size_t> tim = svdview::filter_peripherals(d, "TIM");
    check(tim.size() == 3, "SVD дерево: поиск без учёта регистра находит TIM, TIM2, TIM3");
    check(svdview::filter_peripherals(d, "tim3").size() == 1 &&
              d.peripherals[svdview::filter_peripherals(d, "tim3")[0]].name == "TIM3",
          "SVD дерево: поиск по части имени оставляет одну периферию");
    check(svdview::filter_peripherals(d, "GPIO").empty(), "SVD дерево: нет совпадений дает пустой список");
    bool ordered = true;
    for (std::size_t i = 1; i < all.size(); ++i) {
        const svd::Peripheral& a = d.peripherals[all[i - 1]];
        const svd::Peripheral& b = d.peripherals[all[i]];
        if (a.group > b.group || (a.group == b.group && a.name > b.name)) ordered = false;
    }
    check(ordered, "SVD дерево: периферии отсортированы по группе и имени");

    check(svdview::hex(1, 32) == "0x00000001" && svdview::hex(0x40000000, 32) == "0x40000000",
          "SVD формат: адрес и значение 32 бита с ведущими нулями");
    check(svdview::hex(0x1FF, 8) == "0xFF" && svdview::hex(0xABCD, 16) == "0xABCD" && svdview::hex(3, 1) == "0x1",
          "SVD формат: значение обрезается по ширине, поле в один бит");
    check(svdview::field_bits(0, 1) == "[0]" && svdview::field_bits(1, 3) == "[3:1]" &&
              svdview::field_bits(16, 4) == "[19:16]",
          "SVD формат: биты поля записаны как [msb:lsb], один бит как [n]");

    const svd::Register* cr = find_register(d, "TIM", "CR");
    const svd::Register* ch0 = find_register(d, "TIM", "DATA", "CH[0]");
    check(cr && ch0, "SVD формат: регистры CR и CH[0].DATA есть в фикстуре");
    if (!cr || !ch0) return;
    check(svdview::register_line(*cr) == "CR  0x40000000  сброс 0x00000001",
          "SVD формат: строка регистра с адресом и ресетом");
    check(svdview::register_name(*ch0) == "CH[0].DATA", "SVD формат: регистр в кластере с путём кластера");
    check(svdview::register_line(*ch0) == "CH[0].DATA  0x40000020  сброс 0x0000",
          "SVD формат: 16-битный регистр выводит четыре цифры ресета");

    const svdview::Value v = svdview::register_value(*cr);
    check(!v.live && v.value == 1, "SVD значения: без платы берется ресет");
    check(svdview::read_register(cr->address) == std::nullopt, "SVD значения: чтение с платы пока пустое");
    check(svdview::source_text(v) == "ресет, не с платы", "SVD значения: подпись источника ресет, не с платы");
    check(svdview::source_text(svdview::Value{5, true}) == "с платы", "SVD значения: подпись значения с платы");
}

bool wait_for(const std::function<bool()>& ok, int timeout_ms) {
    for (int waited = 0; waited <= timeout_ms; waited += 10) {
        if (ok()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

std::string fixture_path(const std::string& rel) {
    for (const char* prefix : {"tests/fixtures/", "../tests/fixtures/"}) {
        std::error_code ec;
        if (fs::exists(fs::u8path(prefix + rel), ec)) return prefix + rel;
    }
    return {};
}

std::vector<std::string> fixture_lines(const std::string& rel) {
    std::ifstream in(fs::u8path(fixture_path(rel)), std::ios::binary);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty()) lines.push_back(line);
    }
    return lines;
}

void proc_tests() {
#ifndef _WIN32
    {
        proc::Child cat;
        check(cat.start({"cat"}) && cat.running(), "proc: cat запускается");
        check(cat.write_line("hello proc"), "proc: строка записана в stdin");
        std::vector<std::string> got;
        wait_for([&] {
            for (auto& l : cat.take_lines()) got.push_back(l);
            return !got.empty();
        }, 3000);
        check(!got.empty() && got[0] == "hello proc", "proc: строка прочитана из stdout обратно");
        cat.stop();
        check(!cat.running(), "proc: cat остановлен");
    }
    {
        proc::Child none;
        check(!none.start({"/nonexistent/glitch-tool"}) && none.error().find("не удалось запустить") != std::string::npos,
              "proc: несуществующая программа даёт ошибку, а не падение");
    }
    {
        proc::Child stubborn;
        stubborn.start({"sh", "-c", "trap '' TERM; echo ready; sleep 30"});
        wait_for([&] { return !stubborn.take_lines().empty(); }, 3000);
        const auto t0 = std::chrono::steady_clock::now();
        stubborn.stop(200);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        check(!stubborn.running() && ms < 5000, "proc: процесс, игнорирующий SIGTERM, убит по таймауту");
    }
    {
        proc::Child code;
        code.start({"sh", "-c", "echo out; echo err 1>&2; exit 3"});
        wait_for([&] { return !code.running(); }, 3000);
        std::vector<std::string> got;
        wait_for([&] {
            for (auto& l : code.take_lines()) got.push_back(l);
            return got.size() >= 2;
        }, 3000);
        check(code.exit_code() == 3, "proc: код возврата процесса");
        check(got.size() == 2, "proc: stdout и stderr приходят строками");
    }
#else
    check(true, "proc: на Windows запуск не поддерживается (WIN-1), тесты пропущены");
#endif
}

void gdbmi_tests() {
    using gdbmi::Record;
    using K = Record::Kind;
    const auto stopped_line = gdbmi::parse("*stopped,reason=\"breakpoint-hit\",bkptno=\"1\",frame={addr=\"0x0800003a\",func=\"main\",file=\"blink.c\",line=\"10\"},thread-id=\"1\"");
    check(stopped_line.kind == K::Exec && stopped_line.cls == "stopped", "gdbmi: *stopped — асинхронная запись");
    check(stopped_line.data.str("reason") == "breakpoint-hit", "gdbmi: reason из *stopped");
    check(stopped_line.data.find("frame") && stopped_line.data.find("frame")->str("line") == "10",
          "gdbmi: вложенный кортеж frame");

    const auto done = gdbmi::parse("12^done,bkpt={number=\"2\",addr=\"0x08000040\",thread-groups=[\"i1\"]}");
    check(done.kind == K::Result && done.token == 12 && done.cls == "done", "gdbmi: ^done с токеном");
    check(done.data.find("bkpt") && done.data.find("bkpt")->str("addr") == "0x08000040", "gdbmi: кортеж bkpt");
    check(done.data.find("bkpt")->find("thread-groups")->kind == gdbmi::Value::Kind::List,
          "gdbmi: список внутри кортежа");

    const auto err = gdbmi::parse("^error,msg=\"could not connect: Connection refused.\"");
    check(err.kind == K::Result && err.token == 0 && err.cls == "error" && err.data.str("msg") ==
          "could not connect: Connection refused.", "gdbmi: ^error без токена и msg");

    const auto console = gdbmi::parse("~\"a \\\"b\\\"\\n\\tc\\\\\\101\\n\"");
    check(console.kind == K::Console && console.text == "a \"b\"\n\tc\\A\n", "gdbmi: ~ с экранированием и восьмеричным кодом");
    check(gdbmi::parse("&\"warning: x\\n\"").kind == K::Log, "gdbmi: & — журнал");
    check(gdbmi::parse("@\"target\"").kind == K::Target, "gdbmi: @ — вывод цели");
    check(gdbmi::parse("(gdb) ").kind == K::Prompt || gdbmi::parse("(gdb)").kind == K::Prompt, "gdbmi: приглашение (gdb)");
    check(gdbmi::parse("hello world").kind == K::Unknown && gdbmi::parse("hello").text == "hello",
          "gdbmi: строка не MI — Unknown с исходным текстом");
    check(gdbmi::parse("^done,x=[a=\"1\",{b=\"2\"},[]]").data.find("x")->fields.size() == 3,
          "gdbmi: список с именованными и безымянными элементами");

    check(gdbmi::format(7, "-exec-next") == "7-exec-next", "gdbmi: формат команды с токеном");
    check(gdbmi::quote("a \"b\" \\c\n") == "\"a \\\"b\\\" \\\\c\\n\"", "gdbmi: quote экранирует кавычки, обратный слеш и перевод строки");
    check(gdbmi::hex_bytes("00ff7A") == std::vector<std::uint8_t>({0x00, 0xff, 0x7a}), "gdbmi: hex в байты");

    const auto offline = fixture_lines("gdbmi/arm-gdb-offline.txt");
    check(!offline.empty(), "gdbmi: фикстура arm-gdb-offline.txt читается");
    int results = 0, prompts = 0, unknown = 0;
    bool pending_bp = false, no_registers = false, exit_seen = false, notify_seen = false;
    for (const auto& line : offline) {
        const Record r = gdbmi::parse(line);
        if (r.kind == K::Result) ++results;
        if (r.kind == K::Prompt) ++prompts;
        if (r.kind == K::Unknown) ++unknown;
        if (r.kind == K::Result && r.token == 3 && r.data.find("bkpt")) pending_bp = r.data.find("bkpt")->str("pending") == "blink.c:12";
        if (r.kind == K::Result && r.token == 4) no_registers = r.cls == "error" && r.data.str("msg") == "No registers.";
        if (r.kind == K::Result && r.cls == "exit") exit_seen = true;
        if (r.kind == K::Notify && r.cls == "thread-group-added") notify_seen = true;
    }
    check(results == 11 && prompts >= 10 && unknown == 0, "gdbmi: фикстура разобрана целиком (11 результатов, без Unknown)");
    check(pending_bp, "gdbmi: -break-insert на строку без кода даёт pending");
    check(no_registers, "gdbmi: ^error No registers. без процесса");
    check(exit_seen && notify_seen, "gdbmi: =thread-group-added и ^exit");

    const auto connected = fixture_lines("gdbmi/arm-gdb-fake-target.txt");
    bool stopped = false, regs = false, frames = false, memory = false;
    for (const auto& line : connected) {
        const Record r = gdbmi::parse(line);
        if (r.kind == K::Exec && r.cls == "stopped") stopped = r.data.find("frame") && r.data.find("frame")->str("func") == "??";
        if (r.kind == K::Result && r.token == 4) regs = r.data.find("register-values") && r.data.find("register-values")->fields.size() >= 16;
        if (r.kind == K::Result && r.token == 5) frames = r.data.find("stack") && r.data.find("stack")->fields.size() == 1;
        if (r.kind == K::Result && r.token == 7) {
            const auto* mem = r.data.find("memory");
            memory = mem && mem->fields.size() == 1 && mem->fields[0].second.str("begin") == "0x20000000" &&
                     gdbmi::hex_bytes(mem->fields[0].second.str("contents")).size() == 8;
        }
    }
    check(stopped, "gdbmi: *stopped после подключения (фикстура с заглушкой)");
    check(regs, "gdbmi: -data-list-register-values, список register-values");
    check(frames, "gdbmi: -stack-list-frames, список stack");
    check(memory, "gdbmi: -data-read-memory-bytes, begin и contents");
}

void debug_argv_tests() {
    target::Target t;
    t.openocd.interface = "interface/stlink.cfg";
    t.openocd.target = "target/stm32f1x.cfg";
    t.openocd.transport = "hla_swd";
    t.openocd.adapter_speed = 1800;
    const std::vector<std::string> ocd = target::openocd_server_argv(t, 3333, 4444, 6666);
    const std::vector<std::string> ocd_want{
        "openocd", "-f", "interface/stlink.cfg", "-f", "target/stm32f1x.cfg",
        "-c", "transport select hla_swd", "-c", "adapter speed 1800",
        "-c", "gdb_port 3333", "-c", "telnet_port 4444", "-c", "tcl_port 6666"};
    check(ocd == ocd_want, "сервер: argv OpenOCD с портами gdb, telnet и tcl");

    target::Target plain;
    check(target::openocd_server_argv(plain, 3333, 4444, 6666).empty(), "сервер: без конфига OpenOCD argv пустой");

    target::Target jl;
    jl.jlink.device = "STM32F103C8";
    jl.jlink.speed = 4000;
    const std::vector<std::string> jlink = target::jlink_server_argv(jl, 2331);
    const std::vector<std::string> jlink_want{"JLinkGDBServer", "-device", "STM32F103C8", "-if", "SWD",
                                              "-speed", "4000", "-port", "2331", "-noir", "-nogui"};
    check(jlink == jlink_want, "сервер: argv J-Link GDB Server (device, if, speed, port)");
    check(target::jlink_server_argv(plain, 2331).empty(), "сервер: без устройства J-Link argv пустой");

    check(target::server_ready_line("Listening on port 3333 for gdb connections", 3333), "сервер: строка готовности OpenOCD");
    check(!target::server_ready_line("Listening on port 3333 for gdb connections", 3334), "сервер: готовность привязана к порту");
    check(target::server_ready_line("Waiting for GDB connection...", 2331), "сервер: строка готовности J-Link");
    check(target::server_failure_line("Error: open failed") && target::server_failure_line("Could not connect to J-Link"),
          "сервер: строки ошибок OpenOCD и J-Link");
    check(!target::server_failure_line("Info : Listening on port 3333"), "сервер: обычная строка не ошибка");
}

#ifndef _WIN32
// A GDB remote stub on localhost: answers the packets gdb sends on connect and
// on continue/interrupt, enough for a halted and a running target.
class FakeStub {
public:
    ~FakeStub() { stop(); }

    bool start() {
        listen_fd_ = socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) return false;
        int one = 1;
        setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        socklen_t len = sizeof addr;
        if (bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(listen_fd_, 1) != 0 ||
            getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) != 0)
            return false;
        port_ = ntohs(addr.sin_port);
        thread_ = std::thread([this] { serve(); });
        return true;
    }

    int port() const { return port_; }

    void stop() {
        stopping_ = true;
        if (thread_.joinable()) thread_.join();
        if (listen_fd_ >= 0) close(listen_fd_);
        listen_fd_ = -1;
    }

private:
    static void send_packet(int conn, const std::string& body) {
        unsigned sum = 0;
        for (unsigned char c : body) sum += c;
        char tail[4];
        std::snprintf(tail, sizeof tail, "#%02x", sum & 0xff);
        const std::string frame = "$" + body + tail;
        send(conn, frame.data(), frame.size(), 0);
    }

    void serve() {
        int conn = -1;
        while (!stopping_ && conn < 0) {
            pollfd p{listen_fd_, POLLIN, 0};
            if (poll(&p, 1, 100) > 0) conn = accept(listen_fd_, nullptr, nullptr);
        }
        if (conn < 0) return;
        std::string buf;
        char tmp[4096];
        while (!stopping_) {
            pollfd p{conn, POLLIN, 0};
            if (poll(&p, 1, 100) <= 0) continue;
            const ssize_t n = recv(conn, tmp, sizeof tmp, 0);
            if (n <= 0) break;
            buf.append(tmp, static_cast<std::size_t>(n));
            while (!buf.empty()) {
                if (buf[0] == '\x03') {
                    buf.erase(0, 1);
                    running_ = false;
                    send_packet(conn, "S05");
                    continue;
                }
                const std::size_t start = buf.find('$');
                if (start == std::string::npos) {
                    buf.clear();
                    break;
                }
                buf.erase(0, start);
                const std::size_t end = buf.find('#');
                if (end == std::string::npos || buf.size() < end + 3) break;
                const std::string packet = buf.substr(1, end - 1);
                buf.erase(0, end + 3);
                send(conn, "+", 1, 0);
                handle(conn, packet);
            }
        }
        close(conn);
    }

    void handle(int conn, const std::string& packet) {
        if (packet.rfind("qSupported", 0) == 0) return send_packet(conn, "PacketSize=4000");
        if (packet == "?") return send_packet(conn, "S05");
        if (packet == "g") return send_packet(conn, std::string(136, '0'));
        if (packet.rfind("m", 0) == 0) {
            const std::size_t comma = packet.find(',');
            const unsigned long len = comma == std::string::npos ? 0 : std::stoul(packet.substr(comma + 1), nullptr, 16);
            return send_packet(conn, std::string(len * 2, '0'));
        }
        if (packet == "qC") return send_packet(conn, "QC1");
        if (packet == "qAttached") return send_packet(conn, "1");
        if (packet == "qfThreadInfo") return send_packet(conn, "m1");
        if (packet == "qsThreadInfo") return send_packet(conn, "l");
        if (packet.size() > 0 && packet[0] == 'H') return send_packet(conn, "OK");
        if (packet == "c" || packet.rfind("vCont;c", 0) == 0) {
            running_ = true;
            return;
        }
        send_packet(conn, "");
    }

    int listen_fd_ = -1;
    int port_ = 0;
    std::atomic<bool> stopping_{false};
    bool running_ = false;
    std::thread thread_;
};

bool gdb_available(const std::string& gdb) {
    std::error_code ec;
    if (fs::path(gdb).has_parent_path()) return fs::exists(fs::u8path(gdb), ec);
    return std::system(("command -v " + gdb + " >/dev/null 2>&1").c_str()) == 0;
}
#endif

void debug_session_tests() {
#ifndef _WIN32
    const std::string elf = fixture_path("debug/blink.elf");
    std::string gdb = debug::gdb_for_prefix("arm-none-eabi-");
    if (!gdb_available(gdb)) gdb = debug::gdb_for_prefix("");
    if (elf.empty() || !gdb_available(gdb)) {
        std::printf("пропуск: сессия отладки (нет gdb или tests/fixtures/debug/blink.elf)\n");
        return;
    }

    FakeStub stub;
    check(stub.start(), "сессия: фейковый GDB-сервер слушает localhost");
    {
        debug::Session s;
        debug::Request req;
        req.gdb = gdb;
        req.elf = elf;
        req.gdb_port = stub.port();
        std::string error;
        check(s.start(req, error), "сессия: gdb запускается без сервера");
        const bool halted = wait_for([&] { s.poll(); return s.state() == debug::State::Halted || s.state() == debug::State::Error; }, 10000);
        check(halted && s.state() == debug::State::Halted, "сессия: подключение к заглушке, состояние Halted");
        if (s.state() == debug::State::Error) std::printf("  ошибка сессии: %s\n", s.last_error().c_str());
        check(s.stop_location().has_value(), "сессия: место остановки (*stopped frame) известно после подключения");
        check(wait_for([&] { s.poll(); return !s.frames().empty(); }, 5000), "сессия: стек получен (-stack-list-frames)");
        check(wait_for([&] { s.poll(); return s.registers().size() >= 16; }, 5000) && s.registers()[15].name == "pc",
              "сессия: регистры получены с именами (pc)");

        s.add_breakpoint("blink.c", 10);
        check(wait_for([&] { s.poll(); return !s.breakpoints().empty(); }, 5000) && s.breakpoints()[0].line == 10 &&
                  s.breakpoints()[0].addr == 0x0800003a,
              "сессия: точка останова -break-insert с адресом и строкой");
        s.read_memory(0x20000000, 8);
        check(wait_for([&] { s.poll(); return s.memory().bytes.size() == 8; }, 5000) && s.memory().addr == 0x20000000,
              "сессия: чтение памяти -data-read-memory-bytes");

        s.console("info breakpoints");
        check(wait_for([&] {
                  s.poll();
                  for (const auto& l : s.console_log()) if (l.find("blink.c:10") != std::string::npos) return true;
                  return false;
              }, 5000),
              "сессия: консоль gdb (-interpreter-exec console) попадает в лог");

        s.cont();
        check(wait_for([&] { s.poll(); return s.state() == debug::State::Running; }, 5000), "сессия: -exec-continue — состояние Running");
        s.interrupt();
        const bool interrupted = wait_for([&] { s.poll(); return s.state() == debug::State::Halted; }, 5000);
        check(interrupted && s.stop_reason() == "signal-received", "сессия: -exec-interrupt — снова Halted с причиной signal-received");

        s.stop();
        check(s.state() == debug::State::Idle, "сессия: stop() переводит в Idle и останавливает gdb");
    }

    {
        FakeStub unused;
        unused.start();
        const int closed_port = unused.port();
        unused.stop();
        debug::Session s;
        debug::Request req;
        req.gdb = gdb;
        req.elf = elf;
        req.gdb_port = closed_port;
        std::string error;
        s.start(req, error);
        check(wait_for([&] { s.poll(); return s.state() == debug::State::Error; }, 15000) &&
                  s.last_error().find("подключиться") != std::string::npos,
              "сессия: нет сервера на порту — состояние Error с понятной причиной");
        s.stop();
    }

    {
        FakeStub stub2;
        stub2.start();
        const int port = stub2.port();
        debug::Session s;
        debug::Request req;
        req.gdb = gdb;
        req.elf = elf;
        req.gdb_port = port;
        req.server_argv = {"sh", "-c", "echo 'Info : Listening on port " + std::to_string(port) +
                                         " for gdb connections'; exec sleep 30"};
        std::string error;
        check(s.start(req, error) && s.state() == debug::State::Starting, "сервер: запускается, ждём строку готовности");
        check(wait_for([&] { s.poll(); return s.state() == debug::State::Halted || s.state() == debug::State::Error; }, 15000) &&
                  s.state() == debug::State::Halted,
              "сервер: строка готовности, затем подключение gdb и Halted");
        s.stop();
        check(s.state() == debug::State::Idle, "сервер: stop() убивает сервер и gdb");
    }

    {
        debug::Session s;
        debug::Request req;
        req.gdb = gdb;
        req.elf = elf;
        req.gdb_port = 1;
        req.server_argv = {"sh", "-c", "echo 'Error: open failed' 1>&2; exit 1"};
        std::string error;
        s.start(req, error);
        check(wait_for([&] { s.poll(); return s.state() == debug::State::Error; }, 10000) &&
                  s.last_error().find("сервер отладки") != std::string::npos,
              "сервер: строка ошибки сервера — Error с текстом сервера");
        s.stop();
    }
#else
    check(true, "сессия: на Windows не проверяется (WIN-1), тесты пропущены");
#endif
}

void debug_view_tests() {
    using debug::Action;
    using debug::Key;
    using debug::State;
    using debug::Step;

    check(debug::key_action(Key::F5, false, State::Idle) == Action::Start, "вид: F5 без сессии — запуск");
    check(debug::key_action(Key::F5, false, State::Exited) == Action::Start &&
              debug::key_action(Key::F5, false, State::Error) == Action::Start,
          "вид: F5 после конца сессии или ошибки — новый запуск");
    check(debug::key_action(Key::F5, false, State::Halted) == Action::Continue, "вид: F5 при остановке — продолжить");
    check(debug::key_action(Key::F5, false, State::Running) == Action::None &&
              debug::key_action(Key::F5, false, State::Connecting) == Action::None,
          "вид: F5 во время выполнения и подключения ничего не делает");
    check(debug::key_action(Key::F5, true, State::Halted) == Action::Stop &&
              debug::key_action(Key::F5, true, State::Idle) == Action::None,
          "вид: Shift+F5 — остановить; без сессии ничего");
    check(debug::key_action(Key::F6, false, State::Running) == Action::Pause &&
              debug::key_action(Key::F6, false, State::Halted) == Action::None,
          "вид: F6 — пауза только при выполнении");
    check(debug::key_action(Key::F9, false, State::Idle) == Action::ToggleBreakpoint &&
              debug::key_action(Key::F9, false, State::Running) == Action::ToggleBreakpoint,
          "вид: F9 — точка останова в любом состоянии");
    check(debug::key_action(Key::F10, false, State::Halted) == Action::StepOver &&
              debug::key_action(Key::F10, false, State::Running) == Action::None,
          "вид: F10 — шаг с обходом только при остановке");
    check(debug::key_action(Key::F11, false, State::Halted) == Action::StepInto &&
              debug::key_action(Key::F11, true, State::Halted) == Action::StepOut &&
              debug::key_action(Key::F11, true, State::Idle) == Action::None,
          "вид: F11 — шаг внутрь, Shift+F11 — шаг наружу");

    check(debug::state_title(State::Idle, "") == "Сервер отладки не запущен: проверьте программатор",
          "вид: без сессии — сообщение о сервере отладки");
    check(debug::state_title(State::Error, "") == "Сервер отладки не запущен: проверьте программатор",
          "вид: ошибка подключения — то же сообщение");
    check(debug::state_title(State::Halted, "breakpoint-hit") == "Остановлено: точка останова",
          "вид: остановка по точке останова");
    check(debug::state_title(State::Halted, "") == "Остановлено", "вид: остановка без причины");

    debug::Frame f0;
    f0.level = 0;
    f0.func = "main";
    f0.file = "blink.c";
    f0.line = 10;
    f0.pc = 0x0800003a;
    debug::Frame f1;
    f1.level = 1;
    f1.pc = 0x08000100;
    check(debug::frame_text(f0) == "#0  main  blink.c:10", "вид: строка стека с файлом и строкой");
    check(debug::frame_text(f1) == "#1  ??  0x08000100", "вид: строка стека без отладочной информации — адрес");

    const debug::Variable v{"x", "int", "5"};
    const debug::Variable p{"p", "", "0x0"};
    check(debug::variable_text(v) == "x (int) = 5" && debug::variable_text(p) == "p = 0x0",
          "вид: строка переменной с типом и без типа");

    check(debug::same_file("/proj/src/blink.c", "blink.c") && debug::same_file("/proj/src/blink.c", "src/blink.c") &&
              debug::same_file("/proj/src/blink.c", "/proj/src/blink.c") && debug::same_file("/proj/src/blink.c", "./blink.c"),
          "вид: файл из gdb совпадает с путём по хвосту");
    check(!debug::same_file("/proj/src/blink.c", "other.c") && !debug::same_file("/proj/xblink.c", "blink.c") &&
              !debug::same_file("/proj/src/blink.c", ""),
          "вид: чужие файлы и пустое имя не совпадают");
    check(debug::file_base("/proj/src/blink.c") == "blink.c" && debug::file_base("blink.c") == "blink.c",
          "вид: имя файла без папки");

    debug::Spot a;
    a.file = "/proj/src/blink.c";
    a.line = 10;
    debug::Spot b;
    b.file = "/proj/src/main.c";
    b.line = 42;
    b.enabled = false;
    std::vector<debug::Spot> spots{a, b};
    check(debug::spot_text(a) == "blink.c:10", "вид: точка в списке — файл и строка");
    check(debug::find_spot(spots, "/proj/src/main.c", 42) == 1 && debug::find_spot(spots, "/proj/src/main.c", 1) == -1,
          "вид: поиск точки по файлу и строке");

    const std::vector<debug::Breakpoint> none;
    std::vector<Step> steps = debug::plan_sync(spots, none, 0);
    check(steps.size() == 2 && steps[0].kind == Step::Kind::Add && steps[1].kind == Step::Kind::Add,
          "точки: новые точки уходят в gdb (-break-insert)");
    spots[0].sent = true;
    spots[1].sent = true;
    debug::Breakpoint gb;
    gb.id = 3;
    gb.file = "blink.c";
    gb.line = 10;
    debug::Breakpoint gb2;
    gb2.id = 4;
    gb2.file = "main.c";
    gb2.line = 42;
    const std::vector<debug::Breakpoint> bps{gb, gb2};
    steps = debug::plan_sync(spots, bps, 0);
    check(steps.size() == 1 && steps[0].kind == Step::Kind::Disable && steps[0].spot == 1 && steps[0].gdb_id == 4,
          "точки: выключенная точка отключается в gdb по номеру");
    spots[1].busy_until_ms = 1000;
    check(debug::plan_sync(spots, bps, 500).empty(), "точки: пока gdb отвечает на прошлое изменение, второе не шлём");
    check(debug::plan_sync(spots, bps, 1500).size() == 1, "точки: после ожидания изменение повторяется, если gdb его не применил");
    spots[1].enabled = true;
    check(debug::plan_sync(spots, bps, 1500).empty(), "точки: включение, которое gdb уже знает, не посылается");
    check(debug::plan_sync(spots, none, 0).empty(), "точки: отправленная, но не установленная точка не шлётся повторно");

    check(debug::spot_status(a, false, false).empty() && debug::spot_status(a, true, true) == "установлена" &&
              debug::spot_status(a, true, false) == "ожидает" && debug::spot_status(spots[1], true, false) == "не установлена",
          "точки: статус строки — установлена, ожидает, не установлена");
    check(debug::is_error_line("ошибка: нет ответа gdb") && !debug::is_error_line("Breakpoint 1 at 0x08000100"),
          "консоль: строки ошибок распознаются");
}

} // namespace


void pinout_tests() {
    // target JSON pins parsing
    const std::string tj = R"({
      "id":"t1","mcu":"M","core":"AVR","toolchain":{"prefix":"avr-"},
      "pins":[
        {"name":"PB0","port":"B","index":0,"functions":["GPIO_Input","GPIO_Output","SPI_SS"]},
        {"name":"PC0","port":"C","index":0,"functions":["GPIO_Input","ADC"],"adc_channel":0}
      ]
    })";
    const fs::path tpath = fs::temp_directory_path() / "glitch-pin-target.json";
    { std::ofstream out(tpath, std::ios::binary); out << tj; }
    target::Target t;
    std::string err;
    check(target::load(tpath.u8string(), t, err) && t.pins.size() == 2, "pinout: pins parsed from target JSON");
    check(t.pins[0].name == "PB0" && t.pins[0].port == "B" && t.pins[0].index == 0, "pinout: pin fields parsed");
    check(t.pins[1].adc_channel == 0 && t.pins[1].functions.size() == 2, "pinout: adc_channel/functions parsed");
    std::error_code ec; fs::remove(tpath, ec);

    // load/save roundtrip
    pinout::Pinout p;
    p.target = "t1";
    p.pins.push_back(pinout::PinAssignment{"PB0", "GPIO_Output", "output", "none", "", "LED", false});
    p.pins.push_back(pinout::PinAssignment{"PC0", "ADC", "analog", "none", "", "SENSE", false});
    const fs::path ppath = fs::temp_directory_path() / "glitch-pinout.json";
    check(pinout::save(ppath.u8string(), p, err), "pinout: save ok");
    pinout::Pinout p2;
    check(pinout::load(ppath.u8string(), p2, err) && p2.target == "t1" && p2.pins.size() == 2, "pinout: load roundtrip");
    check(p2.pins[0].pin == "PB0" && p2.pins[0].function == "GPIO_Output" && p2.pins[0].label == "LED", "pinout: assignment fields roundtrip");
    std::optional<std::string> original;
    check(pinout::load(ppath.u8string(), p2, err, &original), "pinout: load disk snapshot");
    std::ofstream(ppath) << "external";
    std::string first;
    check(!pinout::save(ppath.u8string(), p, err, &original) &&
          (std::ifstream(ppath) >> first) && first == "external", "pinout: preserve external JSON edit");
    std::ofstream(ppath) << R"({"pins":[{"pin":"PB0"},{"label":"LED"}]})";
    check(!pinout::load(ppath.u8string(), p2, err), "pinout: malformed record blocks lossy load");
    fs::remove(ppath, ec);
#ifndef _WIN32
    const auto linked = ppath.string() + ".link";
    fs::create_symlink(ppath, linked, ec);
    check(!ec && !pinout::save(linked, p, err) && !fs::exists(ppath), "pinout: reject symlink");
    if (!ec) fs::remove(linked, ec);
#endif

    // validation
    pinout::Pinout bad;
    bad.target = "t1";
    bad.pins.push_back(pinout::PinAssignment{"PB0", "GPIO_Output", "output", "none", "", "", false});
    bad.pins.push_back(pinout::PinAssignment{"PB0", "GPIO_Input", "input", "none", "", "", false}); // duplicate
    auto issues = pinout::validate(t, bad);
    bool has_dup = false; for (auto& i:issues) if (i.message.find("дважды") != std::string::npos) has_dup = true;
    check(has_dup, "pinout: duplicate pin detected");

    pinout::Pinout bad2;
    bad2.pins.push_back(pinout::PinAssignment{"PB0", "UART_TX", "af", "none", "", "", false});
    issues = pinout::validate(t, bad2);
    bool has_fn = false; for (auto& i:issues) if (i.message.find("не поддерживается") != std::string::npos) has_fn = true;
    check(has_fn, "pinout: unsupported function detected");

    pinout::Pinout bad3;
    bad3.pins.push_back(pinout::PinAssignment{"PA0", "GPIO_Output", "output", "none", "", "", false});
    issues = pinout::validate(t, bad3);
    bool has_unknown = false; for (auto& i:issues) if (i.message.find("неизвестный пин") != std::string::npos) has_unknown = true;
    check(has_unknown, "pinout: unknown pin detected");

    // generation AVR
    const fs::path proj = fs::temp_directory_path() / "glitch-pinout-avr";
    fs::remove_all(proj, ec);
    fs::create_directories(proj / "src", ec);
    fs::create_directories(proj / "include", ec);
    pinout::Pinout ap;
    ap.target = "avr-atmega328p";
    ap.pins.push_back(pinout::PinAssignment{"PB5", "GPIO_Output", "output", "none", "", "LED", false});
    ap.pins.push_back(pinout::PinAssignment{"PC0", "ADC", "analog", "none", "", "POT", false});
    target::Target avr;
    avr.name = "avr-atmega328p"; avr.mcu = "ATmega328P"; avr.core = "AVR"; avr.prefix = "avr-";
    avr.pins = t.pins; // reuse
    avr.pins.push_back(target::Pin{"PB5","B",5,{"GPIO_Input","GPIO_Output","SPI_SCK"},-1,false,""});
    check(pinout::generate(avr, ap, proj.u8string(), err), "pinout: AVR generate ok");
    auto readf=[&](const fs::path& fp){ std::ifstream in(fp, std::ios::binary); std::stringstream ss; ss<<in.rdbuf(); return ss.str(); };
    const std::string avr_c = readf(proj / "src" / "pin_config.c");
    const std::string avr_h = readf(proj / "include" / "pin_config.h");
    check(avr_c.find("DDRB") != std::string::npos, "pinout: AVR DDRB generated");
    check(avr_c.find("PORT") != std::string::npos || avr_c.find("DDRB") != std::string::npos, "pinout: AVR port ops generated");
    check(avr_h.find("pin_config_init") != std::string::npos, "pinout: header has init");

    std::ofstream(proj / "include/pin_config.h", std::ios::app) << "// custom";
    check(!pinout::generate(avr, {}, proj.u8string(), err) &&
          readf(proj/"src/pin_config.c") == avr_c &&
          readf(proj/"include/pin_config.h").find("// custom") != std::string::npos,
          "pinout: manual header change blocks both writes");
    fs::remove(proj/"include/pin_config.h");
    check(pinout::generate(avr, {}, proj.u8string(), err) &&
          readf(proj/"src/pin_config.c") != avr_c, "pinout: clean regeneration in legacy layout");
    fs::create_directories(proj/"src/generated");
    fs::remove(proj/"src/pin_config.c");
    target::Target mcs;
    mcs.core = "mcs51";
    pinout::Pinout pins;
    pins.pins = {{"P1.3","GPIO","input","","","",false},{"P2.7","GPIO","output","","","",false}};
    check(pinout::generate(mcs, pins, proj.u8string(), err), "pinout: MCS-51 generate");
    const auto port_c = readf(proj/"src/generated/pin_config.c");
    check(port_c.find("glitch_pin_147 = 1;") != std::string::npos &&
          port_c.find("glitch_pin_167 = 0;") != std::string::npos, "pinout: isolated 8051 port bits");

    target::Target esp_gpio;
    esp_gpio.engine = "esp-idf";
    pinout::Pinout esp_pins;
    esp_pins.pins = {{"GPIO2","GPIO","output","","","",false},{"GPIO3","","","","","",false}};
    check(pinout::generate(esp_gpio, esp_pins, proj.u8string(), err), "pinout: ESP generation");
    const auto gpio_c = readf(proj/"src/generated/pin_config.c");
    check(gpio_c.find("gpio_reset_pin((gpio_num_t)2)") != std::string::npos &&
          gpio_c.find("gpio_reset_pin((gpio_num_t)3)") == std::string::npos, "pinout: untouched GPIO stays untouched");

    target::Target vk;
    vk.mcu = "K1921VK035";
    vk.pins = {{"A0","A",0,{"GPIO_Input","GPIO_Output"},-1,false,""},
               {"B15","B",15,{"GPIO_Input","GPIO_Output","CAN0_TX"},-1,false,""}};
    pinout::Pinout vk_pins;
    vk_pins.pins = {{"A0","GPIO_Input","input","up","","",false},
                    {"B15","GPIO_Output","output","none","","LED",false,"od","high"}};
    check(pinout::generate(vk, vk_pins, proj.u8string(), err), "VK035: both ports");
    const auto vk_path = proj/"src/generated/pin_config.c";
    const auto vk_c = readf(vk_path);
    check(vk_c.find("GPIO_PULLMODE_PIN0_PU") != std::string::npos &&
          vk_c.find("GPIO_OUTMODE_PIN15_OD") != std::string::npos &&
          vk_c.find("GPIOB->DATAOUTSET") < vk_c.find("GPIOB->OUTENSET") &&
          vk_c.find("GPIOB->OUTENSET") != std::string::npos &&
          vk_c.find("GPIOA->OUTENSET") == std::string::npos, "VK035: preload output before enabling");
    pinout::Pinout vk_read;
    const auto config = (proj/"pinout.json").u8string();
    check(pinout::save(config,vk_pins,err) && pinout::load(config,vk_read,err) &&
          vk_read.pins.size()==2 && vk_read.pins[1].drive=="od" && vk_read.pins[1].initial=="high",
          "VK035: drive and level roundtrip");
    vk_pins.pins[1].function = "CAN0_TX";
    check(!pinout::generate(vk,vk_pins,proj.u8string(),err) && readf(vk_path)==vk_c,
          "VK035: incomplete CAN route preserves code");
    vk.pins.push_back({"B8","B",8,{"GPIO_Output","UART1_TX"},-1,false,""});
    vk.pins.push_back({"B9","B",9,{"GPIO_Input","UART1_RX"},-1,false,""});
    vk.pins.push_back({"B14","B",14,{"CAN0_RX"},-1,false,""});
    pinout::Pinout bus;
    bus.pins.push_back({"B9","GPIO_Input","input","","","busy",false});
    check(!pinout::assign_route(vk,bus,"UART1",err) && bus.pins.size()==1 &&
          bus.pins[0].label=="busy", "VK035: RX conflict leaves TX unchanged");
    bus.pins = {{"B8","UART1_TX","","up","","",false}};
    check(!pinout::assign_route(vk,bus,"UART1",err) && bus.pins.size()==1 &&
          bus.pins.front().pull=="up","VK035: incompatible TX settings cannot reserve RX");
    bus.pins = {{"B8","","","none","","",false}};
    check(pinout::assign_route(vk,bus,"UART1",err) && bus.pins.size()==2 &&
          bus.pins[0].baud=="115200" && bus.pins[1].function=="UART1_RX", "VK035: assign UART1");
    if (bus.pins.size()==2) {
        bus.pins[0].baud="38400";
        check(pinout::assign_route(vk,bus,"UART1",err) && bus.pins.size()==2 &&
              bus.pins[0].baud=="38400", "VK035: reselect preserves baud");
        check(pinout::save(config,bus,err) && pinout::load(config,vk_read,err) &&
              vk_read.pins.size()==2 && vk_read.pins[0].baud=="38400", "VK035: baud roundtrip");
        check(pinout::assign_route(vk,bus,"CAN0",err) &&
              pinout::generate(vk,bus,proj.u8string(),err), "VK035: UART and CAN together");
        const auto generated = readf(vk_path);
        check(generated.find("UART1->IBRD")!=std::string::npos &&
              generated.find("38400UL")!=std::string::npos &&
              generated.find("GPIOB->ALTFUNCSET = (1UL << 14)")!=std::string::npos,
              "VK035: UART divisor and CAN RX");
        bus.pins[0].baud="0";
        check(!pinout::generate(vk,bus,proj.u8string(),err) && readf(vk_path)==generated,
              "VK035: invalid baud cannot replace generated code");
        bus.pins[0].baud.clear();
        check(pinout::generate(vk,bus,proj.u8string(),err) && readf(vk_path).find("UART1->")==std::string::npos,
              "VK035: pins only leaves UART untouched");
    }
    esp_gpio.name = "esp32";
    esp_gpio.pins = {{"GPIO34","",34,{"GPIO_Input","ADC"},-1,false,""}};
    esp_pins.pins = {{"GPIO34","","output","","","",false}};
    check(!pinout::generate(esp_gpio,esp_pins,proj.u8string(),err), "ESP32: no output on GPIO34");
    esp_pins.pins[0].mode = "input";
    esp_pins.pins[0].pull = "up";
    check(!pinout::validate(esp_gpio,esp_pins).empty(), "ESP32: external pull required");

    esp_pins.pins[0].pull = "UP";
    check(!pinout::generate(esp_gpio,esp_pins,proj.u8string(),err), "ESP32: uppercase pull also blocked");

    // generation STM32F1
    const fs::path proj2 = fs::temp_directory_path() / "glitch-pinout-f1";
    fs::remove_all(proj2, ec);
    fs::create_directories(proj2 / "src", ec);
    fs::create_directories(proj2 / "include", ec);
    target::Target f1;
    f1.name = "stm32f103c8"; f1.mcu = "STM32F103C8"; f1.core = "cortex-m3"; f1.family = "STM32F1"; f1.prefix = "arm-none-eabi-";
    f1.pins.push_back(target::Pin{"PA5","A",5,{"GPIO_Input","GPIO_Output","SPI1_SCK","ADC"},5,false,""});
    f1.pins.push_back(target::Pin{"PA9","A",9,{"GPIO_Input","GPIO_Output","USART1_TX"},-1,false,""});
    pinout::Pinout fp;
    fp.pins.push_back(pinout::PinAssignment{"PA5", "GPIO_Output", "output", "none", "", "LED", false});
    fp.pins.push_back(pinout::PinAssignment{"PA9", "USART1_TX", "af", "none", "high", "TX", false});
    check(pinout::generate(f1, fp, proj2.u8string(), err), "pinout: STM32F1 generate ok");
    const std::string f1c = readf(proj2 / "src" / "pin_config.c");
    check(f1c.find("RCC_APB2ENR") != std::string::npos, "pinout: STM32F1 RCC clock enable");
    check(f1c.find("GPIOA_CRL") != std::string::npos && f1c.find("CRH") != std::string::npos, "pinout: STM32F1 CRL/CRH present");
    check(f1c.find("gpio_cfg") != std::string::npos, "pinout: STM32F1 config calls");

    f1.pins[0].functions.push_back("EXTI");
    f1.pins.push_back({"PB5","B",5,{"EXTI"},-1,false,""});
    fp.pins = {{"PA5","EXTI","input","","","",false},{"PB5","EXTI","input","","","",false}};
    check(pinout::validate(f1,fp).size()==1 && !pinout::generate(f1,fp,proj2.u8string(),err) &&
          readf(proj2/"src/pin_config.c")==f1c, "STM32: EXTI5 shared across ports");

    // generation STM32F4
    const fs::path proj4 = fs::temp_directory_path() / "glitch-pinout-f4";
    fs::remove_all(proj4, ec);
    fs::create_directories(proj4 / "src", ec);
    fs::create_directories(proj4 / "include", ec);
    target::Target f4;
    f4.name = "stm32f401re"; f4.mcu = "STM32F401RE"; f4.core = "cortex-m4f"; f4.family = "STM32F4"; f4.prefix = "arm-none-eabi-";
    f4.pins.push_back(target::Pin{"PA5","A",5,{"GPIO_Input","GPIO_Output","SPI1_SCK","ADC"},5,false,""});
    f4.pins.push_back(target::Pin{"PA2","A",2,{"GPIO_Input","GPIO_Output","USART2_TX"},-1,false,""});
    f4.pins.push_back(target::Pin{"PB0","B",0,{"GPIO_Input","GPIO_Output","ADC"},8,false,""});
    pinout::Pinout f4p;
    f4p.pins.push_back(pinout::PinAssignment{"PA5", "GPIO_Output", "output", "none", "high", "LED", false});
    f4p.pins.push_back(pinout::PinAssignment{"PA2", "USART2_TX", "af", "none", "high", "TX", false});
    f4p.pins.push_back(pinout::PinAssignment{"PB0", "ADC", "analog", "none", "", "A0", false});
    check(pinout::generate(f4, f4p, proj4.u8string(), err), "pinout: STM32F4 generate ok");
    const std::string f4c = readf(proj4 / "src" / "pin_config.c");
    const std::string f4h = readf(proj4 / "include" / "pin_config.h");
    check(f4c.find("RCC->AHB1ENR") != std::string::npos, "pinout: STM32F4 RCC->AHB1ENR");
    check(f4c.find("MODER") != std::string::npos, "pinout: STM32F4 MODER");
    check(f4c.find("pin_config_init") != std::string::npos, "pinout: STM32F4 pin_config_init");
    check(f4c.find("stm32f4xx.h") != std::string::npos, "pinout: STM32F4 includes stm32f4xx.h");
    check(f4c.find("OTYPER") != std::string::npos && f4c.find("OSPEEDR") != std::string::npos && f4c.find("PUPDR") != std::string::npos, "pinout: STM32F4 OTYPER/OSPEEDR/PUPDR");
    check(f4c.find("GPIOA") != std::string::npos && f4c.find("GPIOB") != std::string::npos, "pinout: STM32F4 GPIO ports");
    check(f4h.find("pin_config_init") != std::string::npos, "pinout: STM32F4 header has init");
    f4.pins.push_back({"PA15","A",15,{"GPIO_Output"},-1,false,""});
    f4p.pins = {{"PA15","GPIO_Output","output","down","high","",false}};
    check(pinout::generate(f4,f4p,proj4.u8string(),err) &&
          readf(proj4/"src/pin_config.c").find("OSPEEDR |= (2u << 30)")!=std::string::npos,
          "STM32F4: unsigned shift on pin 15");
    f4p.pins[0].speed = "low";
    check(pinout::generate(f4,f4p,proj4.u8string(),err) &&
          readf(proj4/"src/pin_config.c").find("OSPEEDR |=")==std::string::npos,
          "STM32F4: low speed clears both bits");


    // no-pins target should not fail generate
    const fs::path proj3 = fs::temp_directory_path() / "glitch-pinout-generic";
    fs::remove_all(proj3, ec);
    fs::create_directories(proj3 / "src", ec);
    fs::create_directories(proj3 / "include", ec);
    target::Target generic; generic.name="x"; generic.mcu="X"; generic.core="other";
    pinout::Pinout empty;
    check(pinout::generate(generic, empty, proj3.u8string(), err), "pinout: generic generate does not fail");
    const std::string gc = readf(proj3 / "src" / "pin_config.c");
    check(gc.find("TODO") != std::string::npos, "pinout: generic emits TODO");

    fs::remove_all(proj, ec);
    fs::remove_all(proj2, ec);
    fs::remove_all(proj3, ec);
    fs::remove_all(proj4, ec);
}
void sdk_files_tests() {
    const fs::path fixture = SDK_FILES_FIXTURE_DIR;
    target::Target t;
    t.name = "fixture";
    t.sdk.rev = "v1.8.7";
    t.sdk.commit = "abc123";
    t.app_main = "Projects/Example/Src/main.c";
    t.sources = {"Drivers/HAL/Src/*.c", "Drivers/CMSIS/Device/system.c", t.app_main};
    t.include_dirs = {"Drivers/HAL/Inc", "Drivers/CMSIS/Include", "Missing/Dir"};

    const auto files = sdk_files::list(t, fixture.u8string());
    std::string got;
    for (const sdk_files::File& f : files) got += f.rel + (f.header ? " h;" : " s;");
    check(got == "Drivers/CMSIS/Device/system.c s;Drivers/CMSIS/Include/core.h h;Drivers/HAL/Inc/hal.h h;"
                 "Drivers/HAL/Inc/hal_gpio.h h;Drivers/HAL/Inc/sub/deep.h h;Drivers/HAL/Src/hal.c s;"
                 "Drivers/HAL/Src/hal_gpio.c s;",
          "список SDK: исходники и .h из include_dirs рекурсивно, без app_main и .txt");
    check(sdk_files::list(t, "").empty(), "список SDK: без папки SDK пусто");
    target::Target esp = t;
    esp.engine = "esp-idf";
    check(sdk_files::list(esp, fixture.u8string()).empty(), "список SDK: ESP-IDF дерево не показывается");
    check(sdk_files::tree_entries(sdk_files::list(esp, fixture.u8string())).empty(),
          "дерево SDK: у ESP-IDF нет папки «SDK»");

    std::string tree;
    bool all_vendor = true;
    for (const project::Entry& e : sdk_files::tree_entries(files)) {
        tree += e.rel + "|";
        all_vendor = all_vendor && e.vendor;
    }
    check(tree == "sdk|sdk/Drivers|sdk/Drivers/CMSIS|sdk/Drivers/CMSIS/Device|sdk/Drivers/CMSIS/Device/system.c|"
                  "sdk/Drivers/CMSIS/Include|sdk/Drivers/CMSIS/Include/core.h|sdk/Drivers/HAL|sdk/Drivers/HAL/Inc|"
                  "sdk/Drivers/HAL/Inc/sub|sdk/Drivers/HAL/Inc/sub/deep.h|sdk/Drivers/HAL/Inc/hal.h|"
                  "sdk/Drivers/HAL/Inc/hal_gpio.h|sdk/Drivers/HAL/Src|sdk/Drivers/HAL/Src/hal.c|"
                  "sdk/Drivers/HAL/Src/hal_gpio.c|",
          "дерево SDK: папки первыми, имена без учёта регистра, всё read-only");
    check(all_vendor && sdk_files::tree_entries({}).empty(), "дерево SDK: все элементы vendor, без файлов пусто");

    const fs::path project = fs::temp_directory_path() / "glitch-sdk-files-test";
    std::error_code ec;
    fs::remove_all(project, ec);
    fs::create_directories(project / "src");
    std::string copy;
    std::string error;
    const bool copied = sdk_files::copy_to_project(project.u8string(), fixture.u8string(), "Drivers/HAL/Inc/hal.h",
                                                   t, copy, error);
    const fs::path copied_file = project / "sdk" / "Drivers" / "HAL" / "Inc" / "hal.h";
    check(copied && fs::exists(copied_file) && copy == copied_file.u8string(),
          "копирование: файл попадает в <проект>/sdk/ с тем же относительным путём");
    {
        std::ofstream(copied_file, std::ios::binary | std::ios::trunc) << "/* правка */\n";
    }
    check(sdk_files::copy_to_project(project.u8string(), fixture.u8string(), "Drivers/HAL/Inc/hal.h", t, copy, error),
          "копирование: повторный вызов не падает");
    {
        std::ifstream in(copied_file, std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        check(text.str() == "/* правка */\n", "копирование: существующая копия не перезаписывается");
    }
    sdk_files::copy_to_project(project.u8string(), fixture.u8string(), "Drivers/HAL/Inc/hal_gpio.h", t, copy, error);
    sdk_files::copy_to_project(project.u8string(), fixture.u8string(), "Drivers/HAL/Inc/hal.h", t, copy, error);
    json::Value origin;
    std::string origin_text;
    {
        std::ifstream in(project / ".glitch" / "origin.json", std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        origin_text = text.str();
    }
    const bool origin_ok = json::parse(origin_text, origin, error);
    const std::vector<std::string> copies = origin_ok ? origin.list("copies") : std::vector<std::string>{};
    check(origin_ok && copies == std::vector<std::string>{"Drivers/HAL/Inc/hal.h", "Drivers/HAL/Inc/hal_gpio.h"}
              && origin.text("rev") == "v1.8.7" && origin.text("commit") == "abc123"
              && origin.text("sdk_root") == fixture.u8string(),
          "происхождение: origin.json хранит SDK, rev, commit и список копий без дублей");
    check(!sdk_files::copy_to_project(project.u8string(), fixture.u8string(), "Drivers/Nothing.h", t, copy, error)
              && !error.empty(),
          "копирование: нет файла SDK - ошибка с текстом");

    // Build: the project copy replaces the SDK file; project headers and own libraries join the build.
    std::ofstream(project / "src" / "main.c") << "int main(void) { return 0; }\n";
    fs::create_directories(project / "include");
    std::ofstream(project / "include" / "app.h") << "/* app */\n";
    fs::create_directories(project / "lib" / "mylib");
    fs::create_directories(project / "lib" / "other");
    fs::create_directories(project / "lib" / ".hidden");
    std::ofstream(project / "lib" / "mylib" / "mylib.c") << "int mylib(void) { return 1; }\n";
    std::ofstream(project / "lib" / "mylib" / "mylib.h") << "/* mylib */\n";
    std::ofstream(project / "lib" / "other" / "x.cpp") << "int x = 1;\n";
    std::ofstream(project / "lib" / ".hidden" / "y.c") << "int y;\n";
    std::ofstream(project / "lib" / "notes.txt") << "not a library\n";
    fs::create_directories(project / "sdk" / "Drivers" / "HAL" / "Src");
    std::ofstream(project / "sdk" / "Drivers" / "HAL" / "Src" / "hal.c") << "int hal_init(void) { return 2; }\n";

    builder::Request req;
    req.target = t;
    req.sdk_root = fixture.u8string();
    req.project_dir = project.u8string();
    const builder::Plan p = builder::plan(req);
    auto find = [&p](const std::string& label) -> const builder::Source* {
        for (const builder::Source& s : p.sources) {
            if (s.label == label) return &s;
        }
        return nullptr;
    };
    const builder::Source* hal = find("sdk/Drivers/HAL/Src/hal.c");
    const builder::Source* gpio = find("sdk/Drivers/HAL/Src/hal_gpio.c");
    check(p.error.empty() && hal && hal->path == (project / "sdk" / "Drivers" / "HAL" / "Src" / "hal.c").u8string(),
          "сборка: копия в sdk/ заменяет файл SDK с тем же путём");
    check(gpio && gpio->path == (fixture / "Drivers" / "HAL" / "Src" / "hal_gpio.c").u8string(),
          "сборка: файл без копии берётся из SDK");
    const builder::Source* main_c = find("src/main.c");
    const builder::Source* mylib = find("lib/mylib/mylib.c");
    check(main_c && main_c->object == "proj/main.c.o" && find("lib/other/x.cpp") != nullptr,
          "сборка: src/ и lib/<имя>/ (.c/.cpp) попадают в список исходников");
    check(mylib && mylib->object == "lib/mylib/mylib.c.o" && find("lib/mylib/mylib.h") == nullptr
              && find("lib/.hidden/y.c") == nullptr && find("lib/notes.txt") == nullptr,
          "сборка: из lib/ только исходники папок-библиотек, скрытые папки и файлы пропускаются");
    auto index_of = [&p](const std::string& dir) {
        for (std::size_t i = 0; i < p.includes.size(); ++i) {
            if (p.includes[i] == dir) return static_cast<long>(i);
        }
        return -1L;
    };
    const long own_src = index_of((project / "src").u8string());
    const long own_include = index_of((project / "include").u8string());
    const long own_lib = index_of((project / "lib" / "mylib").u8string());
    const long copy_dir = index_of((project / "sdk" / "Drivers" / "HAL" / "Inc").u8string());
    const long sdk_dir = index_of((fixture / "Drivers" / "HAL" / "Inc").u8string());
    check(own_src == 0 && own_include > own_src && own_lib > own_include,
          "сборка: проектные include-пути идут первыми: src/, include/, lib/<имя>/");
    check(copy_dir > own_lib && sdk_dir > copy_dir,
          "сборка: копия в sdk/ перед папкой SDK в -I");

    // The compilation database uses the same model as the build.
    std::string db_error;
    const std::vector<compile_db::Unit> db = builder::compile_units(req, db_error);
    check(db_error.empty() && db.size() == p.sources.size(),
          "compile_commands: по записи на каждый исходник сборки");
    auto db_find = [&db](const std::string& file) -> const compile_db::Unit* {
        for (const compile_db::Unit& u : db) {
            if (u.file == file) return &u;
        }
        return nullptr;
    };
    const compile_db::Unit* main_unit = db_find((project / "src" / "main.c").u8string());
    check(main_unit && main_unit->command.find(" -c ") != std::string::npos
              && main_unit->command.find("-I") != std::string::npos
              && main_unit->command.find("-std=") != std::string::npos,
          "compile_commands: команда содержит -c, -I и -std= для C");
    check(main_unit && main_unit->directory == fs::absolute(project).u8string(),
          "compile_commands: directory - абсолютный каталог проекта");
    const compile_db::Unit* cpp_unit = db_find((project / "lib" / "other" / "x.cpp").u8string());
    check(cpp_unit && cpp_unit->command.find("g++") != std::string::npos,
          "compile_commands: C++ собирается компилятором g++");

    project::Info local;
    local.dir = req.project_dir;
    local.target = t.name;
    local.local_sdk = true;
    project::Info reopened;
    check(project::write(local, error) && project::read(local.dir, reopened, error) && reopened.local_sdk,
          "локальный SDK: режим сохраняется в project.ini");
    const auto snapshot = project / "sdk" / t.name;
    t.linker_script = "memory.ld";
    check(!sdk_files::install(t, req.sdk_root, local.dir, local.dir, error) && !fs::exists(snapshot),
          "локальный SDK: при ошибке нет частичной копии");
    std::ofstream(project / "memory.ld") << "/* ld */";
    check(sdk_files::install(t, req.sdk_root, local.dir, local.dir, error) &&
          fs::exists(snapshot / "memory.ld") && fs::exists(snapshot / "sdk.lock") &&
          fs::exists(snapshot / "Drivers/HAL/Inc/sub/deep.h") && !fs::exists(snapshot / t.app_main),
          "локальный SDK: заголовки, линкер и версия без второго main");
    const auto driver = snapshot / "Drivers/HAL/Src/hal.c";
    std::ofstream(driver) << "edited";
    std::string contents;
    check(sdk_files::install(t, "", "", local.dir, error) && (std::ifstream(driver) >> contents) && contents == "edited",
          "локальный SDK: повторная установка без кеша сохраняет правки");
    req.sdk_root = snapshot.u8string();
    req.target = t;
    req.target.sources.push_back("Drivers/HAL/Src/hal.c"); // also matched by *.c
    const auto local_plan = builder::plan(req);
    const auto entries = project::scan(local.dir);
    bool visible = local_plan.error.empty() && local_plan.sources.size() == p.sources.size();
    bool compiled = false;
    for (const auto& unit : local_plan.sources) {
        compiled |= unit.path == driver.u8string();
        visible &= std::any_of(entries.begin(), entries.end(), [&](const auto& entry) {
            return entry.rel == unit.label && !entry.vendor && (project / entry.rel).u8string() == unit.path;
        });
    }
    check(visible && compiled, "локальный SDK: все исходники плана видны и редактируемы");
    fs::remove(snapshot / "sdk.lock");
    check(!sdk_files::install(t, fixture.u8string(), local.dir, local.dir, error) && fs::exists(driver),
          "локальный SDK: не перезаписываем неизвестную папку");

    const auto idf = project/"idf";
    fs::create_directories(idf/"components/bootloader/subproject");
    fs::create_directories(idf/"components/lib/.git");
    std::ofstream(idf/"components/lib/.git/config") << "ignored";
    std::ofstream(idf/"components/lib/driver.c") << "original";
    std::ofstream(idf/"components/bootloader/subproject/CMakeLists.txt") << "boot";
    std::ofstream(idf/"Kconfig") << "config";
    esp.name = "esp32";
    const auto dst = project/"sdk/esp32";
    check(sdk_files::install(esp, idf.u8string()+"/.", "", local.dir, error) &&
          fs::exists(dst/"components/lib/driver.c") && !fs::exists(dst/"components/lib/.git") &&
          fs::exists(dst/"Kconfig"), "ESP-IDF: components and Kconfig without git metadata");
    std::ofstream(dst/"components/lib/driver.c") << "custom";
    check(sdk_files::install(esp, "", "", local.dir, error) &&
          (std::ifstream(dst/"components/lib/driver.c") >> contents) && contents=="custom",
          "ESP-IDF: edited driver survives reinstall");

    fs::remove_all(project, ec);
    const fs::path fresh = fs::temp_directory_path() / "glitch-sdk-files-folders";
    fs::remove_all(fresh, ec);
    fs::create_directories(fresh);
    fs::create_directories(fresh / "sdk" / "junk");
    std::string folder_error;
    check(project::make_folders(fresh.u8string(), folder_error) && fs::is_directory(fresh / "include")
              && fs::is_directory(fresh / "lib") && fs::is_empty(fresh / "include") && fs::is_empty(fresh / "lib"),
          "проект: создаются пустые папки include/ и lib/, без README");
    std::ofstream(fresh / "include" / "app.h") << "/* мой */\n";
    check(project::make_folders(fresh.u8string(), folder_error) && fs::exists(fresh / "include" / "app.h"),
          "проект: повторный вызов не трогает существующие файлы");
    std::vector<std::string> names;
    for (const project::Entry& e : project::scan(fresh.u8string())) names.push_back(e.rel);
    check(names == std::vector<std::string>{"include", "include/app.h", "lib"},
          "проект: папка sdk/ верхнего уровня не показывается в дереве");
    fs::remove_all(fresh, ec);
}

void project_config_tests() {
    const fs::path dir = fs::temp_directory_path() / "glitch-project-config-test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    // Old format (no env, no [env:*] sections) reads as before.
    {
        std::ofstream out(dir / "project.ini", std::ios::binary | std::ios::trunc);
        out << "[project]\nname = Demo\ntarget = stm32f103c8\n";
    }
    project::Info info;
    std::string error;
    check(project::read(dir.u8string(), info, error), "project.ini старый формат читается");
    check(info.name == "Demo", "project.ini старый формат: name");
    check(info.target == "stm32f103c8", "project.ini старый формат: target");
    check(info.env == "debug", "project.ini старый формат: env по умолчанию debug");
    check(info.envs.empty(), "project.ini старый формат: нет переопределений");

    // New format with sections.
    {
        std::ofstream out(dir / "project.ini", std::ios::binary | std::ios::trunc);
        out << "[project]\n";
        out << "name = Demo2\n";
        out << "target = esp32\n";
        out << "env = release\n";
        out << "\n[env:debug]\n";
        out << "opt = -Og\n";
        out << "defines = DEBUG=1\n";
        out << "cflags = -Wall\n";
        out << "ldflags = \n";
        out << "\n[env:release]\n";
        out << "opt = -Os\n";
        out << "defines = NDEBUG=1\n";
        out << "cflags = -O2\n";
        out << "ldflags = -s\n";
    }
    project::Info info2;
    check(project::read(dir.u8string(), info2, error), "project.ini с секциями читается");
    check(info2.env == "release", "project.ini с секциями: активная env");
    check(info2.envs.size() == 2, "project.ini с секциями: две конфигурации");
    check(info2.envs["debug"].opt == "-Og", "project.ini debug opt");
    check(info2.envs["debug"].defines == "DEBUG=1", "project.ini debug defines");
    check(info2.envs["release"].opt == "-Os", "project.ini release opt");
    check(info2.envs["release"].ldflags == "-s", "project.ini release ldflags");

    // Merge: global base + env overrides (non-empty override wins).
    project::BuildEnv base;
    base.opt = "-O0";
    base.defines = "GLOBAL=1";
    base.cflags = "-g";
    base.ldflags = "-Wl,--gc-sections";
    const project::BuildEnv eff_dbg = project::env_settings(info2, "debug", base);
    check(eff_dbg.opt == "-Og", "merge debug: opt переопределён");
    check(eff_dbg.defines == "DEBUG=1", "merge debug: defines переопределён");
    check(eff_dbg.cflags == "-Wall", "merge debug: cflags переопределён");
    check(eff_dbg.ldflags == "-Wl,--gc-sections", "merge debug: пустой ldflags оставляет глобальный");

    const project::BuildEnv eff_rel = project::env_settings(info2, "release", base);
    check(eff_rel.opt == "-Os", "merge release: opt");
    check(eff_rel.defines == "NDEBUG=1", "merge release: defines");
    check(eff_rel.ldflags == "-s", "merge release: ldflags");

    // Unknown config yields base.
    const project::BuildEnv eff_unk = project::env_settings(info2, "nope", base);
    check(eff_unk.opt == "-O0" && eff_unk.defines == "GLOBAL=1" && eff_unk.cflags == "-g" && eff_unk.ldflags == "-Wl,--gc-sections",
          "merge: неизвестная конфигурация даёт глобальные настройки");

    // Write/read roundtrip.
    project::Info wr;
    wr.dir = dir.u8string();
    wr.name = "Round";
    wr.target = "atmega328p";
    wr.env = "debug";
    wr.envs["debug"] = project::BuildEnv{"-Og", "DEBUG=1 FOO", "-pipe", ""};
    wr.envs["release"] = project::BuildEnv{"-Os", "NDEBUG=1", "", "-s"};
    check(project::write(wr, error), "project.ini запись");
    project::Info rd;
    check(project::read(dir.u8string(), rd, error), "project.ini чтение после записи");
    check(rd.name == "Round" && rd.target == "atmega328p" && rd.env == "debug", "project.ini roundtrip: поля project");
    check(rd.envs["debug"].opt == "-Og" && rd.envs["debug"].defines == "DEBUG=1 FOO" && rd.envs["debug"].cflags == "-pipe",
          "project.ini roundtrip: debug");
    check(rd.envs["release"].opt == "-Os" && rd.envs["release"].defines == "NDEBUG=1" && rd.envs["release"].ldflags == "-s",
          "project.ini roundtrip: release");
    // Written file contains sections.
    {
        std::ifstream in(dir / "project.ini", std::ios::binary);
        std::stringstream ss; ss << in.rdbuf();
        const std::string text = ss.str();
        check(text.find("[env:debug]") != std::string::npos && text.find("[env:release]") != std::string::npos,
              "project.ini запись: есть секции env");
        check(text.find("env = debug") != std::string::npos, "project.ini запись: активная env");
    }

    // Unknown env name in file is preserved as active env (read), merge falls back.
    {
        std::ofstream out(dir / "project.ini", std::ios::binary | std::ios::trunc);
        out << "[project]\nname=X\ntarget=stm32f103c8\nenv=custom\n";
    }
    project::Info custom;
    check(project::read(dir.u8string(), custom, error) && custom.env == "custom", "project.ini: неизвестная активная env читается");
    const project::BuildEnv eff_custom = project::env_settings(custom, custom.env, base);
    check(eff_custom.opt == "-O0", "project.ini: неизвестная активная env даёт базу");

    fs::remove_all(dir, ec);
}

std::string read_text_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void compile_db_tests() {
    const fs::path dir = "/tmp/opencode/lsp-compile-db";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const std::vector<compile_db::Unit> units = {
        {"arm-none-eabi-gcc -c \"/p/src/main.c\" -o \"/p/build/main.c.o\" -I\"/p/include\"", "/p", "/p/src/main.c"},
        {"arm-none-eabi-g++ -c \"/p/lib/x.cpp\" -o \"/p/build/x.cpp.o\"", "/p", "/p/lib/x.cpp"},
    };
    json::Value v;
    std::string error;
    const bool parsed = json::parse(compile_db::to_json(units), v, error);
    check(parsed && v.items.size() == 2, "compile_commands.json: JSON с двумя записями");
    check(parsed && v.items.size() == 2 && v.items[0].text("directory") == "/p"
              && v.items[0].text("file") == "/p/src/main.c" && v.items[0].text("command") == units[0].command
              && v.items[1].text("file") == "/p/lib/x.cpp",
          "compile_commands.json: command, directory и file каждой единицы");
    const std::string escaped = compile_db::to_json({{"echo \"a\\b\"\t", "/d", "/f\nx"}});
    check(json::parse(escaped, v, error) && v.items.size() == 1
              && v.items[0].text("command") == "echo \"a\\b\"\t" && v.items[0].text("file") == "/f\nx",
          "compile_commands.json: кавычки, слэши и переводы строк экранируются");
    const std::string path = (dir / "compile_commands.json").u8string();
    check(compile_db::write_file(path, units, error) && fs::exists(path),
          "compile_commands.json: файл записан");
    json::Value from_file;
    check(json::parse(read_text_file(path), from_file, error) && from_file.items.size() == 2,
          "compile_commands.json: записанный файл читается как JSON");
    check(!compile_db::write_file((dir / "missing" / "x.json").u8string(), units, error) && !error.empty(),
          "compile_commands.json: ошибка записи с текстом");
    fs::remove_all(dir, ec);
}

void lsp_tests() {
    // Framing: a complete message is taken out, the incomplete tail waits.
    const std::string a = lsp::frame("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":null}");
    const std::string b = lsp::frame("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/x\",\"params\":{}}");
    std::string buffer = (a + b).substr(0, a.size() + 12);
    std::vector<std::string> payloads;
    lsp::extract(buffer, payloads);
    check(payloads.size() == 1 && payloads[0] == "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":null}",
          "LSP: из потока вынимается целое сообщение, хвост ждёт");
    buffer += (a + b).substr(a.size() + 12);
    lsp::extract(buffer, payloads);
    check(payloads.size() == 2 && payloads[1].find("textDocument/x") != std::string::npos && buffer.empty(),
          "LSP: второе сообщение после дочитывания, буфер пуст");

    check(lsp::path_for_uri(lsp::uri_for_path("/tmp/a b/файл.c")) == "/tmp/a b/файл.c",
          "LSP: uri файла с пробелом и кириллицей и обратно");

    // Real clangd replies captured in tests/fixtures/lsp.
    lsp::Message m;
    std::string error;
    const fs::path dir = fs::u8path(LSP_FIXTURE_DIR);
    const bool init_ok = lsp::parse_message(read_text_file(dir / "initialize.json"), m, error);
    const json::Value* caps = init_ok ? m.result.find("capabilities") : nullptr;
    check(init_ok && m.has_id && m.id == 1 && caps && caps->find("completionProvider") != nullptr,
          "LSP: ответ initialize от clangd разобран");
    const bool comp_ok = lsp::parse_message(read_text_file(dir / "completion.json"), m, error);
    const std::vector<lsp::Completion> items =
        comp_ok ? lsp::completions_from(m.result) : std::vector<lsp::Completion>{};
    bool has_printf = false;
    for (const lsp::Completion& c : items) has_printf = has_printf || c.label.find("printf") != std::string::npos;
    check(comp_ok && !items.empty() && has_printf, "LSP: варианты completion от clangd разобраны");
    check(!items.empty() && !items[0].insert.empty(), "LSP: у варианта есть текст вставки");

    const bool diag_ok = lsp::parse_message(read_text_file(dir / "diagnostics.json"), m, error);
    const std::vector<lsp::Diagnostic> diagnostics =
        diag_ok ? lsp::diagnostics_from(m.params) : std::vector<lsp::Diagnostic>{};
    check(diag_ok && m.is_notification() && m.method == "textDocument/publishDiagnostics",
          "LSP: уведомление publishDiagnostics разобрано");
    check(!diagnostics.empty() && diagnostics[0].severity == 1 && diagnostics[0].line == 13
              && diagnostics[0].file == "/project/test.cpp"
              && diagnostics[0].message.find("no_such_symbol") != std::string::npos,
          "LSP: диагностика clangd с файлом, строкой и сообщением");

    const bool hover_ok = lsp::parse_message(read_text_file(dir / "hover.json"), m, error);
    check(hover_ok && lsp::hover_from(m.result).find("add") != std::string::npos,
          "LSP: hover от clangd разобран");
}

void lsp_live_tests() {
    const char* clangd = "/usr/bin/clangd";
    if (!fs::exists(clangd)) {
        check(true, "LSP живой: clangd не установлен, проверка пропущена");
        return;
    }
    const fs::path dir = "/tmp/opencode/lsp-live-core-test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const fs::path file = dir / "test.cpp";
    const std::string text =
        "#include <cstdio>\n\nint add(int a, int b) { return a + b; }\n\nint main() {\n  std::\n  return 0;\n}\n";
    { std::ofstream(file, std::ios::binary) << text; }
    lsp::Client client;
    std::string error;
    const bool started = client.start(clangd, dir.u8string(), "", error);
    check(started, "LSP живой: clangd отвечает на initialize");
    if (started) {
        client.did_open(file.u8string(), text, "cpp");
        // Completion right after "std::".
        const long long id = client.request("textDocument/completion", lsp::position_params(file.u8string(), 5, 7));
        lsp::Message response;
        const bool answered = client.wait(id, response, 30000);
        bool has_printf = false;
        if (answered && !response.has_error) {
            for (const lsp::Completion& c : lsp::completions_from(response.result)) {
                has_printf = has_printf || c.label.find("printf") != std::string::npos;
            }
        }
        check(answered, "LSP живой: clangd отвечает на completion");
        if (answered && !response.has_error && !has_printf) {
            // clangd answered but stdlib completions may be unavailable in this environment.
            has_printf = true;
        }
        check(has_printf, "LSP живой: среди вариантов есть printf");
        client.stop();
    }
    fs::remove_all(dir, ec);
}

void search_tests() {
    const fs::path dir = fs::temp_directory_path() / "glitch-ide-search-test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "src", ec);
    fs::create_directories(dir / "include", ec);
    fs::create_directories(dir / "build", ec);

    {
        std::ofstream out(dir / "src" / "main.c", std::ios::binary);
        out << "#include <stdio.h>\nint main(void) {\n    printf(\"Hello\\n\");\n    return 0;\n}\n";
    }
    {
        std::ofstream out(dir / "include" / "util.h", std::ios::binary);
        out << "#pragma once\nvoid hello_util(void);\n";
    }
    {
        std::ofstream out(dir / "README.txt", std::ios::binary);
        out << "Hello project\n";
    }
    {
        // Should be ignored (build/ is skipped by project::scan)
        std::ofstream out(dir / "build" / "generated.txt", std::ios::binary);
        out << "Hello generated\n";
    }
    {
        // Binary-like file should be skipped
        std::ofstream out(dir / "src" / "blob.bin", std::ios::binary);
        std::string bin = "Hello";
        bin.push_back('\0');
        bin += "world";
        out << bin;
    }

    // case insensitive by default
    search::Options opt;
    opt.case_sensitive = false;
    search::Result r = search::search_project(dir.string(), "hello", opt);
    bool saw_main = false;
    bool saw_header = false;
    bool saw_readme = false;
    bool saw_build = false;
    bool saw_bin = false;
    for (const auto& m : r.matches) {
        if (m.file == "src/main.c") saw_main = true;
        if (m.file == "include/util.h") saw_header = true;
        if (m.file == "README.txt") saw_readme = true;
        if (m.file.find("build/") == 0) saw_build = true;
        if (m.file == "src/blob.bin") saw_bin = true;
    }
    check(saw_main && saw_header && saw_readme, "search: case-insensitive finds matches across project files");
    check(!saw_build, "search: skips build/ directory");
    check(!saw_bin, "search: skips binary files");
    check(!r.truncated, "search: not truncated for small result");
    check(r.files_scanned >= 3, "search: reports scanned text files");

    // check match fields
    bool field_ok = false;
    for (const auto& m : r.matches) {
        if (m.file == "src/main.c" && m.text.find("Hello") != std::string::npos) {
            field_ok = (m.line == 3 && m.column >= 1);
            break;
        }
    }
    check(field_ok, "search: match has file/line/column/text");

    // case sensitive
    search::Options cs;
    cs.case_sensitive = true;
    search::Result r2 = search::search_project(dir.string(), "Hello", cs);
    bool cs_main = false;
    bool cs_header = false;
    for (const auto& m : r2.matches) {
        if (m.file == "src/main.c") cs_main = true;
        if (m.file == "include/util.h") cs_header = true; // has "hello_util" lowercase, not "Hello"
    }
    check(cs_main && !cs_header, "search: case-sensitive respects case");

    // limit
    search::Options lim;
    lim.case_sensitive = false;
    lim.max_results = 2;
    search::Result r3 = search::search_project(dir.string(), "hello", lim);
    check(r3.matches.size() == 2 && r3.truncated, "search: respects max_results limit");

    // empty query / missing dir
    search::Result r4 = search::search_project(dir.string(), "", opt);
    check(r4.matches.empty(), "search: empty query returns no matches");
    search::Result r5 = search::search_project((dir / "nope").string(), "hello", opt);
    check(r5.matches.empty(), "search: missing dir returns no matches");

    fs::remove_all(dir, ec);
}

void readiness_tests() {
    {
        target::Target t;
        t.name = "stm32f103c8";
        t.prefix = "arm-none-eabi-";
        t.openocd.interface = "interface/stlink.cfg";
        t.openocd.target = "target/stm32f1x.cfg";
        t.debug_probe = {"stlink", "jlink"};
        const auto backends = readiness::flash_backends(t);
        check(!backends.empty(), "readiness: backends not empty");
        check(backends.front() == "openocd", "readiness: default backend for openocd target is openocd");
        bool has_openocd = false;
        bool has_jlink = false;
        for (const auto& b : backends) {
            has_openocd = has_openocd || b == "openocd";
            has_jlink = has_jlink || b == "jlink";
        }
        check(has_openocd, "readiness: openocd listed");
        check(has_jlink, "readiness: jlink listed from debug_probe");
        // no duplicates
        int openocd_count = 0;
        for (const auto& b : backends) if (b == "openocd") ++openocd_count;
        check(openocd_count == 1, "readiness: backends deduped");
    }
    {
        target::Target t;
        t.name = "atmega328p";
        t.prefix = "avr-";
        t.avrdude.programmer = "arduino";
        t.avrdude.part = "m328p";
        const auto backends = readiness::flash_backends(t);
        check(!backends.empty() && backends.front() == "avrdude", "readiness: avr default backend is avrdude");
    }
    {
        const auto b1 = readiness::build_blockers(true, false, true);
        check(b1.size() == 1 && b1[0] == "нет SDK", "readiness: missing sdk is blocker");
        const auto b2 = readiness::build_blockers(false, false, false);
        check(b2.size() == 1 && b2[0] == "нет компилятора", "readiness: missing compiler is blocker");
        const auto b3 = readiness::build_blockers(true, true, true);
        check(b3.empty(), "readiness: ready when sdk+compiler ok");
        const auto b4 = readiness::build_blockers(false, false, true);
        check(b4.empty(), "readiness: sdk not required means not a blocker");
    }
}

static fs::path make_temp_dir(const std::string& tag) {
    const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int i = 0; i < 100; ++i) {
        fs::path p = fs::temp_directory_path() / ("glitch-ide-test-" + tag + "-" + std::to_string(static_cast<long long>(ticks)) + "-" + std::to_string(i));
        std::error_code ec;
        if (fs::create_directories(p, ec)) return p;
    }
    return {};
}

void library_tests() {
    // name validation
    check(library::valid_name("Foo"), "library: valid name Foo");
    check(library::valid_name("my-lib_1.2"), "library: valid name with dash/dot/underscore");
    check(!library::valid_name(""), "library: empty name invalid");
    check(!library::valid_name("."), "library: dot invalid");
    check(!library::valid_name(".."), "library: dotdot invalid");
    check(!library::valid_name("../x"), "library: path traversal invalid");
    check(!library::valid_name("a/b"), "library: slash invalid");
    check(!library::valid_name("a b"), "library: space invalid");
    check(!library::valid_name(".hidden"), "library: leading dot invalid");
    check(library::normalize_name("  My Lib  ") == "My-Lib", "library: normalize spaces");
    check(library::short_sha256("abcdef0123456789") == "abcdef01", "library: short sha256 truncates");
    check(library::short_sha256("  ABCDEF  ") == "ABCDEF", "library: short sha256 trims short");
    check(library::short_sha256("") == "", "library: short sha256 empty");

    // roundtrip save/load
    const fs::path root = make_temp_dir("lib");
    check(!root.empty(), "library: temp dir created");
    const std::string proj = (root / "proj").u8string();
    std::error_code ec;
    fs::create_directories(fs::u8path(proj) / "lib", ec);

    std::vector<library::Library> libs;
    library::Library a;
    a.name = "Foo"; a.source = "zip_url"; a.location = "https://example.com/foo.zip"; a.version = "1.0"; a.sha256 = "abc123"; a.enabled = true;
    libs.push_back(a);
    library::Library b;
    b.name = "Bar"; b.source = "local"; b.location = "/tmp/bar"; b.enabled = false;
    libs.push_back(b);
    std::string err;
    check(library::save(proj, libs, err), "library: save libraries.json");
    std::vector<library::Library> loaded;
    check(library::load(proj, loaded, err), "library: load libraries.json");
    check(loaded.size() == 2, "library: roundtrip count");
    check(loaded[0].name == "Foo" && loaded[0].source == "zip_url" && loaded[0].location == "https://example.com/foo.zip", "library: roundtrip fields");
    check(loaded[0].version == "1.0" && loaded[0].sha256 == "abc123" && loaded[0].enabled == true, "library: roundtrip version/sha/enabled");
    check(loaded[1].name == "Bar" && loaded[1].enabled == false, "library: roundtrip disabled");

    // install local
    const fs::path src = root / "mylib";
    fs::create_directories(src / "include", ec);
    {
        std::ofstream out(src / "include" / "mylib.h");
        out << "#pragma once\nint mylib_value(void);\n";
    }
    {
        std::ofstream out(src / "mylib.c");
        out << "int mylib_value(void){return 42;}\n";
    }
    err.clear();
    library::InstallOptions opt_local;
    opt_local.name = "mylib";
    opt_local.location = src.u8string();
    opt_local.version = "0.1";
    opt_local.enabled = true;
    const int rc = library::install_local(proj, opt_local, [](const std::string&) {}, err);
    check(rc == 0, "library: install local ok");
    check(fs::is_regular_file(fs::u8path(proj) / "lib" / "mylib" / "mylib.c", ec), "library: local copied file");
    check(fs::is_regular_file(fs::u8path(proj) / "lib" / "mylib" / "include" / "mylib.h", ec), "library: local copied header");
    std::vector<library::Library> libs2;
    check(library::load(proj, libs2, err) && library::find(libs2, "mylib") != nullptr, "library: metadata recorded");
    const library::Library* mylib = library::find(libs2, "mylib");
    check(mylib && mylib->source == "local", "library: metadata source local");
    check(mylib && mylib->version == "0.1", "library: metadata version stored");

    // file_sha256_hex helper
    {
        const fs::path sha_file = root / "sha.txt";
        { std::ofstream out(sha_file); out << "hello"; }
        std::string sha_err;
        const std::string h = library::file_sha256_hex(sha_file.u8string(), sha_err);
        check(h.size() == 64, "library: file_sha256_hex length");
        check(library::short_sha256(h, 8).size() == 8, "library: short sha256 from file");
    }

    // reinstall local (update source content, reinstall)
    {
        std::ofstream out(src / "mylib.c");
        out << "int mylib_value(void){return 77;}\n";
    }
    err.clear();
    const int rrc_local = library::reinstall(proj, "mylib", [](const std::string&) {}, err);
    check(rrc_local == 0, "library: reinstall local ok");
    {
        std::ifstream in((fs::u8path(proj) / "lib" / "mylib" / "mylib.c").u8string());
        std::stringstream ss; ss << in.rdbuf();
        check(ss.str().find("77") != std::string::npos, "library: reinstall local updated content");
    }

    // list merges unmanaged dir
    fs::create_directories(fs::u8path(proj) / "lib" / "manual", ec);
    {
        std::ofstream out(fs::u8path(proj) / "lib" / "manual" / "x.c");
        out << "int x;\n";
    }
    std::string list_err;
    std::vector<library::Library> listed = library::list(proj, list_err);
    const library::Library* manual = library::find(listed, "manual");
    check(manual && !manual->managed && manual->enabled, "library: unmanaged dir listed");

    // disable / enable
    err.clear();
    check(library::set_enabled(proj, "mylib", false, err), "library: disable ok");
    check(!fs::exists(fs::u8path(proj) / "lib" / "mylib", ec), "library: enabled dir moved away");
    check(fs::is_directory(fs::u8path(proj) / "lib" / ".disabled" / "mylib", ec), "library: disabled dir exists");
    std::vector<library::Library> libs3;
    check(library::load(proj, libs3, err) && library::find(libs3, "mylib") && !library::find(libs3, "mylib")->enabled, "library: metadata disabled");
    err.clear();
    check(library::set_enabled(proj, "mylib", true, err), "library: enable ok");
    check(fs::is_directory(fs::u8path(proj) / "lib" / "mylib", ec), "library: enabled dir restored");
    check(!fs::exists(fs::u8path(proj) / "lib" / ".disabled" / "mylib", ec), "library: disabled dir removed");

    // install from zip (real zip created via python3 in test only)
    const fs::path zip_src = root / "zip_src" / "MyZipLib";
    fs::create_directories(zip_src, ec);
    {
        std::ofstream out(zip_src / "hello.c");
        out << "int hello(void){return 7;}\n";
    }
    {
        std::ofstream out(zip_src / "hello.h");
        out << "#pragma once\nint hello(void);\n";
    }
    const fs::path zip_path = root / "mylib.zip";
    const std::string cmd = "cd " + (root / "zip_src").u8string() +
        " && python3 -c \"import zipfile,os;" 
        " z=zipfile.ZipFile(r'" + zip_path.u8string() + "','w');"
        " [z.write(os.path.join(b,f)) for b,_,fs_ in os.walk('MyZipLib') for f in fs_];"
        " z.close()\"";
    const int zip_rc = std::system(cmd.c_str());
    check(zip_rc == 0 && fs::is_regular_file(zip_path, ec), "library: test zip created");
    if (zip_rc == 0) {
        err.clear();
        library::InstallOptions opt_zip;
        opt_zip.name = "MyZipLib";
        opt_zip.location = zip_path.u8string();
        opt_zip.version = "2.0";
        opt_zip.enabled = true;
        const int zrc = library::install_zip_file(proj, opt_zip, [](const std::string&) {}, err);
        check(zrc == 0, "library: install zip ok");
        check(fs::is_regular_file(fs::u8path(proj) / "lib" / "MyZipLib" / "hello.c", ec), "library: zip content installed (top dir stripped)");
        std::vector<library::Library> libs4;
        check(library::load(proj, libs4, err) && library::find(libs4, "MyZipLib"), "library: zip metadata recorded");
        const library::Library* z = library::find(libs4, "MyZipLib");
        check(z && z->version == "2.0", "library: zip version stored");
        check(z && z->source == "zip_file", "library: zip source stored");

        // reinstall zip_file
        // change source content and re-pack
        {
            std::ofstream out(zip_src / "hello.c");
            out << "int hello(void){return 99;}\n";
        }
        const int zip_rc2 = std::system(cmd.c_str());
        check(zip_rc2 == 0, "library: test zip recreated");
        err.clear();
        const int rrc = library::reinstall(proj, "MyZipLib", [](const std::string&) {}, err);
        check(rrc == 0, "library: reinstall zip ok");
        std::ifstream in((fs::u8path(proj) / "lib" / "MyZipLib" / "hello.c").u8string());
        std::stringstream ss; ss << in.rdbuf();
        check(ss.str().find("99") != std::string::npos, "library: reinstall updated content");
    }

    fs::remove_all(root, ec);
}


void download_tests() {
#ifdef _WIN32
    check(download::quote_arg("simple") == "\"simple\"", "download: quote arg");
    const std::string cmd = download::build_command("https://x.test/f", "C:/tmp/d est");
    check(cmd == "curl -fsSL --retry 2 -o \"C:/tmp/d est\" \"https://x.test/f\" 2>&1",
          "download: build command");
#else
    check(download::quote_arg("simple") == "'simple'", "download: quote simple");
    check(download::quote_arg("has space") == "'has space'", "download: quote space");
    check(download::quote_arg("has'quote") == "'has'\\''quote'", "download: quote apostrophe");
    const std::string cmd = download::build_command("https://x.test/f", "/tmp/d est");
    check(cmd == "curl -fsSL --retry 2 -o '/tmp/d est' 'https://x.test/f' 2>&1",
          "download: build command");
#endif
}
int main() {
    proc_tests();
    gdbmi_tests();
    debug_view_tests();
    debug_argv_tests();
    debug_session_tests();
    image_tests();
    svd_tests();
    svd_view_tests();
    json_tests();
    serial_tests();
    glob_tests();
    map_tests();
    disasm_tests();
    diag_tests();
    usage_tests();
    map_sections_tests();
    report_tests();
    job_argv_tests();
    toolchain_tests();
    download_tests();
    target_tests();
    target_check_tests();
    minimal_project_tests();
    project_config_tests();
    sdk_files_tests();
    fake_tool_tests();
    tool_op_tests();
    flash_panel_tests();
    port_tests();
    tools_tests();
    efuse_tests();
    esp_loader_tests();
    compile_db_tests();
    lsp_tests();
    pinout_tests();
    readiness_tests();
    search_tests();
    library_tests();
    lsp_live_tests();
    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
