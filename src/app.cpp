#include "app.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "gui/dialogs.hpp"
#include "gui/tool_icons.hpp"
#include "gui/window_state.hpp"
#include "esp_build.hpp"
#include "json.hpp"
#include "minimal_project.hpp"
#include "project.hpp"
#include "sdk.hpp"
#include "sdk_files.hpp"
#include "search.hpp"
#include "toolchain.hpp"

namespace fs = std::filesystem;

namespace ide {

namespace {

// Only the main renderer waits for vsync. Keep background windows updated
// for asynchronous changes, but let input and expose events bypass the timer.
constexpr auto kNextDraw = "glitch.next_draw_ms";
bool needs_frame(SDL_Window* window) {
    if (!window) return false;
    const auto flags = SDL_GetWindowFlags(window);
    if (flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) return false;
    const auto props = SDL_GetWindowProperties(window);
    const auto now = static_cast<Sint64>(SDL_GetTicks());
    if (now < SDL_GetNumberProperty(props, kNextDraw, 0)) return false;
    const int idle_ms = (flags & SDL_WINDOW_INPUT_FOCUS) ? 33 : 100;
    SDL_SetNumberProperty(props, kNextDraw, now + idle_ms);
    return true;
}

constexpr float kTitleH = 34.0f;
constexpr float kStatusH = 24.0f;
constexpr float kConsoleH = 190.0f;
constexpr float kTreeW = 240.0f;
constexpr float kDebugW = 340.0f;
constexpr float kTabsH = 34.0f;
constexpr float kRowH = 22.0f;
constexpr float kCaptionW = 46.0f;
constexpr float kSplitW = 6.0f; // grab area of a splitter

std::string wrap_path(const std::string& s) {
    return "\"" + s + "\"";
}

std::string read_file(const std::string& path, bool& ok) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    ok = static_cast<bool>(in);
    if (!ok) return {};
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool is_file(const std::string& path) {
    std::error_code ec;
    return fs::is_regular_file(fs::u8path(path), ec);
}

bool is_dir(const std::string& path) {
    std::error_code ec;
    return fs::is_directory(fs::u8path(path), ec);
}

// Last two parts of a path, for the status bar.
std::string tail_path(const std::string& path) {
    const fs::path p = fs::u8path(path);
    const fs::path parent = p.parent_path().filename();
    return parent.empty() ? p.filename().u8string() : (parent / p.filename()).u8string();
}

// Cuts one console line into rows that fit max_w. The console font is monospaced, so the
// number of characters per row follows from the advance; rows break at spaces when possible
// and never inside a UTF-8 sequence.
std::vector<std::string> wrap_line(TTF_Font* font, const std::string& text, float max_w) {
    std::vector<std::string> rows;
    if (!font) return rows;
    if (text.empty()) return {std::string()};
    const float advance = std::max(1.0f, ui::text_width(font, "0"));
    const int max_chars = std::max(1, static_cast<int>((max_w + 0.5f) / advance));
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = start;
        std::size_t space = std::string::npos;
        int chars = 0;
        while (end < text.size() && chars < max_chars) {
            if (text[end] == ' ') space = end + 1;
            ++end;
            while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) ++end;
            ++chars;
        }
        if (end < text.size() && space != std::string::npos && space > start) end = space;
        std::string row = text.substr(start, end - start);
        while (!row.empty() && row.back() == ' ') row.pop_back();
        if (!row.empty()) rows.push_back(std::move(row));
        start = end;
        while (start < text.size() && text[start] == ' ') ++start;
    }
    if (rows.empty()) rows.push_back(std::string()); // keep empty lines in the log
    return rows;
}

// Source files the language server understands.
bool is_c_source(const std::string& path) {
    static const char* const ext[] = {".c", ".h", ".cpp", ".hpp", ".cc", ".cxx", ".hh", ".hxx", ".s", ".ino"};
    for (const char* e : ext) {
        const std::size_t n = std::strlen(e);
        if (path.size() > n && path.compare(path.size() - n, n, e) == 0) return true;
    }
    return false;
}

std::string language_id(const std::string& path) {
    const std::size_t dot = path.find_last_of('.');
    const std::string ext = dot == std::string::npos ? std::string() : path.substr(dot);
    return ext == ".c" ? "c" : "cpp";
}

std::string clangd_program() {
    if (const char* env = std::getenv("GLITCH_CLANGD")) {
        if (*env != '\0') {
            const std::string found = toolchain::find_program(env);
            if (!found.empty()) return found;
            std::error_code ec;
            if (fs::is_regular_file(fs::u8path(env), ec)) return env;
        }
    }
    const std::string in_path = toolchain::find_program("clangd");
    if (!in_path.empty()) return in_path;
#ifndef _WIN32
    for (const char* candidate : {"/usr/bin/clangd", "/usr/local/bin/clangd", "/usr/lib/llvm/bin/clangd"}) {
        std::error_code ec;
        if (fs::is_regular_file(fs::u8path(candidate), ec)) return candidate;
    }
#endif
    return "clangd";
}

std::string normalize_project_path(const std::string& path) {
    std::error_code ec;
    const fs::path p = fs::u8path(path);
    const fs::path canon = fs::weakly_canonical(p, ec);
    if (!ec) return canon.lexically_normal().u8string();
    return p.lexically_normal().u8string();
}

std::string dump_string_list(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) out += ',';
        out += '"';
        for (const unsigned char c : items[i]) {
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                        out += buf;
                    } else {
                        out += static_cast<char>(c);
                    }
                    break;
            }
        }
        out += '"';
    }
    out += ']';
    return out;
}

std::vector<std::string> parse_string_list(const std::string& text) {
    std::vector<std::string> out;
    json::Value v;
    std::string err;
    if (!json::parse(text, v, err) || v.type != json::Value::Type::Array) return out;
    for (const json::Value& item : v.items) {
        if (item.type == json::Value::Type::String && !item.string.empty()) out.push_back(item.string);
    }
    return out;
}

void set_render_color(SDL_Renderer* r, SDL_Color c) {
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
}

// Grouped menus, inspired by VS Code / Keil: commands are grouped by purpose instead of one flat list.
enum class MenuAction {
    NewProject, OpenProject, OpenProjectFolder, NewFile, OpenFile, Save, SaveAs, Settings, Quit,
    FindInProject, Find, Replace, ProjectReplace, GoTo, FilePicker, SymbolPicker, Back, Snippet,
    Bookmark, NextBookmark, References, Rename, Format, Signature, Fix, Hover,
    ViewAnalysis, ViewProblems, ViewMonitor, ViewSvd, ViewPins, ViewDebugPanel, ViewProjects, ViewOutput, ViewProblemsPanel, ToggleSidebar, TogglePanel,
    Build, Flash, Reset, Run, LoadSdk, ChooseSdk, InstallTools, Readiness, ExportCompileCommands,
    DebugStart, DebugPause, DebugStop, DebugBreakpoint, DebugStepOver, DebugStepInto, DebugStepOut, DebugPanel,
    Chip, Probes, FlashPanel, Libraries, SearchProject, SaveLog, CopyLog,
};

struct MenuDef {
    const char* id = "";
    const char* label = "";
    float width = 260.0f;
    std::vector<std::string> items;
    std::vector<MenuAction> actions;
};

const std::vector<MenuDef>& menus() {
    static const std::vector<MenuDef> defs = {
        {"menu_file", "Файл", 320.0f,
         {"Новый проект...", "Открыть проект...", "Открыть папку проекта", "Новый файл",
          "Открыть файл...", "Сохранить   Ctrl+S", "Сохранить как...   Ctrl+Shift+S",
          "Настройки...   Ctrl+,", "Выход"},
         {MenuAction::NewProject, MenuAction::OpenProject, MenuAction::OpenProjectFolder, MenuAction::NewFile,
          MenuAction::OpenFile, MenuAction::Save, MenuAction::SaveAs,
          MenuAction::Settings, MenuAction::Quit}},
        {"menu_edit", "Правка", 350.0f,
         {"Найти   Ctrl+F", "Заменить   Ctrl+H", "Поиск по проекту   Ctrl+Shift+F",
          "Замена по проекту   Ctrl+Shift+H", "Открыть по имени   Ctrl+P", "Функции файла   Ctrl+Shift+P",
          "К строке   Ctrl+G", "Назад   Alt+←", "Вставить сниппет   Ctrl+Alt+J",
          "Поставить / снять закладку   Ctrl+F2", "Следующая закладка   Alt+F2",
          "Все использования   Shift+F12", "Переименовать символ   F2", "Форматировать   Alt+Shift+F",
          "Параметры функции   Ctrl+Shift+Space", "Быстрая правка   Ctrl+.", "Справка о символе   Ctrl+K"},
         {MenuAction::Find, MenuAction::Replace, MenuAction::FindInProject, MenuAction::ProjectReplace,
          MenuAction::FilePicker, MenuAction::SymbolPicker, MenuAction::GoTo, MenuAction::Back,
          MenuAction::Snippet, MenuAction::Bookmark, MenuAction::NextBookmark, MenuAction::References,
          MenuAction::Rename, MenuAction::Format, MenuAction::Signature, MenuAction::Fix, MenuAction::Hover}},
        {"menu_view", "Вид", 340.0f,
         {"Анализ прошивки   Ctrl+M", "Проблемы (clangd)", "Монитор порта", "Периферия (SVD)",
          "Панель отладки", "Проекты...", "Панель: Вывод", "Панель: Проблемы",
          "Показать/скрыть боковую панель", "Показать/скрыть нижнюю панель   Ctrl+J"},
         {MenuAction::ViewAnalysis, MenuAction::ViewProblems, MenuAction::ViewMonitor, MenuAction::ViewSvd,
          MenuAction::ViewDebugPanel, MenuAction::ViewProjects, MenuAction::ViewOutput, MenuAction::ViewProblemsPanel,
          MenuAction::ToggleSidebar, MenuAction::TogglePanel}},
        {"menu_build", "Сборка", 340.0f,
         {"Собрать   Ctrl+B", "Прошить   Ctrl+Shift+B", "Сбросить   Ctrl+Shift+R",
          "Запустить   Ctrl+Shift+G", "Загрузить SDK", "Выбрать папку SDK...",
          "Установить инструменты", "Проверка готовности...", "Экспорт compile_commands.json"},
         {MenuAction::Build, MenuAction::Flash, MenuAction::Reset, MenuAction::Run, MenuAction::LoadSdk,
          MenuAction::ChooseSdk, MenuAction::InstallTools, MenuAction::Readiness, MenuAction::ExportCompileCommands}},
        {"menu_debug", "Отладка", 360.0f,
         {"Пуск / продолжить   F5", "Пауза   F6", "Остановить   Shift+F5",
          "Точка останова   F9", "Шаг с обходом   F10", "Шаг с заходом   F11",
          "Шаг с выходом   Shift+F11", "Показать/скрыть панель"},
         {MenuAction::DebugStart, MenuAction::DebugPause, MenuAction::DebugStop, MenuAction::DebugBreakpoint,
          MenuAction::DebugStepOver, MenuAction::DebugStepInto, MenuAction::DebugStepOut, MenuAction::DebugPanel}},
        {"menu_tools", "Инструменты", 320.0f,
         {"Выбор чипа...", "Найти программаторы", "Прошивка...", "Монитор порта",
          "Пины...", "Библиотеки...", "Сохранить лог...", "Копировать лог"},
         {MenuAction::Chip, MenuAction::Probes, MenuAction::FlashPanel, MenuAction::ViewMonitor,
          MenuAction::ViewPins, MenuAction::Libraries, MenuAction::SaveLog, MenuAction::CopyLog}},
    };
    return defs;
}

} // namespace

App::App(Options options) : opts_(std::move(options)) {
    hooks_.ask_yes_no = [](const std::string& question) { return dialogs::ask_yes_no("Glitch IDE", question); };
    hooks_.ask_save_changes = [](const std::string& name) { return dialogs::ask_save_changes(name); };
    hooks_.select_folder = [](const std::string& title) { return dialogs::select_folder(title); };
    hooks_.open_file = []() { return dialogs::open_any_file(); };
    hooks_.save_file_as = [](const std::string& name) {
        return dialogs::save_export(name, "*.c", "Исходный код (*.c)");
    };
}

bool App::init() {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return false;
    }
    if (!TTF_Init()) {
        std::fprintf(stderr, "TTF_Init: %s\n", SDL_GetError());
        return false;
    }
    if (opts_.data_dir.empty()) {
        if (char* pref = SDL_GetPrefPath("GlitchIDE", "glitch-ide")) {
            opts_.data_dir = pref;
            SDL_free(pref);
        }
    }
    std::error_code ec;
    fs::create_directories(fs::u8path(opts_.data_dir), ec);
    tools::set_root((fs::u8path(opts_.data_dir) / "tools").u8string());
    std::string manifest_error;
    if (!tools::load_manifest(opts_.repo + "/tools/manifest.json", manifest_error)) add_line(manifest_error, Kind::Err);
    settings_.set_path((fs::u8path(opts_.data_dir) / "settings.ini").u8string());
    settings_.load();
    light_ = settings_.get("theme") == "light";
    monitor_window_.set_timestamps(settings_.get("monitor.timestamps", "0") == "1");
    monitor_window_.set_auto_reconnect(settings_.get("monitor.auto_reconnect", "1") != "0");
    try {
        console_limit_ = std::clamp(std::stoi(settings_.get("ui.console_lines", "4000")), 100, 100000);
    } catch (...) {
        console_limit_ = 4000;
    }
    try {
        tree_w_ = std::clamp(std::stof(settings_.get("ui.tree_w", "240")), 160.0f, 640.0f);
        console_h_ = std::clamp(std::stof(settings_.get("ui.console_h", "190")), 80.0f, 900.0f);
    } catch (...) {
        tree_w_ = 240.0f;
        console_h_ = 190.0f;
    }

    window_ = SDL_CreateWindow("Glitch IDE", width_, height_,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) {
        std::fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return false;
    }
    SDL_SetWindowBordered(window_, false);
    SDL_SetWindowMinimumSize(window_, 720, 460);
    SDL_SetWindowHitTest(window_, hit_test, this);
    restore_geometry();

    renderer_ = SDL_CreateRenderer(window_, nullptr);
    if (!renderer_) {
        std::fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
        return false;
    }
    auto logo_path = fs::u8path(opts_.repo) / "glitch-ide.png";
    std::error_code logo_error;
    if (!fs::is_regular_file(logo_path, logo_error))
        logo_path = fs::u8path(opts_.repo) / "packaging/glitch-ide.png";
    if (SDL_Surface* logo = SDL_LoadPNG(logo_path.u8string().c_str())) {
        SDL_SetWindowIcon(window_, logo);
        // The renderer owns the texture until shutdown.
        if (auto* texture = SDL_CreateTextureFromSurface(renderer_, logo)) {
            SDL_SetPointerProperty(SDL_GetRendererProperties(renderer_), "glitch.logo", texture);
        }
        SDL_DestroySurface(logo);
    }
    SDL_SetRenderVSync(renderer_, 1);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    cursor_h_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_EW_RESIZE);
    cursor_v_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_NS_RESIZE);
    SDL_StartTextInput(window_);

    const std::string fonts = opts_.repo + "/fonts";
    if (!fontbook_.init(fonts)) {
        std::fprintf(stderr, "Шрифты не загружены из %s\n", fonts.c_str());
        return false;
    }
    fonts_.regular = fontbook_.get(md::Family::Sans, false, false, 15.0f);
    fonts_.bold = fontbook_.get(md::Family::Sans, true, false, 15.0f);
    fonts_.italic = fontbook_.get(md::Family::Sans, false, true, 15.0f);
    fonts_.bold_italic = fontbook_.get(md::Family::Sans, true, true, 15.0f);
    fonts_.strike = fontbook_.get(md::Family::Sans, false, false, 15.0f, true);
    fonts_.mono = fontbook_.get(md::Family::Mono, false, false, 15.0f);
    ui_.renderer = renderer_;
    ui_.scroll_lists = true;
    ui_.fonts = &fonts_;
    ui_.palette = light_ ? ui::light_palette() : ui::dark_palette();
    idle_editor_.set_font(fonts_.mono);

    std::string index_error;
    index_.clear();
    if (!target::read_index(opts_.repo + "/targets", index_, index_error)) {
        add_line(index_error, Kind::Err);
    }
    targets_.clear();
    for (const target::IndexEntry& e : index_) targets_.push_back(e.name);
    if (targets_.empty()) add_line("В targets/ нет описаний целей", Kind::Err);

    if (!opts_.open.empty()) {
        if (is_file(opts_.open) && !is_file(opts_.open + "/project.ini")) {
            open_file(opts_.open);
        } else {
            open_project(opts_.open);
        }
    } else if (settings_.get("ui.open_last", "0") == "1") {
        const std::string last = settings_.get("last_project");
        if (!last.empty() && is_file(last + "/project.ini")) {
            open_project(last);
        } else {
            open_start_window();
        }
    } else {
        open_start_window();
    }
    if (!opts_.sdk.empty() && !targets_.empty()) {
        set_sdk(has_project() ? project_target_ : targets_[target_index_], opts_.sdk);
    }
    recover_tabs();
    update_title();
    return true;
}

void App::shutdown() {
    if (quit_) for (auto& tab : tabs_) drop_recovery(tab);
    if (busy()) {
        task_.cancel();
        if (!task_.wait_for(2000)) task_.detach();
    }
    task_.wait();
    lsp_stop();
    analysis_.close();
    settings_window_.close();
    probe_window_.close();
    readiness_window_.close();
    library_window_.close();
    search_window_.close();
    start_window_.close();
    flash_window_.close();
    monitor_window_.close();
    pinout_window_.close();
    chip_window_.close();
    svd_window_.close();
    problems_window_.close();
    debug_.stop();
    save_geometry();
    save_settings();
    if (cursor_h_) SDL_DestroyCursor(cursor_h_);
    if (cursor_v_) SDL_DestroyCursor(cursor_v_);
    cursor_h_ = cursor_v_ = nullptr;
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    fontbook_.clear();
    TTF_Quit();
    SDL_Quit();
}

SDL_HitTestResult App::hit_test(SDL_Window* win, const SDL_Point* point, void* data) {
    const App& app = *static_cast<const App*>(data);
    const float x = static_cast<float>(point->x);
    const float y = static_cast<float>(point->y);
    const float w = static_cast<float>(app.width_);
    const float h = static_cast<float>(app.height_);

    if (y < kTitleH) {
        const ui::Rect controls[] = {
            app.layout_.menu_file, app.layout_.menu_edit, app.layout_.menu_view, app.layout_.menu_build,
            app.layout_.menu_debug, app.layout_.menu_tools,
            app.layout_.target, app.layout_.config, app.layout_.build, app.layout_.flash,
            app.layout_.analysis, app.layout_.settings, app.layout_.theme,
            app.layout_.caption[0], app.layout_.caption[1], app.layout_.caption[2]};
        for (const ui::Rect& r : controls) {
            if (ui::contains(r, x, y)) return SDL_HITTEST_NORMAL;
        }
    }
    if (!(SDL_GetWindowFlags(win) & SDL_WINDOW_MAXIMIZED)) {
        const float grip = 6.0f;
        const bool left = x < grip;
        const bool right = x >= w - grip;
        const bool top = y < grip;
        const bool bottom = y >= h - grip;
        if (top && left) return SDL_HITTEST_RESIZE_TOPLEFT;
        if (top && right) return SDL_HITTEST_RESIZE_TOPRIGHT;
        if (bottom && left) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
        if (bottom && right) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
        if (left) return SDL_HITTEST_RESIZE_LEFT;
        if (right) return SDL_HITTEST_RESIZE_RIGHT;
        if (top) return SDL_HITTEST_RESIZE_TOP;
        if (bottom) return SDL_HITTEST_RESIZE_BOTTOM;
    }
    return y < kTitleH ? SDL_HITTEST_DRAGGABLE : SDL_HITTEST_NORMAL;
}

void App::restore_geometry() {
    if (settings_.get("win.w").empty()) return;
    winstate::Geometry g;
    try {
        g.x = std::stoi(settings_.get("win.x"));
        g.y = std::stoi(settings_.get("win.y"));
        g.w = std::stoi(settings_.get("win.w"));
        g.h = std::stoi(settings_.get("win.h"));
    } catch (...) {
        return;
    }
    g.has_rect = true;
    g.maximized = settings_.get("win.max") == "1";
    if (winstate::usable(g)) {
        winstate::apply(window_, g);
        width_ = g.w;
        height_ = g.h;
    }
}

void App::save_geometry() {
    winstate::Geometry g;
    if (!winstate::read(window_, g) || !g.has_rect) return;
    settings_.set("win.x", std::to_string(g.x));
    settings_.set("win.y", std::to_string(g.y));
    settings_.set("win.w", std::to_string(g.w));
    settings_.set("win.h", std::to_string(g.h));
    settings_.set("win.max", g.maximized ? "1" : "0");
}

void App::save_settings() {
    settings_.set("ui.tree_w", std::to_string(static_cast<int>(std::lround(tree_w_))));
    settings_.set("ui.console_h", std::to_string(static_cast<int>(std::lround(console_h_))));
    settings_.set("monitor.timestamps", monitor_window_.timestamps() ? "1" : "0");
    settings_.set("monitor.auto_reconnect", monitor_window_.auto_reconnect() ? "1" : "0");
    settings_.save();
}

void App::update_title() {
    std::string title = "Glitch IDE";
    if (!project_name_.empty()) {
        title += " - " + project_name_;

    }
    if (editor_active()) {
        const std::string path = file_path();
        title += " - " + (path.empty() ? std::string("без имени") : fs::u8path(path).filename().u8string());
        if (current_editor().buf.modified()) title += " *";
    }
    SDL_SetWindowTitle(window_, title.c_str());
}

bool App::in_project(const std::string& path) const {
    return has_project() && path.rfind(project_dir_ + "/", 0) == 0;
}

std::string App::rel_path(const std::string& path) const {
    if (in_project(path)) return path.substr(project_dir_.size() + 1);
    return path;
}

std::string App::sdk_for(const std::string& name) const {
    return settings_.get("sdk." + name);
}

namespace {

// The folder of the compiler from tools/manifest.json when the target names it and it is installed, otherwise `settings_dir`.
std::string compiler_dir(const target::Target& t, const std::string& settings_dir) {
    if (!t.compiler_tool.empty()) {
        const std::string own = tools::find(t.compiler_tool);
        if (!own.empty()) return fs::path(own).parent_path().u8string();
    }
    return settings_dir;
}

} // namespace

std::string App::toolchain_dir(const std::string& prefix) const {
    return settings_.get("toolchain." + toolchain::prefix_id(prefix) + ".dir");
}

std::vector<std::string> App::console_text() const {
    std::vector<std::string> out;
    for (const Line& line : console_) out.push_back(line.text);
    return out;
}

void App::save_console_log() {
    const std::string path = dialogs::save_export("glitch-ide.log", "*.log;*.txt", "Лог (*.log, *.txt)");
    if (path.empty()) return;
    std::ofstream out(fs::u8path(path), std::ios::binary);
    if (!out) {
        add_line("Не удалось сохранить лог: " + path, Kind::Err);
        return;
    }
    const auto lines = console_text();
    for (std::size_t i = 0; i < lines.size(); ++i) {
        out << lines[i];
        if (i + 1 < lines.size()) out << '\n';
    }
    out.flush();
    if (!out.good()) {
        add_line("Ошибка записи лога: " + path, Kind::Err);
        return;
    }
    add_line("Лог сохранён: " + path, Kind::Ok);
}

void App::copy_console_log() {
    const auto lines = console_text();
    std::string text;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        text += lines[i];
        if (i + 1 < lines.size()) text += '\n';
    }
    if (!SDL_SetClipboardText(text.c_str())) {
        const char* err = SDL_GetError();
        add_line(std::string("Не удалось скопировать лог: ") + (err && *err ? err : "неизвестная ошибка"), Kind::Err);
        return;
    }
    add_line("Лог скопирован в буфер обмена", Kind::Ok);
}

void App::export_compile_commands() {
    if (!has_project()) {
        add_line("Откройте проект, чтобы экспортировать compile_commands.json", Kind::Warn);
        return;
    }
    target::Target t;
    if (!load_project_target(t)) return;
    std::string error;
    builder::Request req;
    req.target = t;
    req.sdk_root = build_sdk(t);
    req.target_dir = target_dir(t.name);
    req.project_dir = project_dir_;
    req.project_linker = project_linker_;
    req.out_dir = project_dir_ + "/build/" + project_target_;
    req.options = build_options(t);
    const std::vector<compile_db::Unit> units = builder::compile_units(req, error);
    if (!error.empty()) {
        add_line("compile_commands.json: " + error, Kind::Err);
        return;
    }
    const fs::path out = fs::u8path(project_dir_) / "compile_commands.json";
    if (!compile_db::write_file(out.u8string(), units, error)) {
        add_line("compile_commands.json: " + error, Kind::Err);
        return;
    }
    add_line("Экспортирован compile_commands.json: " + out.u8string() + " (" + std::to_string(units.size()) + " ед.)", Kind::Ok);
}

static bool compiler_download_available(const target::Target& t) {
    if (target::download_for_this_os(t)) return true;
    for (const auto& tool : tools::manifest())
        if (tool.name == t.compiler_tool && tool.platform == tools::host_platform()) return true;
    return false;
}

void App::open_project_folder() {
    if (!has_project()) {
        add_line("Откройте проект", Kind::Warn);
        return;
    }
    const std::string path = project_dir_;
#ifdef _WIN32
    job::run_argv({"explorer.exe", path}, [](const std::string&) {});
#else
    job::run_argv({"xdg-open", path}, [](const std::string&) {});
#endif
}

void App::add_line(const std::string& text, Kind kind, bool has_diag, const diag::Diagnostic& d) {
    // Tabs and control characters have no glyph in the console font. The line is kept whole
    // here: cutting it to the width of the panel happens in draw_console.
    std::string clean;
    for (char c : text) {
        if (c == '\t') clean += "    ";
        else if (c == '\r' || (static_cast<unsigned char>(c) < 0x20)) continue; // control characters have no glyph
        else clean += c;
    }
    Line line;
    line.text = std::move(clean);
    line.kind = kind;
    line.has_diag = has_diag;
    line.diag = d;
    console_.push_back(std::move(line));
    if (console_.size() > static_cast<std::size_t>(console_limit_)) {
        const std::size_t dropped = console_.size() - static_cast<std::size_t>(console_limit_);
        console_.erase(console_.begin(), console_.begin() + static_cast<long>(dropped));
        // The log is counted from its top: keep a scrolled-up view on the same lines.
        if (!console_follow_) console_offset_ = std::max(0, console_offset_ - static_cast<int>(dropped));
    }
    console_rows_dirty_ = true;
}

bool App::load_project_target(target::Target& t) {
    std::string error;
    if (!target::load(target_file(project_target_), t, error)) {
        add_line(error, Kind::Err);
        return false;
    }
    return true;
}

std::vector<std::string> App::recent_projects() const {
    std::vector<std::string> items = parse_string_list(settings_.get("recent_projects"));
    const std::string last = settings_.get("last_project");
    if (items.empty() && !last.empty()) items.push_back(last);
    std::vector<std::string> out;
    for (const std::string& item : items) {
        if (item.empty()) continue;
        const std::string n = normalize_project_path(item);
        bool seen = false;
        for (const std::string& q : out) {
            if (q == n) { seen = true; break; }
        }
        if (!seen) out.push_back(n);
    }
    return out;
}

void App::remember_project(const std::string& dir) {
    const std::string n = normalize_project_path(dir);
    if (n.empty()) return;
    std::vector<std::string> items = recent_projects();
    items.erase(std::remove(items.begin(), items.end(), n), items.end());
    items.insert(items.begin(), n);
    if (items.size() > 20) items.resize(20);
    settings_.set("recent_projects", dump_string_list(items));
    settings_.set("last_project", n);
}

void App::forget_recent_project(const std::string& dir) {
    const std::string n = normalize_project_path(dir);
    std::vector<std::string> items = recent_projects();
    items.erase(std::remove(items.begin(), items.end(), n), items.end());
    settings_.set("recent_projects", dump_string_list(items));
    settings_.set("last_project", items.empty() ? std::string() : items.front());
    save_settings();
    refresh_start_window();
}

void App::invalidate_build() {
    build_invalidated_ = true;
    last_build_ok_ = false;
    pending_build_ = pending_flash_ = false;
    build_result_.reset();
    has_report_ = has_disasm_ = false;
    diags_.clear();
    build_log_.clear();
    if (analysis_.is_open()) analysis_.close();
}

bool App::project_dirty() const {
    for (const auto& tab : tabs_)
        if (in_project(tab.path) && tab.editor->buf.modified()) return true;
    return false;
}

std::map<std::string, std::int64_t> App::source_times() const {
    std::map<std::string, std::int64_t> result;
    for (const auto& entry : project::scan(project_dir_)) {
        if (entry.dir) continue;
        std::error_code ec;
        const auto stamp = fs::last_write_time(fs::u8path(project_dir_) / fs::u8path(entry.rel), ec);
        if (!ec) result[entry.rel] = stamp.time_since_epoch().count();
    }
    return result;
}

void App::check_external_files() {
    for (auto& tab : tabs_) {
        if (tab.path.empty()) continue;
        editor_files::Contents disk;
        std::string error;
        if (!editor_files::read(tab.path, disk, error)) {
            add_line("Ошибка чтения " + tab.path + ": " + error, Kind::Warn);
            continue;
        }
        if (disk) tab.missing_notified = false;
        if (disk == tab.baseline) { tab.ignored_external.reset(); continue; }
        if (!disk) {
            if (!tab.missing_notified) add_line("Файл удалён или перемещён: " + tab.path, Kind::Warn);
            tab.missing_notified = true;
            tab.ignored_external.reset();
            if (!tab.editor->buf.modified()) tab.editor->buf.mark_modified();
            continue;
        }
        if (disk == tab.ignored_external) continue;
        auto& ed = *tab.editor;
        if (ed.buf.file_text() != *disk) {
            const std::string question = "Файл изменён извне: " + tab.path +
                (ed.buf.modified() ? "\nОтбросить локальные правки и перечитать файл?" : "\nПеречитать файл?");
            if (!hooks_.ask_yes_no(question)) {
                if (!ed.buf.modified()) ed.buf.mark_modified();
                tab.ignored_external = std::move(disk);
                continue;
            }
            const auto caret = ed.buf.caret();
            ed.hide_completions();
            ed.clear_hover();
            ed.buf.load(*disk);
            ed.buf.set_caret(caret,false);
            ed.reveal();
        }
        ed.buf.mark_saved();
        tab.baseline = std::move(disk);
        tab.ignored_external.reset();
        drop_recovery(tab);
    }
    update_title();
}

bool App::open_project(const std::string& dir_in) {
    std::error_code dir_error;
    auto absolute_dir = fs::absolute(fs::u8path(dir_in), dir_error).lexically_normal();
    if (dir_error || dir_in.empty()) return false;
    if (!absolute_dir.has_filename()) absolute_dir = absolute_dir.parent_path();
    const std::string dir = absolute_dir.generic_u8string();
    project::Info info;
    std::string error;
    if (!project::read(dir, info, error)) {
        // Allow opening an existing ESP-IDF project folder (no project.ini).
        const bool has_cmake = is_file(dir + "/CMakeLists.txt");
        const bool has_main = is_dir(dir + "/main") || is_dir(dir + "/src");
        if (has_cmake && has_main) {
            info.dir = dir;
            info.name = fs::u8path(dir).filename().u8string();
            info.target = targets_.empty() ? std::string() : targets_[0];
            // persist project.ini so next open is normal
            project::write(info, error);
        } else {
            add_line(error, Kind::Err);
            return false;
        }
    }
    const auto it = std::find(targets_.begin(), targets_.end(), info.target);
    if (it == targets_.end()) {
        add_line("Цель проекта «" + info.target + "» не найдена в targets/", Kind::Err);
        return false;
    }
    if (!confirm_all_tabs()) return false;
    lsp_stop();
    for (auto& tab : tabs_) drop_recovery(tab);
    invalidate_build();
    reset_navigation();
    pinout_window_.close();
    project_dir_ = dir;
    project_name_ = info.name;
    project_target_ = info.target;
    project_linker_ = info.linker;
    local_sdk_ = info.local_sdk;
    local_sdk_ready_ = local_sdk_ && is_file(dir + "/sdk/" + info.target + "/sdk.lock");
    project_env_ = info.env.empty() ? "debug" : info.env;
    project_envs_ = info.envs;
    target_index_ = static_cast<int>(it - targets_.begin());
    tabs_.clear();
    active_tab_ = -1;
    tabs_scroll_ = 0.0f;
    tree_ = ProjectTree{};
    refresh_tree();
    report_ = analysis::Report{};
    has_report_ = false;
    has_disasm_ = false;
    disasm_ = analysis::Disassembly{};
    if (analysis_.is_open()) analysis_.close();
    last_build_ok_ = false;
    diags_.clear();
    build_result_.reset();
    remember_project(dir);
    save_settings();
    refresh_start_window();
    if (start_window_.is_open()) start_window_.close();
    {
        std::string lib_err;
        std::vector<library::Library> libs;
        if (!library::load(project_dir_, libs, lib_err) && !lib_err.empty()) {
            add_line("libraries.json: " + lib_err, Kind::Warn);
        }
    }
    add_line("Проект «" + info.name + "», цель " + info.target + ", конфигурация " + project_env_, Kind::Info);
    refresh_library_window();
    project_pinout_ = pinout::Pinout{};
    project_pinout_.target = project_target_;
    update_title();

    const std::string candidates[] = {dir + "/src/main.c", dir + "/src/main.cpp", dir + "/main/main.c", dir + "/main/main.cpp", dir + "/main/app_main.c"};
    for (const auto& c : candidates) { if (is_file(c)) { open_file(c); break; } }
    return true;
}

namespace {

bool copy_template_dir(const fs::path& from, const fs::path& to, std::string& error, bool bundled = false) {
    std::error_code ec;
    if (!fs::exists(from, ec) || !fs::is_directory(from, ec)) {
        error = "шаблон не найден: " + from.u8string();
        return false;
    }
    fs::create_directories(to, ec);
    if (ec) { error = "не создана папка проекта: " + ec.message(); return false; }
    for (auto it = fs::recursive_directory_iterator(from, ec), end = fs::recursive_directory_iterator(); it != end && !ec; it.increment(ec)) {
        const fs::path rel = fs::relative(it->path(), from, ec);
        if (ec) { error = ec.message(); return false; }
        if (bundled && (rel == "src/pin_config.c" || rel == "include/pin_config.h")) continue;
        const fs::path dst = to / rel;
        if (it->is_directory(ec)) {
            fs::create_directories(dst, ec);
            if (ec) { error = "не создана папка " + dst.u8string() + ": " + ec.message(); return false; }
        } else if (it->is_regular_file(ec)) {
            fs::create_directories(dst.parent_path(), ec);
            fs::copy_file(it->path(), dst, fs::copy_options::none, ec);
            if (ec) { error = "не скопирован файл шаблона " + it->path().u8string() + ": " + ec.message(); return false; }
        }
    }
    if (ec) { error = ec.message(); return false; }
    return true;
}

} // namespace

bool App::create_project(const std::string& dir) {
    if (targets_.empty()) return false;
    if (is_file(dir + "/project.ini")) {
        add_line("В этой папке уже есть проект", Kind::Err);
        return false;
    }
    std::error_code ec;
    fs::create_directories(fs::u8path(dir), ec);
    if (ec) {
        add_line("Не создана папка проекта: " + ec.message(), Kind::Err);
        return false;
    }

    if (fs::is_symlink(fs::u8path(dir) / ".glitch", ec)) {
        add_line("Создание отменено: .glitch является ссылкой", Kind::Err);
        return false;
    }
    for (const char* reserved : {"project.ini", "src", "include", ".glitch/generated", "sdk", "ld", "pinout.json"}) {
        const auto path = fs::u8path(dir) / reserved;
        if (fs::is_symlink(path, ec) || (fs::exists(path, ec) &&
            (!fs::is_directory(path, ec) || !fs::is_empty(path, ec)))) {
            add_line("Создание отменено, путь уже занят: " + path.u8string(), Kind::Err);
            return false;
        }
    }
    target::Target t;
    std::string terror;
    const bool loaded = target::load(target_file(targets_[target_index_]), t, terror);
    const bool esp = loaded && t.engine == "esp-idf";

    bool templated = false;
    // 1) Repo template by family/id (own templates; preferred).
    if (loaded) {
        std::vector<std::string> candidates;
        candidates.push_back(opts_.repo + "/templates/" + t.name);
        candidates.push_back(opts_.repo + "/templates/" + t.id);
        if (!t.template_name.empty()) candidates.push_back(opts_.repo + "/templates/" + t.template_name);
        for (const std::string& c : candidates) {
            const fs::path src = fs::u8path(c);
            if (!fs::is_directory(src, ec)) continue;
            std::string cerr;
            if (!copy_template_dir(src, fs::u8path(dir), cerr, true)) {
                add_line(cerr, Kind::Err);
                return false;
            }
            fs::create_directories(fs::u8path(dir) / "src/generated", ec);
            if (ec || !pinout::generate(t, {}, dir, cerr)) {
                add_line(ec ? ec.message() : cerr, Kind::Err);
                return false;
            }
            templated = true;
            add_line("Шаблон: " + src.filename().u8string(), Kind::Info);
            break;
        }
    }

    // 2) SDK template (fallback: template inside fetched SDK).
    if (!templated && loaded && !t.sdk.kind.empty() && !t.sdk.root.empty() && t.sdk.root != ".") {
        const std::string sdk_root = sdk_for(t.name);
        if (!sdk_root.empty()) {
            const fs::path src = fs::u8path(sdk_root) / fs::u8path(t.sdk.root);
            if (fs::is_directory(src, ec)) {
                std::string cerr;
                if (!copy_template_dir(src, fs::u8path(dir), cerr)) {
                    add_line(cerr, Kind::Err);
                    return false;
                }
                templated = true;
                add_line("Шаблон скопирован из SDK: " + src.u8string(), Kind::Info);
            }
        }
    }

    // 3) Built-in fallback. A Cortex-M target gets its own startup and linker script, generated from its memory map.
    std::string project_linker;
    if (!templated && loaded && minimal_project::supports(t)) {
        std::string gen_error;
        if (!minimal_project::write(t, dir, gen_error)) {
            add_line(gen_error, Kind::Err);
            return false;
        }
        project_linker = minimal_project::linker_path(t);
        add_line("Каркас без шаблона: src/startup.c и " + project_linker + " по памяти цели", Kind::Info);
    } else if (!templated) {
        fs::create_directories(fs::u8path(dir) / "src", ec);
        if (ec) {
            add_line("Не создана папка проекта: " + ec.message(), Kind::Err);
            return false;
        }
        std::ofstream main_c(fs::u8path(dir) / "src" / "main.c", std::ios::binary | std::ios::trunc);
        if (!main_c) {
            add_line("Не записан src/main.c", Kind::Err);
            return false;
        }
        if (esp) {
            main_c << "/* Точка входа ESP-IDF: app_main вызывается загрузчиком из main(). */\n"
                      "#include <stdio.h>\n"
                      "\n"
                      "void app_main(void)\n"
                      "{\n"
                      "    printf(\"hello from glitch\\n\");\n"
                      "}\n";
        } else {
            main_c << minimal_project::main_source();
        }
        if (esp) {
            std::ofstream cmake(fs::u8path(dir) / "src" / "CMakeLists.txt", std::ios::binary | std::ios::trunc);
            if (!cmake) {
                add_line("Не записан src/CMakeLists.txt", Kind::Err);
                return false;
            }
            cmake << "idf_component_register(SRCS \"main.c\" INCLUDE_DIRS \".\")\n";
        }
    }

    std::string error;
    fs::create_directories(fs::u8path(dir) / "src/generated", ec);
    if (ec) { add_line(ec.message(), Kind::Err); return false; }
    if (!project::make_folders(dir, error)) {
        add_line(error, Kind::Err);
        return false;
    }
    project::Info info;
    info.dir = dir;
    info.name = fs::u8path(dir).filename().u8string();
    info.target = targets_[target_index_];
    info.linker = project_linker;
    info.local_sdk = loaded;
    if (!project::write(info, error)) {
        add_line(error, Kind::Err);
        return false;
    }
    add_line("Проект создан: " + dir, Kind::Ok);
    if (!open_project(dir)) return false;
    if (loaded) prepare_sdk(t);
    return true;
}

namespace {

std::string rel_parent(const std::string& rel) {
    const auto slash = rel.rfind('/');
    return slash == std::string::npos ? std::string() : rel.substr(0, slash);
}

std::string rel_base(const std::string& rel) {
    const auto slash = rel.rfind('/');
    return slash == std::string::npos ? rel : rel.substr(slash + 1);
}

} // namespace

code::Editor& App::current_editor() {
    return active_tab_ >= 0 ? *tabs_[active_tab_].editor : idle_editor_;
}

std::unique_ptr<code::Editor> App::make_editor() const {
    auto editor = std::make_unique<code::Editor>();
    editor->set_font(fonts_.mono);
    editor->set_viewport(layout_.editor);
    return editor;
}

int App::tab_index(const std::string& path) const {
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        if (editor_files::same_file(tabs_[i].path, path)) return static_cast<int>(i);
    }
    return -1;
}

std::string App::tab_name(int index) const {
    const std::string& path = tabs_[index].path;
    if (path.empty() && !tabs_[index].recovered_from.empty())
        return fs::u8path(tabs_[index].recovered_from).filename().u8string() + " (восстановлено)";
    return path.empty() ? std::string("без имени") : fs::u8path(path).filename().u8string();
}

// The file name, with its folder when another open tab has the same name.
std::string App::tab_label(int index) const {
    const std::string name = tab_name(index);
    const std::string& path = tabs_[index].path;
    if (path.empty()) return name;
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        if (static_cast<int>(i) == index || tabs_[i].path.empty()) continue;
        if (fs::u8path(tabs_[i].path).filename().u8string() == name) {
            return fs::u8path(path).parent_path().filename().u8string() + "/" + name;
        }
    }
    return name;
}

float App::tab_width(int index) const {
    const float text = ui::text_width(fonts_.regular, tab_label(index));
    const float dot = tabs_[index].editor->buf.modified() ? 14.0f : 0.0f;
    return std::clamp(text + dot + 65.0f, 120.0f, 240.0f);
}

void App::ensure_tab_visible(int index) {
    float left = 0.0f;
    for (int i = 0; i < index; ++i) left += tab_width(i) + 2.0f;
    const float w = tab_width(index);
    const float view = layout_.tabs.w - 8.0f;
    if (left < tabs_scroll_) tabs_scroll_ = left;
    if (left + w > tabs_scroll_ + view) tabs_scroll_ = left + w - view;
    tabs_scroll_ = std::max(0.0f, tabs_scroll_);
}

void App::activate_tab(int index) {
    if (index < 0 || index >= static_cast<int>(tabs_.size())) return;
    active_tab_ = index;
    code::Editor& editor = *tabs_[index].editor;
    editor.set_viewport(layout_.editor);
    editor.reveal();
    ensure_tab_visible(index);
    if (!tabs_[index].vendor.empty()) {
        tree_.select("sdk/" + tabs_[index].vendor);
    } else if (in_project(tabs_[index].path)) {
        tree_.select(rel_path(tabs_[index].path));
    }
    update_title();
    if (lsp_started_) lsp_sync_file();
}

bool App::close_tab(int index) {
    if (index < 0 || index >= static_cast<int>(tabs_.size())) return false;
    if (tabs_[index].editor->buf.modified()) {
        const int answer = hooks_.ask_save_changes(tab_name(index));
        if (answer == 0) return false;
        if (answer == 1 && !save_tab(index)) return false;
    }
    lsp_close(tabs_[index].path);
    drop_recovery(tabs_[index]);
    tabs_.erase(tabs_.begin() + index);
    if (tabs_.empty()) {
        active_tab_ = -1;
        update_title();
        return true;
    }
    if (active_tab_ > index) {
        --active_tab_;
    } else if (active_tab_ == index) {
        active_tab_ = std::min(index, static_cast<int>(tabs_.size()) - 1);
    }
    activate_tab(active_tab_);
    return true;
}

namespace {
enum Conflict { Cancel, Overwrite, Copy, Reload };

int resolve_conflict(SDL_Window* window, const std::string& path, bool exists) {
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, Cancel, "Отмена"},
        {0, Copy, "Сохранить копию…"},
        {0, Overwrite, exists ? "Перезаписать" : "Создать заново"},
        {0, Reload, "Отбросить правки и перечитать"}
    };
    const std::string message = path + (exists ? "\nФайл изменён другой программой." : "\nФайл удалён или перемещён.");
    const SDL_MessageBoxData dialog{SDL_MESSAGEBOX_WARNING, window, "Конфликт сохранения", message.c_str(),
                                    exists ? 4 : 3, buttons, nullptr};
    int choice = Cancel;
    return SDL_ShowMessageBox(&dialog, &choice) ? choice : Cancel;
}
} // namespace

bool App::save_tab(int index, SaveMode mode) {
    Tab& tab = tabs_[index];
    auto& buffer = tab.editor->buf;
    std::string path = tab.path;
    if (path.empty() || mode == SaveMode::As || mode == SaveMode::Copy) {
        const auto& original = path.empty() ? tab.recovered_from : path;
        path = hooks_.save_file_as(original.empty() ? "untitled.c" : fs::u8path(original).filename().u8string());
        if (path.empty()) return false;
    } else if (!tab.vendor.empty()) {
        if (!copy_sdk_tab(index)) return false;
        path = tab.path;
    }
    const int other = tab_index(path);
    if (other >= 0 && other != index) {
        add_line("Файл уже открыт в другой вкладке: " + path, Kind::Warn);
        return false;
    }
    const bool original = editor_files::same_file(path, tab.path);
    if (original && (mode == SaveMode::Copy || !tab.vendor.empty())) {
        add_line("Укажите другой путь для копии: " + path, Kind::Warn);
        return false;
    }
    std::string error;
    editor_files::Contents current;
    if (!editor_files::read(path, current, error)) {
        add_line("Не удалось проверить файл: " + path + " " + error, Kind::Err);
        return false;
    }
    const std::string bytes = buffer.file_text();
    if (current != bytes && original && current != tab.baseline) {
        add_line("Файл изменён или удалён извне: " + path + ". Проверьте изменения перед сохранением.", Kind::Warn);
        if (mode == SaveMode::BeforeBuild) return false;
        switch (resolve_conflict(window_, path, current.has_value())) {
            case Copy: return save_tab(index, SaveMode::Copy);
            case Reload:
                if (current) {
                    buffer.load(*current);
                    tab.baseline = std::move(current);
                    drop_recovery(tab);
                    tab.editor->reveal();
                    update_title();
                }
                return false;
            case Overwrite: break;
            default: return false;
        }
    }
    if (current && !original && current != bytes && !hooks_.ask_yes_no("Заменить существующий файл «" + path + "»?"))
        return false;
    if (current != bytes && !editor_files::save(path, bytes, current, error)) {
        add_line("Не удалось записать: " + path + " " + error, Kind::Err);
        return false;
    }
    // Commit the new tab identity only after the destination is safely installed.
    if (!tab.path.empty() && path != tab.path) lsp_close(tab.path);
    tab.path = path;
    tab.vendor.clear();
    tab.recovered_from.clear();
    tab.missing_notified = false;
    tab.ignored_external.reset();
    tab.baseline = bytes;
    buffer.mark_saved();
    drop_recovery(tab);
    if (in_project(path)) refresh_tree();
    add_line("Сохранён: " + rel_path(path), Kind::Info);
    if (index == active_tab_ && mode != SaveMode::BeforeBuild) activate_tab(index);
    else update_title();
    return true;
}

bool App::save_file() {
    return active_tab_ >= 0 && save_tab(active_tab_);
}

bool App::save_file_as() {
    return active_tab_ >= 0 && save_tab(active_tab_, SaveMode::As);
}

void App::drop_recovery(Tab& tab) {
    if (tab.draft && !tab.draft->discard())
        add_line("Не удалось удалить резервную копию: " + tab.path, Kind::Warn);
    tab.draft.reset();
    tab.draft_revision.reset();
}

void App::checkpoint_tabs() {
    const Uint64 now = SDL_GetTicks();
    if (quit_ || now < next_checkpoint_) return;
    next_checkpoint_ = now + 2000;
    for (auto& tab : tabs_) {
        auto& buf = tab.editor->buf;
        if (!buf.modified()) {
            if (tab.draft) drop_recovery(tab);
            continue;
        }
        if (tab.draft_revision == buf.revision()) continue;
        if (!tab.draft) tab.draft = editor_files::Draft::create(opts_.data_dir);
        const auto& source = tab.path.empty() ? tab.recovered_from : tab.path;
        std::string error;
        if (tab.draft && tab.draft->write(source, buf.file_text(), error)) {
            tab.draft_revision = buf.revision();
        } else if (!recovery_warned_) {
            add_line("Не удалось записать резервную копию правок. Сохраните файлы вручную. " + error, Kind::Warn);
            recovery_warned_ = true;
        }
    }
}

void App::recover_tabs() {
    // Restore into unsaved tabs. A crash must never authorize an overwrite of the original.
    for (auto& draft : editor_files::Draft::claim(opts_.data_dir)) {
        std::string text;
        Tab tab;
        if (!draft->restore(tab.recovered_from, text)) {
            add_line("Не удалось прочитать резервную копию из папки recovery", Kind::Warn);
            continue;
        }
        tab.editor = make_editor();
        tab.editor->buf.load(text);
        tab.editor->buf.mark_modified();
        tab.draft_revision = tab.editor->buf.revision();
        tab.draft = std::move(draft);
        add_line("Восстановлены несохранённые правки: " +
                 (tab.recovered_from.empty() ? std::string("без имени") : tab.recovered_from), Kind::Info);
        tabs_.push_back(std::move(tab));
        if (start_window_.is_open()) start_window_.close();
        activate_tab(static_cast<int>(tabs_.size()) - 1);
    }
}

// Asks about every changed file. False when the user cancels.
bool App::confirm_all_tabs() {
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        if (!tabs_[i].editor->buf.modified()) continue;
        const int answer = hooks_.ask_save_changes(tab_name(static_cast<int>(i)));
        if (answer == 0) return false;
        if (answer == 1 && !save_tab(static_cast<int>(i))) return false;
    }
    return true;
}

bool App::save_project_tabs() {
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        if (tabs_[i].editor->buf.modified() && in_project(tabs_[i].path)
            && !save_tab(static_cast<int>(i), SaveMode::BeforeBuild)) {
            return false;
        }
    }
    return true;
}

void App::close_tabs_under(const std::string& path) {
    code::Editor* current = active_tab_ >= 0 ? tabs_[active_tab_].editor.get() : nullptr;
    tabs_.erase(std::remove_if(tabs_.begin(), tabs_.end(), [this, &path](Tab& t) {
        if (t.path != path && t.path.rfind(path + "/", 0) != 0) return false;
        lsp_close(t.path);
        drop_recovery(t);
        return true;
    }), tabs_.end());
    active_tab_ = -1;
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        if (tabs_[i].editor.get() == current) active_tab_ = static_cast<int>(i);
    }
    if (active_tab_ < 0 && !tabs_.empty()) active_tab_ = 0;
    if (active_tab_ >= 0) {
        activate_tab(active_tab_);
    } else {
        update_title();
    }
}

void App::retarget_tabs(const std::string& from, const std::string& to) {
    for (Tab& t : tabs_) {
        if (t.path != from && t.path.rfind(from + "/", 0) != 0) continue;
        lsp_close(t.path);
        t.path = to + t.path.substr(from.size());
        t.draft_revision.reset();
    }
    if (lsp_started_) lsp_sync_file();
    update_title();
}

std::string App::active_rel() const {
    if (active_tab_ >= 0 && !tabs_[active_tab_].vendor.empty()) return "sdk/" + tabs_[active_tab_].vendor;
    const std::string path = file_path();
    return in_project(path) ? rel_path(path) : std::string();
}

void App::refresh_tree() {
    std::vector<project::Entry> entries;
    if (has_project()) {
        entries = project::scan(project_dir_);
        target::Target t;
        std::string error;
        if (!local_sdk_ && target::load(target_file(project_target_), t, error)) {
            const auto sdk_entries = sdk_files::tree_entries(sdk_files::list(t, sdk_for(t.name)));
            entries.insert(entries.end(), sdk_entries.begin(), sdk_entries.end());
        }
    }
    tree_.set_entries(std::move(entries));
}

void App::process_tree_requests() {
    for (const TreeRequest& r : tree_.take_requests()) tree_request(r);
}

void App::tree_request(const TreeRequest& r) {
    if (!has_project()) return;
    const bool sdk_item = sdk_files::is_sdk_rel(r.path) || sdk_files::is_sdk_rel(r.target);
    const bool sdk_name = r.kind == TreeRequest::Kind::Create && r.path.empty() && r.name == "sdk";
    if (!local_sdk_ && (sdk_item || sdk_name) && r.kind != TreeRequest::Kind::Open) {
        add_line("Папка SDK только для чтения: переименовать, удалить и перенести нельзя", Kind::Warn);
        return;
    }
    switch (r.kind) {
        case TreeRequest::Kind::Create: {
            const std::string rel = r.path.empty() ? r.name : r.path + "/" + r.name;
            std::string error;
            const bool ok = r.dir ? project::create_dir(project_dir_, rel, error)
                                  : project::create_file(project_dir_, rel, error);
            if (!ok) {
                add_line(error, Kind::Err);
                return;
            }
            add_line(std::string(r.dir ? "Папка создана: " : "Файл создан: ") + rel, Kind::Info);
            refresh_tree();
            tree_.select(rel);
            if (!r.dir) {
                open_file(project_dir_ + "/" + rel);
                tree_.set_focus(false);
            }
            break;
        }
        case TreeRequest::Kind::Rename: {
            const std::string parent = rel_parent(r.path);
            move_item(r.path, parent.empty() ? r.name : parent + "/" + r.name);
            break;
        }
        case TreeRequest::Kind::Move:
            move_item(r.path, r.target.empty() ? rel_base(r.path) : r.target + "/" + rel_base(r.path));
            break;
        case TreeRequest::Kind::Remove: {
            const std::string path = project_dir_ + "/" + r.path;
            for (const auto& tab : tabs_) {
                if (tab.editor->buf.modified() && (tab.path == path || tab.path.rfind(path + "/", 0) == 0)) {
                    add_line("Перед удалением сохраните или закройте вкладку " + tab.path, Kind::Warn);
                    return;
                }
            }
            if (!hooks_.ask_yes_no("Удалить «" + rel_base(r.path) + "»? Содержимое будет потеряно.")) return;
            std::string error;
            if (!project::remove_entry(project_dir_, r.path, error)) {
                add_line(error, Kind::Err);
                return;
            }
            close_tabs_under(project_dir_ + "/" + r.path);
            tree_.removed(r.path);
            refresh_tree();
            add_line("Удалено: " + r.path, Kind::Info);
            break;
        }
        case TreeRequest::Kind::Open:
            if (is_file(project_dir_ + "/" + r.path)) {
                open_file(project_dir_ + "/" + r.path);
            } else if (!local_sdk_ && sdk_files::is_sdk_rel(r.path) && r.path.size() > 4) {
                open_sdk_file(r.path.substr(4));
            }
            break;
    }
}

void App::move_item(const std::string& from, const std::string& to) {
    std::string error;
    if (!project::move_entry(project_dir_, from, to, error)) {
        add_line(error, Kind::Err);
        return;
    }
    retarget_tabs(project_dir_ + "/" + from, project_dir_ + "/" + to);
    tree_.moved(from, to);
    refresh_tree();
    tree_.select(to);
    add_line("Перенесено: " + from + " → " + to, Kind::Info);
}

void App::cycle_tab(int step) {
    const int n = static_cast<int>(tabs_.size());
    if (n == 0) return;
    activate_tab(((active_tab_ + step) % n + n) % n);
    tree_.set_focus(false);
}

void App::new_file() {
    Tab tab;
    tab.editor = make_editor();
    tabs_.push_back(std::move(tab));
    activate_tab(static_cast<int>(tabs_.size()) - 1);
    tree_.set_focus(false);
}

bool App::open_file(const std::string& path, int line) {
    int index = tab_index(path);
    if (index < 0) {
        Tab tab;
        std::string error;
        if (!editor_files::read(path, tab.baseline, error) || !tab.baseline) {
            add_line("Не удалось открыть: " + path + " " + error, Kind::Err);
            return false;
        }
        tab.path = path;
        tab.editor = make_editor();
        tab.editor->buf.load(*tab.baseline);
        tabs_.push_back(std::move(tab));
        index = static_cast<int>(tabs_.size()) - 1;
    }
    activate_tab(index);
    code::Editor& editor = *tabs_[index].editor;
    if (line > 0) {
        const int target_line = std::min(line - 1, editor.buf.line_count() - 1);
        editor.buf.set_caret(code::Pos{target_line, 0}, false);
    }
    editor.reveal();
    return true;
}

bool App::open_sdk_file(const std::string& rel, int line) {
    target::Target t;
    if (!load_project_target(t)) return false;
    const std::string copy = project_dir_ + "/sdk/" + rel;
    if (is_file(copy)) return open_file(copy, line);
    const std::string root = build_sdk(t);
    const std::string path = root + "/" + rel;
    if (root.empty() || !is_file(path)) {
        add_line("Нет файла SDK: " + rel, Kind::Err);
        return false;
    }
    if (!open_file(path, line)) return false;
    tabs_[tab_index(path)].vendor = rel;
    tree_.select("sdk/" + rel);
    update_title();
    return true;
}

bool App::copy_sdk_tab(int index) {
    Tab& tab = tabs_[index];
    if (tab.vendor.empty()) return true;
    target::Target t;
    if (!load_project_target(t)) return false;
    std::string copy;
    std::string error;
    if (!sdk_files::copy_to_project(project_dir_, sdk_for(t.name), tab.vendor, t, copy, error)) {
        add_line(error, Kind::Err);
        return false;
    }
    if (tab_index(copy) >= 0) {
        add_line("Копия SDK уже открыта в другой вкладке: " + copy, Kind::Warn);
        return false;
    }
    const std::string rel = tab.vendor;
    lsp_close(tab.path);
    tab.path = copy;
    tab.vendor.clear();
    tree_.select("sdk/" + rel);
    add_line("файл скопирован в проект: sdk/" + rel, Kind::Info);
    update_title();
    return true;
}

// The first change to an SDK file copies it into the project; the change itself stays in the buffer.
void App::copy_edited_sdk_tab() {
    if (active_tab_ < 0) return;
    const Tab& tab = tabs_[active_tab_];
    if (tab.vendor.empty() || !tab.editor->buf.modified()) return;
    copy_sdk_tab(active_tab_);
}

void App::select_target(int index) {
    if (index < 0 || index >= static_cast<int>(targets_.size())) return;
    if (!has_project()) {
        target_index_ = index;
        if (readiness_window_.is_open()) refresh_readiness_window();
        return;
    }
    project::Info info;
    info.dir = project_dir_;
    info.name = project_name_;
    info.target = targets_[index];
    info.linker = project_linker_;
    info.local_sdk = local_sdk_;
    info.env = project_env_;
    info.envs = project_envs_;
    std::string error;
    if (!project::write(info, error)) {
        // Keep the old choice visible: the project still builds for it.
        add_line(error, Kind::Err);
        return;
    }
    target_index_ = index;
    lsp_stop();
    invalidate_build();
    pinout_window_.close();
    project_pinout_ = {};
    project_target_ = targets_[index];
    target::Target t;
    if (load_project_target(t)) prepare_sdk(t);
    refresh_tree();
    if (readiness_window_.is_open()) refresh_readiness_window();
    add_line("Цель проекта: " + project_target_, Kind::Info);
}

void App::toggle_theme() {
    light_ = !light_;
    ui_.palette = light_ ? ui::light_palette() : ui::dark_palette();
    analysis_.set_palette(ui_.palette);
    settings_window_.set_palette(ui_.palette);
    probe_window_.set_palette(ui_.palette);
    readiness_window_.set_palette(ui_.palette);
    library_window_.set_palette(ui_.palette);
    search_window_.set_palette(ui_.palette);
    start_window_.set_palette(ui_.palette);
    flash_window_.set_palette(ui_.palette);
    monitor_window_.set_palette(ui_.palette);
    pinout_window_.set_palette(ui_.palette);
    chip_window_.set_palette(ui_.palette);
    svd_window_.set_palette(ui_.palette);
    settings_.set("theme", light_ ? "light" : "dark");
    settings_window_.set_value("ui.light", light_ ? "1" : "0");
    save_settings();
}

void App::set_sdk(const std::string& name, const std::string& path) {
    if (name == project_target_) { lsp_stop(); invalidate_build(); }
    settings_.set("sdk." + name, path);
    if (has_project() && name == project_target_) {
        target::Target t;
        if (load_project_target(t)) prepare_sdk(t);
        refresh_tree();
    }
    save_settings();
    refresh_settings_window();
}

bool App::uses_local_sdk(const target::Target& t) const {
    return has_project() && local_sdk_ && project_target_ == t.name && project_linker_.empty()
        && !t.sdk.kind.empty();
}

std::string App::build_sdk(const target::Target& t) const {
    return uses_local_sdk(t) ? project_dir_ + "/sdk/" + t.name : sdk_for(t.name);
}

bool App::prepare_sdk(const target::Target& t) {
    local_sdk_ready_ = uses_local_sdk(t) && is_file(build_sdk(t) + "/sdk.lock");
    if (!uses_local_sdk(t) || local_sdk_ready_) return true;
    const auto cache = sdk_for(t.name);
    if (!is_dir(cache) && !is_dir(build_sdk(t))) return true; // SDK download is offered on build.
    std::string error;
    if (t.engine == "esp-idf") {
        start_op(Op::CopySdk, [t, cache, dir = project_dir_](const job::Log& log) {
            log("Копирование компонентов ESP-IDF в sdk/" + t.name);
            std::string message;
            if (sdk_files::install(t, cache, "", dir, message)) return 0;
            log(message);
            return 1;
        });
        return false;
    }
    if (!sdk_files::install(t, cache, target_dir(t.name), project_dir_, error)) {
        add_line(error, Kind::Err);
        return false;
    }
    lsp_stop();
    refresh_tree();
    local_sdk_ready_ = true;
    add_line("SDK скопирован в проект: sdk/" + t.name, Kind::Ok);
    return true;
}

bool App::sdk_ready(const target::Target& t, std::string& reason, bool cache) const {
    if (t.sdk.kind.empty()) return true;
    const std::string root = cache ? sdk_for(t.name) : build_sdk(t);
    if (root.empty()) {
        reason = "SDK для " + t.name + " не загружен";
        return false;
    }
    if (!is_dir(root)) {
        reason = "SDK для " + t.name + " не найден по пути " + root;
        return false;
    }
    if (!t.linker_script.empty()) {
        const bool in_sdk = is_file(root + "/" + t.linker_script);
        const bool in_target = (cache || !uses_local_sdk(t)) && is_file(target_dir(t.name) + "/" + t.linker_script);
        if (!in_sdk && !in_target) {
            reason = "SDK для " + t.name + " не найден по пути " + root;
            return false;
        }
    }
    if (t.engine == "esp-idf" && !is_file(root + "/Kconfig")) {
        reason = "В папке " + root + " нет дерева ESP-IDF (Kconfig)";
        return false;
    }
    return true;
}

void App::set_build_env(const std::string& env) {
    if (project_dir_.empty()) return;
    const std::string next = env.empty() ? "debug" : env;
    if (next == project_env_) return;
    project::Info info;
    std::string error;
    if (!project::read(project_dir_, info, error)) {
        add_line(error, Kind::Err);
        return;
    }
    info.env = next;
    if (!project::write(info, error)) {
        add_line(error, Kind::Err);
        return;
    }
    lsp_stop();
    invalidate_build();
    project_env_ = info.env;
    project_envs_ = info.envs;
    add_line("Конфигурация: " + project_env_, Kind::Info);
    update_title();
}

void App::cycle_build_env() {
    set_build_env(project_env_ == "debug" ? "release" : "debug");
}

builder::Options App::build_options(const target::Target& t) const {
    builder::Options o;
    project::BuildEnv base;
    base.opt = settings_.get("build.opt");
    base.cflags = settings_.get("build.cflags");
    base.ldflags = settings_.get("build.ldflags");
    project::Info pinfo;
    pinfo.env = project_env_;
    pinfo.envs = project_envs_;
    const project::BuildEnv eff = project::env_settings(pinfo, project_env_.empty() ? "debug" : project_env_, base);
    o.opt = eff.opt;
    o.defines = eff.defines;
    o.cflags = eff.cflags;
    o.ldflags = eff.ldflags;
    o.c_std = settings_.get("build.std");
    o.debug = settings_.get("build.debug") == "1";
    o.extra_warnings = settings_.get("build.wextra") == "1";
    o.toolchain_dir = compiler_dir(t, toolchain_dir(t.prefix));
    return o;
}

bool App::start_op(Op op, job::Work work, int timeout_s) {
    if (op_ != Op::None) {
        add_line("Дождитесь окончания текущей операции", Kind::Warn);
        pending_build_ = false;
        pending_flash_ = false;
        return false;
    }
    op_ = op;
    if (!task_.start(std::move(work), timeout_s)) {
        op_ = Op::None;
        pending_build_ = false;
        pending_flash_ = false;
        return false;
    }
    return true;
}

int App::flash_timeout() const {
    try {
        return std::max(0, std::stoi(settings_.get("flash.timeout_s", "120")));
    } catch (...) {
        return 120;
    }
}

void App::cancel_op() {
    if (!busy() || task_.cancelled()) return;
    add_line("Отмена операции...", Kind::Warn);
    task_.cancel();
}

void App::scan_probes() {
    programmers_ = probe::programmers();
    const std::vector<std::string> ports = probe::serial_ports();
    add_line("Найдено программаторов: " + std::to_string(programmers_.size()) + ", портов: " +
                 std::to_string(ports.size()),
             Kind::Info);
    for (const probe::Programmer& p : programmers_) {
        add_line("  " + p.name + " (" + p.vid_pid + ")" + (p.port.empty() ? "" : " " + p.port), Kind::Output);
    }
    for (const std::string& port : ports) {
        add_line("  порт " + port, Kind::Output);
    }
    if (programmers_.empty() && ports.empty()) {
        add_line("  ничего не подключено (USB-программатор или COM-порт не найдены)", Kind::Output);
    }
}

void App::install_tools() {
    add_line("== Установка инструментов для " + tools::host_platform(), Kind::Info);
    start_op(Op::Tools, [](const job::Log& log) {
        int rc = 0;
        for (const tools::Tool& t : tools::manifest()) {
            if (t.platform != tools::host_platform()) continue;
            if (tools::install(t, log) != 0) rc = 1;
        }
        return rc;
    });
}

std::vector<ChipCard> App::chip_cards() const {
    if (chip_cards_ready_) return chip_cards_cache_;
    std::vector<ChipCard> out;
    out.reserve(targets_.size());
    for (const std::string& name : targets_) {
        target::Target t;
        std::string error;
        if (!target::load(target_file(name), t, error)) continue;
        ChipCard c;
        c.name = name;
        c.vendor = t.vendor;
        c.family = t.family.empty() ? std::string("без семейства") : t.family;
        c.mcu = t.mcu;
        c.core = t.core;
        for (const target::Region& r : t.regions) {
            char buf[128];
            if (r.length % 1024 == 0) {
                std::snprintf(buf, sizeof buf, "%s  %llu КБ  с 0x%08llX", r.name.c_str(),
                              static_cast<unsigned long long>(r.length / 1024),
                              static_cast<unsigned long long>(r.origin));
            } else {
                std::snprintf(buf, sizeof buf, "%s  %.1f КБ  с 0x%08llX", r.name.c_str(),
                              static_cast<double>(r.length) / 1024.0, static_cast<unsigned long long>(r.origin));
            }
            c.regions.push_back(buf);
        }
        c.probes = t.debug_probe;
        c.sdk = t.sdk.kind.empty() ? std::string("не требуется") : std::string("скачается при сборке при необходимости");
        if (compiler_download_available(t)) c.toolchain = t.prefix + " (скачается при сборке)";
        else c.toolchain = t.prefix.empty() ? std::string("не указан") : t.prefix;
        c.provenance = t.provenance.empty() ? std::string("не указан") : t.provenance;
        out.push_back(c);
    }
    chip_cards_cache_ = out;
    chip_cards_ready_ = true;
    return out;
}

void App::open_chip_window() {
    if (targets_.empty()) {
        add_line("В targets/ нет описаний чипов", Kind::Err);
        return;
    }
    if (!chip_window_.open(ui_.palette, fonts_)) {
        add_line("Не открылось окно выбора чипа", Kind::Err);
        return;
    }
    chip_window_.set_chips(chip_cards());
    chip_window_.set_create([this](const std::string& name) { pending_chip_ = name; });
}

void App::open_svd_window() {
    if (targets_.empty()) {
        add_line("В targets/ нет описаний чипов", Kind::Err);
        return;
    }
    const std::string name = targets_[target_index_];
    target::Target t;
    std::string error;
    if (!target::load(target_file(name), t, error)) {
        add_line("Периферия: " + error, Kind::Err);
        return;
    }
    if (t.svd.empty()) {
        add_line("У цели " + name + " не задан SVD", Kind::Warn);
        return;
    }
    const std::string sdk = sdk_for(name);
    const std::string path = svd::find_file(t, sdk);
    if (path.empty()) {
        add_line("SVD не найден: " + (fs::path(sdk) / fs::u8path(t.svd)).u8string(), Kind::Warn);
        return;
    }
    svd::Device device;
    if (!svd::load(path, device, error)) {
        add_line("Периферия: " + error, Kind::Err);
        return;
    }
    if (!svd_window_.open(ui_.palette, fonts_)) {
        add_line("Не открылось окно периферии", Kind::Err);
        return;
    }
    svd_window_.set_device(std::move(device), name, path);
}

void App::open_probe_window() {
    if (!probe_window_.open(ui_.palette, fonts_)) {
        add_line("Не открылось окно программаторов", Kind::Err);
        return;
    }
    probe_window_.set_select([this](const probe::Programmer& p) { select_probe(p); });
    probe_window_.set_refresh([this] { refresh_probe_window(); });
    refresh_probe_window();
}

void App::open_monitor_window() {
    if (!monitor_window_.open(ui_.palette, fonts_)) {
        add_line("Не открылось окно монитора порта", Kind::Err);
        return;
    }
    if (monitor_window_.connected() || monitor_window_.reconnecting()) return;
    const std::string port = selected_port_.empty() ? settings_.get("flash.port") : selected_port_;
    if (!monitor_window_.connect(port, 115200)) add_line("Монитор порта: " + monitor_window_.status(), Kind::Warn);
}

void App::open_pinout_window() {
    if (!has_project()) {
        add_line("Откройте проект, чтобы настроить пины", Kind::Warn);
        return;
    }
    target::Target t;
    if (!load_project_target(t)) return;
    if (t.pins.empty()) {
        add_line("У цели " + t.name + " нет описания пинов (pins в JSON). Можно добавить позже.", Kind::Warn);
        // Still open window to show the message.
    }
    if (pinout_window_.is_open()) { SDL_RaiseWindow(pinout_window_.window()); return; }
    auto snapshot = std::make_shared<editor_files::Contents>();
    const auto path = project_dir_ + "/pinout.json";
    std::string load_error;
    if (is_file(path) && !pinout::load(path, project_pinout_, load_error, snapshot.get())) {
        add_line(load_error, Kind::Err);
        return;
    }
    if (!*snapshot) project_pinout_ = {};
    if (project_pinout_.target.empty()) project_pinout_.target = t.name;
    if (!pinout_window_.open(ui_.palette, fonts_)) {
        add_line("Не открылось окно пинов", Kind::Err);
        return;
    }
    pinout_window_.set_data(t, project_pinout_);
    auto generate = [this, snapshot](const pinout::Pinout& p, bool save) -> std::string {
        target::Target tt;
        if (!load_project_target(tt) || (!p.target.empty() && tt.name != p.target))
            return "Проверьте цель проекта";
        for (const auto& tab : tabs_) {
            if (!tab.editor->buf.modified() || !in_project(tab.path)) continue;
            const auto rel = rel_path(tab.path);
            if (rel == "src/generated/pin_config.c" || rel == "src/pin_config.c" ||
                rel == "include/pin_config.h" || (save && rel == "pinout.json"))
                return "Есть несохранённые изменения в " + rel;
        }
        std::string err;
        if (save && !pinout::save(project_dir_ + "/pinout.json", p, err, snapshot.get())) {
            add_line("pinout.json: " + err, Kind::Err);
            return "Ошибка сохранения pinout.json";
        }
        project_pinout_ = p;
        const auto issues = pinout::validate(tt, p);
        if (!issues.empty()) add_line("Пины: " + pinout::format_issues(issues), Kind::Warn);
        if (!pinout::generate(tt, p, project_dir_, err)) {
            add_line("Генерация пинов: " + err, Kind::Err);
            return save ? "Настройки сохранены, код не обновлён. См. вывод" : "Код не обновлён. См. вывод";
        }
        refresh_tree();
        add_line("Сгенерированы pin_config.h и pin_config.c", Kind::Ok);
        return save ? "Сохранено и сгенерировано" : "Сгенерировано";
    };
    pinout_window_.set_handlers([generate](const auto& p) { return generate(p, true); },
                                [generate](const auto& p) { return generate(p, false); });
}

void App::refresh_probe_window() {
    probe_scan_ms_ = SDL_GetTicks();
    probe_window_.set_list(probe::programmers(), probe::serial_ports());
    probe_window_.set_selected(settings_.get("flash.probe_serial"), selected_port_);
}

void App::refresh_start_window() {
    if (!start_window_.is_open()) return;
    std::vector<StartWindow::Entry> entries;
    for (const std::string& path : recent_projects()) {
        StartWindow::Entry e;
        e.path = path;
        std::error_code ec;
        e.exists = fs::is_directory(fs::u8path(path), ec);
        entries.push_back(std::move(e));
    }
    start_window_.set_entries(std::move(entries));
    start_window_.set_open_last(settings_.get("ui.open_last", "0") == "1");
}

void App::open_start_window() {
    if (!start_window_.open(ui_.palette, fonts_)) return;
    start_window_.set_palette(ui_.palette);
    start_window_.set_on_open([this](const std::string& path) { open_project(path); });
    start_window_.set_on_new([this]() { open_chip_window(); });
    start_window_.set_on_open_folder([this]() { open_project_dialog(); });
    start_window_.set_on_remove([this](const std::string& path) { forget_recent_project(path); });
    start_window_.set_on_toggle_open_last([this](bool value) {
        settings_.set("ui.open_last", value ? "1" : "0");
        save_settings();
        if (settings_window_.is_open()) settings_window_.set_values(settings_values());
        refresh_start_window();
    });
    refresh_start_window();
}

void App::refresh_readiness_window() {
    if (!readiness_window_.is_open()) return;
    ReadinessWindow::State s;
    if (targets_.empty()) {
        s.blockers = {"нет целей"};
        readiness_window_.set_state(s);
        return;
    }
    const int idx = std::max(0, std::min(target_index_, static_cast<int>(targets_.size()) - 1));
    const std::string name = targets_[static_cast<std::size_t>(idx)];
    target::Target t;
    std::string error;
    if (!target::load(target_file(name), t, error)) {
        s.target_name = name;
        s.blockers = {"не удалось загрузить цель: " + error};
        readiness_window_.set_state(s);
        return;
    }
    s.target_name = name;
    s.has_project = has_project();
    s.project_name = project_name_;
    s.project_target = project_target_;
    s.sdk_required = !t.sdk.kind.empty();
    s.sdk_path = build_sdk(t);
    std::string reason;
    s.sdk_ok = sdk_ready(t, reason);
    s.sdk_reason = reason;
    s.compiler_name = toolchain::tool_name(t.prefix, "gcc");
    s.compiler_dir = compiler_dir(t, toolchain_dir(t.prefix));
    s.compiler_ok = toolchain::available(s.compiler_dir, t.prefix);
    if (s.compiler_ok) s.compiler_version = toolchain::version(s.compiler_dir, t.prefix);
    s.compiler_download = compiler_download_available(t);
    s.backends = readiness::backend_statuses(t);
    s.selected_backend = settings_.get("flash.backend");
    if (s.selected_backend.empty()) s.selected_backend = flash::default_backend(t);
    s.selected_port = !selected_port_.empty() ? selected_port_ : settings_.get("flash.port");
    s.selected_probe_serial = settings_.get("flash.probe_serial");
    s.programmer_count = programmers_.size();
    s.port_count = probe::serial_ports().size();
    s.blockers = readiness::build_blockers(s.sdk_required, s.sdk_ok, s.compiler_ok);
    readiness_window_.set_state(s);
}

void App::refresh_library_window() {
    if (!library_window_.is_open()) return;
    library_window_.set_project_name(project_name_);
    if (!has_project()) {
        library_window_.set_libraries({});
        library_window_.set_status("Нет открытого проекта", true);
        return;
    }
    std::string err;
    std::vector<library::Library> libs = library::list(project_dir_, err);
    library_window_.set_libraries(std::move(libs));
    if (!err.empty()) library_window_.set_status(err, true);
    else library_window_.set_status("Готово", false);
}

void App::open_library_window() {
    if (!library_window_.open(ui_.palette, fonts_)) {
        add_line("Не открылось окно библиотек", Kind::Err);
        return;
    }
    library_window_.set_on_refresh([this] { refresh_library_window(); });
    library_window_.set_on_add_folder([this] {
        if (!has_project()) { library_window_.set_status("Нет открытого проекта", true); return; }
        const std::string path = hooks_.select_folder("Папка библиотеки");
        if (path.empty()) return;
        std::string name = library_window_.name_input();
        if (name.empty()) name = fs::u8path(path).filename().u8string();
        name = library::normalize_name(name);
        if (!library::valid_name(name)) {
            library_window_.set_status("Недопустимое имя библиотеки: " + name, true);
            return;
        }
        library::InstallOptions opt;
        opt.name = name;
        opt.location = path;
        opt.version = library_window_.version_input();
        opt.sha256 = library_window_.sha256_input();
        opt.enabled = true;
        std::string err;
        const int rc = library::install_local(project_dir_, opt, [](const std::string&) {}, err);
        if (rc != 0) {
            library_window_.set_status(err.empty() ? "Не удалось добавить библиотеку" : err, true);
            add_line(err.empty() ? "Не удалось добавить библиотеку" : err, Kind::Err);
        } else {
            add_line("Библиотека добавлена: " + name, Kind::Ok);
            library_window_.set_status("Добавлено: " + name, false);
            refresh_tree();
        }
        refresh_library_window();
    });
    library_window_.set_on_add_zip([this] {
        if (!has_project()) { library_window_.set_status("Нет открытого проекта", true); return; }
        const std::string path = hooks_.open_file();
        if (path.empty()) return;
        std::string name = library_window_.name_input();
        if (name.empty()) {
            name = fs::u8path(path).stem().u8string();
        }
        name = library::normalize_name(name);
        if (!library::valid_name(name)) {
            library_window_.set_status("Недопустимое имя библиотеки: " + name, true);
            return;
        }
        library::InstallOptions opt;
        opt.name = name;
        opt.location = path;
        opt.version = library_window_.version_input();
        opt.sha256 = library_window_.sha256_input();
        opt.enabled = true;
        if (opt.sha256.empty()) {
            std::string sha_err;
            const std::string got = library::file_sha256_hex(path, sha_err);
            if (!got.empty()) {
                opt.sha256 = got;
                library_window_.set_sha256_input(got);
                library_window_.set_status("SHA256 посчитан: " + library::short_sha256(got) + "...", false);
            }
        }
        const std::string lib_name = name;
        library_window_.set_status("Установка из ZIP...", false);
        start_op(Op::Library, [this, opt](const job::Log& log) mutable {
            std::string err;
            const int rc = library::install_zip_file(project_dir_, opt, log, err);
            if (rc != 0) log(err.empty() ? "Не удалось установить библиотеку" : err);
            return rc;
        });
    });
    library_window_.set_on_add_url([this] {
        if (!has_project()) { library_window_.set_status("Нет открытого проекта", true); return; }
        const std::string url = library_window_.url_input();
        if (url.empty()) { library_window_.set_status("Укажите URL", true); return; }
        std::string name = library_window_.name_input();
        if (name.empty()) {
            std::string base = fs::u8path(url).filename().u8string();
            // strip query
            const auto q = base.find('?');
            if (q != std::string::npos) base = base.substr(0, q);
            if (base.size() > 4 && base.substr(base.size() - 4) == ".zip") base = base.substr(0, base.size() - 4);
            name = base;
        }
        name = library::normalize_name(name);
        if (!library::valid_name(name)) {
            library_window_.set_status("Недопустимое имя библиотеки: " + name, true);
            return;
        }
        library::InstallOptions opt;
        opt.name = name;
        opt.location = url;
        opt.version = library_window_.version_input();
        opt.sha256 = library_window_.sha256_input();
        opt.enabled = true;
        library_window_.set_status("Загрузка по URL...", false);
        start_op(Op::Library, [this, opt](const job::Log& log) mutable {
            std::string err;
            const int rc = library::install_zip_url(project_dir_, opt, log, err);
            if (rc != 0) log(err.empty() ? "Не удалось установить библиотеку" : err);
            return rc;
        });
    });
    library_window_.set_on_remove([this] {
        if (!has_project()) { library_window_.set_status("Нет открытого проекта", true); return; }
        const library::Library* lib = library_window_.selected_lib();
        if (!lib) return;
        const std::string name = lib->name;
        std::string err;
        if (!library::remove(project_dir_, name, err)) {
            library_window_.set_status(err.empty() ? "Не удалось удалить библиотеку" : err, true);
            add_line(err.empty() ? "Не удалось удалить библиотеку" : err, Kind::Err);
        } else {
            add_line("Библиотека удалена: " + name, Kind::Ok);
            library_window_.set_status("Удалено: " + name, false);
            refresh_tree();
        }
        refresh_library_window();
    });
    library_window_.set_on_toggle([this] {
        if (!has_project()) { library_window_.set_status("Нет открытого проекта", true); return; }
        const library::Library* lib = library_window_.selected_lib();
        if (!lib) return;
        const std::string name = lib->name;
        const bool new_enabled = !lib->enabled;
        std::string err;
        if (!library::set_enabled(project_dir_, name, new_enabled, err)) {
            library_window_.set_status(err.empty() ? "Не удалось изменить состояние" : err, true);
            add_line(err.empty() ? "Не удалось изменить состояние" : err, Kind::Err);
        } else {
            add_line(std::string("Библиотека ") + (new_enabled ? "включена: " : "выключена: ") + name, Kind::Ok);
            library_window_.set_status(std::string(new_enabled ? "Включено: " : "Выключено: ") + name, false);
            refresh_tree();
        }
        refresh_library_window();
    });
    library_window_.set_on_reinstall([this] {
        if (!has_project()) { library_window_.set_status("Нет открытого проекта", true); return; }
        const library::Library* lib = library_window_.selected_lib();
        if (!lib) return;
        if (!lib->managed) { library_window_.set_status("Неуправляемую библиотеку нельзя переустановить", true); return; }
        const std::string name = lib->name;
        library_window_.set_status("Переустановка: " + name + "...", false);
        start_op(Op::Library, [this, name](const job::Log& log) {
            std::string err;
            const int rc = library::reinstall(project_dir_, name, log, err);
            if (rc != 0) log(err.empty() ? "Не удалось переустановить библиотеку" : err);
            else log("Библиотека обновлена: " + name);
            return rc;
        });
    });
    library_window_.set_on_open_folder([this] {
        if (!has_project()) { library_window_.set_status("Нет открытого проекта", true); return; }
        const library::Library* lib = library_window_.selected_lib();
        std::string path;
        if (lib) {
            path = lib->enabled ? library::lib_dir(project_dir_, lib->name)
                                : library::disabled_dir(project_dir_, lib->name);
            if (!fs::exists(fs::u8path(path))) path = library::lib_dir(project_dir_, lib->name);
            if (!fs::exists(fs::u8path(path))) path = (fs::u8path(project_dir_) / "lib").u8string();
        } else {
            path = (fs::u8path(project_dir_) / "lib").u8string();
        }
        std::error_code ec;
        fs::create_directories(fs::u8path(path), ec);
        const std::string uri = std::string("file://") + fs::absolute(fs::u8path(path)).u8string();
        SDL_OpenURL(uri.c_str());
    });
    refresh_library_window();
}

void App::open_readiness_window() {
    if (!readiness_window_.open(ui_.palette, fonts_)) {
        add_line("Не открылось окно проверки готовности", Kind::Err);
        return;
    }
    readiness_window_.set_on_refresh([this] { refresh_readiness_window(); });
    readiness_window_.set_on_fetch_sdk([this] {
        if (targets_.empty()) return;
        const int idx = std::max(0, std::min(target_index_, static_cast<int>(targets_.size()) - 1));
        fetch_sdk(targets_[static_cast<std::size_t>(idx)]);
        refresh_readiness_window();
    });
    readiness_window_.set_on_choose_sdk([this] {
        if (targets_.empty()) return;
        const int idx = std::max(0, std::min(target_index_, static_cast<int>(targets_.size()) - 1));
        choose_sdk(targets_[static_cast<std::size_t>(idx)]);
        refresh_readiness_window();
    });
    readiness_window_.set_on_download_toolchain([this] {
        if (targets_.empty()) return;
        const int idx = std::max(0, std::min(target_index_, static_cast<int>(targets_.size()) - 1));
        download_toolchain(targets_[static_cast<std::size_t>(idx)]);
        refresh_readiness_window();
    });
    readiness_window_.set_on_install_tools([this] { install_tools(); });
    readiness_window_.set_on_scan_probes([this] {
        scan_probes();
        refresh_probe_window();
        refresh_readiness_window();
    });
    readiness_window_.set_on_open_monitor([this] { open_monitor_window(); });
    readiness_window_.set_on_open_settings([this] { open_settings(); });
    refresh_readiness_window();
}


void App::select_probe(const probe::Programmer& programmer) {
    settings_.set("flash.probe_serial", programmer.serial);
    if (!programmer.port.empty()) {
        set_probe(programmer.port);
    } else {
        save_settings();
    }
    probe_window_.set_selected(programmer.serial, selected_port_);
    std::string text = "Программатор выбран: " + programmer.name;
    if (!programmer.serial.empty()) text += ", серийный номер " + programmer.serial;
    add_line(text, Kind::Ok);
}

void App::set_probe(const std::string& port) {
    selected_port_ = port;
    settings_.set("flash.port", port);
    save_settings();
}

void App::open_flash_window() {
    if (!flash_window_.open(ui_.palette, fonts_)) {
        add_line("Не открылось окно прошивки", Kind::Err);
        return;
    }
    flash_window_.set_handler([this](FlashWindow::Action action) { flash_window_action(action); });
    flash_window_.set_refresh([this] { refresh_flash_window(); });
    refresh_flash_window();
}

void App::refresh_flash_window() {
    FlashWindow::State s;
    s.has_project = has_project();
    s.busy = busy();
    s.target_name = has_project() ? project_target_
                                  : (!targets_.empty() ? targets_[target_index_] : std::string());
    target::Target t;
    bool have_target = false;
    if (has_project()) {
        have_target = load_project_target(t);
    }
    if (have_target) {
        s.mcu = t.mcu;
        s.avr = t.prefix.rfind("avr-", 0) == 0 || !t.avrdude.programmer.empty();
        const std::string mcu = t.mcu;
        std::string low_mcu;
        for (char c : mcu) low_mcu += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        s.stm32 = low_mcu.rfind("stm32", 0) == 0 || t.openocd.target.find("stm32") != std::string::npos;
        s.esp = t.engine == "esp-idf" || t.prefix.rfind("xtensa-", 0) == 0;

        auto hex_address = [](std::uint64_t address) {
            std::ostringstream out;
            out << "0x" << std::hex << address;
            return out.str();
        };
        if (s.esp) {
            // The ESP build writes flash_args: bootloader, partition table and app.
            const std::string build_dir = project_dir_ + "/build/" + project_target_;
            std::vector<std::pair<std::uint64_t, std::string>> parts;
            std::ifstream args_in(fs::u8path(build_dir + "/flash_args"), std::ios::binary);
            if (args_in) {
                std::stringstream text;
                text << args_in.rdbuf();
                parts = flash::parse_flash_args(text.str(), build_dir);
            }
            for (const flash::ImagePart& part : flash::image_parts(parts)) {
                s.images.push_back(
                    FlashWindow::ImageRow{part.name, hex_address(part.address), flash::size_text(part.size), part.file});
            }
            std::string table_path;
            for (const auto& [address, file] : parts) {
                if (address == 0x8000 || file.find("partition-table") != std::string::npos) table_path = file;
            }
            if (!table_path.empty()) {
                bool ok = false;
                const std::string data = read_file(table_path, ok);
                if (ok) {
                    const std::vector<flash::Partition> table =
                        flash::parse_partition_table(std::vector<std::uint8_t>(data.begin(), data.end()));
                    for (const flash::Partition& p : table) {
                        const bool written = std::any_of(parts.begin(), parts.end(),
                                                         [&](const auto& item) { return item.first == p.offset; });
                        if (written) continue;
                        s.images.push_back(FlashWindow::ImageRow{p.name + " (" + flash::partition_kind(p.type, p.subtype) + ")",
                                                                 hex_address(p.offset), flash::size_text(p.size), ""});
                    }
                }
            }
        } else if (last_build_ok_ && build_result_) {
            auto add = [&](const std::string& name, const std::string& file) {
                if (file.empty()) return;
                std::error_code ec;
                const std::uintmax_t size = fs::file_size(fs::u8path(file), ec);
                s.images.push_back(FlashWindow::ImageRow{name, hex_address(t.flash.offset),
                                                        ec ? std::string() : flash::size_text(size), file});
            };
            add("ELF", build_result_->elf);
            add("HEX", build_result_->hex);
            add("BIN", build_result_->bin);
        }
    }

    s.programmers = probe::programmers();
    s.ports = probe::serial_ports();
    s.serial = settings_.get("flash.probe_serial");
    s.port = selected_port_.empty() ? settings_.get("flash.port") : selected_port_;
    s.backend = settings_.get("flash.backend");
    try {
        s.baud = std::stoi(settings_.get("flash.baud", "0"));
    } catch (...) {
        s.baud = 0;
    }
    s.verify = settings_.get("flash.verify", "1") == "1";
    s.reset = settings_.get("flash.reset", "1") == "1";
    s.open_monitor = settings_.get("flash.open_monitor", "0") == "1";
    flash_window_.set_state(std::move(s));
}

void App::apply_flash_window_settings() {
    settings_.set("flash.backend", flash_window_.backend());
    selected_port_ = flash_window_.port();
    settings_.set("flash.port", selected_port_);
    settings_.set("flash.baud", std::to_string(flash_window_.baud()));
    settings_.set("flash.verify", flash_window_.verify() ? "1" : "0");
    settings_.set("flash.reset", flash_window_.reset() ? "1" : "0");
    settings_.set("flash.open_monitor", flash_window_.open_monitor() ? "1" : "0");
    const std::string serial = flash_window_.serial();
    if (!serial.empty()) settings_.set("flash.probe_serial", serial);
    save_settings();
}

bool App::fill_flash_image(flash::Request& req) {
    if (!last_build_ok_ || !build_result_) return false;
    req.image.elf = build_result_->elf;
    req.image.hex = build_result_->hex;
    req.image.bin = build_result_->bin;
    if (req.target.engine == "esp-idf") {
        std::ifstream args_in(fs::u8path(req.out_dir + "/flash_args"), std::ios::binary);
        if (args_in) {
            std::stringstream text;
            text << args_in.rdbuf();
            req.image.parts = flash::parse_flash_args(text.str(), req.out_dir, &req.flash_mode, &req.flash_freq,
                                                      &req.flash_size);
        }
    }
    return true;
}

void App::run_flash_command(const std::string& command) {
    if (command.empty()) {
        flash_window_.set_status("операция не поддерживается для этой цели или программатора");
        return;
    }
    const bool started = start_op(
        Op::Flash,
        [command](const job::Log& log) {
            log("$ " + command);
            return job::run_command(command + " 2>&1", log);
        },
        flash_timeout());
    if (started) {
        flash_window_.set_busy(true);
        flash_window_.set_status("выполняется...");
    }
}

void App::flash_window_action(FlashWindow::Action action) {
    if (!has_project()) {
        flash_window_.set_status("сначала откройте проект");
        return;
    }
    apply_flash_window_settings();
    flash::Request req;
    if (!flash_request(req)) return;
    req.backend = flash_window_.backend();
    req.port = flash_window_.port();
    req.baud = flash_window_.baud();
    req.verify = flash_window_.verify();
    req.reset = flash_window_.reset();
    if (req.target.flash.size == 0) {
        // The target may describe the flash only as a memory region.
        for (const target::Region& region : req.target.regions) {
            if (region.name.find("FLASH") != std::string::npos) {
                req.target.flash.size = region.length;
                break;
            }
        }
    }
    const bool has_image = fill_flash_image(req);
    const std::string backend = req.backend.empty() ? flash::default_backend(req.target) : req.backend;

    switch (action) {
    case FlashWindow::Action::Flash:
        flush(); // builds first when the last build failed or is missing
        flash_window_.set_busy(busy());
        break;
    case FlashWindow::Action::Reset:
        reset_target(false);
        flash_window_.set_busy(busy());
        break;
    case FlashWindow::Action::Erase:
    case FlashWindow::Action::EraseAll: {
        if (action == FlashWindow::Action::Erase && has_image && !req.image.bin.empty()) {
            // Erase only the image, «стереть всё» keeps the full flash size.
            std::error_code ec;
            const std::uintmax_t size = fs::file_size(fs::u8path(req.image.bin), ec);
            if (!ec) req.target.flash.size = size;
        }
        run_flash_command(flash::op_command(req, flash::Op::Erase));
        break;
    }
    case FlashWindow::Action::Verify: {
        if (!has_image) {
            flash_window_.set_status("сначала соберите проект");
            break;
        }
        const std::string file =
            !req.image.elf.empty() ? req.image.elf : (!req.image.hex.empty() ? req.image.hex : req.image.bin);
        run_flash_command(flash::op_command(req, flash::Op::Verify, file));
        break;
    }
    case FlashWindow::Action::Read: {
        std::error_code ec;
        fs::create_directories(fs::u8path(req.out_dir), ec);
        const std::string ext = backend == "avrdude" ? ".hex" : ".bin";
        run_flash_command(flash::op_command(req, flash::Op::Read, req.out_dir + "/readback" + ext));
        break;
    }
    case FlashWindow::Action::FuseRead: {
        const std::string memory = flash_window_.fuse_memory();
        const std::string command = flash::avr_fuse_command(req, memory, "");
        if (command.empty()) {
            flash_window_.set_status("fuses: нужен AVR с avrdude");
            break;
        }
        auto output = std::make_shared<std::string>();
        fuse_output_ = output;
        fuse_memory_ = memory;
        fuse_write_value_.clear();
        option_read_file_.clear();
        const bool started = start_op(
            Op::Fuse,
            [command, output](const job::Log& log) {
                log("$ " + command);
                return job::run_command(command + " 2>&1", [output, log](const std::string& line) {
                    *output += line;
                    *output += '\n';
                    log(line);
                });
            },
            flash_timeout());
        if (!started) {
            fuse_output_.reset();
            fuse_memory_.clear();
        } else {
            flash_window_.set_busy(true);
        }
        break;
    }
    case FlashWindow::Action::FuseWrite: {
        const std::string memory = flash_window_.fuse_memory();
        std::uint8_t parsed = 0;
        if (!flash::parse_fuse_hex(flash_window_.fuse_value(), parsed)) {
            flash_window_.set_status("значение fuse: hex 0x00..0xff");
            break;
        }
        char text[8];
        std::snprintf(text, sizeof text, "0x%02x", parsed);
        if (!hooks_.ask_yes_no("Записать " + memory + " = " + text +
                              "? Изменение fuses необратимо: чип можно заблокировать.")) {
            break;
        }
        const std::string command = flash::avr_fuse_command(req, memory, text);
        if (command.empty()) {
            flash_window_.set_status("fuses: нужен AVR с avrdude");
            break;
        }
        fuse_output_.reset();
        fuse_memory_ = memory;
        fuse_write_value_ = text;
        option_read_file_.clear();
        const bool started = start_op(
            Op::Fuse,
            [command](const job::Log& log) {
                log("$ " + command);
                return job::run_command(command + " 2>&1", log);
            },
            flash_timeout());
        if (!started) {
            fuse_memory_.clear();
            fuse_write_value_.clear();
        } else {
            flash_window_.set_busy(true);
        }
        break;
    }
    case FlashWindow::Action::OptionRead: {
        std::error_code ec;
        fs::create_directories(fs::u8path(req.out_dir), ec);
        const std::string file = req.out_dir + "/option_bytes.bin";
        const std::string command = flash::op_command(flash::option_read_request(req), flash::Op::Read, file);
        if (command.empty()) {
            flash_window_.set_status("option bytes: нужен OpenOCD/J-Link с доступом к памяти");
            break;
        }
        fuse_output_.reset();
        fuse_memory_.clear();
        fuse_write_value_.clear();
        option_read_file_ = file;
        const bool started = start_op(
            Op::Fuse,
            [command](const job::Log& log) {
                log("$ " + command);
                return job::run_command(command + " 2>&1", log);
            },
            flash_timeout());
        if (!started) option_read_file_.clear();
        else flash_window_.set_busy(true);
        break;
    }
    case FlashWindow::Action::OptionWrite: {
        if (!hooks_.ask_yes_no("Записать option bytes STM32? Неверные биты могут навсегда "
                              "защитить чип от чтения и записи.")) {
            break;
        }
        run_flash_command(flash::stm32_option_write_command(
            req, flash_window_.option_hardware_watchdog(), flash_window_.option_reset_standby(),
            flash_window_.option_reset_stop(), flash_window_.option_user()));
        break;
    }
    }
}

void App::flush() {
    build(true);
}

void App::flash_built_image() {
    if (!last_build_ok_ || !build_result_ || !has_project()) return;
    if (project_dirty() || flash_sources_ != source_times()) {
        invalidate_build();
        add_line("Проект изменился во время сборки. Прошивка отменена. Повторите команду.", Kind::Warn);
        return;
    }
    flash::Request req;
    if (!flash_request(req)) return;
    req.image.elf = build_result_->elf;
    req.image.hex = build_result_->hex;
    req.image.bin = build_result_->bin;
    if (req.target.engine == "esp-idf") {
        // The ESP build writes flash_args: addresses of bootloader, partition table and app.
        std::ifstream args_in(fs::u8path(req.out_dir + "/flash_args"), std::ios::binary);
        if (args_in) {
            std::stringstream text;
            text << args_in.rdbuf();
            req.image.parts = flash::parse_flash_args(text.str(), req.out_dir, &req.flash_mode,
                                                     &req.flash_freq, &req.flash_size);
        }
    }

    const std::string backend = req.backend.empty() ? flash::default_backend(req.target) : req.backend;
    add_line("== Прошивка «" + project_name_ + "» для " + project_target_ + " (" + backend + ")", Kind::Info);
    if (!flash::available(backend)) {
        add_line("Не найдена программа " + flash::tool_name(backend) +
                     ". Установите её в системе (openocd, JLinkExe, avrdude, esptool, dfu-util).", Kind::Warn);
        return;
    }
    if (monitor_window_.connected() || monitor_window_.reconnecting()) {
        monitor_window_.disconnect();
        add_line("Монитор порта закрыт перед прошивкой", Kind::Info);
    }
    start_op(Op::Flash, [req](const job::Log& log) { return flash::run(req, log); }, flash_timeout());
}

bool App::flash_request(flash::Request& req) {
    target::Target t;
    if (!load_project_target(t)) return false;
    req.target = t;
    req.out_dir = project_dir_ + "/build/" + project_target_;
    req.backend = settings_.get("flash.backend");
    req.probe_serial = settings_.get("flash.probe_serial");
    // No port here: flash::run asks for one, or takes the only USB serial port for esptool.
    req.port = selected_port_.empty() ? settings_.get("flash.port") : selected_port_;
    try {
        req.baud = std::stoi(settings_.get("flash.baud", "0"));
    } catch (...) {
        req.baud = 0;
    }
    const std::string programmer = settings_.get("flash.programmer");
    if (!programmer.empty()) req.target.avrdude.programmer = programmer;
    req.verify = settings_.get("flash.verify", "1") == "1";
    req.reset = settings_.get("flash.reset", "1") == "1";
    req.erase = settings_.get("flash.erase", "0") == "1";
    return true;
}

void App::reset_target(bool resume) {
    if (!has_project()) {
        add_line("Сначала откройте или создайте проект", Kind::Warn);
        return;
    }
    flash::Request req;
    if (!flash_request(req)) return;
    const std::string backend = req.backend.empty() ? flash::default_backend(req.target) : req.backend;
    const char* action = resume ? "Запуск" : "Сброс";
    add_line(std::string("== ") + action + " «" + project_name_ + "» для " + project_target_ + " (" + backend + ")",
             Kind::Info);
    if (flash::reset_command(req, resume).empty()) {
        add_line("Сброс без прошивки не поддерживается для " + backend +
                     ". Поддерживаются OpenOCD и esptool.",
                 Kind::Warn);
        return;
    }
    if (!flash::available(backend)) {
        add_line("Не найдена программа " + flash::tool_name(backend) + ".", Kind::Warn);
        return;
    }
    start_op(Op::Reset, [req, resume](const job::Log& log) { return flash::reset(req, resume, log); }, flash_timeout());
}

void App::fetch_sdk(const std::string& name) {
    target::Target t;
    std::string error;
    if (!target::load(target_file(name), t, error)) {
        add_line(error, Kind::Err);
        pending_build_ = false;
        return;
    }
    if (t.sdk.kind.empty()) {
        add_line("Для " + name + " SDK не требуется", Kind::Info);
        pending_build_ = false;
        return;
    }
    pending_target_ = name;
    fetch_root_ = std::make_shared<std::string>();
    auto root = fetch_root_;
    const std::string cache = opts_.data_dir + "/sdk";
    add_line("Загрузка SDK для " + name + "...", Kind::Info);
    start_op(Op::Fetch, [t, cache, root](const job::Log& log) {
        std::string path;
        const int rc = sdk::fetch(t, cache, log, path);
        if (rc == 0) *root = path;
        return rc;
    });
}

void App::choose_sdk(const std::string& name) {
    const std::string dir = hooks_.select_folder("Папка SDK для " + name);
    if (dir.empty()) return;
    set_sdk(name, dir);
    add_line("SDK для " + name + ": " + dir, Kind::Info);
}

void App::download_toolchain(const std::string& name) {
    target::Target t;
    std::string error;
    if (!target::load(target_file(name), t, error)) {
        add_line(error, Kind::Err);
        pending_build_ = false;
        return;
    }
    for (const tools::Tool& tool : tools::manifest()) {
        if (tool.name != t.compiler_tool || tool.platform != tools::host_platform()) continue;
        pending_prefix_ = t.prefix;
        toolchain_bin_ = std::make_shared<std::string>();
        auto bin = toolchain_bin_;
        add_line("Загрузка компилятора " + tool.name + " " + tool.version + " из tools/manifest.json", Kind::Info);
        start_op(Op::Toolchain, [tool, bin](const job::Log& log) {
            const int rc = tools::install(tool, log);
            if (rc == 0) *bin = fs::path(tools::entry_path(tool)).parent_path().u8string();
            return rc;
        });
        return;
    }
    const target::Download* found = target::download_for_this_os(t);
    if (!found) {
        add_line("Для этой системы нет ссылки на компилятор " + t.prefix + "gcc", Kind::Err);
        pending_build_ = false;
        return;
    }
    const target::Download download = *found;
    const std::string prefix = t.prefix;
    const std::string dest = opts_.data_dir + "/toolchains/" + toolchain::prefix_id(prefix);
    pending_prefix_ = prefix;
    toolchain_bin_ = std::make_shared<std::string>();
    auto bin = toolchain_bin_;
    add_line("Загрузка компилятора " + toolchain::tool_name(prefix, "gcc") + " в " + dest, Kind::Info);
    start_op(Op::Toolchain, [download, prefix, dest, bin](const job::Log& log) {
        std::string dir;
        const int rc = toolchain::install(download, prefix, dest, log, dir);
        if (rc == 0) *bin = dir;
        return rc;
    });
}

void App::find_toolchain(const std::string& name) {
    target::Target t;
    std::string error;
    if (!target::load(target_file(name), t, error)) {
        add_line(error, Kind::Err);
        return;
    }
    const std::string dir = toolchain::find_in_path(t.prefix);
    if (dir.empty()) {
        add_line("Компилятор " + toolchain::tool_name(t.prefix, "gcc") + " не найден в PATH", Kind::Warn);
        return;
    }
    const std::string key = "toolchain." + toolchain::prefix_id(t.prefix) + ".dir";
    settings_.set(key, dir);
    save_settings();
    settings_window_.set_value(key, dir);
    add_line("Компилятор найден в PATH: " + dir, Kind::Ok);
    refresh_settings_window();
}

void App::choose_toolchain(const std::string& name) {
    target::Target t;
    std::string error;
    if (!target::load(target_file(name), t, error)) {
        add_line(error, Kind::Err);
        return;
    }
    const std::string dir = hooks_.select_folder("Папка с компилятором " + toolchain::tool_name(t.prefix, "gcc"));
    if (dir.empty()) return;
    if (!toolchain::available(dir, t.prefix)) {
        add_line("В папке " + dir + " нет " + toolchain::tool_name(t.prefix, "gcc"), Kind::Warn);
        return;
    }
    const std::string key = "toolchain." + toolchain::prefix_id(t.prefix) + ".dir";
    settings_.set(key, dir);
    save_settings();
    settings_window_.set_value(key, dir);
    add_line("Компилятор: " + dir, Kind::Ok);
    refresh_settings_window();
}

void App::build(bool flash_after) {
    if (!has_project()) {
        add_line("Сначала откройте или создайте проект", Kind::Warn);
        return;
    }
    panel_tab_ = PanelTab::Output;
    if (console_collapsed_) { console_collapsed_ = false; console_h_ = console_h_saved_; }
    if (busy()) {
        add_line("Дождитесь окончания текущей операции", Kind::Warn);
        return;
    }
    target::Target t;
    if (!load_project_target(t)) return;

    std::string reason;
    if (!prepare_sdk(t)) {
        if (op_ == Op::CopySdk) {
            pending_build_ = true;
            pending_flash_ = flash_after;
        }
        return;
    }
    // A project with its own linker script (generated without a template) builds without the SDK.
    if (project_linker_.empty() && !sdk_ready(t, reason)) {
        if (uses_local_sdk(t) && is_file(build_sdk(t) + "/sdk.lock")) {
            add_line(t.engine == "esp-idf" ? reason : "В локальном SDK отсутствует скрипт линковщика: " + t.linker_script, Kind::Err);
            return;
        }
        add_line(reason + ". Загрузите SDK: меню «Проект» → «Загрузить SDK» или настройки → SDK.", Kind::Warn);
        if (hooks_.ask_yes_no("SDK для " + t.name + " не загружен. Загрузить его сейчас?")) {
            pending_build_ = true;
            fetch_sdk(t.name);
            pending_flash_ = flash_after && pending_build_ && op_ == Op::Fetch;
        } else {
            pending_flash_ = false;
        }
        return;
    }
    if (!toolchain::available(compiler_dir(t, toolchain_dir(t.prefix)), t.prefix)) {
        add_line("Компилятор не найден: " + toolchain::tool_name(t.prefix, "gcc")
                     + ". Укажите папку в настройках (Компилятор) или скачайте компилятор.", Kind::Warn);
        if (compiler_download_available(t) && hooks_.ask_yes_no("Компилятор " + toolchain::tool_name(t.prefix, "gcc") + " не найден. Скачать?")) {
            pending_build_ = true;
            download_toolchain(t.name);
            pending_flash_ = flash_after && pending_build_ && op_ == Op::Toolchain;
        } else {
            pending_flash_ = false;
        }
        return;
    }
    if (settings_.get("build.save_before", "1") == "1" && !save_project_tabs()) return;
    if (flash_after && project_dirty()) {
        add_line("Сохраните изменения перед прошивкой.", Kind::Warn);
        return;
    }
    build_invalidated_ = false;
    flash_sources_.clear();
    if (flash_after) flash_sources_ = source_times();

    diags_.clear();
    last_build_ok_ = false;
    build_log_.clear();
    has_report_ = false;
    has_disasm_ = false;
    disasm_ = analysis::Disassembly{};
    if (analysis_.is_open()) {
        analysis_.clear_disassembly();
    }
    build_result_ = std::make_shared<builder::Result>();

    if (t.engine == "esp-idf") {
        espbuild::Options options;
        options.target_dir = target_dir(t.name);
        options.idf_root = build_sdk(t);
        options.toolchain_dir = toolchain_dir(t.prefix);
        if (!t.compiler_tool.empty()) {
            // The compiler from tools/manifest.json, when it is installed, is the one the build uses.
            const std::string own = tools::find(t.compiler_tool);
            if (!own.empty()) options.toolchain_dir = fs::path(own).parent_path().u8string();
        }
        options.idf_target = t.idf_target.empty() ? t.name : t.idf_target;
        options.arch = (t.core.rfind("riscv", 0) == 0) ? "riscv" : "xtensa";
        options.ld_dir = t.ld_dir.empty() ? options.idf_target : t.ld_dir;
        options.soc_dir = t.soc_dir.empty() ? options.idf_target : t.soc_dir;
        options.efuse_target = t.efuse_target.empty() ? options.idf_target : t.efuse_target;
        options.compiler_prefix = t.prefix;
        options.rom_ld = t.rom_ld;
        options.idf_arch_flags = t.idf_arch_flags;
        options.project_dir = project_dir_;
        options.out_dir = project_dir_ + "/build/" + project_target_;
        options.sdkconfig = project_dir_ + "/sdkconfig";
        // Accept both our layout (src/) and standard ESP-IDF layout (main/).
        if (is_file(project_dir_ + "/src/main.c") || is_dir(project_dir_ + "/src")) options.main_dir = project_dir_ + "/src";
        else if (is_dir(project_dir_ + "/main")) options.main_dir = project_dir_ + "/main";
        else options.main_dir = project_dir_ + "/src";
        const builder::Options bo = build_options(t);
        options.opt = bo.opt;
        options.c_std = bo.c_std;
        options.debug = bo.debug;
        options.extra_warnings = bo.extra_warnings;
        options.cflags = bo.cflags;
        options.ldflags = bo.ldflags;
        options.app_name = project_name_.empty() ? t.id : project_name_;
        options.jobs = 0;
        auto result = build_result_;
        add_line("== Сборка «" + project_name_ + "» для " + project_target_ + " (ESP-IDF)", Kind::Info);
        const bool started = start_op(Op::Build, [options, result](const job::Log& log) {
            espbuild::Result r;
            const int rc = espbuild::build(options, log, r);
            if (rc == 0) {
                result->elf = r.elf;
                result->bin = r.bin;
                result->map = r.map;
            }
            return rc;
        });
        if (started) pending_flash_ = flash_after;
    if (started && analysis_.is_open()) analysis_.set_disasm_loading(true);
        return;
    }

    builder::Request req;
    req.target = t;
    req.sdk_root = build_sdk(t);
    req.target_dir = target_dir(t.name);
    req.project_dir = project_dir_;
    req.project_linker = project_linker_;
    req.out_dir = project_dir_ + "/build/" + project_target_;
    req.options = build_options(t);
    auto result = build_result_;
    has_disasm_ = false;
    disasm_ = analysis::Disassembly{};
    if (analysis_.is_open()) analysis_.clear_disassembly();
    add_line("== Сборка «" + project_name_ + "» для " + project_target_, Kind::Info);
    const bool started = start_op(Op::Build, [req, result](const job::Log& log) {
        builder::Result r;
        const int rc = builder::build(req, log, r);
        if (rc == 0) *result = r;
        return rc;
    });
    if (started) pending_flash_ = flash_after;
    if (started && analysis_.is_open()) analysis_.set_disasm_loading(true);
}

void App::refresh_report() {
    if (!has_project()) return;
    target::Target t;
    if (!load_project_target(t)) return;
    const std::string out = project_dir_ + "/build/" + project_target_;
    const std::string base = t.engine == "esp-idf" ? project_name_ : t.id;
    analysis::Input in;
    in.elf = out + "/" + base + ".elf";
    in.map = out + "/" + base + ".map";
    in.bin = out + "/" + base + ".bin";
    for (const target::Region& r : t.regions) {
        analysis::Region a;
        a.name = r.name;
        a.origin = r.origin;
        a.length = r.length;
        a.bounded = true;
        in.regions.push_back(a);
    }
    in.log = build_log_;
    report_ = analysis::build_report(in);
    has_report_ = true;
    if (analysis_.is_open()) analysis_.set_report(project_target_, report_);
}

void App::start_disasm() {
    if (!build_result_ || build_result_->elf.empty() || !has_project()) return;
    target::Target t;
    if (!load_project_target(t)) return;
    const std::string objdump = toolchain::tool_command(compiler_dir(t, toolchain_dir(t.prefix)), t.prefix, "objdump");
    const std::string elf = build_result_->elf;
    disasm_output_.clear();
    start_op(Op::Disasm, [objdump, elf](const job::Log& log) {
        return job::run_command(objdump + " -d " + wrap_path(elf) + " 2>&1", log);
    });
}

void App::open_analysis() {
    if (!analysis_.open(ui_.palette, fonts_)) {
        add_line("Не открылось окно анализа", Kind::Err);
        return;
    }
    if (!has_report_) refresh_report();
    if (has_report_) analysis_.set_report(project_target_, report_);
    if (has_disasm_) {
        analysis_.set_disassembly(disasm_);
    } else if (!busy()) {
        start_disasm();
    }
    analysis_.set_disasm_loading(op_ == Op::Build || op_ == Op::Disasm);
}

std::string App::target_file(const std::string& name) const {
    for (const target::IndexEntry& e : index_) {
        if (e.name == name) return opts_.repo + "/targets/" + e.path;
    }
    return {};
}

std::string App::target_dir(const std::string& name) const {
    std::string file = target_file(name);
    if (file.size() > 5 && file.compare(file.size() - 5, 5, ".json") == 0) file.resize(file.size() - 5);
    return file;
}

std::vector<TargetInfo> App::target_infos() const {
    std::vector<TargetInfo> out;
    for (const std::string& name : targets_) {
        target::Target t;
        std::string error;
        if (!target::load(target_file(name), t, error)) continue;
        TargetInfo info;
        info.name = name;
        info.prefix = t.prefix;
        info.sdk_path = sdk_for(name);
        info.sdk_required = !t.sdk.kind.empty();
        std::string reason;
        info.sdk_ok = sdk_ready(t, reason, true);
        info.toolchain_dir = compiler_dir(t, toolchain_dir(t.prefix));
        info.toolchain_ok = toolchain::available(info.toolchain_dir, t.prefix);
        if (info.toolchain_ok) info.toolchain_version = toolchain::version(info.toolchain_dir, t.prefix);
        info.can_download = compiler_download_available(t);
        out.push_back(info);
    }
    return out;
}

SettingsWindow::Values App::settings_values() const {
    SettingsWindow::Values v;
    v["ui.light"] = light_ ? "1" : "0";
    v["ui.open_last"] = settings_.get("ui.open_last", "0");
    v["ui.console_lines"] = std::to_string(console_limit_);
    v["build.opt"] = settings_.get("build.opt");
    v["build.std"] = settings_.get("build.std");
    v["build.debug"] = settings_.get("build.debug", "0");
    v["build.wextra"] = settings_.get("build.wextra", "0");
    v["build.save_before"] = settings_.get("build.save_before", "1");
    v["build.cflags"] = settings_.get("build.cflags");
    v["build.ldflags"] = settings_.get("build.ldflags");
    v["flash.backend"] = settings_.get("flash.backend");
    v["flash.port"] = settings_.get("flash.port");
    v["flash.baud"] = settings_.get("flash.baud");
    v["flash.timeout_s"] = settings_.get("flash.timeout_s", "120");
    v["flash.programmer"] = settings_.get("flash.programmer");
    v["flash.verify"] = settings_.get("flash.verify", "1");
    v["flash.reset"] = settings_.get("flash.reset", "1");
    v["flash.erase"] = settings_.get("flash.erase", "0");
    v["flash.open_monitor"] = settings_.get("flash.open_monitor", "0");
    for (const std::string& name : targets_) {
        target::Target t;
        std::string error;
        if (!target::load(target_file(name), t, error)) continue;
        const std::string key = "toolchain." + toolchain::prefix_id(t.prefix) + ".dir";
        v[key] = settings_.get(key);
    }
    return v;
}

void App::apply_settings(const SettingsWindow::Values& values) {
    lsp_stop();
    for (const auto& [key, value] : values) {
        const bool ours = key.rfind("toolchain.", 0) == 0 || key.rfind("build.", 0) == 0 ||
                          key.rfind("ui.", 0) == 0 || key.rfind("flash.", 0) == 0;
        if ((key.rfind("build.",0)==0 || key.rfind("toolchain.",0)==0) && settings_.get(key) != value)
            invalidate_build();
        if (ours && key != "ui.light") settings_.set(key, value);
    }
    const auto light = values.find("ui.light");
    if (light != values.end()) light_ = light->second == "1";
    ui_.palette = light_ ? ui::light_palette() : ui::dark_palette();
    analysis_.set_palette(ui_.palette);
    settings_window_.set_palette(ui_.palette);
    probe_window_.set_palette(ui_.palette);
    readiness_window_.set_palette(ui_.palette);
    library_window_.set_palette(ui_.palette);
    search_window_.set_palette(ui_.palette);
    start_window_.set_palette(ui_.palette);
    flash_window_.set_palette(ui_.palette);
    monitor_window_.set_palette(ui_.palette);
    pinout_window_.set_palette(ui_.palette);
    chip_window_.set_palette(ui_.palette);
    svd_window_.set_palette(ui_.palette);
    settings_.set("theme", light_ ? "light" : "dark");
    const auto lines = values.find("ui.console_lines");
    if (lines != values.end()) {
        try {
            console_limit_ = std::clamp(std::stoi(lines->second), 100, 100000);
        } catch (...) {
            add_line("Строк в выводе: нужно целое число", Kind::Warn);
        }
    }
    const auto timeout = values.find("flash.timeout_s");
    if (timeout != values.end()) {
        try {
            if (std::stoi(timeout->second) < 0) throw std::invalid_argument("negative");
        } catch (...) {
            settings_.set("flash.timeout_s", "120");
            add_line("Таймаут прошивки: нужно целое число секунд (0 — без лимита), оставлено 120", Kind::Warn);
        }
    }
    save_settings();
    refresh_start_window();
    add_line("Настройки сохранены", Kind::Ok);
}

void App::refresh_settings_window() {
    if (settings_window_.is_open()) settings_window_.set_targets(target_infos());
}

void App::open_settings() {
    if (!settings_window_.open(ui_.palette, fonts_)) {
        add_line("Не открылось окно настроек", Kind::Err);
        return;
    }
    settings_window_.set_action([this](const std::string& action, const std::string& arg) {
        settings_action(action, arg);
    });
    settings_window_.set_values(settings_values());
    settings_window_.set_targets(target_infos());
    settings_window_.set_info(opts_.data_dir);
}

void App::settings_action(const std::string& action, const std::string& arg) {
    if (action == "close") {
        settings_window_.close();
    } else if (action == "cancel") {
        settings_window_.set_values(settings_values());
    } else if (action == "apply") {
        apply_settings(settings_window_.draft());
        refresh_settings_window();
    } else if (action == "find_toolchain") {
        find_toolchain(arg);
    } else if (action == "choose_toolchain") {
        choose_toolchain(arg);
    } else if (action == "download_toolchain") {
        download_toolchain(arg);
    } else if (action == "fetch_sdk") {
        fetch_sdk(arg);
    } else if (action == "choose_sdk") {
        choose_sdk(arg);
    } else if (action == "scan_ports") {
        const std::vector<std::string> ports = probe::serial_ports();
        if (ports.empty()) {
            add_line("COM-порты не найдены", Kind::Warn);
        } else {
            settings_window_.set_value("flash.port", ports.front());
            add_line("Порты: " + [&ports] {
                std::string all;
                for (const std::string& p : ports) all += (all.empty() ? "" : ", ") + p;
                return all;
            }(), Kind::Info);
        }
    }
}

void App::on_output(const std::string& line) {
    if (op_ == Op::Disasm) {
        disasm_output_.push_back(line);
        return;
    }
    if (op_ == Op::Build) {
        build_log_.push_back(line);
        diag::Diagnostic d;
        if (diag::parse(line, d)) {
            diags_.push_back(d);
            add_line(line, d.error ? Kind::Err : Kind::Warn, true, d);
            return;
        }
    }
    if (op_ == Op::Flash || op_ == Op::Reset || op_ == Op::Fuse) {
        const bool failed = line.find("Error") != std::string::npos || line.find("error") != std::string::npos ||
                            line.find("failed") != std::string::npos || line.find("не удалась") != std::string::npos ||
                            line.find("не найдена") != std::string::npos;
        add_line(line, failed ? Kind::Err : Kind::Output);
        return;
    }
    if (op_ == Op::Fetch && !line.empty()) {
        add_line(line, Kind::Output);
        return;
    }
    add_line(line, Kind::Output);
}

void App::finish_op() {
    const Op op = op_;
    op_ = Op::None;
    const int code = task_.exit_code();
    const bool then_build = pending_build_;
    pending_build_ = false;
    const bool then_flash = pending_flash_;
    pending_flash_ = false;
    const bool timed_out = task_.timed_out();
    const bool interrupted = timed_out || task_.cancelled();

    if (interrupted) {
        if (op == Op::Build) last_build_ok_ = false;
        if (op == Op::Disasm) disasm_output_.clear();
        const char* what = op == Op::Build      ? "Сборка"
                           : op == Op::Flash    ? "Прошивка"
                           : op == Op::Reset    ? "Сброс"
                           : op == Op::Fuse     ? "Fuses"
                           : op == Op::Fetch    ? "Загрузка SDK"
                           : op == Op::Toolchain ? "Загрузка компилятора"
                           : op == Op::Tools    ? "Установка инструментов"
                                                : "Операция";
        add_line(std::string(what) + (timed_out ? " прервана: таймаут" : " отменена"),
                 timed_out ? Kind::Err : Kind::Warn);
    } else if (op == Op::Build && build_invalidated_) {
        add_line("Проект или параметры изменились. Результат сборки отброшен.", Kind::Warn);
    } else if (op == Op::Build) {
        if (code == 0) {
            last_build_ok_ = true;
            add_line("Сборка прошла успешно", Kind::Ok);
            if (build_result_) {
                add_line("  " + build_result_->hex, Kind::Ok);
                add_line("  " + build_result_->bin, Kind::Ok);
            }
            refresh_report();
        } else {
            refresh_report();
            if (!report_.error.empty()) {
                add_line("Сборка не удалась: " + report_.error, Kind::Err);
            } else {
                int errors = 0;
                for (const auto& d : diags_) errors += d.error ? 1 : 0;
                add_line("Сборка не удалась, ошибок: " + std::to_string(errors), Kind::Err);
            }
        }
        if (then_flash && code == 0) flash_built_image();
    } else if (op == Op::Flash) {
        add_line(code == 0 ? "Прошивка завершена" : "Прошивка не удалась", code == 0 ? Kind::Ok : Kind::Err);
        flash_window_.set_status(code == 0 ? "прошивка завершена" : "прошивка не удалась");
        if (code == 0 && settings_.get("flash.open_monitor", "0") == "1") {
            open_monitor_window();
        }
    } else if (op == Op::Fuse) {
        if (code == 0) {
            std::string result = "fuses: готово";
            if (fuse_output_) {
                std::uint8_t value = 0;
                if (flash::parse_fuse_hex(*fuse_output_, value)) flash_window_.set_fuse(fuse_memory_, value);
                else result = "не удалось разобрать ответ avrdude";
            } else if (!fuse_write_value_.empty()) {
                std::uint8_t value = 0;
                if (flash::parse_fuse_hex(fuse_write_value_, value)) flash_window_.set_fuse(fuse_memory_, value);
            } else if (!option_read_file_.empty()) {
                bool ok = false;
                const std::string data = read_file(option_read_file_, ok);
                const std::vector<std::uint8_t> bytes(data.begin(), data.end());
                if (ok && !bytes.empty()) flash_window_.set_option_bytes(bytes);
                else result = "option bytes не прочитаны";
            }
            flash_window_.set_status(result);
        } else {
            flash_window_.set_status("операция с fuses не удалась");
        }
    } else if (op == Op::Tools) {
        add_line(code == 0 ? "Инструменты установлены" : "Не все инструменты установлены",
                 code == 0 ? Kind::Ok : Kind::Err);
    } else if (op == Op::Library) {
        add_line(code == 0 ? "Операция с библиотекой завершена" : "Операция с библиотекой не удалась",
                 code == 0 ? Kind::Ok : Kind::Err);
    } else if (op == Op::Reset) {
        add_line(code == 0 ? "Готово" : "Сброс не удался", code == 0 ? Kind::Ok : Kind::Err);
        flash_window_.set_status(code == 0 ? "сброс выполнен" : "сброс не удался");
    } else if (op == Op::CopySdk) {
        if (code == 0) {
            local_sdk_ready_ = local_sdk_ && is_file(project_dir_ + "/sdk/" + project_target_ + "/sdk.lock");
            refresh_tree();
            lsp_stop();
            add_line("Копирование SDK завершено", Kind::Ok);
            if (then_build) build(then_flash);
        }
    } else if (op == Op::Fetch) {
        if (code == 0 && fetch_root_ && !fetch_root_->empty()) {
            set_sdk(pending_target_, *fetch_root_);
            add_line("SDK для " + pending_target_ + " готов: " + *fetch_root_, Kind::Ok);
            if (op_ == Op::CopySdk) {
                pending_build_ = then_build;
                pending_flash_ = then_flash;
            } else if (then_build) build(then_flash);
        } else {
            add_line("Не удалось загрузить SDK для " + pending_target_, Kind::Err);
        }
    } else if (op == Op::Toolchain) {
        if (code == 0 && toolchain_bin_ && !toolchain_bin_->empty()) {
            const std::string key = "toolchain." + toolchain::prefix_id(pending_prefix_) + ".dir";
            settings_.set(key, *toolchain_bin_);
            save_settings();
            settings_window_.set_value(key, *toolchain_bin_);
            add_line("Компилятор установлен: " + *toolchain_bin_, Kind::Ok);
            refresh_settings_window();
            if (then_build) build(then_flash);
        } else {
            add_line("Компилятор не установлен", Kind::Err);
        }
    } else if (op == Op::Disasm) {
        disasm_ = analysis::parse_disasm(disasm_output_);
        has_disasm_ = true;
        disasm_output_.clear();
        if (analysis_.is_open()) analysis_.set_disassembly(disasm_);
    }
    if (!interrupted && !busy() && !has_disasm_ && build_result_ && !build_result_->elf.empty()) start_disasm();
    if (analysis_.is_open()) analysis_.set_disasm_loading(op_ == Op::Build || op_ == Op::Disasm);
    fuse_output_.reset();
    fuse_memory_.clear();
    fuse_write_value_.clear();
    option_read_file_.clear();
    if (flash_window_.is_open() && (op == Op::Flash || op == Op::Reset || op == Op::Fuse)) refresh_flash_window();
    if (readiness_window_.is_open()) refresh_readiness_window();
    if (op == Op::Library) { refresh_tree(); refresh_library_window(); }
}

void App::poll_task() {
    for (const std::string& line : task_.take_lines()) on_output(line);
    if (op_ != Op::None && !task_.running()) {
        for (const std::string& line : task_.take_lines()) on_output(line);
        finish_op();
    }
}

void App::set_clip(const ui::Rect& r) {
    SDL_Rect c{static_cast<int>(r.x), static_cast<int>(r.y), static_cast<int>(r.w), static_cast<int>(r.h)};
    SDL_SetRenderClipRect(renderer_, &c);
}

void App::clear_clip() {
    SDL_SetRenderClipRect(renderer_, nullptr);
}

void App::compute_layout() {
    const float w = static_cast<float>(width_);
    const float h = static_cast<float>(height_);
    const float btn_y = (kTitleH - 28.0f) / 2.0f;

    layout_.title = ui::Rect{0, 0, w, kTitleH + 40};

    // Grouped menus (VS Code / Keil): File, Edit, View, Build, Debug, Tools.
    float mx = 36.0f;
    auto place_menu = [&](float width) {
        ui::Rect r{mx, btn_y, width, 28};
        mx += width + 4.0f;
        return r;
    };
    layout_.menu_file = place_menu(64);
    layout_.menu_edit = place_menu(70);
    layout_.menu_view = place_menu(54);
    layout_.menu_build = place_menu(72);
    layout_.menu_debug = place_menu(76);
    layout_.menu_tools = place_menu(104);
    // Keep every command available at the minimum width. Expand common
    // actions to include labels only when the whole group fits.
    float x = 8;
    auto place = [&](float width = 32) {
        const ui::Rect r{x, kTitleH + 6, width, 28};
        x += width;
        return r;
    };
    layout_.create = place();
    layout_.open = place();
    layout_.save = place();
    x += 12;
    layout_.chip = place();
    layout_.target = place(w >= 800 ? 210 : 160);
    x += 6;
    layout_.config = place(92);
    x += 12;
    layout_.build = place(w >= 900 ? 102 : 32);
    layout_.flash = place(w >= 900 ? 106 : 32);
    x += 12;
    layout_.run = place();
    layout_.stop = place();
    x += 12;
    layout_.monitor = place(w >= 1080 ? 108 : 32);
    layout_.analysis = place(w >= 1080 ? 96 : 32);
    layout_.theme = {w - 76, kTitleH + 6, 32, 28};
    layout_.settings = {w - 40, kTitleH + 6, 32, 28};
    for (int i = 0; i < 3; ++i) {
        layout_.caption[i] = ui::Rect{w - (3 - i) * kCaptionW, 0, kCaptionW, kTitleH};
    }
    layout_.status = ui::Rect{0, h - kStatusH, w, kStatusH};
    // The tree and the console are resized by dragging their splitters; the sizes are kept in
    // the settings, so they stay where the user put them. (VS Code: sidebar/bottom panel can be hidden.)
    const float tree_w = tree_collapsed_ ? 0.0f : std::clamp(tree_w_, 160.0f, std::max(160.0f, w * 0.5f));
    const float console_h = console_collapsed_ ? 0.0f : std::clamp(console_h_, 80.0f, std::max(80.0f, h * 0.6f));
    layout_.console = ui::Rect{0, h - kStatusH - console_h, w, console_h};
    // Bottom panel tabs (VS Code / Keil): Output + Problems + Monitor in one place.
    layout_.panel_output_tab = ui::Rect{8.0f, layout_.console.y + 4.0f, 86.0f, 22.0f};
    layout_.panel_problems_tab = ui::Rect{98.0f, layout_.console.y + 4.0f, 120.0f, 22.0f};
    layout_.panel_monitor_tab = ui::Rect{222.0f, layout_.console.y + 4.0f, 110.0f, 22.0f};
    const float body_top = layout_.title.h;
    const float body_h = layout_.console.y - body_top;
    layout_.tree = ui::Rect{0, body_top, tree_w, body_h};
    layout_.sidebar_project_tab = ui::Rect{4.0f, body_top + 4.0f, 86.0f, 24.0f};
    layout_.sidebar_search_tab = ui::Rect{94.0f, body_top + 4.0f, 86.0f, 24.0f};
    layout_.split_tree = ui::Rect{tree_w - kSplitW / 2.0f, body_top, kSplitW, body_h};
    layout_.split_console = ui::Rect{0, layout_.console.y - kSplitW / 2.0f, w, kSplitW};
    const float debug_w = debug_open_ ? kDebugW : 0.0f;
    layout_.debug = ui::Rect{w - debug_w, body_top, debug_w, body_h};
    layout_.tabs = ui::Rect{tree_w, body_top, w - tree_w - debug_w, kTabsH};
    layout_.editor = ui::Rect{tree_w, body_top + kTabsH, w - tree_w - debug_w, body_h - kTabsH};
}

void App::run_menu_action(int action) {
    const auto a = static_cast<MenuAction>(action);
    switch (a) {
        case MenuAction::NewProject: open_chip_window(); break; // VS Code/Keil: создание проекта начинается с выбора цели
        case MenuAction::OpenProject: open_project_dialog(); break;
        case MenuAction::OpenProjectFolder: open_project_folder(); break;
        case MenuAction::NewFile: new_file(); break;
        case MenuAction::OpenFile: open_file_dialog(); break;
        case MenuAction::Save: save_file(); break;
        case MenuAction::SaveAs: save_file_as(); break;
        case MenuAction::Settings: open_settings(); break;
        case MenuAction::Quit: if (confirm_all_tabs()) quit_ = true; break;
        case MenuAction::Find: open_find_bar(FindMode::Find); break;
        case MenuAction::Replace: open_find_bar(FindMode::Replace); break;
        case MenuAction::ProjectReplace: open_find_bar(FindMode::ProjectReplace); break;
        case MenuAction::GoTo: open_find_bar(FindMode::GoTo); break;
        case MenuAction::FilePicker: open_find_bar(FindMode::File); break;
        case MenuAction::SymbolPicker: open_find_bar(FindMode::Symbol); break;
        case MenuAction::Snippet: open_find_bar(FindMode::Snippet); break;
        case MenuAction::Back: go_back(); break;
        case MenuAction::Bookmark: bookmark(true,false); break;
        case MenuAction::NextBookmark: bookmark(false,false); break;
        case MenuAction::References: lsp_references(); break;
        case MenuAction::Rename: open_find_bar(FindMode::Rename); break;
        case MenuAction::Format: lsp_format(); break;
        case MenuAction::Signature: lsp_signature(); break;
        case MenuAction::Fix: lsp_fix(); break;
        case MenuAction::Hover: lsp_hover(); break;
        case MenuAction::FindInProject: focus_search(); break;
        case MenuAction::ViewAnalysis: open_analysis(); break;
        case MenuAction::ViewProblems: panel_tab_ = PanelTab::Problems; open_problems_window(); break;
        case MenuAction::ViewMonitor: open_monitor_window(); break;
        case MenuAction::ViewSvd: open_svd_window(); break;
        case MenuAction::ViewPins: open_pinout_window(); break;
        case MenuAction::ViewDebugPanel: toggle_debug_panel(); break;
        case MenuAction::ViewProjects: open_start_window(); break;
        case MenuAction::ViewOutput: panel_tab_ = PanelTab::Output; if (console_collapsed_) { console_collapsed_ = false; console_h_ = console_h_saved_; } break;
        case MenuAction::ViewProblemsPanel: panel_tab_ = PanelTab::Problems; if (console_collapsed_) { console_collapsed_ = false; console_h_ = console_h_saved_; } break;
        case MenuAction::ToggleSidebar:
            if (tree_collapsed_) { tree_collapsed_ = false; tree_w_ = tree_w_saved_; }
            else { tree_w_saved_ = tree_w_; tree_collapsed_ = true; }
            break;
        case MenuAction::TogglePanel:
            if (console_collapsed_) { console_collapsed_ = false; console_h_ = console_h_saved_; }
            else { console_h_saved_ = std::max(120.0f, console_h_); console_collapsed_ = true; }
            break;
        case MenuAction::Build: build(); break;
        case MenuAction::Flash: flush(); break;
        case MenuAction::Reset: reset_target(false); break;
        case MenuAction::Run: reset_target(true); break;
        case MenuAction::LoadSdk: if (!targets_.empty()) fetch_sdk(targets_[target_index_]); break;
        case MenuAction::ChooseSdk: if (!targets_.empty()) choose_sdk(targets_[target_index_]); break;
        case MenuAction::InstallTools: install_tools(); break;
        case MenuAction::Readiness: open_readiness_window(); break;
        case MenuAction::ExportCompileCommands: export_compile_commands(); break;
        case MenuAction::DebugStart: debug_command(debug::Key::F5, false); break;
        case MenuAction::DebugPause: debug_command(debug::Key::F6, false); break;
        case MenuAction::DebugStop: debug_command(debug::Key::F5, true); break;
        case MenuAction::DebugBreakpoint: debug_command(debug::Key::F9, false); break;
        case MenuAction::DebugStepOver: debug_command(debug::Key::F10, false); break;
        case MenuAction::DebugStepInto: debug_command(debug::Key::F11, false); break;
        case MenuAction::DebugStepOut: debug_command(debug::Key::F11, true); break;
        case MenuAction::DebugPanel: toggle_debug_panel(); break;
        case MenuAction::Chip: open_chip_window(); break;
        case MenuAction::Probes: scan_probes(); open_probe_window(); break;
        case MenuAction::FlashPanel: open_flash_window(); break;
        case MenuAction::Libraries: open_library_window(); break;
        case MenuAction::SearchProject: focus_search(); break;
        case MenuAction::SaveLog: save_console_log(); break;
        case MenuAction::CopyLog: copy_console_log(); break;
    }
}

void App::new_project_dialog() {
    const std::string dir = hooks_.select_folder("Папка для нового проекта");
    if (dir.empty()) return;
    create_project(dir);
}

void App::open_project_dialog() {
    const std::string dir = hooks_.select_folder("Папка проекта");
    if (!dir.empty()) open_project(dir);
}

void App::open_file_dialog() {
    const std::string path = hooks_.open_file();
    if (!path.empty()) open_file(path);
}

void App::draw_caption_icons(const ui::Rect& r, int which, bool maximized) {
    const float cx = r.x + r.w / 2.0f;
    const float cy = r.y + r.h / 2.0f;
    set_render_color(renderer_, ui_.palette.text);
    if (which == 0) {
        SDL_RenderLine(renderer_, cx - 5, cy, cx + 5, cy);
    } else if (which == 1) {
        const float x0 = cx - 5;
        const float y0 = cy - 5;
        if (maximized) {
            SDL_RenderLine(renderer_, x0 + 3, y0 - 3, x0 + 13, y0 - 3);
            SDL_RenderLine(renderer_, x0 + 13, y0 - 3, x0 + 13, y0 + 7);
        }
        SDL_RenderLine(renderer_, x0, y0, x0 + 10, y0);
        SDL_RenderLine(renderer_, x0 + 10, y0, x0 + 10, y0 + 10);
        SDL_RenderLine(renderer_, x0 + 10, y0 + 10, x0, y0 + 10);
        SDL_RenderLine(renderer_, x0, y0 + 10, x0, y0);
    } else {
        SDL_RenderLine(renderer_, cx - 5, cy - 5, cx + 5, cy + 5);
        SDL_RenderLine(renderer_, cx + 5, cy - 5, cx - 5, cy + 5);
    }
}

void App::draw_titlebar() {
    const auto& pal = ui_.palette;
    using ui::Icon;
    ui::fill_rect(ui_, layout_.title, pal.panel_bg);
    ui::fill_rect(ui_, {0, 0, float(width_), kTitleH}, light_ ? pal.button_bg : SDL_Color{9,10,18,255});
    auto* logo = static_cast<SDL_Texture*>(SDL_GetPointerProperty(
        SDL_GetRendererProperties(renderer_), "glitch.logo", nullptr));
    if (logo) {
        const SDL_FRect dst{6, 4, 26, 26};
        SDL_RenderTexture(renderer_, logo, nullptr, &dst);
    } else {
        ui::icon(ui_, Icon::Mark, 11, 9, pal.accent);
    }
    ui::separator(ui_, {0, layout_.title.h - 1, float(width_), 1});
    for (const auto& r : {layout_.chip, layout_.build, layout_.run, layout_.monitor, layout_.theme})
        ui::separator(ui_, {r.x - 6, r.y + 4, 1, 20});

    const auto& defs = menus();
    const ui::Rect rects[] = {layout_.menu_file, layout_.menu_edit, layout_.menu_view,
                              layout_.menu_build, layout_.menu_debug, layout_.menu_tools};
    for (std::size_t i = 0; i < defs.size() && i < 6; ++i) {
        const MenuDef& m = defs[i];
        const int choice = ui::menu(ui_, m.id, rects[i], m.label, m.items, m.width);
        if (choice >= 0 && choice < static_cast<int>(m.actions.size())) {
            run_menu_action(static_cast<int>(m.actions[static_cast<std::size_t>(choice)]));
        }
    }

    if (targets_.empty()) {
        ui::button(ui_, "target", layout_.target, "нет целей", false);
    } else {
        const int picked = ui::dropdown(ui_, "target", layout_.target, targets_, target_index_);
        if (picked >= 0) select_target(picked);
    }

    {
        std::vector<std::string> envs = {"debug", "release"};
        for (const auto& kv : project_envs_) {
            bool seen = false;
            for (const auto& e : envs) if (e == kv.first) { seen = true; break; }
            if (!seen) envs.push_back(kv.first);
        }
        int cur = 0;
        for (std::size_t i = 0; i < envs.size(); ++i) if (envs[i] == project_env_) cur = static_cast<int>(i);
        if (layout_.config.w > 0) {
            if (has_project()) {
                const int picked = ui::dropdown(ui_, "config", layout_.config, envs, cur);
                if (picked >= 0 && picked < static_cast<int>(envs.size())) set_build_env(envs[picked]);
            } else {
                ui::button(ui_, "config", layout_.config, project_env_.empty() ? "Debug" : project_env_.c_str(), false);
            }
        }
    }
    const auto gold = light_ ? SDL_Color{151,93,12,255} : SDL_Color{243,191,100,255};
    const auto green = light_ ? SDL_Color{17,117,82,255} : SDL_Color{104,214,155,255};
    const auto red = light_ ? SDL_Color{178,44,68,255} : SDL_Color{241,113,129,255};
    const char* hint = "";
    auto tool = [&](ui::Rect r, const char* id, Icon glyph, SDL_Color color,
                    const char* help, const char* label = "", bool enabled = true) {
        const bool clicked = ui::tool_button(ui_, id, r, enabled);
        if (ui_.open_popup.empty() && ui::contains(r, ui_.input.mouse_x, ui_.input.mouse_y)) hint = help;
        ui::icon(ui_, glyph, r.x + 8, r.y + 6, enabled ? color : pal.text_dim);
        if (r.w > 32)
            ui::draw_text(ui_, fonts_.regular, label, r.x + 31, r.y + (r.h - ui::text_height(fonts_.regular))/2,
                          enabled ? pal.text : pal.text_dim);
        return clicked;
    };
    if (tool(layout_.create,"new",Icon::New,pal.text,"Создать файл")) new_file();
    if (tool(layout_.open,"open",Icon::Open,gold,"Открыть проект   Ctrl+Shift+O")) open_project_dialog();
    if (tool(layout_.save,"save",Icon::Save,pal.link,"Сохранить файл   Ctrl+S","",editor_active())) save_file();
    if (tool(layout_.chip,"chip",Icon::Chip,pal.accent,"Выбрать микроконтроллер")) open_chip_window();
    const bool ready = has_project() && !busy();
    if (tool(layout_.build,"build",Icon::Build,gold,"Собрать   Ctrl+B","Собрать",ready)) build();
    if (tool(layout_.flash,"flash",Icon::Flash,pal.link,"Прошить   Ctrl+Shift+B","Прошить",ready)) flush();
    if (tool(layout_.run,"debug_run",Icon::Run,green,"Пуск / продолжить   F5","",ready))
        debug_command(debug::Key::F5, false);
    if (tool(layout_.stop,"debug_stop",Icon::Stop,red,"Остановить отладку   Shift+F5"))
        debug_command(debug::Key::F5, true);
    if (tool(layout_.monitor,"monitor",Icon::Terminal,green,"Монитор порта","Монитор")) open_monitor_window();
    if (tool(layout_.analysis,"analysis",Icon::Chart,pal.accent,"Анализ прошивки   Ctrl+M","Анализ")) open_analysis();
    if (tool(layout_.theme,"theme",Icon::Theme,pal.text,light_ ? "Включить тёмную тему" : "Включить светлую тему")) toggle_theme();
    if (tool(layout_.settings,"settings",Icon::Settings,pal.text,"Настройки   Ctrl+,")) open_settings();
    if (tool_hint_ != hint) {
        tool_hint_ = hint;
        hint_since_ = SDL_GetTicks();
    }

    std::string title = "Glitch IDE";
    if (!project_name_.empty()) {
        title += " - " + project_name_;

    }
    const float left = layout_.menu_tools.x + layout_.menu_tools.w + 12;
    const float right = layout_.caption[0].x - 12.0f;
    const float tw = ui::text_width(fonts_.regular, title);
    if (right - left > tw) {
        ui::draw_text(ui_, fonts_.regular, title, left + (right - left - tw) / 2.0f,
                      (kTitleH - ui::text_height(fonts_.regular)) / 2.0f, ui_.palette.text_dim);
    }

    const bool maximized = (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) != 0;
    if (ui::tool_button(ui_, "win_min", layout_.caption[0])) SDL_MinimizeWindow(window_);
    draw_caption_icons(layout_.caption[0], 0, maximized);
    if (ui::tool_button(ui_, "win_max", layout_.caption[1])) {
        if (maximized) SDL_RestoreWindow(window_); else SDL_MaximizeWindow(window_);
    }
    draw_caption_icons(layout_.caption[1], 1, maximized);
    if (ui::tool_button(ui_, "win_close", layout_.caption[2])) {
        SDL_Event quit{};
        quit.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&quit);
    }
    draw_caption_icons(layout_.caption[2], 2, false);
}

void App::draw_sidebar() {
    if (tree_collapsed_) return;
    const ui::Rect r = layout_.tree;
    ui::fill_rect(ui_, r, ui_.palette.panel_bg);
    auto tab = [&](const ui::Rect& tr, const char* label, bool active) {
        if (!active && (ui::contains(tr, ui_.input.mouse_x, ui_.input.mouse_y))) ui::fill_rounded_rect(ui_, tr, 4.0f, ui_.palette.button_hover);
        ui::icon(ui_, tr.x == layout_.sidebar_project_tab.x ? ui::Icon::Project : ui::Icon::Search,
                 tr.x + 6, tr.y + 4, active ? ui_.palette.accent : ui_.palette.text_dim);
        if (active) ui::fill_rect(ui_, {tr.x, tr.y + tr.h + 2, tr.w, 2}, ui_.palette.accent);
        ui::draw_text(ui_, fonts_.regular, label, tr.x + 29.0f, tr.y + 3.0f, active ? ui_.palette.text : ui_.palette.text_dim);
    };
    tab(layout_.sidebar_project_tab, "Проект", sidebar_mode_ == SidebarMode::Project);
    tab(layout_.sidebar_search_tab, "Поиск", sidebar_mode_ == SidebarMode::Search);
    ui::separator(ui_, ui::Rect{r.x, r.y + 32.0f, r.w, 1.0f});

    const ui::Rect body{r.x, r.y + 34.0f, r.w, r.h - 34.0f};
    if (sidebar_mode_ == SidebarMode::Search) {
        draw_search_sidebar();
        return;
    }
    if (!has_project()) {
        ui::draw_text(ui_, fonts_.regular, "Проект не открыт.", r.x + 12.0f, body.y + 12.0f, ui_.palette.text_dim);
        ui::draw_text(ui_, fonts_.regular, "Меню Файл → Открыть проект...", r.x + 12.0f, body.y + 34.0f, ui_.palette.text_dim);
        return;
    }
    tree_.draw(ui_, fonts_, body, project_name_, active_rel());
}

void App::focus_search() {
    close_find_bar();
    tree_.set_focus(false);
    debug_panel_.blur();
    current_editor().hide_completions();
    sidebar_mode_ = SidebarMode::Search;
    sidebar_search_focus_ = true;
    if (tree_collapsed_) { tree_collapsed_ = false; tree_w_ = tree_w_saved_; }
}

void App::draw_search_sidebar() {
    const ui::Rect r = layout_.tree;
    const ui::Rect body{r.x, r.y + 34.0f, r.w, r.h - 34.0f};
    const ui::Rect qbox{body.x + 8.0f, body.y + 8.0f, body.w - 16.0f, 28.0f};
    const ui::Rect btn{body.x + 8.0f, body.y + 42.0f, 88.0f, 26.0f};
    const ui::Rect case_r{body.x + 104, body.y + 42, 40, 26};
    const auto text = sidebar_query_.text();
    ui::fill_rounded_rect(ui_, qbox, 4, ui_.palette.button_bg);
    set_clip(qbox);
    const auto& buf = sidebar_query_.buffer();
    auto width = [&](int pos) { return ui::text_width(fonts_.regular,text.substr(0,pos)); };
    const float caret = width(buf.caret().col);
    const float x = qbox.x + 8 - std::max(0.f,caret - qbox.w + 16);
    if (sidebar_search_focus_ && buf.has_selection()) {
        auto [a,b] = buf.selection();
        ui::fill_rect(ui_, {x+width(a.col), qbox.y+4, width(b.col)-width(a.col), 20}, ui_.palette.button_active);
    }
    ui::draw_text(ui_, fonts_.regular, text.empty() ? "Поиск по проекту..." : text,
                  x, qbox.y+5, text.empty() ? ui_.palette.text_dim : ui_.palette.text);
    if (sidebar_search_focus_) ui::fill_rect(ui_, {x+caret,qbox.y+5,1,18},ui_.palette.text);
    clear_clip();
    if (ui_.input.pressed && !ui::contains(layout_.sidebar_search_tab,ui_.input.mouse_x,ui_.input.mouse_y))
        sidebar_search_focus_ = ui::contains(qbox,ui_.input.mouse_x,ui_.input.mouse_y);
    if (ui::button(ui_, "sb_search", btn, "Найти")) sidebar_search();
    if (ui::toggle_button(ui_, "sb_case", case_r, "Aa", sidebar_case_)) sidebar_case_ = !sidebar_case_;
    ui::draw_text(ui_,fonts_.regular,sidebar_status_,body.x+8,body.y+72,ui_.palette.text_dim);
    const float list_y = body.y + 96;
    const float line_h = static_cast<float>(TTF_GetFontLineSkip(fonts_.mono));
    const int visible = std::max(1, static_cast<int>((body.y + body.h - list_y) / line_h));
    const int total = static_cast<int>(sidebar_matches_.size());
    sidebar_search_offset_ = std::clamp(sidebar_search_offset_, 0, std::max(0, total - visible));
    set_clip(ui::Rect{body.x, list_y, body.w, body.y + body.h - list_y});
    float y = list_y;
    for (int i = sidebar_search_offset_; i < std::min(total, sidebar_search_offset_ + visible); ++i) {
        const auto& m = sidebar_matches_[static_cast<std::size_t>(i)];
        const ui::Rect row{body.x + 4.0f, y, body.w - 8.0f, line_h};
        if (ui::contains(row, ui_.input.mouse_x, ui_.input.mouse_y)) ui::fill_rect(ui_, row, ui_.palette.button_hover);
        const std::string label = m.file + ":" + std::to_string(m.line) + " " + m.text;
        ui::draw_text(ui_, fonts_.mono, label, row.x + 4.0f, y, ui_.palette.text);
        y += line_h;
    }
    clear_clip();

    // Click result
    if (ui_.input.pressed) {
        float yy = list_y;
        for (int i = sidebar_search_offset_; i < std::min(total, sidebar_search_offset_ + visible); ++i) {
            const ui::Rect row{body.x + 4.0f, yy, body.w - 8.0f, line_h};
            if (ui::contains(row, ui_.input.mouse_x, ui_.input.mouse_y)) {
                const auto& m = sidebar_matches_[static_cast<std::size_t>(i)];
                const std::string path = (fs::u8path(project_dir_) / fs::u8path(m.file)).u8string();
                if (open_file(path, m.line)) {
                    if (editor_active()) {
                        code::Editor& ed = current_editor();
                        const int line = std::clamp(m.line - 1, 0, ed.buf.line_count() - 1);
                        const int col = std::clamp(m.column - 1, 0, static_cast<int>(ed.buf.line(line).size()));
                        ed.buf.set_caret(code::Pos{line, col}, false);
                        ed.reveal();
                    }
                }
                break;
            }
            yy += line_h;
        }
    }
}

void App::draw_tree() { draw_sidebar(); }

void App::draw_tabs() {
    const ui::Rect r = layout_.tabs;
    ui::fill_rect(ui_, r, ui_.palette.panel_bg);
    tab_hits_.clear();
    const int n = static_cast<int>(tabs_.size());
    float total = 0.0f;
    for (int i = 0; i < n; ++i) total += tab_width(i) + 2.0f;
    tabs_scroll_ = std::clamp(tabs_scroll_, 0.0f, std::max(0.0f, total - (r.w - 8.0f)));
    set_clip(r);
    float x = r.x + 4.0f - tabs_scroll_;
    for (int i = 0; i < n; ++i) {
        const float w = tab_width(i);
        const ui::Rect tab{x, r.y + 4.0f, w, r.h - 4.0f};
        const bool active = i == active_tab_;
        const bool hover = ui::contains(tab, ui_.input.mouse_x, ui_.input.mouse_y);
        const SDL_Color bg = active ? ui_.palette.window_bg : (hover ? ui_.palette.button_hover : ui_.palette.panel_bg);
        ui::fill_rounded_rect(ui_, tab, 5.0f, bg);
        if (active) ui::fill_rect(ui_, ui::Rect{tab.x + 6.0f, tab.y, tab.w - 12.0f, 2.0f}, ui_.palette.accent);

        const std::string label = tab_label(i);
        TTF_Font* font = active ? fonts_.bold : fonts_.regular;
        const float ty = tab.y + (tab.h - ui::text_height(font)) / 2.0f;
        const auto ext = label.substr(label.find_last_of('.') + 1);
        const bool header = ext == "h" || ext == "hpp";
        const bool source = ext == "c" || ext == "cpp";
        ui::draw_text(ui_, fonts_.bold, header ? "H" : source ? "C" : "#", tab.x + 10, ty,
                      header ? ui_.palette.accent : source ? ui_.palette.link : ui_.palette.text_dim);
        ui::draw_text(ui_, font, label, tab.x + 30.0f, ty, active ? ui_.palette.text : ui_.palette.text_dim);
        if (tabs_[i].editor->buf.modified()) {
            const float dot_x = tab.x + 30.0f + ui::text_width(font, label) + 6.0f;
            ui::fill_rounded_rect(ui_, ui::Rect{dot_x, tab.y + tab.h / 2.0f - 3.0f, 6.0f, 6.0f}, 3.0f,
                                  ui_.palette.accent);
        }

        const ui::Rect close{tab.x + tab.w - 22.0f, tab.y + (tab.h - 14.0f) / 2.0f, 14.0f, 14.0f};
        const bool close_hover = ui::contains(close, ui_.input.mouse_x, ui_.input.mouse_y);
        if (close_hover) ui::fill_rounded_rect(ui_, close, 3.0f, ui_.palette.button_pressed);
        const SDL_Color glyph = close_hover ? ui_.palette.accent : ui_.palette.text_dim;
        SDL_SetRenderDrawColor(renderer_, glyph.r, glyph.g, glyph.b, glyph.a);
        SDL_RenderLine(renderer_, close.x + 4.0f, close.y + 4.0f, close.x + 10.0f, close.y + 10.0f);
        SDL_RenderLine(renderer_, close.x + 10.0f, close.y + 4.0f, close.x + 4.0f, close.y + 10.0f);

        tab_hits_.push_back(TabHit{tab, close, i});
        x += w + 2.0f;
    }
    clear_clip();
    ui::fill_rect(ui_, ui::Rect{r.x, r.y + r.h - 1.0f, r.w, 1.0f}, ui_.palette.panel_border);
}

bool App::tab_click(float x, float y, int button) {
    if (!ui::contains(layout_.tabs, x, y)) return false;
    for (const TabHit& hit : tab_hits_) {
        if (!ui::contains(hit.tab, x, y)) continue;
        const int index = hit.index;
        if (button == SDL_BUTTON_MIDDLE || (button == SDL_BUTTON_LEFT && ui::contains(hit.close, x, y))) {
            close_tab(index);
        } else if (button == SDL_BUTTON_LEFT) {
            tree_.set_focus(false);
            activate_tab(index);
        }
        break;
    }
    return true;
}

void App::draw_editor() {
    draw_tabs();
    const ui::Rect r = layout_.editor;
    if (!editor_active()) {
        ui::fill_rect(ui_, r, ui_.palette.window_bg);
        const float cy = r.y + r.h / 2.0f - 20.0f;
        const std::string hint = "Откройте файл слева или создайте проект";
        ui::draw_text(ui_, fonts_.regular, hint, r.x + (r.w - ui::text_width(fonts_.regular, hint)) / 2.0f,
                      cy, ui_.palette.text_dim);
        return;
    }
    current_editor().set_viewport(r);
    // diagnostics for current file: compiler errors and clangd's
    {
        std::vector<int> derr, dwarn;
        if (active_tab_ >= 0 && active_tab_ < static_cast<int>(tabs_.size())) {
            const std::string& path = tabs_[active_tab_].path;
            const std::string name = path.empty() ? std::string() : path.substr(path.find_last_of('/') + 1);
            for (const auto& d : diags_) {
                if (d.line <= 0) continue;
                if (d.file == path || (!path.empty() && d.file == name)) {
                    (d.error ? derr : dwarn).push_back(d.line);
                }
            }
            for (const auto& [file, list] : lsp_diags_) {
                if (file != path && (name.empty() || fs::u8path(file).filename().u8string() != name)) continue;
                for (const auto& d : list) {
                    if (d.line < 0) continue;
                    (d.severity == 1 ? derr : dwarn).push_back(d.line + 1);
                }
            }
        }
        current_editor().set_diag_lines(std::move(derr), std::move(dwarn));
    }
    debug_apply_marks();
    current_editor().draw(ui_);
}

void App::draw_panel_tabs() {
    const ui::Rect r = layout_.console;
    int errors = 0;
    int warnings = 0;
    for (const auto& d : diags_) (d.error ? errors : warnings) += 1;

    auto tab = [&](const ui::Rect& tr, const char* label, bool active) {
        if (!active && (ui::contains(tr, ui_.input.mouse_x, ui_.input.mouse_y))) ui::fill_rounded_rect(ui_, tr, 4.0f, ui_.palette.button_hover);
        const bool problems = tr.x == layout_.panel_problems_tab.x;
        ui::icon(ui_, problems ? ui::Icon::Alert : tr.x == layout_.panel_output_tab.x ? ui::Icon::Terminal : ui::Icon::Chip,
                 tr.x + 5, tr.y + 2, active ? ui_.palette.accent : ui_.palette.text_dim);
        ui::draw_text(ui_, fonts_.regular, label, tr.x + 26.0f, tr.y + 1.0f, active ? ui_.palette.text : ui_.palette.text_dim);
        if (active) ui::fill_rect(ui_, ui::Rect{tr.x + 6.0f, tr.y + tr.h - 2.0f, tr.w - 12.0f, 2.0f}, ui_.palette.accent);
    };
    tab(layout_.panel_output_tab, "Вывод", panel_tab_ == PanelTab::Output);
    const std::string p = "Проблемы " + std::to_string(errors + warnings);
    tab(layout_.panel_problems_tab, p.c_str(), panel_tab_ == PanelTab::Problems);
    const std::string m = monitor_window_.connected() ? "Монитор ●" : "Монитор";
    tab(layout_.panel_monitor_tab, m.c_str(), panel_tab_ == PanelTab::Monitor);

    // The monitor uses this space for connection status and controls.
    if (panel_tab_ == PanelTab::Monitor) return;
    const std::string counts = "ошибок: " + std::to_string(errors) + "   предупреждений: " + std::to_string(warnings);
    ui::draw_text(ui_, fonts_.regular, counts,
                  r.x + r.w - 12.0f - ui::text_width(fonts_.regular, counts), r.y + 6.0f, ui_.palette.text_dim);
}

void App::draw_problems_panel() {
    const ui::Rect r = layout_.console;
    problem_hits_.clear();
    const float line_h = static_cast<float>(TTF_GetFontLineSkip(fonts_.mono)) + 4.0f;
    const float body_top = r.y + 30.0f;
    const float body_h = r.h - 34.0f;
    const int visible = std::max(1, static_cast<int>(body_h / line_h));
    const int total = static_cast<int>(diags_.size());
    problems_offset_ = std::clamp(problems_offset_, 0, std::max(0, total - visible));

    if (diags_.empty()) {
        ui::draw_text(ui_, fonts_.regular, "Проблем нет. Соберите проект (Ctrl+B), чтобы увидеть диагностику.",
                      r.x + 12.0f, body_top + 4.0f, ui_.palette.text_dim);
        return;
    }

    const bool light = ui::is_light_palette(ui_.palette);
    set_clip(ui::Rect{r.x, body_top, r.w, body_h});
    float y = body_top;
    for (int i = problems_offset_; i < std::min(total, problems_offset_ + visible); ++i) {
        const auto& d = diags_[static_cast<std::size_t>(i)];
        const ui::Rect row{r.x, y, r.w, line_h};
        if (ui::contains(row, ui_.input.mouse_x, ui_.input.mouse_y)) ui::fill_rect(ui_, row, ui_.palette.button_hover);
        problem_hits_.push_back({row, d});
        const SDL_Color color = d.error ? (light ? SDL_Color{180, 0, 0, 255} : SDL_Color{240, 110, 110, 255})
                                        : (light ? SDL_Color{150, 100, 0, 255} : SDL_Color{230, 190, 90, 255});
        const std::string loc = d.file.empty() ? std::string() : (fs::u8path(d.file).filename().u8string() + ":" + std::to_string(d.line));
        const std::string text = (d.error ? "ошибка  " : "предупр. ") + loc + "  " + d.message;
        ui::draw_text(ui_, fonts_.mono, text, r.x + 12.0f, y + 2.0f, color);
        y += line_h;
    }
    clear_clip();
}

void App::draw_monitor_panel() {
    const ui::Rect r = layout_.console;
    const float line_h = static_cast<float>(TTF_GetFontLineSkip(fonts_.mono));
    const float top = r.y + 30.0f;
    const float body_h = r.h - 34.0f;
    const auto& lines = monitor_window_.log().lines();
    const auto& times = monitor_window_.log().times();
    const int total = static_cast<int>(lines.size());
    const int visible = std::max(1, static_cast<int>(body_h / line_h));
    const int max_offset = std::max(0, total - visible);
    monitor_offset_ = std::clamp(monitor_offset_, 0, max_offset);
    const int first = std::max(0, total - visible - monitor_offset_);

    // Status + actions (embedded monitor panel, VS Code-style terminal area).
    std::string st = monitor_window_.connected() ? ("подключено: " + monitor_window_.port_name())
                                                 : (monitor_window_.reconnecting() ? "переподключение..." : "не подключено");
    if (!monitor_window_.status().empty()) st += "  [" + monitor_window_.status() + "]";
    const ui::Rect btn_open{r.x + r.w - 260.0f, r.y + 4.0f, 120.0f, 22.0f};
    const ui::Rect btn_conn{r.x + r.w - 132.0f, r.y + 4.0f, 120.0f, 22.0f};
    const float status_x = layout_.panel_monitor_tab.x + layout_.panel_monitor_tab.w + 10;
    const float status_w = btn_open.x - status_x - 8;
    if (status_w > 0) {
        set_clip({status_x, btn_open.y, status_w, btn_open.h});
        ui::draw_text(ui_, fonts_.regular, st, status_x,
                      btn_open.y + (btn_open.h - ui::text_height(fonts_.regular)) / 2, ui_.palette.text_dim);
        clear_clip();
    }
    if (ui::button(ui_, "mon_open_win", btn_open, "Окно монитора")) open_monitor_window();
    if (monitor_window_.connected() || monitor_window_.reconnecting()) {
        if (ui::button(ui_, "mon_disc", btn_conn, "Отключить")) monitor_window_.disconnect();
    } else {
        if (ui::button(ui_, "mon_conn", btn_conn, "Подключить")) {
            const std::string port = selected_port_.empty() ? settings_.get("flash.port") : selected_port_;
            if (!monitor_window_.connect(port, 115200)) add_line("Монитор порта: " + monitor_window_.status(), Kind::Warn);
        }
    }

    set_clip(ui::Rect{r.x, top, r.w, body_h});
    float y = top;
    for (int i = first; i < std::min(total, first + visible); ++i) {
        std::string text = lines[static_cast<std::size_t>(i)];
        if (monitor_window_.timestamps() && i < static_cast<int>(times.size())) {
            text = serial::format_timestamp(times[static_cast<std::size_t>(i)]) + " " + text;
        }
        ui::draw_text(ui_, fonts_.mono, text, r.x + 12.0f, y, ui_.palette.text);
        y += line_h;
    }
    clear_clip();
}

void App::draw_console() {
    if (console_collapsed_) return;
    const ui::Rect r = layout_.console;
    ui::fill_rect(ui_, r, ui_.palette.panel_bg);
    console_hits_.clear();
    draw_panel_tabs();
    if (panel_tab_ == PanelTab::Problems) {
        draw_problems_panel();
        return;
    }
    if (panel_tab_ == PanelTab::Monitor) {
        draw_monitor_panel();
        return;
    }

    const float line_h = static_cast<float>(TTF_GetFontLineSkip(fonts_.mono));
    const float body_top = r.y + 30.0f;
    const float body_h = r.h - 34.0f;
    const float body_w = std::max(1.0f, r.w - 24.0f);
    if (console_rows_dirty_ || body_w > console_rows_w_ + 0.5f || body_w < console_rows_w_ - 0.5f) {
        rewrap_console(body_w);
    }
    console_visible_rows_ = std::max(1, static_cast<int>(body_h / line_h));
    console_total_rows_ = static_cast<int>(console_rows_.size());
    const int max_offset = std::max(0, console_total_rows_ - console_visible_rows_);
    console_offset_ = std::clamp(console_offset_, 0, max_offset);
    if (console_follow_) console_offset_ = max_offset;
    const int first = console_offset_;
    const int last = std::min(console_total_rows_, first + console_visible_rows_);

    const bool light = ui::is_light_palette(ui_.palette);
    set_clip(ui::Rect{r.x, body_top, r.w, body_h});
    float y = body_top;
    for (int i = first; i < last; ++i) {
        const Line& line = console_rows_[static_cast<std::size_t>(i)];
        SDL_Color color = ui_.palette.text;
        switch (line.kind) {
            case Kind::Err: color = light ? SDL_Color{180, 0, 0, 255} : SDL_Color{240, 110, 110, 255}; break;
            case Kind::Warn: color = light ? SDL_Color{150, 100, 0, 255} : SDL_Color{230, 190, 90, 255}; break;
            case Kind::Ok: color = light ? SDL_Color{0, 120, 60, 255} : SDL_Color{120, 210, 140, 255}; break;
            case Kind::Info: color = ui_.palette.text_dim; break;
            case Kind::Output: break;
        }
        const ui::Rect row{r.x, y, r.w, line_h};
        if (line.has_diag) {
            if (ui::contains(row, ui_.input.mouse_x, ui_.input.mouse_y)) ui::fill_rect(ui_, row, ui_.palette.button_hover);
            console_hits_.push_back({row, line.diag});
        }
        ui::draw_text(ui_, fonts_.mono, line.text, r.x + 12.0f, y, color);
        y += line_h;
    }
    clear_clip();

    // A hint that the log is scrolled away from the tail, so new output is easy to miss.
    if (!console_follow_ && max_offset > 0) {
        const std::string hint = "↓ новые строки";
        const float hw = ui::text_width(fonts_.regular, hint);
        ui::fill_rounded_rect(ui_, ui::Rect{r.x + r.w - hw - 24.0f, body_top + 4.0f, hw + 12.0f, 20.0f}, 4.0f,
                              ui_.palette.popup_bg);
        ui::draw_text(ui_, fonts_.regular, hint, r.x + r.w - hw - 18.0f, body_top + 6.0f, ui_.palette.accent);
    }
}

void App::rewrap_console(float max_w) {
    console_rows_.clear();
    for (const Line& line : console_) {
        for (std::string& row : wrap_line(fonts_.mono, line.text, max_w)) {
            Line out;
            out.text = std::move(row);
            out.kind = line.kind;
            out.has_diag = line.has_diag;
            out.diag = line.diag;
            console_rows_.push_back(std::move(out));
        }
    }
    console_rows_w_ = max_w;
    console_rows_dirty_ = false;
}

void App::draw_splitters() {
    const auto& pal = ui_.palette;
    const bool dragging = split_drag_ != Splitter::None;
    split_hover_ = Splitter::None;
    if (!dragging) {
        if (!tree_collapsed_ && ui::contains(layout_.split_tree, ui_.input.mouse_x, ui_.input.mouse_y)) split_hover_ = Splitter::Tree;
        else if (!console_collapsed_ && ui::contains(layout_.split_console, ui_.input.mouse_x, ui_.input.mouse_y)) split_hover_ = Splitter::Console;
    }

    const Splitter hot = dragging ? split_drag_ : split_hover_;
    if (!tree_collapsed_ && layout_.split_tree.h > 0) {
        const ui::Rect line{layout_.split_tree.x + kSplitW / 2.0f, layout_.split_tree.y, 1.0f, layout_.split_tree.h};
        ui::fill_rect(ui_, line, pal.panel_border);
        if (hot == Splitter::Tree) ui::fill_rect(ui_, ui::Rect{line.x - 1.0f, line.y, 3.0f, line.h}, pal.accent);
    }
    if (!console_collapsed_ && layout_.split_console.w > 0) {
        const ui::Rect line{layout_.split_console.x, layout_.split_console.y + kSplitW / 2.0f,
                            layout_.split_console.w, 1.0f};
        ui::fill_rect(ui_, line, pal.panel_border);
        if (hot == Splitter::Console) ui::fill_rect(ui_, ui::Rect{line.x, line.y - 1.0f, line.w, 3.0f}, pal.accent);
    }

    const int want = hot == Splitter::Tree ? 1 : hot == Splitter::Console ? 2 : 0;
    if (want != cursor_kind_) {
        cursor_kind_ = want;
        SDL_Cursor* c = want == 1 ? cursor_h_ : want == 2 ? cursor_v_ : SDL_GetDefaultCursor();
        if (c) SDL_SetCursor(c);
    }
}

bool App::splitter_press(float x, float y) {
    Splitter hit = Splitter::None;
    if (!tree_collapsed_ && ui::contains(layout_.split_tree, x, y)) hit = Splitter::Tree;
    else if (!console_collapsed_ && ui::contains(layout_.split_console, x, y)) hit = Splitter::Console;
    if (hit == Splitter::None) return false;

    // A second click on the same splitter puts the panel back to its default size.
    const std::uint32_t now = SDL_GetTicks();
    if (hit == split_click_ && now - split_click_ms_ < 400) {
        if (hit == Splitter::Tree) tree_w_ = kTreeW;
        else console_h_ = kConsoleH;
        split_click_ = Splitter::None;
        save_settings();
        return true;
    }
    split_click_ = hit;
    split_click_ms_ = now;
    split_drag_ = hit;
    return true;
}

void App::draw_status() {
    const ui::Rect r = layout_.status;
    ui::fill_rect(ui_, r, ui_.palette.panel_bg);
    std::string text;
    if (has_project()) text += project_target_ + "   /   " + project_env_;
    else text += "проект не открыт";
    if (editor_active()) {
        const code::Pos caret = current_editor().buf.caret();
        const std::string path = file_path();
        text += "   " + (path.empty() ? std::string("без имени") : rel_path(path));
        if (current_editor().buf.modified()) text += " *";
        text += "   стр " + std::to_string(caret.line + 1) + ", кол " + std::to_string(caret.col + 1);
    }
    const std::string name = has_project() ? project_target_ : (targets_.empty() ? std::string() : targets_[target_index_]);
    const std::string sdk = name.empty() ? std::string() : sdk_for(name);
    if (local_sdk_ && local_sdk_ready_)
        text += "   SDK: sdk/" + name;
    else text += "   SDK: " + (sdk.empty() ? std::string("не загружен") : tail_path(sdk));
    if (busy()) text += "   идёт операция...";
    const float ty = r.y + (r.h - ui::text_height(fonts_.regular)) / 2;
    float right = r.x + r.w - 10;
    ui::separator(ui_, {r.x, r.y, r.w, 1});
    if (busy() && !task_.cancelled()) {
        right -= 96;
        if (ui::button(ui_, "cancel_op", {right, r.y + 2, 96, r.h - 4}, "Отмена")) cancel_op();
        right -= 12;
    }
    if (has_report_ && !report_.error.empty()) {
        const SDL_Color red = light_ ? SDL_Color{180, 0, 0, 255} : SDL_Color{240, 110, 110, 255};
        const std::string warn = "не помещается: " + report_.error;
        const float x = std::max(r.x + 10, right - ui::text_width(fonts_.regular, warn));
        set_clip({x, r.y, right - x, r.h});
        ui::draw_text(ui_, fonts_.regular, warn, x, ty, red);
        right = x - 12;
    }
    const auto badge = has_project() ? project_name_ : std::string("Glitch IDE");
    const float bw = std::min(180.f, ui::text_width(fonts_.bold, badge) + 32);
    if (right > bw + 12) {
        set_clip({0, r.y, bw, r.h});
        ui::fill_rect(ui_, {0, r.y, bw, r.h}, ui_.palette.accent);
        ui::draw_text(ui_, fonts_.bold, badge, 16, ty, ui_.palette.window_bg);
        set_clip({bw + 12, r.y, right - bw - 12, r.h});
        ui::draw_text(ui_, fonts_.regular, text, bw + 12, ty, ui_.palette.text_dim);
    }
    SDL_SetRenderClipRect(renderer_, nullptr);
}

void App::dispatch(const SDL_Event& e) {
    SDL_Window* target = SDL_GetWindowFromEvent(&e);
    if (target && target != window_) SDL_ClearProperty(SDL_GetWindowProperties(target), kNextDraw);
    if (analysis_.is_open() && target == analysis_.window()) {
        analysis_.handle_event(e);
        if (analysis_.close_requested()) {
            analysis_.clear_close_request();
            analysis_.close();
        }
        return;
    }
    if (chip_window_.is_open() && target == chip_window_.window()) {
        chip_window_.handle_event(e);
        if (chip_window_.close_requested()) {
            chip_window_.clear_close_request();
            chip_window_.close();
        }
        return;
    }
    if (svd_window_.is_open() && target == svd_window_.window()) {
        svd_window_.handle_event(e);
        if (svd_window_.close_requested()) {
            svd_window_.clear_close_request();
            svd_window_.close();
        }
        return;
    }
    if (probe_window_.is_open() && target == probe_window_.window()) {
        probe_window_.handle_event(e);
        if (probe_window_.close_requested()) {
            probe_window_.clear_close_request();
            probe_window_.close();
        }
        return;
    }
    if (flash_window_.is_open() && target == flash_window_.window()) {
        flash_window_.handle_event(e);
        if (flash_window_.close_requested()) {
            flash_window_.clear_close_request();
            flash_window_.close();
        }
        return;
    }
    if (monitor_window_.is_open() && target == monitor_window_.window()) {
        monitor_window_.handle_event(e);
        if (monitor_window_.close_requested()) {
            monitor_window_.clear_close_request();
            monitor_window_.close();
        }
        return;
    }
    if (pinout_window_.is_open() && target == pinout_window_.window()) {
        pinout_window_.handle_event(e);
        if (pinout_window_.close_requested()) {
            pinout_window_.clear_close_request();
            pinout_window_.close();
        }
        return;
    }
    if (problems_window_.is_open() && target == problems_window_.window()) {
        problems_window_.handle_event(e);
        if (problems_window_.close_requested()) {
            problems_window_.clear_close_request();
            problems_window_.close();
        }
        return;
    }
    if (start_window_.is_open() && target == start_window_.window()) {
        start_window_.handle_event(e);
        if (start_window_.close_requested()) {
            start_window_.clear_close_request();
            start_window_.close();
        }
        return;
    }
    if (library_window_.is_open() && target == library_window_.window()) {
        library_window_.handle_event(e);
        if (library_window_.close_requested()) {
            library_window_.clear_close_request();
            library_window_.close();
        }
        return;
    }

    if (search_window_.is_open() && target == search_window_.window()) {
        search_window_.handle_event(e);
        if (search_window_.close_requested()) {
            search_window_.clear_close_request();
            search_window_.close();
        }
        return;
    }
    if (readiness_window_.is_open() && target == readiness_window_.window()) {
        readiness_window_.handle_event(e);
        if (readiness_window_.close_requested()) {
            readiness_window_.clear_close_request();
            readiness_window_.close();
        }
        return;
    }
    if (settings_window_.is_open() && target == settings_window_.window()) {
        settings_window_.handle_event(e);
        if (settings_window_.close_requested()) {
            settings_window_.clear_close_request();
            settings_window_.close();
        }
        return;
    }
    // Mouse events arrive in window points, the UI is laid out in render pixels. Convert them
    // so clicks land on the right widget when the display scale is not 1.
    SDL_Event conv = e;
    const bool spatial = e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                         e.type == SDL_EVENT_MOUSE_BUTTON_UP || e.type == SDL_EVENT_MOUSE_WHEEL;
    if (spatial && renderer_ && SDL_GetWindowFromEvent(&e) == window_) {
        SDL_ConvertEventToRenderCoordinates(renderer_, &conv);
    }
    handle_event(conv);
    copy_edited_sdk_tab();
    process_tree_requests();
}

void App::lsp_start() {
    if (lsp_started_ || !has_project()) return;
    if (settings_.get("lsp.enabled", "1") != "1") return;
    target::Target t;
    if (!load_project_target(t)) return;
    const std::string out = project_dir_ + "/build/" + project_target_;
    std::error_code ec;
    fs::create_directories(fs::u8path(out), ec);
    std::string db_dir = out;
    if (t.engine == "esp-idf") {
        // The ESP build writes its own database; before the first build clangd falls back to the project.
        if (!fs::exists(fs::u8path(out + "/compile_commands.json"), ec)) db_dir = project_dir_;
    } else {
        builder::Request req;
        req.target = t;
        req.sdk_root = build_sdk(t);
        req.target_dir = target_dir(t.name);
        req.project_dir = project_dir_;
        req.project_linker = project_linker_;
        req.out_dir = out;
        req.options = build_options(t);
        std::string plan_error;
        const std::vector<compile_db::Unit> units = builder::compile_units(req, plan_error);
        if (!plan_error.empty()) {
            add_line("clangd: " + plan_error, Kind::Warn);
        } else {
            std::string db_error;
            if (!compile_db::write_file(out + "/compile_commands.json", units, db_error)) {
                add_line("clangd: " + db_error, Kind::Warn);
            }
        }
    }
    std::string error;
    if (!lsp_.start(clangd_program(), project_dir_, db_dir, error)) {
        add_line("clangd не запущен: " + error, Kind::Warn);
        return;
    }
    lsp_started_ = true;
    lsp_sync_tabs(true);
    add_line("clangd: запущен, база компиляции: " + db_dir, Kind::Info);
}

void App::lsp_stop() {
    if (!lsp_started_) return;
    lsp_.stop();
    lsp_started_ = false;
    lsp_pending_.reset();
    lsp_docs_.clear();
    lsp_queue_.clear();
    lsp_project_scanned_ = false;
    lsp_diags_.clear();
    lsp_refresh_problems();
    for (auto& tab : tabs_) {
        tab.editor->hide_completions();
        tab.editor->clear_hover();
    }
}

void App::lsp_close(const std::string& path) {
    if (!lsp_started_ || path.empty()) return;
    if (lsp_pending_ && lsp_pending_->file == path) lsp_pending_.reset();
    if (lsp_docs_.erase(path)) lsp_.did_close(path);
    if (lsp_diags_.erase(path)) lsp_refresh_problems();
}

void App::lsp_sync_file() {
    if (!lsp_started_) return;
    if (lsp_pending_ && lsp_pending_->file != file_path()) lsp_pending_.reset();
    lsp_sync_tabs(true);
}

void App::lsp_sync_tabs(bool force) {
    const auto now = SDL_GetTicks();
    bool refresh = false;
    for (const auto& tab : tabs_) {
        if (tab.path.empty() || !is_c_source(tab.path)) continue;
        auto& buf = tab.editor->buf;
        auto [it, added] = lsp_docs_.try_emplace(tab.path);
        auto& doc = it->second;
        if (added) {
            doc.text = buf.text();
            doc.revision = buf.revision();
            lsp_.did_open(tab.path, doc.text, language_id(tab.path));
            continue;
        }
        if (doc.revision != buf.revision()) {
            doc.revision = buf.revision();
            doc.last_edit = now;
            doc.dirty = true;
        }
        // Never reconstruct the document on an unchanged frame.
        if (!doc.dirty || (!force && now - doc.last_edit < 250)) continue;
        doc.dirty = false;
        auto text = buf.text();
        if (text == doc.text) continue;
        doc.text = std::move(text);
        lsp_.did_change(tab.path, doc.text, ++doc.version);
        if (lsp_diags_.erase(tab.path)) refresh = true;
    }
    if (refresh) lsp_refresh_problems();
}

void App::lsp_refresh_problems() {
    lsp_all_diags_.clear();
    for (const auto& [path, list] : lsp_diags_)
        lsp_all_diags_.insert(lsp_all_diags_.end(), list.begin(), list.end());
    std::stable_sort(lsp_all_diags_.begin(), lsp_all_diags_.end(),
                     [](const lsp::Diagnostic& a, const lsp::Diagnostic& b) {
        if (a.file != b.file) return a.file < b.file;
        if (a.line != b.line) return a.line < b.line;
        return a.column < b.column;
    });
    if (problems_window_.is_open()) problems_window_.set_list(lsp_all_diags_);
}

void App::lsp_frame() {
    if (!lsp_started_) return;
    if (!lsp_.running()) {
        add_line("clangd: процесс завершился", Kind::Warn);
        lsp_stop();
        return;
    }
    lsp_sync_tabs(false);
    // Project-wide diagnostics are expensive. Queue them only for the Problems
    // window and open one source per frame, with priority for live buffers.
    if (problems_window_.is_open() && !lsp_project_scanned_) {
        for (const auto& entry : project::scan(project_dir_))
            if (!entry.dir && !entry.vendor && is_c_source(entry.rel))
                lsp_queue_.push_back(project_dir_ + "/" + entry.rel);
        lsp_project_scanned_ = true;
    }
    if (!lsp_queue_.empty()) {
        auto path = std::move(lsp_queue_.back());
        lsp_queue_.pop_back();
        if (!lsp_docs_.count(path)) {
            bool ok = false;
            auto raw = read_file(path, ok);
            if (ok) {
                code::Buffer buffer;
                buffer.load(raw);
                auto& doc = lsp_docs_[path];
                doc.text = buffer.text();
                lsp_.did_open(path, doc.text, language_id(path));
            }
        }
    }
    if (lsp_pending_ && (!editor_active() || find_bar_active() || lsp_pending_->file != file_path()
        || lsp_pending_->revision != current_editor().buf.revision()
        || !(lsp_pending_->caret == current_editor().buf.caret()))) lsp_pending_.reset();
    if (lsp_pending_ && SDL_GetTicks() - lsp_pending_->started > 10000) {
        lsp_pending_.reset();
        add_line("clangd: время ожидания ответа истекло", Kind::Warn);
    }
    std::vector<lsp::Message> messages;
    lsp_.poll(messages);
    bool refresh = false;
    for (const auto& m : messages) {
        if (m.is_notification() && m.method == "textDocument/publishDiagnostics") {
            auto path = lsp::path_for_uri(m.params.text("uri"));
            if (!lsp_docs_.count(path)) {
                const int index = tab_index(path);
                if (index >= 0) path = tabs_[index].path;
            }
            const auto it = lsp_docs_.find(path);
            if (it == lsp_docs_.end() || it->second.dirty) continue;
            const auto* version = m.params.find("version");
            if (version && version->type == json::Value::Type::Number && version->number != it->second.version) continue;
            lsp_diags_[path] = lsp::diagnostics_from(m.params);
            refresh = true;
            if (lsp_pending_ && lsp_pending_->command == LspCommand::Fix && lsp_pending_->file == path) {
                lsp_pending_.reset();
                lsp_fix();
            }
            continue;
        }
        if (!m.is_response() || !lsp_pending_ || m.id != lsp_pending_->id) continue;
        const auto req = std::move(*lsp_pending_);
        lsp_pending_.reset();
        if (!editor_active() || file_path() != req.file) continue;
        auto& editor = current_editor();
        if (editor.buf.revision() != req.revision || !(editor.buf.caret() == req.caret)) continue;
        if (m.has_error) {
            add_line("clangd: " + m.error.text("message", "не удалось выполнить запрос"), Kind::Warn);
            continue;
        }
        switch (req.command) {
        case LspCommand::Completion: {
            std::vector<code::CompletionItem> items;
            for (auto& c : lsp::completions_from(m.result)) {
                if (c.start.line >= 0) {
                    const auto valid = [&](lsp::Position p) {
                        if (p.line < 0 || p.line >= editor.buf.line_count() || p.column < 0) return false;
                        const auto& line = editor.buf.line(p.line);
                        const auto col = std::size_t(p.column);
                        return col == line.size() || (col < line.size() && (line[col] & 0xc0) != 0x80);
                    };
                    if (!valid(c.start) || !valid(c.end)) continue;
                }
                items.push_back({std::move(c.label), std::move(c.detail), std::move(c.insert),
                                 {c.start.line, c.start.column}, {c.end.line, c.end.column}});
            }
            editor.show_completions(std::move(items));
            break;
        }
        case LspCommand::Fix: break; // Served by publishDiagnostics above.
        case LspCommand::Hover: editor.set_hover(lsp::hover_from(m.result)); break;
        case LspCommand::Signature: editor.set_hover(lsp::signature_from(m.result)); break;
        case LspCommand::Definition: {
            auto locations = lsp::locations_from(m.result);
            if (!locations.empty()) lsp_open_location(locations.front());
            else add_line("clangd: определение не найдено", Kind::Info);
            break;
        }
        case LspCommand::References: lsp_show_references(lsp::locations_from(m.result)); break;
        case LspCommand::Rename: {
            lsp::Changes changes;
            if (lsp::changes_from(m.result, changes))
                lsp_apply(changes, "Переименовать в «" + req.name + "»", true);
            else add_line("clangd: переименование недоступно", Kind::Warn);
            break;
        }
        case LspCommand::Format: {
            lsp::Changes changes;
            if (lsp::edits_from(m.result, changes[req.file])) lsp_apply(changes, "Форматирование", false);
            else add_line("clangd: форматирование недоступно", Kind::Warn);
            break;
        }
        }
    }
    if (refresh) lsp_refresh_problems();
}

void App::lsp_request(LspCommand command, code::Pos pos, const std::string& name) {
    if (!editor_active() || !is_c_source(file_path()) || !has_project()) {
        add_line("clangd: откройте исходный файл в проекте", Kind::Info);
        return;
    }
    lsp_start();
    if (!lsp_started_) return;
    lsp_sync_file(); // Flush unsent edits before computing positions in clangd.
    const std::string path = file_path();
    std::string params = lsp::position_params(path, pos.line, pos.col);
    std::string method;
    switch (command) {
    case LspCommand::Fix:
        // clangd sends edits with diagnostics. If still parsing after a change,
        // keep the command pending for the matching document and version.
        lsp_pending_.reset();
        if (const auto list = lsp_diags_.find(path); list != lsp_diags_.end()) {
            const lsp::Diagnostic* best = nullptr;
            for (const auto& diag : list->second) {
                if (diag.line != pos.line || diag.fixes.empty()) continue;
                if (!best || std::abs(diag.column - pos.col) < std::abs(best->column - pos.col)) best = &diag;
            }
            if (best) {
                const auto fix = best->fixes.front();
                lsp_apply(fix.changes, fix.title, true);
            } else add_line("clangd: для этой строки нет готовых исправлений", Kind::Info);
        } else {
            lsp_pending_ = LspRequest{command, -1, SDL_GetTicks(), path, current_editor().buf.revision(), pos, {}};
        }
        return;
    case LspCommand::Completion: method = "completion"; break;
    case LspCommand::Hover: method = "hover"; break;
    case LspCommand::Definition: method = "definition"; break;
    case LspCommand::Signature: method = "signatureHelp"; break;
    case LspCommand::References:
        method = "references";
        params.pop_back();
        params += R"(,"context":{"includeDeclaration":true}})";
        break;
    case LspCommand::Rename:
        method = "rename";
        params.pop_back();
        params += ",\"newName\":" + lsp::quote(name) + "}";
        break;
    case LspCommand::Format:
        method = "formatting";
        params = R"({"textDocument":{"uri":)" + lsp::quote(lsp::uri_for_path(path))
               + R"(},"options":{"tabSize":4,"insertSpaces":true}})";
        break;
    }
    const auto id = lsp_.request("textDocument/" + method, params);
    auto& buf = current_editor().buf;
    lsp_pending_ = LspRequest{command, id, SDL_GetTicks(), path, buf.revision(), buf.caret(), name};
}

void App::lsp_completion() { lsp_request(LspCommand::Completion, current_editor().buf.caret()); }
void App::lsp_hover() { lsp_request(LspCommand::Hover, current_editor().buf.caret()); }
void App::lsp_definition(code::Pos pos) { lsp_request(LspCommand::Definition, pos); }
void App::lsp_references() { lsp_request(LspCommand::References, current_editor().buf.caret()); }
void App::lsp_signature() { lsp_request(LspCommand::Signature, current_editor().buf.caret()); }
void App::lsp_format() { lsp_request(LspCommand::Format, current_editor().buf.caret()); }
void App::lsp_rename(const std::string& name) {
    if (!name.empty()) lsp_request(LspCommand::Rename, current_editor().buf.caret(), name);
}

void App::lsp_fix() { lsp_request(LspCommand::Fix, current_editor().buf.caret()); }

void App::lsp_show_references(const std::vector<lsp::Location>& locations) {
    std::vector<search::Match> matches;
    std::map<std::string, code::Buffer> files;
    for (const auto& loc : locations) {
        auto [it, added] = files.try_emplace(loc.file);
        if (added) {
            const int index = tab_index(loc.file);
            if (index >= 0) it->second.load(tabs_[index].editor->buf.text());
            else {
                editor_files::Contents bytes;
                std::string error;
                if (editor_files::read(loc.file, bytes, error) && bytes) it->second.load(*bytes);
            }
        }
        const auto& buf = it->second;
        if (loc.line < 0 || loc.line >= buf.line_count()) continue;
        matches.push_back({rel_path(loc.file), loc.line + 1, loc.column + 1, buf.line(loc.line)});
    }
    open_search_window();
    const auto count = matches.size();
    search_window_.set_results(std::move(matches), false, files.size());
    search_window_.set_status("Использования и объявления: " + std::to_string(count)
                               + "   Файлов: " + std::to_string(files.size()));
}

void App::lsp_apply(const lsp::Changes& changes, const std::string& title, bool preview) {
    // All coordinates refer to one snapshot. Stage all changes before opening
    // tabs, revalidate that snapshot, then commit a single undo step per tab.
    struct Pending {
        std::string file, before, after;
        int index = -1;
    };
    std::vector<Pending> pending;
    std::size_t count = 0;
    std::string summary;
    std::error_code ec;
    const auto root = fs::canonical(fs::u8path(project_dir_), ec);
    if (ec) return;
    for (const auto& [path, edits] : changes) {
        if (edits.empty()) continue;
        const auto file = fs::canonical(fs::u8path(path), ec);
        const auto rel = file.lexically_relative(root);
        const int index = tab_index(path);
        if (ec || rel.empty() || *rel.begin() == ".." || (index >= 0 && !tabs_[index].vendor.empty())) {
            add_line("clangd: правки за пределами проекта или в SDK отменены: " + path, Kind::Warn);
            return;
        }
        Pending item;
        item.file = path;
        if (index >= 0) item.before = tabs_[index].editor->buf.text();
        else {
            editor_files::Contents bytes;
            std::string error;
            if (!editor_files::read(path, bytes, error) || !bytes) {
                add_line("clangd: не удалось прочитать " + path, Kind::Err);
                return;
            }
            code::Buffer buf;
            buf.load(*bytes);
            item.before = buf.text();
        }
        const auto doc = lsp_docs_.find(index < 0 ? path : tabs_[index].path);
        if ((doc != lsp_docs_.end() && item.before != doc->second.text)
            || !lsp::apply_edits(item.before, edits, item.after)) {
            add_line("clangd: текст изменился или диапазон недопустим. Повторите команду: " + path, Kind::Warn);
            return;
        }
        if (item.before == item.after) continue;
        count += edits.size();
        if (pending.size() < 8) summary += "\n" + rel.generic_u8string() + " — " + std::to_string(edits.size())
            + " (стр. " + std::to_string(edits.front().start.line + 1) + ")";
        pending.push_back(std::move(item));
    }
    if (pending.empty()) {
        add_line("clangd: правок нет", Kind::Info);
        return;
    }
    if (pending.size() > 8) summary += "\n…";
    if (preview && !hooks_.ask_yes_no(title + "?\nПравок: " + std::to_string(count)
            + "   Файлов: " + std::to_string(pending.size()) + summary
            + "\n\nИзменения останутся в редакторе до сохранения.")) return;
    const int original = active_tab_;
    std::set<int> seen;
    for (auto& item : pending) {
        item.index = tab_index(item.file);
        if (item.index < 0 && open_file(item.file)) item.index = active_tab_;
        if (item.index < 0 || !seen.insert(item.index).second
            || tabs_[item.index].editor->buf.text() != item.before) {
            activate_tab(original);
            add_line("clangd: набор файлов изменился. Правки отменены", Kind::Warn);
            return;
        }
    }
    for (const auto& item : pending) {
        auto& editor = *tabs_[item.index].editor;
        editor.hide_completions();
        editor.clear_hover();
        editor.buf.replace_all(item.after);
        editor.reveal();
    }
    activate_tab(original);
    lsp_sync_file();
    add_line(title + " — правок: " + std::to_string(count) + ", файлов: " + std::to_string(pending.size()), Kind::Ok);
}

void App::run_project_search(const std::string& query, bool case_sensitive) {
    if (!has_project()) {
        search_window_.set_status("Нет открытого проекта", true);
        search_window_.set_results({}, false, 0);
        return;
    }
    if (query.empty()) {
        search_window_.set_status("Пустой запрос", true);
        search_window_.set_results({}, false, 0);
        return;
    }
    search::Options opt;
    opt.case_sensitive = case_sensitive;
    opt.max_results = 500;
    const search::Result r = search::search_project(project_dir_, query, opt);
    search_window_.set_results(r.matches, r.truncated, r.files_scanned);
    if (r.matches.empty()) search_window_.set_status("Совпадений не найдено", false);
}

void App::open_search_window() {
    if (!search_window_.open(ui_.palette, fonts_)) {
        add_line("Не открылось окно поиска", Kind::Err);
        return;
    }
    search_window_.set_on_search([this](const std::string& query, bool case_sensitive) {
        run_project_search(query, case_sensitive);
    });
    search_window_.set_on_open([this](const search::Match& m) {
        const std::string path = (fs::u8path(project_dir_) / fs::u8path(m.file)).u8string();
        if (open_file(path, m.line)) {
            if (editor_active()) {
                code::Editor& ed = current_editor();
                const int line = std::clamp(m.line - 1, 0, ed.buf.line_count() - 1);
                const int col = std::clamp(m.column - 1, 0, static_cast<int>(ed.buf.line(line).size()));
                ed.buf.set_caret(code::Pos{line, col}, false);
                ed.reveal();
            }
        }
    });
    if (!search_window_.query().empty()) run_project_search(search_window_.query(), search_window_.case_sensitive());
    else search_window_.set_status(has_project() ? "Введите запрос" : "Нет открытого проекта", !has_project());
}

void App::open_problems_window() {
    if (!problems_window_.open(ui_.palette, fonts_)) {
        add_line("Не открылось окно «Проблемы»", Kind::Err);
        return;
    }
    problems_window_.set_palette(ui_.palette);
    problems_window_.set_select(
        [this](const lsp::Diagnostic& d) { lsp_open_location(lsp::Location{d.file, d.line, d.column}); });
    problems_window_.set_list(lsp_all_diags_);
    lsp_start();
}

void App::lsp_open_location(const lsp::Location& location) {
    remember_location();
    if (!open_file(location.file, location.line + 1)) return;
    code::Editor& editor = current_editor();
    const int line = std::clamp(location.line, 0, editor.buf.line_count() - 1);
    const int col = std::clamp(location.column, 0, static_cast<int>(editor.buf.line(line).size()));
    editor.buf.set_caret(code::Pos{line, col}, false);
    editor.reveal();
}

void App::handle_event(const SDL_Event& e) {
    switch (e.type) {
        case SDL_EVENT_QUIT:
            if (confirm_all_tabs()) quit_ = true;
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            check_external_files();
            refresh_tree();
            break;
        case SDL_EVENT_WINDOW_RESIZED:
            width_ = e.window.data1;
            height_ = e.window.data2;
            break;
        case SDL_EVENT_TEXT_INPUT:
            if (find_bar_active()) {
                handle_find_event(e);
            } else if (tree_.editing()) {
                tree_.text(e.text.text);
            } else if (debug_panel_.console_focused()) {
                debug_panel_.text(e.text.text);
            } else if (sidebar_mode_ == SidebarMode::Search && sidebar_search_focus_ && !tree_collapsed_) {
                sidebar_query_.insert(e.text.text);
            } else if (editor_active() && !tree_.has_focus()) {
                current_editor().text(e.text.text);
            }
            break;
        case SDL_EVENT_KEY_DOWN: {
            if (e.key.key == SDLK_ESCAPE && !ui_.open_popup.empty()) {
                ui_.open_popup.clear();
                break;
            }
            const SDL_Keymod mod = static_cast<SDL_Keymod>(e.key.mod);
            const bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
            const bool shift = (mod & SDL_KMOD_SHIFT) != 0;
            if (editor_active() && current_editor().completions_open()) {
                const SDL_Keycode k = e.key.key;
                if (k == SDLK_ESCAPE || k == SDLK_UP || k == SDLK_DOWN || k == SDLK_RETURN
                    || k == SDLK_KP_ENTER || k == SDLK_TAB) {
                    current_editor().key(k, mod);
                    break;
                }
            }
            const auto key = e.key.key;
            const bool alt = mod & SDL_KMOD_ALT;
            if (find_bar_active() && handle_find_event(e)) break;
            if (sidebar_mode_ == SidebarMode::Search && sidebar_search_focus_ && !tree_collapsed_) {
                if (key == SDLK_RETURN || key == SDLK_KP_ENTER) { sidebar_search(); break; }
                if (key == SDLK_ESCAPE) { sidebar_search_focus_ = false; break; }
                if (sidebar_query_.key(key,mod)) break;
            }
            if (ctrl && key == SDLK_SPACE) {
                if (shift) lsp_signature(); else lsp_completion();
            } else if (ctrl && shift && key == SDLK_F) {
                focus_search();
                sidebar_query_.set(sidebar_query_.text(),true);
                if (tree_collapsed_) { tree_collapsed_ = false; tree_w_ = tree_w_saved_; }
            } else if (ctrl && key == SDLK_P) {
                open_find_bar(shift ? FindMode::Symbol : FindMode::File);
            } else if (ctrl && alt && key == SDLK_J) {
                open_find_bar(FindMode::Snippet);
            } else if (alt && key == SDLK_LEFT) {
                go_back();
            } else if (key == SDLK_F2 && (ctrl || alt)) {
                bookmark(ctrl,shift);
            } else if (key == SDLK_F2 && !tree_.has_focus()) {
                open_find_bar(FindMode::Rename);
            } else if (shift && key == SDLK_F12) {
                lsp_references();
            } else if (ctrl && key == SDLK_PERIOD) {
                lsp_fix();
            } else if (ctrl && !shift && key == SDLK_K) {
                lsp_hover();
            } else if (shift && alt && key == SDLK_F) {
                lsp_format();
            } else if (ctrl && key == SDLK_F) {
                open_find_bar(FindMode::Find);
            } else if (key == SDLK_F3 && editor_active()) {
                input_.set(last_find_);
                if (last_find_.empty()) open_find_bar(FindMode::Find);
                else find_next(shift);
            } else if (ctrl && key == SDLK_H) {
                open_find_bar(shift ? FindMode::ProjectReplace : FindMode::Replace);
            } else if (ctrl && !shift && key == SDLK_G) {
                open_find_bar(FindMode::GoTo);
            } else if (e.key.key == SDLK_ESCAPE && busy() && !tree_.editing() && !tree_.menu_open()) {
                cancel_op();
            } else if (ctrl && e.key.key == SDLK_O) {
                if (shift) open_project_dialog(); else open_file_dialog();
            } else if (ctrl && e.key.key == SDLK_S) {
                if (shift) save_file_as(); else save_file();
            } else if (ctrl && e.key.key == SDLK_J) {
                if (console_collapsed_) { console_collapsed_ = false; console_h_ = console_h_saved_; }
                else { console_h_saved_ = std::max(120.0f, console_h_); console_collapsed_ = true; }
            } else if (ctrl && e.key.key == SDLK_B) {
                if (shift) flush(); else build();
            } else if (ctrl && shift && e.key.key == SDLK_R) {
                reset_target(false);
            } else if (ctrl && shift && e.key.key == SDLK_G) {
                reset_target(true);
            } else if (ctrl && e.key.key == SDLK_M) {
                open_analysis();
            } else if (ctrl && e.key.key == SDLK_COMMA) {
                open_settings();
            } else if (ctrl && e.key.key == SDLK_W) {
                if (editor_active()) close_tab(active_tab_);
            } else if (ctrl && e.key.key == SDLK_N) {
                new_file();
            } else if (ctrl && e.key.key == SDLK_TAB) {
                cycle_tab(shift ? -1 : 1);
            } else if (e.key.key == SDLK_F12) {
                if (editor_active()) lsp_definition(current_editor().buf.caret());
            } else if (debug_key_event(e)) {
                // consumed by the debugger: F5..F11 and the console field
            } else if (sidebar_mode_ == SidebarMode::Project && !tree_collapsed_ && tree_.key(e.key.key, mod)) {
                break;
            } else if (editor_active() && !tree_.has_focus() && !sidebar_search_focus_) {
                current_editor().key(e.key.key, mod);
            }
            break;
        }
        case SDL_EVENT_MOUSE_MOTION:
            ui_.input.mouse_x = e.motion.x;
            ui_.input.mouse_y = e.motion.y;
            if (split_drag_ == Splitter::Tree) {
                tree_w_ = std::clamp(e.motion.x, 160.0f, std::max(160.0f, static_cast<float>(width_) * 0.5f));
                break;
            }
            if (split_drag_ == Splitter::Console) {
                const float h = static_cast<float>(height_) - kStatusH - e.motion.y;
                console_h_ = std::clamp(h, 80.0f, std::max(80.0f, static_cast<float>(height_) * 0.6f));
                break;
            }
            if (tree_.mouse_move(e.motion.x, e.motion.y)) break;
            if (editor_active()) {
                if (current_editor().scrollbar_dragging()) current_editor().scrollbar_drag(e.motion.y);
                else current_editor().drag(e.motion.x, e.motion.y);
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT) {
                ui_.input.mouse_x = e.button.x;
                ui_.input.mouse_y = e.button.y;
                ui_.input.down = true;
                ui_.input.pressed = true;
                debug_panel_.blur();
            }
            if (!ui_.open_popup.empty()) break;
            if (find_bar_active() && handle_find_event(e)) break;
            if (e.button.button == SDL_BUTTON_LEFT && splitter_press(e.button.x, e.button.y)) break;
            if (sidebar_mode_ == SidebarMode::Project && !tree_collapsed_ &&
                tree_.mouse_down(e.button.x, e.button.y, e.button.button)) break;
            if (ui::contains(layout_.tabs,e.button.x,e.button.y)) {
                sidebar_search_focus_ = false;
                tree_.set_focus(false);
            }
            if (tab_click(e.button.x, e.button.y, e.button.button)) break;
            if (e.button.button != SDL_BUTTON_LEFT) break;
            if (ui::contains(layout_.panel_output_tab, e.button.x, e.button.y)) { panel_tab_ = PanelTab::Output; break; }
            if (ui::contains(layout_.panel_problems_tab, e.button.x, e.button.y)) { panel_tab_ = PanelTab::Problems; break; }
            if (ui::contains(layout_.panel_monitor_tab, e.button.x, e.button.y)) { panel_tab_ = PanelTab::Monitor; if (console_collapsed_) { console_collapsed_ = false; console_h_ = console_h_saved_; } break; }
            if (ui::contains(layout_.sidebar_project_tab, e.button.x, e.button.y)) { sidebar_mode_ = SidebarMode::Project; sidebar_search_focus_ = false; break; }
            if (ui::contains(layout_.sidebar_search_tab, e.button.x, e.button.y)) { focus_search(); break; }
            if (ui::contains(layout_.editor, e.button.x, e.button.y) || ui::contains(layout_.tabs, e.button.x, e.button.y)) sidebar_search_focus_ = false;
            if (panel_tab_ == PanelTab::Problems) {
                for (const auto& [row, d] : problem_hits_) {
                    if (ui::contains(row, e.button.x, e.button.y)) { open_file(d.file, d.line); return; }
                }
            }
            for (const auto& [row, d] : console_hits_) {
                if (ui::contains(row, e.button.x, e.button.y)) {
                    open_file(d.file, d.line);
                    return;
                }
            }
            if (editor_active() && ui::contains(layout_.editor, e.button.x, e.button.y)) {
                if (current_editor().scrollbar_hit(e.button.x, e.button.y)) {
                    current_editor().scrollbar_press(e.button.y);
                    break;
                }
                tree_.set_focus(false);
                if ((SDL_GetModState() & SDL_KMOD_CTRL) != 0 && is_c_source(file_path())) {
                    lsp_definition(current_editor().pos_at(e.button.x, e.button.y));
                    break;
                }
                current_editor().press(e.button.x, e.button.y, (SDL_GetModState() & SDL_KMOD_SHIFT) != 0);
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT) {
                ui_.input.mouse_x = e.button.x;
                ui_.input.mouse_y = e.button.y;
                ui_.input.down = false;
                ui_.input.released = true;
            }
            if (split_drag_ != Splitter::None) {
                split_drag_ = Splitter::None;
                save_settings();
                break;
            }
            if (tree_.mouse_up(e.button.x, e.button.y, e.button.button)) break;
            current_editor().release();
            break;
        case SDL_EVENT_MOUSE_WHEEL: {
            const float mx = ui_.input.mouse_x;
            const float my = ui_.input.mouse_y;
            if (!ui_.open_popup.empty()) {
                const float dy = e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.y : e.wheel.y;
                ui_.popup_offset -= static_cast<int>(std::round(dy * 3));
                break;
            }
            if (sidebar_mode_ == SidebarMode::Search && ui::contains(layout_.tree,mx,my)) {
                sidebar_search_offset_ -= int(std::round(e.wheel.y * 3));
                break;
            }
            if (tree_.wheel(mx, my, e.wheel.y)) break;
            if (debug_open_ && ui::contains(layout_.debug, mx, my)) {
                debug_panel_.wheel(e.wheel.y);
            } else if (ui::contains(layout_.tabs, mx, my)) {
                tabs_scroll_ -= e.wheel.y * 40.0f;
            } else if (ui::contains(layout_.console, mx, my)) {
                const int step = std::max(1, static_cast<int>(std::lround(std::fabs(e.wheel.y) * 3.0f)));
                if (panel_tab_ == PanelTab::Problems) {
                    problems_offset_ = std::max(0, problems_offset_ - (e.wheel.y > 0 ? step : (e.wheel.y < 0 ? -step : 0)));
                } else if (panel_tab_ == PanelTab::Monitor) {
                    monitor_offset_ = std::max(0, monitor_offset_ + (e.wheel.y > 0 ? step : (e.wheel.y < 0 ? -step : 0)));
                } else {
                    const int max_offset = std::max(0, console_total_rows_ - console_visible_rows_);
                    if (e.wheel.y > 0) console_offset_ -= step; else if (e.wheel.y < 0) console_offset_ += step;
                    console_offset_ = std::clamp(console_offset_, 0, max_offset);
                    // At the bottom the log follows new output again; anywhere above it stays put.
                    console_follow_ = console_offset_ >= max_offset;
                }
            } else if (editor_active() && ui::contains(layout_.editor, mx, my)) {
                current_editor().wheel(e.wheel.y);
            }
            break;
        }
        default:
            break;
    }
}

void App::frame() {
    checkpoint_tabs();
    poll_search();
    poll_task();
    lsp_frame();
    SDL_GetRenderOutputSize(renderer_, &width_, &height_);
    compute_layout();
    ui_.screen_h = static_cast<float>(height_);
    debug_frame();

    SDL_SetRenderDrawColor(renderer_, ui_.palette.window_bg.r, ui_.palette.window_bg.g,
                           ui_.palette.window_bg.b, 255);
    SDL_RenderClear(renderer_);
    ui::begin_frame(ui_);
    draw_titlebar();
    process_tree_requests();
    draw_tree();
    draw_editor();
    draw_console();
    draw_splitters();
    if (debug_open_) draw_debug();
    draw_status();
    tree_.draw_overlay(ui_, fonts_);
    draw_find_bar();
    ui::end_frame(ui_);
    if (!tool_hint_.empty() && SDL_GetTicks() - hint_since_ >= 350 && ui_.open_popup.empty()) {
        const float width = ui::text_width(fonts_.regular, tool_hint_) + 18;
        const ui::Rect box{std::min(ui_.input.mouse_x, width_ - width - 6), layout_.title.h + 2, width, 28};
        ui::fill_rect(ui_, box, ui_.palette.popup_bg);
        ui::stroke_rect(ui_, box, ui_.palette.popup_border);
        ui::draw_text(ui_, fonts_.regular, tool_hint_, box.x + 9, box.y + 4, ui_.palette.text);
    }
    SDL_RenderPresent(renderer_);
    ui_.input.pressed = false;
    ui_.input.released = false;

    // Drain serial data even when the monitor is embedded or minimized.
    monitor_window_.poll();

    if (needs_frame(analysis_.window())) analysis_.frame();
    if (needs_frame(settings_window_.window())) settings_window_.frame();
    if (needs_frame(monitor_window_.window())) monitor_window_.frame();
    if (needs_frame(svd_window_.window())) svd_window_.frame();
    if (needs_frame(pinout_window_.window())) pinout_window_.frame();
    if (needs_frame(probe_window_.window())) {
        if (SDL_GetTicks() - probe_scan_ms_ >= 2000) refresh_probe_window();
        probe_window_.frame();
    }
    if (needs_frame(readiness_window_.window())) readiness_window_.frame();
    if (needs_frame(library_window_.window())) library_window_.frame();
    if (needs_frame(search_window_.window())) search_window_.frame();
    if (needs_frame(start_window_.window())) start_window_.frame();
    if (needs_frame(flash_window_.window())) flash_window_.frame();
    if (needs_frame(problems_window_.window())) problems_window_.frame();
    if (needs_frame(chip_window_.window())) {
        chip_window_.frame();
        if (!pending_chip_.empty()) {
            const std::string name = pending_chip_;
            pending_chip_.clear();
            chip_window_.close();
            for (std::size_t i = 0; i < targets_.size(); ++i) {
                if (targets_[i] == name) target_index_ = static_cast<int>(i);
            }
            new_project_dialog();
        }
    }
}

bool App::save_screenshot(const std::string& path) {
    SDL_Surface* pixels = SDL_RenderReadPixels(renderer_, nullptr);
    if (!pixels) return false;
    const bool ok = SDL_SaveBMP(pixels, path.c_str());
    SDL_DestroySurface(pixels);
    return ok;
}

} // namespace ide
