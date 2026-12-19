#include "selftest.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "catalog.hpp"
#include "settings_window.hpp"
#include "target.hpp"
#include "tools.hpp"
#include "toolchain.hpp"

namespace fs = std::filesystem;

namespace ide {

namespace {

constexpr const char* kMarker = "IDE-SELFTEST-42";
constexpr const char* kBroken = "    this is not valid c";
constexpr const char* kFlag = "-DSELFTEST_FLAG=1";
constexpr const char* kBlob = "static const unsigned char ovf_blob[1200000] = {1};";
constexpr const char* kBlobRef = "    const volatile unsigned char* volatile ovf_ref = ovf_blob; (void)ovf_ref;";

int failures = 0;
App* g_app = nullptr;
int g_sdk_questions = 0;
int g_toolchain_questions = 0;
int g_save_answer = 2;
bool g_yes_answer = false;

void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) {
        ++failures;
        if (g_app) {
            for (const std::string& line : g_app->console_text()) std::printf("      | %s\n", line.c_str());
        }
    }
}

void tick(App& app) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) app.dispatch(e);
    app.frame();
}

void wait_idle(App& app) {
    const Uint64 started = SDL_GetTicks();
    while (app.busy() && SDL_GetTicks() - started < 900000) {
        tick(app);
        SDL_Delay(30);
    }
    tick(app);
}

Uint32 window_id(SDL_Window* w) {
    return w ? SDL_GetWindowID(w) : 0;
}

void press_key(App& app, SDL_Keycode key, SDL_Keymod mod = SDL_KMOD_NONE, SDL_Window* w = nullptr) {
    SDL_Event e{};
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = key;
    e.key.mod = mod;
    e.key.windowID = window_id(w);
    app.dispatch(e);
}

void type_text(App& app, const char* text, SDL_Window* w = nullptr) {
    SDL_Event e{};
    e.type = SDL_EVENT_TEXT_INPUT;
    e.text.text = text;
    e.text.windowID = window_id(w);
    app.dispatch(e);
}

// A pointer press and release at a point of one window, with frames in between, the way a user clicks.
void click(App& app, SDL_Window* window, float x, float y) {
    SDL_Event move{};
    move.type = SDL_EVENT_MOUSE_MOTION;
    move.motion.x = x;
    move.motion.y = y;
    move.motion.windowID = window_id(window);
    app.dispatch(move);

    SDL_Event down{};
    down.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    down.button.button = SDL_BUTTON_LEFT;
    down.button.x = x;
    down.button.y = y;
    down.button.windowID = window_id(window);
    app.dispatch(down);
    tick(app);

    SDL_Event up = down;
    up.type = SDL_EVENT_MOUSE_BUTTON_UP;
    app.dispatch(up);
    tick(app);
}

void click_rect(App& app, SDL_Window* window, const ui::Rect& r) {
    click(app, window, r.x + r.w / 2.0f, r.y + r.h / 2.0f);
}

// Item `index` of a popup list that opens under `anchor`; rows are as high as the anchor.
ui::Rect popup_item(const ui::Rect& anchor, int index) {
    return ui::Rect{anchor.x, anchor.y + anchor.h + 4.0f + anchor.h * index, anchor.w, anchor.h};
}

void click_popup_item(App& app, SDL_Window* window, const ui::Rect& anchor, int index) {
    const ui::Rect item = popup_item(anchor, index);
    click(app, window, item.x + 30.0f, item.y + item.h / 2.0f);
}

bool widget_rect(SettingsWindow& w, const std::string& id, ui::Rect& out) {
    return w.widget(id, out);
}

bool file_exists(const std::string& path) {
    std::error_code ec;
    return fs::is_regular_file(fs::u8path(path), ec);
}

bool tree_row(App& app, const std::string& rel, ui::Rect& out) {
    for (const auto& row : app.tree().rows()) {
        if (row.entry >= 0 && app.tree().entries()[static_cast<std::size_t>(row.entry)].rel == rel) {
            out = row.rect;
            return true;
        }
    }
    return false;
}

bool menu_item(App& app, const std::string& label, ui::Rect& out) {
    for (const auto& m : app.tree().menu_rows()) {
        if (m.label == label) {
            out = m.rect;
            return true;
        }
    }
    return false;
}

void right_click(App& app, float x, float y) {
    SDL_Event down{};
    down.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    down.button.button = SDL_BUTTON_RIGHT;
    down.button.x = x;
    down.button.y = y;
    app.dispatch(down);
    tick(app);
    SDL_Event up = down;
    up.type = SDL_EVENT_MOUSE_BUTTON_UP;
    app.dispatch(up);
    tick(app);
}

// Presses on a tree row, moves past the drag threshold and releases over another row.
void drag(App& app, float x0, float y0, float x1, float y1) {
    SDL_Event down{};
    down.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    down.button.button = SDL_BUTTON_LEFT;
    down.button.x = x0;
    down.button.y = y0;
    app.dispatch(down);
    tick(app);
    SDL_Event move{};
    move.type = SDL_EVENT_MOUSE_MOTION;
    move.motion.x = x0 + 12.0f;
    move.motion.y = y0 + 2.0f;
    app.dispatch(move);
    tick(app);
    move.motion.x = x1;
    move.motion.y = y1;
    app.dispatch(move);
    tick(app);
    SDL_Event up = down;
    up.type = SDL_EVENT_MOUSE_BUTTON_UP;
    up.button.x = x1;
    up.button.y = y1;
    app.dispatch(up);
    tick(app);
}

int main_body_line(const code::Buffer& buf) {
    int main_line = -1;
    for (int i = 0; i < buf.line_count(); ++i) {
        if (buf.line(i).find("main(") != std::string::npos) {
            main_line = i;
            break;
        }
    }
    if (main_line < 0) return -1;
    for (int i = main_line; i < buf.line_count(); ++i) {
        if (buf.line(i).find('{') != std::string::npos) return i;
    }
    return -1;
}

int line_of(const code::Buffer& buf, const std::string& needle) {
    for (int i = 0; i < buf.line_count(); ++i) {
        if (buf.line(i).find(needle) != std::string::npos) return i;
    }
    return -1;
}

std::string read_text(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool file_contains(const std::string& path, const std::string& needle) {
    return read_text(path).find(needle) != std::string::npos;
}

// The firmware image: the .bin that lies directly in the build folder (ESP-IDF also writes bootloader.bin).
std::string find_firmware_bin(const std::string& dir) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file() && it->path().extension() == ".bin") return it->path().string();
    }
    return {};
}

std::string find_named(const std::string& dir, const std::string& name) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename().string() == name) return it->path().string();
    }
    return {};
}

// The compile command of the project's main.c, found by its name.
std::string find_main_command(const std::string& dir) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (it->path().extension() == ".cmd" && name.rfind("main.c.o", 0) == 0) return it->path().string();
    }
    return {};
}

bool console_has(App& app, const std::string& needle) {
    for (const std::string& line : app.console_text()) {
        if (line.find(needle) != std::string::npos) return true;
    }
    return false;
}

} // namespace

namespace {

std::string compiler_tool_name(const std::string& repo, const std::string& target_name) {
    std::vector<target::IndexEntry> index;
    std::string error;
    if (!target::read_index(repo + "/targets", index, error)) return {};
    for (const target::IndexEntry& e : index) {
        if (e.name != target_name) continue;
        target::Target t;
        if (target::load(repo + "/targets/" + e.path, t, error)) return t.compiler_tool;
    }
    return {};
}

} // namespace

int run_selftest(App& app, const SelftestOptions& o) {
    // A compiler installed from tools/manifest.json makes the "no compiler" steps moot.
    bool compiler_preinstalled = !tools::find(compiler_tool_name(o.repo, o.target)).empty();
    g_app = &app;
    // The steps assume a fixed window size: the window manager may give a narrower one.
    if (SDL_Window* win = app.main_window()) {
        SDL_SetWindowSize(win, 1200, 760);
        tick(app);
        tick(app);
    }
    Dialogs& dialogs = app.dialogs();
    dialogs.ask_yes_no = [](const std::string& question) {
        if (question.find("SDK") != std::string::npos) ++g_sdk_questions;
        if (question.find("Скачать") != std::string::npos) ++g_toolchain_questions;
        return g_yes_answer;
    };
    dialogs.ask_save_changes = [](const std::string&) { return g_save_answer; };
    dialogs.select_folder = [](const std::string&) { return std::string(); };
    dialogs.open_file = []() { return std::string(); };
    dialogs.save_file_as = [](const std::string&) { return std::string(); };

    const auto& targets = app.targets();
    const auto it = std::find(targets.begin(), targets.end(), o.target);
    check(it != targets.end(), "цель " + o.target + " есть в targets/");
    if (it == targets.end()) return 1;
    const int target_pos = static_cast<int>(it - targets.begin());

    tick(app);
    auto choose_target = [&](int index) {
        const auto anchor = app.layout().target;
        click_rect(app, nullptr, anchor);
        const int rows = std::max(1, int((app.layout().status.y + app.layout().status.h
                                         - anchor.y - anchor.h - 8) / anchor.h));
        const int offset = std::max(0, index - rows + 1);
        if (offset > 0) {
            SDL_Event wheel{};
            wheel.type = SDL_EVENT_MOUSE_WHEEL;
            wheel.wheel.y = -float(offset) / 3;
            app.dispatch(wheel);
            tick(app);
        }
        click_popup_item(app, nullptr, anchor, index - offset);
    };
    const int other = target_pos == int(targets.size()) - 1 ? 0 : int(targets.size()) - 1;
    choose_target(other);
    check(app.target_index() == other, "выпадающий список цели переключает цель");
    choose_target(target_pos);
    check(app.target_index() == target_pos, "цель выбрана обратно: " + o.target);

    // Projects do not need the SDK: it is checked when the build starts.
    app.set_sdk(o.target, "");
    const std::string dir = (fs::absolute(fs::u8path(o.work_dir)) / (o.target + "-proj")).u8string();
    std::error_code ec;
    fs::remove_all(fs::u8path(dir), ec);
    fs::create_directories(fs::u8path(dir), ec);
    check(app.create_project(dir) && app.has_project(), "проект создаётся без SDK");
    const std::string main_c = dir + "/src/main.c";
    check(app.file_path() == main_c && (file_contains(main_c, "int main(void)") || file_contains(main_c, "void app_main(void)")),
          "в проекте есть src/main.c с точкой входа");
    if (app.file_path() != main_c) return 1;

    g_sdk_questions = 0;
    const std::size_t sdk_lines_before = app.console_text().size();
    click_rect(app, nullptr, app.layout().build);
    const std::vector<std::string> sdk_after = app.console_text();
    const bool sdk_build_started = std::any_of(sdk_after.begin() + static_cast<long>(std::min(sdk_lines_before, sdk_after.size())), sdk_after.end(),
                                               [](const std::string& l) { return l.find("== Сборка") != std::string::npos; });
    check(!app.busy() && !sdk_build_started && g_sdk_questions == 1,
          "сборка без SDK спрашивает о загрузке и ничего не запускает");
    check(console_has(app, "SDK для " + o.target + " не загружен"), "сообщение о незагруженном SDK в выводе");

    click_rect(app, nullptr, app.layout().menu_build);
    click_popup_item(app, nullptr, app.layout().menu_build, 4); // «Загрузить SDK»
    wait_idle(app);
    check(!app.sdk_for(o.target).empty(), "пункт меню «Загрузить SDK» загружает SDK");
    if (app.sdk_for(o.target).empty()) return 1;

    tick(app);
    const auto& rows = app.tree().rows();
    const auto& entries = app.tree().entries();
    const auto main_row = std::find_if(rows.begin(), rows.end(), [&](const auto& r) {
        return r.entry >= 0 && entries[static_cast<std::size_t>(r.entry)].rel == "src/main.c";
    });
    check(main_row != rows.end(), "файл есть в дереве проекта");
    if (main_row != rows.end()) {
        click(app, nullptr, main_row->rect.x + 40.0f, main_row->rect.y + 8.0f);
        check(app.file_path() == main_c && app.editor_active(), "клик по файлу в дереве открывает его");
    }

    click_rect(app, nullptr, app.layout().editor);
    const int body = main_body_line(app.editor().buf);
    check(body >= 0, "в main.c найдено тело main()");
    if (body < 0) return 1;
    app.editor().buf.set_caret(code::Pos{body, static_cast<int>(app.editor().buf.line(body).size())}, false);
    press_key(app, SDLK_RETURN);
    type_text(app, (std::string("    const char* volatile ide_marker = \"") + kMarker + "\"; (void)ide_marker;").c_str());
    check(app.editor().buf.modified(), "текст добавлен в редактор");

    click_rect(app, nullptr, app.layout().menu_file);
    click_popup_item(app, nullptr, app.layout().menu_file, 5); // «Сохранить»
    check(!app.editor().buf.modified() && file_contains(main_c, kMarker), "меню «Сохранить» записывает файл");

    g_yes_answer = true; // компилятор может не быть установлен: отвечаем «да» на «Скачать?»
    click_rect(app, nullptr, app.layout().build);
    wait_idle(app);
    g_yes_answer = false;
    compiler_preinstalled = compiler_preinstalled || !tools::find(compiler_tool_name(o.repo, o.target)).empty();
    check(app.build_ok(), "кнопка «Собрать» собирает проект");
    const std::string build_dir = dir + "/build/" + o.target;
    const std::string bin = find_firmware_bin(build_dir);
    check(!bin.empty() && file_contains(bin, kMarker), "прошивка .bin содержит правку из проекта");

    click_rect(app, nullptr, app.layout().analysis);
    tick(app);
    check(app.analysis().is_open(), "кнопка «Анализ» открывает окно анализа");
    check(app.has_report(), "карта памяти рассчитана по сборке");
    if (app.has_report()) {
        const auto& regions = app.report().regions;
        const auto flash = std::find_if(regions.begin(), regions.end(), [](const auto& r) {
            return r.name.find("FLASH") != std::string::npos;
        });
        const auto ram = std::find_if(regions.begin(), regions.end(), [](const auto& r) { return r.name == "RAM"; });
        check(flash != regions.end() && flash->used > 0 && flash->overflow == 0, "FLASH занят в карте памяти");
        check(ram != regions.end() && ram->used > 0, "RAM занят в карте памяти");
        check(app.report().linked && app.report().bin_size > 0, "в карте памяти указан размер BIN");
        check(!app.report().symbols.empty() && !app.report().objects.empty(), "есть символы и объекты по файлам");
    }
    wait_idle(app);
    check(app.has_disasm() && !app.disassembly().lines.empty(), "дизассемблер получен от objdump");
    bool has_main = false;
    for (const auto& f : app.disassembly().functions) has_main = has_main || f.first == "main" || f.first == "app_main";
    check(has_main, "в дизассемблере есть функция main");

    SDL_Window* analysis_window = app.analysis().window();
    tick(app);
    check(app.analysis().save_screenshot(o.shot_dir + "/" + o.target + "-memory.bmp"), "скриншот карты памяти");
    click_rect(app, analysis_window, app.analysis().tab_rect(AnalysisWindow::kTabDisasm));
    check(app.analysis().tab() == AnalysisWindow::kTabDisasm, "вкладка «Дизассемблер» переключается кликом");
    tick(app);
    check(app.analysis().save_screenshot(o.shot_dir + "/" + o.target + "-disasm.bmp"), "скриншот дизассемблера");
    const auto& funcs = app.analysis().function_rows();
    check(!funcs.empty(), "список функций дизассемблера нарисован");
    if (!funcs.empty()) {
        const auto& first = funcs.front();
        click(app, analysis_window, first.first.x + 20.0f, first.first.y + 8.0f);
        check(app.analysis().top_line() == static_cast<int>(app.disassembly().functions[first.second].second),
              "клик по функции прокручивает дизассемблер к её метке");
    }
    SDL_Event search{};
    search.type = SDL_EVENT_TEXT_INPUT;
    search.text.text = "main";
    search.text.windowID = window_id(analysis_window);
    app.dispatch(search);
    check(app.analysis().filter() == "main", "поиск по символам принимает текст");
    tick(app);
    const auto filtered = app.analysis().function_rows().size();
    check(filtered >= 1 && filtered < app.disassembly().functions.size(), "поиск сужает список функций");
    press_key(app, SDLK_BACKSPACE, SDL_KMOD_NONE, analysis_window);
    check(app.analysis().filter() == "mai", "Backspace удаляет символ поиска");
    for (int i = 0; i < 3; ++i) press_key(app, SDLK_BACKSPACE, SDL_KMOD_NONE, analysis_window);
    tick(app);
    check(app.analysis().filter().empty(), "поиск очищается Backspace");

    click_rect(app, analysis_window, app.analysis().tab_rect(AnalysisWindow::kTabMemory));
    check(app.analysis().tab() == AnalysisWindow::kTabMemory, "вкладка «Карта памяти» переключается кликом");

    const bool theme_before = app.light_theme();
    click_rect(app, nullptr, app.layout().theme);
    check(app.light_theme() != theme_before, "кнопка темы переключает тему");
    tick(app);
    check(app.save_screenshot(o.shot_dir + "/" + o.target + "-ok.bmp"), "скриншот главного окна");

    const std::string saved_text = app.editor().buf.text();
    const int broken_at = line_of(app.editor().buf, "ide_marker");
    app.editor().buf.set_caret(code::Pos{broken_at, static_cast<int>(app.editor().buf.line(broken_at).size())}, false);
    press_key(app, SDLK_RETURN);
    type_text(app, kBroken);
    press_key(app, SDLK_S, SDL_KMOD_CTRL);
    press_key(app, SDLK_B, SDL_KMOD_CTRL);
    wait_idle(app);
    check(!app.build_ok(), "сборка с ошибкой не проходит");
    check(!app.has_disasm() && !app.analysis().has_disasm() && !app.analysis().disasm_loading(),
          "после неудачной сборки окно анализа не показывает старый дизассемблер");
    check(!app.diagnostics().empty(), "компилятор выдал диагностику");
    const int broken_line = line_of(app.editor().buf, "this is not valid c");
    const bool located = std::any_of(app.diagnostics().begin(), app.diagnostics().end(),
                                     [&](const diag::Diagnostic& d) {
                                         return d.error && d.line == broken_line + 1
                                             && fs::path(d.file).lexically_normal() == fs::path(main_c).lexically_normal();
                                     });
    check(located, "ошибка указывает на строку " + std::to_string(broken_line + 1) + " в src/main.c");
    tick(app);
    check(app.save_screenshot(o.shot_dir + "/" + o.target + "-error.bmp"), "скриншот ошибки");

    const auto& console = app.console_rows();
    const auto error_row = std::find_if(console.begin(), console.end(), [&](const auto& r) {
        return r.second.line == broken_line + 1;
    });
    check(error_row != console.end(), "строка ошибки в панели вывода кликабельна");
    if (error_row != console.end()) {
        click(app, nullptr, error_row->first.x + 30.0f, error_row->first.y + 6.0f);
        check(app.editor().buf.caret().line == broken_line, "клик по ошибке ставит курсор в её строку");
    }

    for (int i = 0; i < 8 && app.editor().buf.text() != saved_text; ++i) {
        press_key(app, SDLK_Z, SDL_KMOD_CTRL);
    }
    check(app.editor().buf.text() == saved_text, "Ctrl+Z возвращает текст к сохранённому состоянию");
    press_key(app, SDLK_S, SDL_KMOD_CTRL);
    click_rect(app, nullptr, app.layout().build);
    wait_idle(app);
    check(app.build_ok(), "после исправления сборка снова проходит");
    check(app.analysis().has_disasm() && !app.analysis().disasm_loading(),
          "после исправления дизассемблер снова показан в окне анализа");

    // Too large a firmware: the linker stops, the memory map says by how much.
    const std::string before_blob = app.editor().buf.text();
    app.editor().buf.set_caret(code::Pos{0, 0}, false);
    type_text(app, kBlob);
    press_key(app, SDLK_RETURN);
    const int body2 = main_body_line(app.editor().buf);
    app.editor().buf.set_caret(code::Pos{body2, static_cast<int>(app.editor().buf.line(body2).size())}, false);
    press_key(app, SDLK_RETURN);
    type_text(app, kBlobRef);
    press_key(app, SDLK_S, SDL_KMOD_CTRL);
    click_rect(app, nullptr, app.layout().build);
    wait_idle(app);
    check(!app.build_ok(), "слишком большая прошивка не собирается");
    const auto& regions = app.report().regions;
    const auto over = std::find_if(regions.begin(), regions.end(), [](const auto& r) {
        return r.name.find("FLASH") != std::string::npos;
    });
    check(over != regions.end() && over->overflow > 0, "карта памяти показывает, на сколько байт не хватает FLASH");
    check(console_has(app, "переполнен на"), "в выводе сказано, на сколько байт переполнена память");
    check(app.report().error.find("переполнен") != std::string::npos, "при переполнении карта называет переполненную область");
    app.open_analysis();
    tick(app);
    check(app.save_screenshot(o.shot_dir + "/" + o.target + "-overflow.bmp"), "скриншот главного окна при переполнении");
    check(app.analysis().save_screenshot(o.shot_dir + "/" + o.target + "-overflow-map.bmp"), "скриншот карты при переполнении");

    for (int i = 0; i < 20 && app.editor().buf.text() != before_blob; ++i) {
        press_key(app, SDLK_Z, SDL_KMOD_CTRL);
    }
    check(app.editor().buf.text() == before_blob, "Ctrl+Z убирает лишний код");
    press_key(app, SDLK_S, SDL_KMOD_CTRL);
    click_rect(app, nullptr, app.layout().build);
    wait_idle(app);
    check(app.build_ok(), "после удаления лишнего кода прошивка снова собирается");

    // Settings window: compiler folder, build flags, a checkbox and the optimisation list.
    click_rect(app, nullptr, app.layout().menu_file);
    click_popup_item(app, nullptr, app.layout().menu_file, 7); // «Настройки...»
    tick(app);
    check(app.settings_window().is_open(), "пункт меню «Настройки» открывает окно настроек");
    SDL_Window* settings = app.settings_window().window();
    tick(app);
    app.settings_window().save_screenshot(o.shot_dir + "/" + o.target + "-settings-compiler.bmp");

    std::string toolchain_prefix;
    for (const TargetInfo& info : app.target_infos()) {
        if (info.name == o.target) toolchain_prefix = info.prefix;
    }
    const std::string toolchain_key = "toolchain." + toolchain::prefix_id(toolchain_prefix) + ".dir";
    ui::Rect field;
    check(widget_rect(app.settings_window(), "field:" + toolchain_key, field), "в настройках есть поле папки компилятора");
    click_rect(app, settings, field);
    press_key(app, SDLK_A, SDL_KMOD_CTRL, settings);
    type_text(app, "/nonexistent-compiler-folder", settings);
    press_key(app, SDLK_RETURN, SDL_KMOD_NONE, settings);
    ui::Rect apply;
    widget_rect(app.settings_window(), "btn:apply", apply);
    click_rect(app, settings, apply);
    check(app.settings_window().draft().at(toolchain_key) == "/nonexistent-compiler-folder", "путь к компилятору сохраняется в настройках");

    g_toolchain_questions = 0;
    const std::size_t lines_before = app.console_text().size();
    click_rect(app, nullptr, app.layout().build);
    wait_idle(app); // сборка, запущенная кликом, должна закончиться до следующих шагов
    const std::vector<std::string> after = app.console_text();
    const bool started = std::any_of(after.begin() + static_cast<long>(std::min(lines_before, after.size())), after.end(),
                                     [](const std::string& l) { return l.find("== Сборка") != std::string::npos; });
    if (compiler_preinstalled) {
        check(true, "компилятор из манифеста установлен: проверка «без компилятора» пропущена");
    } else {
        check(!app.busy() && !started && g_toolchain_questions == 1,
              "сборка без компилятора предлагает скачать его и ничего не запускает");
        check(console_has(app, "Компилятор не найден"), "сообщение о ненайденном компиляторе в выводе");
    }

    ui::Rect nav;
    widget_rect(app.settings_window(), "nav:1", nav);
    click_rect(app, settings, nav);
    ui::Rect flags_field;
    widget_rect(app.settings_window(), "field:build.cflags", flags_field);
    click_rect(app, settings, flags_field);
    type_text(app, kFlag, settings);
    press_key(app, SDLK_RETURN, SDL_KMOD_NONE, settings);
    ui::Rect opt_dropdown;
    widget_rect(app.settings_window(), "dd:build.opt", opt_dropdown);
    click_rect(app, settings, opt_dropdown);
    click_popup_item(app, settings, opt_dropdown, 1);
    check(app.settings_window().draft().at("build.opt") == "-O0", "выпадающий список оптимизации выбирает -O0");
    ui::Rect save_before;
    widget_rect(app.settings_window(), "check:build.save_before", save_before);
    click_rect(app, settings, save_before);
    check(app.settings_window().draft().at("build.save_before") == "0", "флажок «Сохранять перед сборкой» переключается");
    click_rect(app, settings, save_before);
    click_rect(app, settings, apply);

    // The compiler is found again: restore the folder, then build with the new flags.
    widget_rect(app.settings_window(), "nav:0", nav);
    click_rect(app, settings, nav);
    widget_rect(app.settings_window(), "field:" + toolchain_key, field);
    click_rect(app, settings, field);
    press_key(app, SDLK_A, SDL_KMOD_CTRL, settings);
    press_key(app, SDLK_BACKSPACE, SDL_KMOD_NONE, settings);
    press_key(app, SDLK_RETURN, SDL_KMOD_NONE, settings);
    widget_rect(app.settings_window(), "btn:apply", apply);
    click_rect(app, settings, apply);
    check(app.settings_window().draft().at(toolchain_key).empty(), "пустая папка компилятора: искать в PATH");

    click_rect(app, nullptr, app.layout().build);
    wait_idle(app);
    check(app.build_ok(), "сборка с новыми флагами проходит");
    const std::string cmd = find_main_command(build_dir + "/obj");
    check(!cmd.empty() && file_contains(cmd, kFlag), "флаги из настроек попадают в команду компилятора");
    check(!cmd.empty() && file_contains(cmd, "-O0"), "оптимизация из настроек попадает в команду компилятора");

    widget_rect(app.settings_window(), "nav:1", nav);
    click_rect(app, settings, nav);
    widget_rect(app.settings_window(), "field:build.cflags", flags_field);
    click_rect(app, settings, flags_field);
    press_key(app, SDLK_A, SDL_KMOD_CTRL, settings);
    press_key(app, SDLK_BACKSPACE, SDL_KMOD_NONE, settings);
    press_key(app, SDLK_RETURN, SDL_KMOD_NONE, settings);
    widget_rect(app.settings_window(), "dd:build.opt", opt_dropdown);
    click_rect(app, settings, opt_dropdown);
    click_popup_item(app, settings, opt_dropdown, 0);
    widget_rect(app.settings_window(), "btn:apply", apply);
    click_rect(app, settings, apply);
    widget_rect(app.settings_window(), "nav:1", nav);
    click_rect(app, settings, nav);
    app.settings_window().save_screenshot(o.shot_dir + "/" + o.target + "-settings-build.bmp");
    check(app.settings_window().draft().at("build.cflags").empty(), "флаги сборки очищаются обратно");

    ui::Rect close;
    widget_rect(app.settings_window(), "btn:close", close);
    click_rect(app, settings, close);
    check(!app.settings_window().is_open(), "кнопка «Закрыть» закрывает окно настроек");

    // Flash panel: opens, lists the built images and closes without hardware.
    app.open_flash_window();
    tick(app);
    check(app.flash_window().is_open(), "окно прошивки открывается");
    tick(app);
    check(app.flash_window().save_screenshot(o.shot_dir + "/" + o.target + "-flash-panel.bmp"),
          "скриншот окна прошивки");
    click_rect(app, app.flash_window().window(), app.flash_window().tab_rect(1));
    tick(app);
    check(app.flash_window().save_screenshot(o.shot_dir + "/" + o.target + "-flash-fuses.bmp"),
          "скриншот вкладки fuses/option bytes");
    app.flash_window().close();
    check(!app.flash_window().is_open(), "окно прошивки закрывается");

    press_key(app, SDLK_B, SDL_KMOD_CTRL);
    wait_idle(app);
    check(app.build_ok(), "сборка проходит после возврата настроек");

    click_rect(app, nullptr, app.layout().menu_file);
    click_popup_item(app, nullptr, app.layout().menu_file, 3); // «Новый файл»
    check(app.editor_active() && app.file_path().empty(), "пункт меню «Новый файл» открывает пустой буфер");
    app.open_file(main_c);
    check(app.file_path() == main_c, "проект возвращён: src/main.c открыт снова");

    // Tabs and the project tree: a second file, folders, drag and drop, renaming, deleting, nested sources.
    const std::string util = dir + "/src/util.c";
    const int tabs_before = app.tab_count();
    ui::Rect row;
    tick(app);
    check(tree_row(app, "src", row), "папка src есть в дереве");
    click(app, nullptr, row.x + 40.0f, row.y + 8.0f);
    click_rect(app, nullptr, app.tree().new_file_button());
    check(app.tree().editing(), "кнопка «+ Файл» начинает ввод имени");
    type_text(app, "util.c");
    press_key(app, SDLK_RETURN);
    check(file_exists(util) && app.file_path() == util, "новый файл создан в папке src и открыт");
    check(app.tab_count() == tabs_before + 1, "второй файл открыт, первый остался открытым");
    type_text(app, "int util_value(void) { return 42; }");
    check(app.editor().buf.modified(), "в новом файле можно печатать");
    g_save_answer = 1;
    press_key(app, SDLK_W, SDL_KMOD_CTRL);
    g_save_answer = 2;
    check(app.tab_count() == tabs_before && file_contains(util, "util_value"), "Ctrl+W спрашивает и сохраняет файл");

    tick(app);
    tick(app);
    check(tree_row(app, "src/util.c", row), "файл util.c виден в дереве");
    click(app, nullptr, row.x + 40.0f, row.y + 8.0f);
    check(app.file_path() == util, "клик по файлу в дереве открывает вкладку");
    press_key(app, SDLK_TAB, SDL_KMOD_CTRL);
    check(app.file_path() == main_c, "Ctrl+Tab переходит к следующей вкладке");
    press_key(app, SDLK_TAB, SDL_KMOD_CTRL | SDL_KMOD_SHIFT);
    check(app.file_path() == util, "Ctrl+Shift+Tab возвращает предыдущую вкладку");

    tick(app);
    check(tree_row(app, "src", row), "папка src на месте");
    right_click(app, row.x + 40.0f, row.y + 8.0f);
    check(app.tree().menu_open(), "правый клик по папке открывает меню");
    ui::Rect item;
    check(menu_item(app, "Новая папка", item), "в меню папки есть «Новая папка»");
    click(app, nullptr, item.x + item.w / 2.0f, item.y + item.h / 2.0f);
    check(app.tree().editing(), "«Новая папка» начинает ввод имени");
    type_text(app, "lib");
    press_key(app, SDLK_RETURN);
    check(fs::is_directory(fs::u8path(dir + "/src/lib")), "папка создана на диске");

    ui::Rect lib_row;
    tick(app);
    check(tree_row(app, "src/util.c", row) && tree_row(app, "src/lib", lib_row), "строки util.c и lib видны");
    drag(app, row.x + 40.0f, row.y + 8.0f, lib_row.x + 40.0f, lib_row.y + 8.0f);
    check(file_exists(dir + "/src/lib/util.c") && !file_exists(util), "файл перетащен в папку lib");
    check(app.file_path() == dir + "/src/lib/util.c", "вкладка перетащенного файла указывает на новое место");

    tick(app);
    check(tree_row(app, "src/lib", row), "папка lib на месте");
    click(app, nullptr, row.x + 40.0f, row.y + 8.0f);
    press_key(app, SDLK_F2);
    check(app.tree().editing(), "F2 начинает переименование");
    type_text(app, "libs");
    press_key(app, SDLK_RETURN);
    check(fs::is_directory(fs::u8path(dir + "/src/libs")) && file_exists(dir + "/src/libs/util.c"),
          "папка переименована вместе с содержимым");
    check(app.file_path() == dir + "/src/libs/util.c", "открытый файл переехал вместе с папкой");

    tick(app);
    ui::Rect libs_row;
    tick(app);
    check(tree_row(app, "src/libs", libs_row), "папка libs на месте");
    click(app, nullptr, libs_row.x + 40.0f, libs_row.y + 8.0f);
    tick(app);
    check(tree_row(app, "src/libs/util.c", row), "файл виден внутри папки libs");
    click(app, nullptr, row.x + 40.0f, row.y + 8.0f);
    g_yes_answer = true;
    press_key(app, SDLK_DELETE);
    g_yes_answer = false;
    check(!file_exists(dir + "/src/libs/util.c"), "Delete удаляет файл после подтверждения");
    check(app.file_path() != dir + "/src/libs/util.c", "вкладка удалённого файла закрыта");

    tick(app);
    check(tree_row(app, "project.ini", row), "project.ini виден в дереве");
    right_click(app, row.x + 40.0f, row.y + 8.0f);
    bool removable = false;
    for (const auto& m : app.tree().menu_rows()) removable = removable || m.label == "Удалить";
    check(app.tree().menu_open() && !removable, "project.ini нельзя удалить из дерева");
    press_key(app, SDLK_ESCAPE);
    check(!app.tree().menu_open(), "Escape закрывает меню дерева");

    { std::ofstream(dir + "/src/libs/extra.c") << "int extra_value(void) { return 1; }\n"; }
    click_rect(app, nullptr, app.layout().build);
    wait_idle(app);
    check(app.build_ok() && !find_named(build_dir + "/obj", "extra.c.o").empty(),
          "файл во вложенной папке src собирается");

    if (app.analysis().is_open()) {
        SDL_Event close_event{};
        close_event.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
        close_event.window.windowID = window_id(app.analysis().window());
        app.dispatch(close_event);
        check(!app.analysis().is_open(), "окно анализа закрывается по запросу закрытия");
    }

    std::printf("%s: %s\n", o.target.c_str(), failures == 0 ? "все проверки пройдены" : "есть ошибки");
    return failures == 0 ? 0 : 1;
}

int run_window_shots(App& app, const SelftestOptions& o) {
    const std::string prefix = o.shot_dir + "/" + o.target + "-ui-";
    tick(app);
    check(app.has_project(), "проект открыт");
    check(app.save_screenshot(prefix + "main-before-build.bmp"), "скриншот главного окна до сборки");

    click_rect(app, nullptr, app.layout().panel_monitor_tab);
    check(app.save_screenshot(prefix + "monitor-panel.bmp"), "скриншот встроенной панели монитора");
    click_rect(app, nullptr, app.layout().panel_output_tab);

    click_rect(app, nullptr, app.layout().build);
    wait_idle(app);
    tick(app);
    check(app.save_screenshot(prefix + "main-after-build.bmp"), "скриншот главного окна после сборки");

    click_rect(app, nullptr, app.layout().menu_tools);
    click_popup_item(app, nullptr, app.layout().menu_tools, 0); // «Выбор чипа...»
    tick(app);
    check(app.chip_window().is_open(), "окно выбора чипа открывается из меню");
    app.chip_window().select(o.target);
    tick(app);
    check(app.chip_window().save_screenshot(prefix + "chip-selected.bmp"), "скриншот окна выбора чипа");
    app.chip_window().close();

    click_rect(app, nullptr, app.layout().menu_tools);
    click_popup_item(app, nullptr, app.layout().menu_tools, 1); // «Найти программаторы»
    tick(app);
    check(app.probe_window().is_open(), "окно программаторов открывается из меню");
    tick(app);
    check(app.probe_window().save_screenshot(prefix + "probe.bmp"), "скриншот окна программаторов");

    click_rect(app, nullptr, app.layout().menu_tools);
    click_popup_item(app, nullptr, app.layout().menu_tools, 3); // «Монитор порта»
    tick(app);
    check(app.monitor_window().is_open(), "окно монитора открывается из меню");
    tick(app);
    check(app.monitor_window().save_screenshot(prefix + "monitor-no-port.bmp"), "скриншот окна монитора без порта");

    click_rect(app, nullptr, app.layout().menu_file);
    click_popup_item(app, nullptr, app.layout().menu_file, 7); // «Настройки...»
    tick(app);
    SettingsWindow& settings = app.settings_window();
    ui::Rect nav;
    if (settings.widget("nav:2", nav)) click_rect(app, settings.window(), nav);
    tick(app);
    settings.save_screenshot(prefix + "settings-firmware.bmp");
    if (settings.widget("nav:3", nav)) click_rect(app, settings.window(), nav);
    tick(app);
    check(settings.save_screenshot(prefix + "settings-sdk.bmp"), "скриншот настроек, вкладка SDK");

    click_rect(app, nullptr, app.layout().analysis);
    tick(app);
    check(app.analysis().is_open() && app.analysis().save_screenshot(prefix + "analysis-memory.bmp"),
          "скриншот окна анализа");

    click_rect(app, nullptr, app.layout().menu_view);
    click_popup_item(app, nullptr, app.layout().menu_view, 3); // «Периферия (SVD)»
    tick(app);
    if (app.svd_window().is_open()) {
        app.svd_window().select_peripheral("GPIOA");
        app.svd_window().select_register("DATA");
        tick(app);
        check(app.svd_window().save_screenshot(prefix + "svd-periph.bmp"), "скриншот окна периферии (SVD)");
        app.svd_window().close();
    } else {
        std::printf("%s: окно периферии не открыто (нет SVD, см. консоль)\n", o.target.c_str());
    }
    // Debugger: without a server the panel says so; then it is drawn from fixture data.
    const debug::Session& session = app.debug_session();
    press_key(app, SDLK_F5);
    const Uint64 debug_started = SDL_GetTicks();
    while ((session.state() == debug::State::Starting || session.state() == debug::State::Connecting) &&
           SDL_GetTicks() - debug_started < 60000) {
        tick(app);
        SDL_Delay(30);
    }
    tick(app);
    check(app.debug_open() && session.state() != debug::State::Halted && session.state() != debug::State::Running,
          "отладка без сервера: панель открыта, состояние «не подключено»");
    tick(app);
    check(app.save_screenshot(prefix + "debug-no-server.bmp"), "скриншот панели отладки без сервера");
    press_key(app, SDLK_F5, SDL_KMOD_SHIFT);
    tick(app);
    click_rect(app, nullptr, app.layout().menu_debug);
    click_popup_item(app, nullptr, app.layout().menu_debug, 7); // «Показать/скрыть панель»
    tick(app);
    check(!app.debug_open(), "меню «Панель отладки» скрывает панель");
    click_rect(app, nullptr, app.layout().menu_debug);
    click_popup_item(app, nullptr, app.layout().menu_debug, 7);
    tick(app);
    check(app.debug_open(), "меню «Панель отладки» открывает панель");

    app.open_file(app.project_dir() + "/src/main.c");
    const int body = main_body_line(app.editor().buf);
    app.editor().buf.set_caret(code::Pos{std::max(0, body + 1), 0}, false);
    press_key(app, SDLK_F9);
    tick(app);
    check(app.debug_spots().size() == 1, "F9 ставит точку останова на строке курсора");

    debug::Snapshot fixture;
    fixture.state = debug::State::Halted;
    fixture.reason = "breakpoint-hit";
    debug::Frame top;
    top.level = 0;
    top.func = "main";
    top.file = "main.c";
    top.line = body + 2;
    top.pc = 0x08001dec;
    debug::Frame up;
    up.level = 1;
    up.func = "Reset_Handler";
    up.pc = 0x08000100;
    fixture.frames = {top, up};
    fixture.locals = {debug::Variable{"counter", "int", "5"}, debug::Variable{"buf", "uint8_t [4]", "{0, 1, 2, 3}"}};
    fixture.console = {"Breakpoint 1 at 0x08001dec: file main.c, line " + std::to_string(body + 2) + ".",
                       "ошибка: No symbol \"ovf\" in current context."};
    app.set_debug_fixture(fixture);
    tick(app);
    tick(app);
    check(app.save_screenshot(prefix + "debug-stopped.bmp"), "скриншот панели отладки при остановке (фикстура)");
    app.debug_panel().select_tab(debug::Panel::Tab::Locals);
    tick(app);
    tick(app);
    check(app.save_screenshot(prefix + "debug-locals.bmp"), "скриншот панели отладки, переменные");
    app.debug_panel().select_tab(debug::Panel::Tab::Breakpoints);
    tick(app);
    tick(app);
    check(app.save_screenshot(prefix + "debug-breakpoints.bmp"), "скриншот панели отладки, точки останова");
    app.debug_panel().select_tab(debug::Panel::Tab::Console);
    tick(app);
    tick(app);
    check(app.save_screenshot(prefix + "debug-console.bmp"), "скриншот панели отладки, консоль");

    std::printf("%s: скриншоты сохранены в %s\n", o.target.c_str(), o.shot_dir.c_str());
    return failures == 0 ? 0 : 1;
}

} // namespace ide
