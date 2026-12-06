#include "transport.h"
#include <FL/Fl.H>
#include <FL/Fl_Window.H>
#include <FL/Fl_Input.H>
#include <FL/Fl_Button.H>
#include <FL/Fl_Box.H>
#include <FL/Fl_Hold_Browser.H>
#include <FL/Fl_Preferences.H>
#include <FL/Fl_Native_File_Chooser.H>
#include <string>
#include <vector>
#include <algorithm>
#include <chrono>
#include <thread>

struct App {
    Transport transport;
    Fl_Input *source;
    Fl_Box *status;
    Fl_Hold_Browser *history;
    Fl_Preferences preferences{Fl_Preferences::USER, "augma", "augma-player"};
    std::vector<std::string> entries;
    Fl_Window *window;
    bool running = true;
    std::string message = "Idle";
    bool failed = false;

    void refresh_history() {
        history->clear();
        for (const auto &entry : entries) history->add(entry.c_str());
    }
    void save_history() {
        preferences.deleteAllEntries();
        preferences.set("count", (int)entries.size());
        for (size_t i = 0; i < entries.size(); ++i)
            preferences.set(std::to_string(i).c_str(), entries[i].c_str());
        preferences.flush();
        refresh_history();
    }
    void load_history() {
        int count = 0;
        preferences.get("count", count, 0);
        for (int i = 0; i < count; ++i) {
            char *value = nullptr;
            preferences.get(std::to_string(i).c_str(), value, "");
            if (value && *value) entries.emplace_back(value);
            free(value);
        }
        refresh_history();
    }

    void show(const std::string &text) {
        message = text;
        status->copy_label(message.c_str());
        status->redraw();
    }
    void play() {
        if (source->value()[0]) {
            failed = false;
            std::string value = source->value();
            bool ok = transport.play(value, "auto");
            if (ok) {
                entries.erase(std::remove(entries.begin(), entries.end(), value), entries.end());
                entries.insert(entries.begin(), value);
                save_history();
            }
            show(ok ? "Opening" : "Playback request failed");
#ifdef _WIN32
            if (ok) window->iconize();
#elif !defined(__APPLE__)
            if (ok) window->hide();
#endif
        }
    }
    static void browse(Fl_Widget *, void *data) {
        App &app = *static_cast<App *>(data);
        Fl_Native_File_Chooser picker;
        picker.title("Open media");
        picker.type(Fl_Native_File_Chooser::BROWSE_FILE);
        if (picker.show() == 0) app.source->value(picker.filename());
    }
    static void play_cb(Fl_Widget *, void *data) { static_cast<App *>(data)->play(); }
    static void select_cb(Fl_Widget *, void *data) {
        App &app = *static_cast<App *>(data);
        int selected = app.history->value();
        if (selected > 0) app.source->value(app.entries[selected - 1].c_str());
        if (selected > 0 && Fl::event_clicks()) { Fl::event_clicks(0); app.play(); }
    }
    static void delete_cb(Fl_Widget *, void *data) {
        App &app = *static_cast<App *>(data);
        int selected = app.history->value();
        if (selected > 0) { app.entries.erase(app.entries.begin() + selected - 1); app.save_history(); }
    }
    static void clear_cb(Fl_Widget *, void *data) {
        App &app = *static_cast<App *>(data);
        app.entries.clear(); app.save_history();
    }
    static void close_cb(Fl_Widget *, void *data) {
        App &app = *static_cast<App *>(data);
        app.running = false;
        app.window->hide();
    }
    void restore() {
#ifndef __APPLE__
        window->show();
        source->take_focus();
#endif
    }
    static void poll_cb(void *data) {
        App &app = *static_cast<App *>(data);
        std::string event = app.transport.poll();
        if (event.rfind("READY ", 0) == 0) app.show("Opening");
        else if (event.rfind("FIRST_FRAME ", 0) == 0 || event.rfind("VIDEO_RESUMED ", 0) == 0) app.show("Playing");
        else if (event.rfind("VIDEO_STALLED ", 0) == 0) app.show("Playback interrupted; waiting for the stream");
        else if (event.rfind("STREAM_ERROR ", 0) == 0) {
            auto pos = event.find(' ', 13);
            app.failed = true;
            app.show("Stream failed: " + (pos == std::string::npos ? event : event.substr(pos + 1)) + ". Press Open to retry.");
            app.restore();
        } else if (event.rfind("ERROR ", 0) == 0 && !app.failed) {
            app.failed = true;
            app.show("Playback failed. Press Open to retry.");
            app.restore();
        } else if (event.rfind("DESKTOP_CLOSED ", 0) == 0 || event.rfind("CLOSED ", 0) == 0) {
            if (!app.failed) app.show("Stopped");
            app.restore();
        } else if (event.rfind("AUDIO ", 0) == 0) app.show("Audio track " + event.substr(6));
        else if (event.rfind("MONO ", 0) == 0) app.show("Audio mode " + event.substr(5));
        Fl::repeat_timeout(0.1, poll_cb, data);
    }
};

int main(int argc, char **argv) {
    App app;
    if (!app.transport.start(argv[0])) return 1;
    Fl_Window window(650, 400, "Augma Player");
    app.window = &window;
    window.callback(App::close_cb, &app);
    app.source = new Fl_Input(12, 12, 530, 28);
    Fl_Button browse(550, 12, 88, 28, "Browse...");
    Fl_Button play(548, 52, 90, 28, "Open");
    app.history = new Fl_Hold_Browser(12, 96, 626, 220, "History");
    app.history->align(FL_ALIGN_TOP_LEFT);
    app.history->format_char(0);
    Fl_Button remove(440, 326, 96, 28, "Delete");
    Fl_Button clear(544, 326, 94, 28, "Clear all");
    app.status = new Fl_Box(12, 342, 410, 46, "Idle");
    app.status->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_WRAP);
    browse.callback(App::browse, &app);
    play.callback(App::play_cb, &app);
    app.history->callback(App::select_cb, &app);
    remove.callback(App::delete_cb, &app);
    clear.callback(App::clear_cb, &app);
    window.resizable(app.history);
    window.end();
    app.load_history();
    Fl::add_timeout(0.1, App::poll_cb, &app);
    if (argc > 1) {
        app.source->value(argv[1]);
#ifdef __APPLE__
        window.show();
#endif
        app.play();
        if (app.message == "Playback request failed") window.show();
    } else window.show();
    while (app.running) {
        if (window.shown()) Fl::wait();
        else {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            Fl::check();
        }
    }
    return 0;
}
