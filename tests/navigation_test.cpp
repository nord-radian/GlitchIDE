#include "app.hpp"
#include "text_search.hpp"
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
    app.shutdown();
    fs::remove_all(root);
    return failures ? 1 : 0;
}
