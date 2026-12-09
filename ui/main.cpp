#include "transport.h"
#include <FL/Fl.H>
#include <FL/Fl_Double_Window.H>
#include <FL/Fl_Group.H>
#include <FL/Fl_Input.H>
#include <FL/Fl_Button.H>
#include <FL/Fl_Box.H>
#include <FL/Fl_Hold_Browser.H>
#include <FL/Fl_Preferences.H>
#include <FL/Fl_Native_File_Chooser.H>
#include <FL/fl_draw.H>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr Fl_Color kBgWindow      = 0x181A1F00;
constexpr Fl_Color kBgSurface     = 0x22252C00;
constexpr Fl_Color kBgInput       = 0x1C1F2600;
constexpr Fl_Color kBgButton      = 0x2A2E3800;
constexpr Fl_Color kBgButtonHover = 0x353B4800;
constexpr Fl_Color kAccent        = 0x3B82F600;
constexpr Fl_Color kAccentHover   = 0x2563EB00;
constexpr Fl_Color kSelection     = 0x2B4C7E00;
constexpr Fl_Color kBorder        = 0x32374400;
constexpr Fl_Color kTextPrimary   = 0xF3F4F600;
constexpr Fl_Color kTextSecondary = 0x9CA3AF00;
constexpr Fl_Color kTextMuted     = 0x6B728000;
constexpr Fl_Color kColorPlaying  = 0x34D39900;
constexpr Fl_Color kColorOpening  = 0x60A5FA00;
constexpr Fl_Color kColorStalled  = 0xFBBF2400;
constexpr Fl_Color kColorError    = 0xF8717100;
constexpr Fl_Color kBgErrorBar    = 0x331E2200;
constexpr Fl_Color kBgStalledBar  = 0x332A1B00;

std::string trim(const std::string &s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool is_url(const std::string &s) {
    return s.find("://") != std::string::npos;
}

std::string url_decode(const std::string &in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size() &&
            std::isxdigit(static_cast<unsigned char>(in[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(in[i + 2]))) {
            char hex[3] = { in[i + 1], in[i + 2], 0 };
            out.push_back(static_cast<char>(std::strtol(hex, nullptr, 16)));
            i += 2;
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

std::string normalize_dropped_text(const std::string &raw) {
    std::string line = raw;
    auto nl = line.find_first_of("\r\n");
    if (nl != std::string::npos) line.resize(nl);
    line = trim(line);
    if (line.rfind("file://", 0) == 0) {
        std::string path = url_decode(line.substr(7));
#ifdef _WIN32
        if (path.size() >= 3 && path[0] == '/' && std::isalpha(static_cast<unsigned char>(path[1])) && path[2] == ':')
            path.erase(0, 1);
#endif
        return path;
    }
    return line;
}

std::string format_history_row(const std::string &entry) {
    if (is_url(entry)) {
        auto pos = entry.find("://");
        std::string scheme = entry.substr(0, pos);
        for (char &c : scheme) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        std::string rest = entry.substr(pos + 3);
        return "[" + (scheme.empty() ? "URL" : scheme) + "]  " + rest;
    }
    auto slash = entry.find_last_of("/\\");
    std::string name = (slash == std::string::npos) ? entry : entry.substr(slash + 1);
    std::string dir = (slash == std::string::npos) ? "" : entry.substr(0, slash);
    std::string ext = "FILE";
    auto dot = name.find_last_of('.');
    if (dot != std::string::npos && dot + 1 < name.size()) {
        ext = name.substr(dot + 1);
        for (char &c : ext) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    if (dir.empty()) return "[" + ext + "]  " + name;
    return "[" + ext + "]  " + name + "   —   " + dir;
}

std::string human_error(const std::string &event) {
    std::istringstream in(event);
    std::string type;
    unsigned long seq = 0;
    std::string code;
    in >> type >> seq >> code;
    std::string detail;
    std::getline(in, detail);
    detail = trim(detail);

    std::string safe_code = code.empty() ? "ERR_PLAYBACK" : code;
    std::string reason;
    std::string next = "Press Open to retry.";

    if (code == "ERR_SCRAMBLED") {
        reason = "Stream is scrambled and cannot be decrypted";
        next = "Check your CAS/descrambler setup, then retry.";
    } else if (code == "ERR_HTTP") {
        reason = detail.empty() ? "Server returned an HTTP error" : ("Server returned " + detail);
        next = "Verify the stream URL and server status, then retry.";
    } else if (code == "ERR_NETWORK") {
        reason = "Could not connect to the stream";
        next = "Check network connectivity and URL, then retry.";
    } else if (code == "ERR_STREAM_EOF") {
        reason = "Live stream ended unexpectedly";
        next = "Press Open to reconnect.";
    } else if (code == "ERR_NO_SIGNAL") {
        reason = "No broadcast signal received";
        next = "Check tuner or channel availability, then retry.";
    } else if (code == "ERR_PLAYER_EXIT") {
        reason = "Playback worker exited unexpectedly";
        next = "Press Open to retry.";
    } else if (!detail.empty()) {
        reason = detail;
    } else {
        reason = "Unable to play this media source";
        next = "Verify the file or URL and press Open to retry.";
    }
    return reason + " [" + safe_code + "] — " + next;
}

class StyledButton : public Fl_Button {
    Fl_Color base_color_;
    Fl_Color hover_color_;
    bool hovered_ = false;
public:
    StyledButton(int x, int y, int w, int h, const char *l, Fl_Color base, Fl_Color hover, Fl_Color text = kTextPrimary)
        : Fl_Button(x, y, w, h, l), base_color_(base), hover_color_(hover) {
        box(FL_ROUNDED_BOX);
        color(base_color_);
        selection_color(hover_color_);
        labelcolor(text);
        labelsize(13);
        clear_visible_focus();
    }
    int handle(int event) override {
        if (event == FL_ENTER) {
            hovered_ = true;
            if (active()) { color(hover_color_); redraw(); }
            return 1;
        }
        if (event == FL_LEAVE) {
            hovered_ = false;
            color(base_color_);
            redraw();
            return 1;
        }
        return Fl_Button::handle(event);
    }
    void draw() override {
        color(active() ? (hovered_ ? hover_color_ : base_color_) : kBgSurface);
        Fl_Button::draw();
    }
};

class HistoryBrowser : public Fl_Hold_Browser {
    void (*on_open_)(void *) = nullptr;
    void (*on_delete_)(void *) = nullptr;
    void *cb_data_ = nullptr;
public:
    HistoryBrowser(int x, int y, int w, int h) : Fl_Hold_Browser(x, y, w, h) {
        box(FL_FLAT_BOX);
        color(kBgInput);
        selection_color(kSelection);
        textcolor(kTextPrimary);
        textsize(13);
        format_char(0);
    }
    void set_key_callbacks(void (*open_fn)(void *), void (*del_fn)(void *), void *data) {
        on_open_ = open_fn;
        on_delete_ = del_fn;
        cb_data_ = data;
    }
    int handle(int event) override {
        if (event == FL_KEYDOWN) {
            int k = Fl::event_key();
            if ((k == FL_Enter || k == FL_KP_Enter) && value() > 0 && on_open_) {
                on_open_(cb_data_);
                return 1;
            }
            if ((k == FL_Delete || k == FL_BackSpace) && value() > 0 && on_delete_) {
                on_delete_(cb_data_);
                return 1;
            }
        }
        return Fl_Hold_Browser::handle(event);
    }
};

class DropWindow : public Fl_Double_Window {
    void (*on_drop_)(const std::string &, void *) = nullptr;
    void *drop_data_ = nullptr;
    bool dragging_ = false;
public:
    DropWindow(int w, int h, const char *title) : Fl_Double_Window(w, h, title) {}
    void set_drop_callback(void (*fn)(const std::string &, void *), void *data) {
        on_drop_ = fn;
        drop_data_ = data;
    }
    int handle(int event) override {
        switch (event) {
        case FL_DND_ENTER:
        case FL_DND_DRAG:
            if (!dragging_) { dragging_ = true; redraw(); }
            return 1;
        case FL_DND_LEAVE:
            if (dragging_) { dragging_ = false; redraw(); }
            return 1;
        case FL_DND_RELEASE:
            dragging_ = false;
            redraw();
            return 1;
        case FL_PASTE:
            if (Fl::event_text() && *Fl::event_text() && on_drop_) {
                std::string src = normalize_dropped_text(Fl::event_text());
                if (!src.empty()) {
                    on_drop_(src, drop_data_);
                    return 1;
                }
            }
            break;
        default:
            break;
        }
        return Fl_Double_Window::handle(event);
    }
    void draw() override {
        Fl_Double_Window::draw();
        if (dragging_) {
            fl_color(kAccent);
            fl_line_style(FL_SOLID, 3);
            fl_rect(8, 8, w() - 16, h() - 16);
            fl_line_style(0);
        }
    }
};

} // namespace

enum class UiState { Idle, Opening, Playing, Stalled, Error };

struct App {
    Transport transport;
    DropWindow *window = nullptr;
    Fl_Input *source = nullptr;
    HistoryBrowser *history = nullptr;
    Fl_Box *empty_hint = nullptr;
    StyledButton *remove_btn = nullptr;
    StyledButton *clear_btn = nullptr;
    Fl_Group *status_bar = nullptr;
    Fl_Box *status_dot = nullptr;
    Fl_Box *status_text = nullptr;
    StyledButton *status_action = nullptr;
    Fl_Preferences preferences{Fl_Preferences::USER, "augma", "augma-player"};
    std::vector<std::string> entries;
    std::string last_source;
    std::string message = "Ready";
    UiState state = UiState::Idle;
    bool running = true;
    bool playing = false;
    bool failed = false;

    void update_history_buttons() {
        bool has_entries = !entries.empty();
        bool has_sel = history->value() > 0;
        if (has_entries) clear_btn->activate(); else clear_btn->deactivate();
        if (has_sel) remove_btn->activate(); else remove_btn->deactivate();
        if (has_entries) empty_hint->hide(); else empty_hint->show();
        window->redraw();
    }

    void refresh_history() {
        history->clear();
        for (const auto &entry : entries) {
            history->add(format_history_row(entry).c_str());
        }
        update_history_buttons();
    }

    void save_history() {
        preferences.deleteAllEntries();
        preferences.set("count", static_cast<int>(entries.size()));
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

    void set_state(UiState s, const std::string &text) {
        state = s;
        message = text;
        status_text->copy_label(message.c_str());
        status_text->copy_tooltip(message.c_str());

        Fl_Color bar_bg = kBgSurface;
        Fl_Color dot_col = kTextMuted;
        Fl_Color txt_col = kTextSecondary;
        const char *action_lbl = nullptr;

        switch (s) {
        case UiState::Idle:
            break;
        case UiState::Opening:
            dot_col = kColorOpening;
            txt_col = kTextPrimary;
            break;
        case UiState::Playing:
            dot_col = kColorPlaying;
            txt_col = kTextPrimary;
            action_lbl = "Stop";
            break;
        case UiState::Stalled:
            bar_bg = kBgStalledBar;
            dot_col = kColorStalled;
            txt_col = kColorStalled;
            action_lbl = "Stop";
            break;
        case UiState::Error:
            bar_bg = kBgErrorBar;
            dot_col = kColorError;
            txt_col = kColorError;
            action_lbl = "Retry";
            break;
        }

        status_bar->color(bar_bg);
        status_dot->labelcolor(dot_col);
        status_text->labelcolor(txt_col);
        if (action_lbl) {
            status_action->copy_label(action_lbl);
            status_action->show();
        } else {
            status_action->hide();
        }
        status_bar->redraw();
    }

    void play_source(const std::string &raw) {
        std::string value = trim(raw);
        if (value.empty()) return;
        source->value(value.c_str());
        last_source = value;
        failed = false;

        bool ok = transport.play(value, "auto");
        if (ok) {
            playing = true;
            entries.erase(std::remove(entries.begin(), entries.end(), value), entries.end());
            entries.insert(entries.begin(), value);
            if (entries.size() > 50) entries.resize(50);
            save_history();
            set_state(UiState::Opening, "Opening stream…");
#ifdef _WIN32
            window->iconize();
#elif !defined(__APPLE__)
            window->hide();
#endif
        } else {
            playing = false;
            failed = true;
            std::string err = is_url(value)
                ? "Could not open stream [ERR_OPEN] — Verify the URL and press Open to retry."
                : "Could not open local file [ERR_OPEN] — Check that the file exists and is readable.";
            set_state(UiState::Error, err);
        }
    }

    void play() {
        play_source(source->value() ? source->value() : "");
    }

    void restore() {
#ifndef __APPLE__
        window->show();
        source->take_focus();
#endif
    }

    static void browse_cb(Fl_Widget *, void *data) {
        App &app = *static_cast<App *>(data);
        Fl_Native_File_Chooser picker;
        picker.title("Open TS or MMT/TLV Recording");
        picker.type(Fl_Native_File_Chooser::BROWSE_FILE);
        picker.filter("Broadcast Recordings\t*.{ts,m2ts,mts,tlv,mmts,mmt}\nAll Files\t*");
        if (picker.show() == 0 && picker.filename() && *picker.filename()) {
            app.source->value(picker.filename());
            app.source->take_focus();
        }
    }
    static void play_cb(Fl_Widget *, void *data) { static_cast<App *>(data)->play(); }
    static void drop_cb(const std::string &src, void *data) { static_cast<App *>(data)->play_source(src); }
    static void select_cb(Fl_Widget *, void *data) {
        App &app = *static_cast<App *>(data);
        int selected = app.history->value();
        app.update_history_buttons();
        if (selected > 0 && static_cast<size_t>(selected) <= app.entries.size()) {
            app.source->value(app.entries[selected - 1].c_str());
            if (Fl::event_clicks()) {
                Fl::event_clicks(0);
                app.play();
            }
        }
    }
    static void open_selected_cb(void *data) {
        App &app = *static_cast<App *>(data);
        int selected = app.history->value();
        if (selected > 0 && static_cast<size_t>(selected) <= app.entries.size()) {
            app.play_source(app.entries[selected - 1]);
        }
    }
    static void delete_selected_cb(void *data) {
        App &app = *static_cast<App *>(data);
        int selected = app.history->value();
        if (selected > 0 && static_cast<size_t>(selected) <= app.entries.size()) {
            app.entries.erase(app.entries.begin() + selected - 1);
            app.save_history();
        }
    }
    static void delete_cb(Fl_Widget *, void *data) { delete_selected_cb(data); }
    static void clear_cb(Fl_Widget *, void *data) {
        App &app = *static_cast<App *>(data);
        app.entries.clear();
        app.save_history();
    }
    static void status_action_cb(Fl_Widget *, void *data) {
        App &app = *static_cast<App *>(data);
        if (app.state == UiState::Error) {
            if (!app.last_source.empty()) app.play_source(app.last_source);
            else app.play();
        } else if (app.playing) {
            if (app.transport.stop()) {
                app.playing = false;
                app.set_state(UiState::Idle, "Stopped");
            }
        }
    }
    static void close_cb(Fl_Widget *, void *data) {
        App &app = *static_cast<App *>(data);
        app.running = false;
        app.window->hide();
    }
    static void poll_cb(void *data) {
        App &app = *static_cast<App *>(data);
        for (;;) {
            std::string event = app.transport.poll();
            if (event.empty()) break;
            if (event.rfind("READY ", 0) == 0) {
                app.set_state(UiState::Opening, "Opening stream…");
            } else if (event.rfind("FIRST_FRAME ", 0) == 0 || event.rfind("VIDEO_RESUMED ", 0) == 0) {
                app.playing = true;
                app.set_state(UiState::Playing, "Playing");
            } else if (event.rfind("VIDEO_STALLED ", 0) == 0) {
                app.set_state(UiState::Stalled, "Playback interrupted — waiting for stream…");
            } else if (event.rfind("STREAM_ERROR ", 0) == 0) {
                app.playing = false;
                app.failed = true;
                app.set_state(UiState::Error, human_error(event));
                app.restore();
            } else if (event.rfind("ERROR ", 0) == 0 && !app.failed) {
                app.playing = false;
                app.failed = true;
                app.set_state(UiState::Error, human_error(event));
                app.restore();
            } else if (event.rfind("DESKTOP_CLOSED ", 0) == 0 || event.rfind("CLOSED ", 0) == 0) {
                app.playing = false;
                if (!app.failed) app.set_state(UiState::Idle, "Ready");
                app.restore();
            } else if (event.rfind("AUDIO ", 0) == 0) {
                app.set_state(UiState::Playing, "Audio track " + event.substr(6));
            } else if (event.rfind("MONO ", 0) == 0) {
                int mode = std::atoi(event.c_str() + 5);
                std::string label = mode == 1 ? "Audio: Main" : mode == 2 ? "Audio: Secondary" : "Audio: Dual Stereo";
                app.set_state(UiState::Playing, label);
            }
        }
        Fl::repeat_timeout(0.1, poll_cb, data);
    }
};

int main(int argc, char **argv) {
    Fl::scheme("gtk+");
    Fl::background(0x18, 0x1A, 0x1F);
    Fl::background2(0x1C, 0x1F, 0x26);
    Fl::foreground(0xF3, 0xF4, 0xF6);

    App app;
    if (!app.transport.start(argv[0])) return 1;

    constexpr int W = 680;
    constexpr int H = 460;
    DropWindow window(W, H, "Augma Player");
    app.window = &window;
    window.color(kBgWindow);
    window.size_range(520, 340);
    window.callback(App::close_cb, &app);
    window.set_drop_callback(App::drop_cb, &app);

    // Header
    auto *title = new Fl_Box(20, 16, 300, 26, "Augma Player");
    title->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    title->labelfont(FL_HELVETICA_BOLD);
    title->labelsize(17);
    title->labelcolor(kTextPrimary);

    // Input row group (resizable horizontally only on input)
    auto *input_row = new Fl_Group(20, 52, W - 40, 32);
    app.source = new Fl_Input(20, 52, W - 40 - 186, 32);
    app.source->box(FL_ROUNDED_BOX);
    app.source->color(kBgInput);
    app.source->textcolor(kTextPrimary);
    app.source->cursor_color(kTextPrimary);
    app.source->selection_color(kSelection);
    app.source->textsize(13);
    app.source->when(FL_WHEN_ENTER_KEY | FL_WHEN_NOT_CHANGED);
    app.source->callback(App::play_cb, &app);
    app.source->tooltip("Enter stream URL or local recording path, or drop a file here");

    auto *browse = new StyledButton(W - 20 - 178, 52, 90, 32, "Browse…", kBgButton, kBgButtonHover);
    browse->callback(App::browse_cb, &app);

    auto *open_btn = new StyledButton(W - 20 - 80, 52, 80, 32, "Open", kAccent, kAccentHover);
    open_btn->labelfont(FL_HELVETICA_BOLD);
    open_btn->callback(App::play_cb, &app);

    input_row->resizable(app.source);
    input_row->end();

    // Recent header row
    auto *recent_row = new Fl_Group(20, 98, W - 40, 26);
    auto *recent_lbl = new Fl_Box(20, 98, 200, 26, "Recent");
    recent_lbl->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    recent_lbl->labelfont(FL_HELVETICA_BOLD);
    recent_lbl->labelsize(12);
    recent_lbl->labelcolor(kTextSecondary);

    auto *recent_spacer = new Fl_Box(220, 98, W - 40 - 360, 26);
    recent_spacer->box(FL_NO_BOX);

    app.remove_btn = new StyledButton(W - 20 - 156, 98, 72, 24, "Remove", kBgButton, kBgButtonHover, kTextSecondary);
    app.remove_btn->labelsize(12);
    app.remove_btn->callback(App::delete_cb, &app);

    app.clear_btn = new StyledButton(W - 20 - 78, 98, 78, 24, "Clear All", kBgButton, kBgButtonHover, kTextSecondary);
    app.clear_btn->labelsize(12);
    app.clear_btn->callback(App::clear_cb, &app);

    recent_row->resizable(recent_spacer);
    recent_row->end();

    // History container (resizable center area)
    auto *history_box = new Fl_Group(20, 130, W - 40, H - 196);
    history_box->box(FL_ROUNDED_BOX);
    history_box->color(kBgInput);

    app.history = new HistoryBrowser(22, 132, W - 44, H - 200);
    app.history->callback(App::select_cb, &app);
    app.history->set_key_callbacks(App::open_selected_cb, App::delete_selected_cb, &app);

    app.empty_hint = new Fl_Box(32, 132, W - 64, H - 200,
        "No recent media\n\nOpen a TS/TLV recording, paste a stream URL, or drop a file here");
    app.empty_hint->align(FL_ALIGN_CENTER | FL_ALIGN_INSIDE | FL_ALIGN_WRAP);
    app.empty_hint->labelsize(13);
    app.empty_hint->labelcolor(kTextMuted);

    history_box->resizable(app.history);
    history_box->end();

    // Reserved bottom status bar
    app.status_bar = new Fl_Group(20, H - 54, W - 40, 38);
    app.status_bar->box(FL_ROUNDED_BOX);
    app.status_bar->color(kBgSurface);

    app.status_dot = new Fl_Box(30, H - 54, 16, 38, "●");
    app.status_dot->align(FL_ALIGN_CENTER | FL_ALIGN_INSIDE);
    app.status_dot->labelsize(11);
    app.status_dot->labelcolor(kTextMuted);

    app.status_text = new Fl_Box(50, H - 54, W - 40 - 118, 38, "Ready");
    app.status_text->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);
    app.status_text->labelsize(12);
    app.status_text->labelcolor(kTextSecondary);

    app.status_action = new StyledButton(W - 20 - 76, H - 48, 66, 26, "Stop", kBgButton, kBgButtonHover);
    app.status_action->labelsize(12);
    app.status_action->callback(App::status_action_cb, &app);
    app.status_action->hide();

    app.status_bar->resizable(app.status_text);
    app.status_bar->end();

    window.resizable(history_box);
    window.end();

    app.load_history();
    app.set_state(UiState::Idle, "Ready");
    Fl::add_timeout(0.1, App::poll_cb, &app);

    if (argc > 1) {
        app.source->value(argv[1]);
#ifdef __APPLE__
        window.show();
#endif
        app.play();
        if (app.failed) window.show();
    } else {
        window.show();
    }

    while (app.running) {
        if (window.shown()) {
            Fl::wait();
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            Fl::check();
        }
    }
    return 0;
}
