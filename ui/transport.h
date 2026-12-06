#pragma once
#include <string>
#include <algorithm>
#include <cctype>
#include <sstream>
inline std::string media_format(const std::string &source, const std::string &format) {
    (void)source;
    return format;
}
inline bool visible_event(const std::string &event, unsigned long active) {
    std::istringstream in(event);
    std::string type;
    in >> type;
    if (type == "CLOCK" || type == "BYTES") return false;
    if (type == "READY" || type == "FIRST_FRAME" || type == "ERROR" ||
        type == "STREAM_ERROR" || type == "VIDEO_STALLED" || type == "VIDEO_RESUMED" ||
        type == "DESKTOP_CLOSED" || type == "CLOSED" || type == "OPEN") {
        unsigned long seq;
        return (in >> seq) && seq == active;
    }
    return true;
}
class Transport {
    struct Impl;
    Impl *p;
public:
    Transport();
    ~Transport();
    Transport(const Transport&) = delete;
    bool start(const char *argv0);
    bool play(const std::string &source, const std::string &format);
    bool stop();
    bool audio();
    std::string poll();
};
