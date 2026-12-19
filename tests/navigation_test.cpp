#include "app.hpp"
#include "idf_components.hpp"
#include "text_search.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
static int failures;
static void check(bool passed, const char* name) {
    std::printf("%s %s\n",passed?"ok":"FAIL",name);
    failures += !passed;
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const auto root = fs::temp_directory_path() / ("glitch-navigation-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root)) return 2;
    fs::create_directories(root/"src");
    fs::create_directories(root/"data");
    std::ofstream(root/"project.ini") << "[project]\nname = nav\ntarget = avr-atmega328p\n";
    const std::string source = "int foo;\nvoid blink(void) {\n    foo++;\n}\n";
    std::ofstream(root/"src/main.c",std::ios::binary) << source;
    std::ofstream(root/"src/other.c",std::ios::binary) << "extern int foo;\n";
    ide::Options opt;
    opt.repo = argv[1];
    opt.data_dir = (root/"data").u8string();
    opt.open = root.u8string();
    ide::App app(opt);
    if (!app.init()) return 2;
    bool accept = true, prompted = false;
    app.dialogs().ask_yes_no = [&](auto&) { prompted = true; return accept; };
    app.dialogs().ask_save_changes = [](auto&) { return 2; };
    app.dialogs().save_file_as = [&](auto&) { return (root/"missing/test.c").u8string(); };
    auto key = [&](SDL_Keycode k,int mod=0) {
        SDL_Event e{};
        e.type=SDL_EVENT_KEY_DOWN;
        e.key.key=k;
        e.key.mod=SDL_Keymod(mod);
        app.dispatch(e);
    };
    auto type = [&](const char* s) {
        SDL_Event e{};
        e.type=SDL_EVENT_TEXT_INPUT;
        e.text.text=s;
        app.dispatch(e);
    };
    constexpr auto ctrl=SDL_KMOD_CTRL, shift=SDL_KMOD_SHIFT, alt=SDL_KMOD_ALT;
    app.frame();
    auto& b = app.editor().buf;
    check(b.text()==source,"opened project source");
    const auto original_path=app.file_path();
    check(!app.save_file_as() && app.file_path()==original_path,"failed Save As keeps original tab path");
    key(SDLK_L,ctrl);
    b.set_caret({},false);
    key(SDLK_P,ctrl|shift); type("blink"); app.frame(); key(SDLK_RETURN);
    check(b.caret()==code::Pos{1,5},"outline jumps to function");
    key(SDLK_LEFTBRACKET,ctrl|shift); key(SDLK_DOWN);
    check(b.caret().line==4,"skip folded block");
    key(SDLK_LEFT,alt);
    check(b.caret()==code::Pos{},"navigation back");
    key(SDLK_F2,ctrl);
    key(SDLK_P,ctrl); type("other"); app.frame(); key(SDLK_RETURN);
    check(app.file_path()==(root/"src/other.c").u8string(),"quick open file");
    key(SDLK_F2,alt);
    check(app.file_path()==original_path,"bookmark across files");
    b.load("foo foo foo");
    key(SDLK_F,ctrl); type("foo"); key(SDLK_RETURN);
    check(b.caret().col==3,"first match under caret");
    key(SDLK_RETURN); check(b.caret().col==7,"next match");
    key(SDLK_RETURN,shift);check(b.caret().col==3,"previous match");
    key(SDLK_RETURN,shift);check(b.caret().col==11,"wrap backwards");
    key(SDLK_H,ctrl);type("bar");key(SDLK_RETURN,ctrl);key(SDLK_ESCAPE);
    check(b.text()=="bar bar bar","replace all");
    key(SDLK_Z,ctrl);check(b.text()=="foo foo foo","replace all undo");
    b.load("ЯБЛОКО яблоком");
    key(SDLK_F,ctrl);type("яблока");key(SDLK_BACKSPACE);type("о");key(SDLK_W,alt);key(SDLK_RETURN);
    check(b.selected_text()=="ЯБЛОКО","Russian case folding, backspace and word boundary");
    key(SDLK_ESCAPE);
    key(SDLK_J,ctrl|alt);type("while");key(SDLK_RETURN);
    check(b.text().find("while (condition)") == 0,"insert snippet at selection");
    key(SDLK_Z,ctrl);
    check(b.text()=="ЯБЛОКО яблоком","snippet undo");
    b.load(source); b.insert("// foo\n");
    key(SDLK_H,ctrl|shift);key(SDLK_A,ctrl);type("foo");key(SDLK_TAB);type("bar");key(SDLK_RETURN);
    auto apply = [&] {
        prompted=false;
        for(int i=0;i<60&&!prompted;i++) {
            app.frame();SDL_Delay(3);key(SDLK_RETURN,ctrl);
        }
    };
    accept=false;
    apply();
    check(prompted && b.text()=="// foo\n"+source,"cancel project replace");
    accept=true;
    apply();
    check(prompted && b.text().find("// bar") == 0 && b.text().find("foo")==std::string::npos,"project replace includes unsaved text");
    app.open_file((root/"src/other.c").u8string());
    check(app.editor().buf.text()=="extern int bar;\n" && app.editor().buf.modified(),"second file edited in memory");
    key(SDLK_Z,ctrl);
    check(app.editor().buf.text()=="extern int foo;\n","undo project replace in second file");
    app.open_file(original_path);
    key(SDLK_Z,ctrl); check(b.text()=="// foo\n"+source,"project replace undo preserves earlier edit");
    std::ifstream in(root/"src/main.c",std::ios::binary);
    check(std::string(std::istreambuf_iterator<char>(in),{})==source,"project replace does not write disk");
    in.close();
    SDL_Event focus{};
    focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
    std::ofstream(root/"src/main.c",std::ios::binary).close();
    prompted = false;
    accept = false;
    app.handle_event(focus);
    check(prompted && b.modified() && b.text()=="// foo\n"+source,"keep local edits after external truncation");
    prompted = false;
    app.handle_event(focus);
    check(!prompted,"unchanged empty file does not prompt twice");
    accept = true;
    std::ofstream(root/"src/main.c",std::ios::binary) << "int external;\n";
    app.handle_event(focus);
    check(prompted && !b.modified() && b.text()=="int external;\n","reload new external revision");
    fs::remove(root/"src/main.c");
    app.handle_event(focus);
    check(b.modified() && b.text()=="int external;\n","retain deleted file in editor");
    app.open_analysis();
    app.open_monitor_window();
    app.frame();
    auto without_vsync = [](SDL_Window* window) {
        int interval = -1;
        return window && SDL_GetRenderVSync(SDL_GetRenderer(window), &interval) && interval == 0;
    };
    check(without_vsync(app.analysis().window()), "analysis does not wait for a second vsync");
    check(without_vsync(app.monitor_window().window()), "monitor does not wait for a second vsync");
    if (auto* monitor = app.monitor_window().window()) {
        SDL_Event close{};
        close.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
        close.window.windowID = SDL_GetWindowID(monitor);
        app.dispatch(close);
        app.frame();
        check(!app.monitor_window().is_open() && app.analysis().is_open(), "close only the monitor");
    }
    const std::string chip = "stm32f103c8";
    for (int i = 0; i < static_cast<int>(app.targets().size()); ++i)
        if (app.targets()[i] == chip) app.select_target(i);
    const auto cache = root/"cache";
    const auto example = cache/"Projects/STM32F103RB-Nucleo/Templates";
    fs::create_directories(example/"SW4STM32");
    fs::create_directories(example/"Src");
    std::ofstream(example/"SW4STM32/startup_stm32f103xb.s") << "/* startup */\n";
    std::ofstream(example/"Src/system_stm32f1xx.c") << "int system_clock;\n";
    app.set_sdk(chip, cache.u8string());
    const auto occupied = root/"occupied";
    fs::create_directories(occupied/"src");
    std::ofstream(occupied/"src/main.c") << "existing";
    std::string saved;
    check(!app.create_project(occupied.u8string()) && (std::ifstream(occupied/"src/main.c") >> saved)
          && saved=="existing", "new project preserves existing source");
    const auto fresh = root/"fresh";
    const auto sdk = fresh/"sdk"/chip;
    const auto system = sdk/"Projects/STM32F103RB-Nucleo/Templates/Src/system_stm32f1xx.c";
    check(app.create_project(fresh.u8string()) && fs::exists(system) &&
          fs::exists(sdk/"STM32F103C8x_FLASH.ld"), "create project with local startup, system and linker script");
    check(fs::exists(fresh/"src/generated/pin_config.c") && !fs::exists(fresh/"src/pin_config.c") &&
          fs::exists(fresh/"include/pin_config.h"), "single generated pin implementation");
    app.open_pinout_window();
    SDL_Event save_pins{};
    save_pins.type = SDL_EVENT_KEY_DOWN;
    save_pins.key.key = SDLK_S;
    save_pins.key.mod = SDL_KMOD_CTRL;
    app.pinout_window().handle_event(save_pins);
    check(fs::exists(fresh/"pinout.json"), "pins window saves configuration");
    std::ofstream(fresh/"pinout.json") << "external";
    app.pinout_window().handle_event(save_pins);
    check((std::ifstream(fresh/"pinout.json") >> saved) && saved=="external", "stale pins window preserves external edit");
    auto& pins = app.pinout_window();
    target::Target vk;
    std::string pin_error;
    check(target::load(opt.repo+"/targets/cortex-m4f/k1921vk035.json",vk,pin_error), "VK035 target loaded");
    pins.set_data(vk, {});
    auto pin_key = [&](SDL_Keycode key) {
        SDL_Event e{};
        e.type=SDL_EVENT_KEY_DOWN;
        e.key.key=key;
        pins.handle_event(e);
    };
    pin_key(SDLK_RIGHT);
    pin_key(SDLK_RIGHT);
    pins.frame();
    check(!pins.pinout().pins.empty() && pinout::output_mode(pins.pinout().pins.front()),
          "VK035: function selection sets output");
    pin_key(SDLK_DELETE);
    check(!pins.pinout().pins.empty() && pins.pinout().pins.front().function.empty(),
          "Delete clears assignment");
    SDL_SetWindowSize(pins.window(),760,420);
    pins.frame();
    SDL_Event wheel{};
    wheel.type=SDL_EVENT_MOUSE_WHEEL;
    wheel.wheel.y=-30;
    pins.handle_event(wheel);
    pins.frame();
    SDL_Event press{};
    press.type=SDL_EVENT_MOUSE_BUTTON_DOWN;
    press.button.button=SDL_BUTTON_LEFT;
    press.button.x=42; press.button.y=80;
    pins.handle_event(press);
    pin_key(SDLK_RIGHT);
    check(pins.pinout().pins.size()>16 && pins.pinout().pins.front().function.empty() &&
          std::any_of(pins.pinout().pins.begin()+16,pins.pinout().pins.end(),
                      [](const auto& a){return !a.function.empty();}), "VK035: scroll to port B in small window");
    pins.set_data(vk, {});
    press.button.x=300; press.button.y=100;
    pins.handle_event(press);
    pins.frame();
    const auto& routed=pins.pinout().pins;
    check(std::any_of(routed.begin(),routed.end(),[](const auto& a){return a.pin=="B10" &&
          a.function=="UART0_TX" && a.baud=="115200";}) &&
          std::any_of(routed.begin(),routed.end(),[](const auto& a){return a.pin=="B11" &&
          a.function=="UART0_RX";}), "VK035: click assigns UART0 pair in narrow window");
    pins.close();
    if (fs::exists(system)) {
        app.open_file(system.u8string());
        app.editor().buf.insert("// project edit\n");
        check(app.save_file(), "save local SDK in editor");
        std::ifstream original(example/"Src/system_stm32f1xx.c");
        std::string first;
        std::getline(original,first);
        check(first=="int system_clock;", "cache unchanged by SDK edit");
        original.close();
        fs::remove_all(cache);
        app.set_sdk(chip,"");
        app.set_build_env("release");
        check(app.open_project(fresh.u8string()), "reopen project without SDK cache");
        app.open_file(system.u8string());
        check(app.editor().buf.text().find("// project edit")==0, "local SDK edit survives reopen");
    }
    const auto idf_root = root/"esp";
    fs::create_directories(idf_root/"src");
    std::ofstream(idf_root/"src/CMakeLists.txt") << "idf_component_register(SRCS \"main.c\")\n";
    std::ofstream(idf_root/"src/main.c") << "void app_main(void) {}\n";
    idf::Project idf_project;
    idf_project.project_dir = idf_root.u8string();
    idf_project.idf_root = (idf_root/"sdk").u8string();
    idf_project.main_dir = (idf_root/"src").u8string();
    idf_project.target = "esp32";
    idf_project.arch = "xtensa";
    std::string resolve_error;
    std::vector<cmake::Component> components;
    check(idf::resolve(idf_project,components,resolve_error) && components.size()==1 &&
          components[0].name=="main", "ESP-IDF: src remains main after full evaluation");
    app.shutdown();
    fs::remove_all(root);
    return failures ? 1 : 0;
}
