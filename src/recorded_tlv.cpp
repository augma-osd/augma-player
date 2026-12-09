#include "recorded_tlv.h"
#include <aribtlv/demuxer.hpp>
#include <aribtlv/recording.hpp>
#include <aribtlv/duration_probe.hpp>
#include <tlvdemux/mse_remuxer.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <map>
#include <stdexcept>
#include <vector>
#include <atomic>
#include <thread>
#include <mutex>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

struct recorded_tlv : aribtlv::Sink, tlvdemux::MseSink {
    int fd;
    int64_t offset = 0;
    std::mutex file_mutex;
    aribtlv::DurationProbe probe;
    std::thread indexer;
    std::atomic<int> index_state{0};
    std::atomic<bool> interrupted{false}, closing{false};
    void (*raw_callback)(void *, const uint8_t *, size_t) = nullptr;
    void *raw_opaque = nullptr;
    std::unique_ptr<aribtlv::Demuxer> demux;
    std::unique_ptr<tlvdemux::MseRemuxer> mux;
    std::optional<uint64_t> video, audio;
    std::map<uint16_t, uint64_t> audio_tracks;
    std::map<uint16_t, bool> audio_dual;
    std::mutex audio_mutex;
    std::atomic<int> requested_audio{-1}, switched_audio{-1};
    std::atomic<int> selected_audio_packet{-1};
    std::optional<int64_t> audio_pts;
    std::deque<std::vector<uint8_t>> output;
    size_t cursor = 0;
    bool eof = false;
    double duration = 0, base = 0, start = 0;
    uint64_t source_size = 0;
    std::optional<uint16_t> video_pid;

    explicit recorded_tlv(int source_fd) : fd(
#ifdef _WIN32
        _dup(source_fd)
#else
        dup(source_fd)
#endif
    ) {
        if (fd < 0) throw std::runtime_error("cannot duplicate recording fd");
        reset();
        indexer=std::thread([this] { build_index(); });
    }
    void build_index() {
        struct stat st;
        if (fstat(fd,&st) || st.st_size<=0 || !probe.begin(st.st_size)) { index_state=-1; return; }
        source_size=st.st_size;
        std::array<uint8_t,65536> b;
        while (!closing && probe.state()==aribtlv::DurationProbeState::NeedRange) {
            auto r=probe.nextRange(); if(!r) { index_state=-1; return; }
            uint64_t pos=0;
            while (!closing && pos<r->length) {
                size_t want=std::min<uint64_t>(b.size(),r->length-pos);
                ssize_t n=read_at(b.data(),want,r->offset+pos);
                if(n<=0 || !probe.pushRange(r->request_id,r->offset+pos,b.data(),n,pos+n==r->length)) { index_state=-1; return; }
                pos+=n;
            }
        }
        if (closing) return;
        if (probe.state()!=aribtlv::DurationProbeState::Complete) { index_state=-1; return; }
        auto value=probe.duration().value;
        duration=static_cast<double>(value.value)/value.timescale;
        auto first=probe.presentationStart();
        if(first) start=static_cast<double>(first->value)/first->timescale;
        video_pid=probe.selectedVideoPacketId();
        std::fprintf(stderr,"TLV duration probe bytes=%llu duration=%.3f\n",(unsigned long long)probe.transferredBytes(),duration);
        index_state=1;
    }
    ~recorded_tlv() { closing=true; if(indexer.joinable())indexer.join();
#ifdef _WIN32
        _close(fd);
#else
        close(fd);
#endif
    }
    ssize_t read_at(void *buf,size_t size,int64_t pos) {
#ifdef _WIN32
        std::lock_guard<std::mutex> lock(file_mutex);
        if (_lseeki64(fd,pos,SEEK_SET)<0) return -1;
        return _read(fd,buf,static_cast<unsigned>(size));
#else
        return pread(fd,buf,size,pos);
#endif
    }
    void reset() {
        video.reset(); audio.reset(); { std::lock_guard<std::mutex> lock(audio_mutex); audio_tracks.clear(); audio_dual.clear(); } audio_pts.reset(); output.clear(); cursor=0; eof=false;
        mux = std::make_unique<tlvdemux::MseRemuxer>(*this, tlvdemux::MseOptions{0, tlvdemux::MseOutputMode::Multiplexed});
        demux = std::make_unique<aribtlv::Demuxer>(*this);
    }
    void onService(const aribtlv::ServiceInfo &) override {}
    void onTrack(const aribtlv::TrackInfo &t) override {
        if (t.kind == aribtlv::TrackKind::Video && !video) {
            video=t.track_id; mux->selectTrack(t.kind,video);
        } else if (t.kind == aribtlv::TrackKind::Audio) {
            std::lock_guard<std::mutex> lock(audio_mutex);
            audio_tracks[t.packet_id] = t.track_id;
            audio_dual[t.packet_id] = t.audio && (t.audio->component_type & 0x1f) == 2;
            int selected = selected_audio_packet.load();
            if (!audio && (selected < 0 || selected == t.packet_id)) {
                audio=t.track_id;
                selected_audio_packet=t.packet_id;
                mux->selectTrack(t.kind,audio);
            }
        }
    }
    void onTrackRemoved(const aribtlv::TrackInfo &t) override {
        if (t.kind != aribtlv::TrackKind::Audio) return;
        std::lock_guard<std::mutex> lock(audio_mutex);
        auto entry = audio_tracks.find(t.packet_id);
        if (entry == audio_tracks.end() || entry->second != t.track_id) return;
        bool selected = audio == t.track_id;
        audio_tracks.erase(entry);
        audio_dual.erase(t.packet_id);
        if (requested_audio.load() == t.packet_id) { requested_audio = -1; switched_audio = 0xffff; }
        if (selected) {
            audio.reset();
            if (!audio_tracks.empty()) {
                auto next = audio_tracks.begin();
                audio = next->second;
                selected_audio_packet = next->first;
                mux->selectTrack(t.kind, audio);
                switched_audio = next->first;
            } else {
                selected_audio_packet = -1;
                mux->selectTrack(t.kind, std::nullopt);
            }
        }
    }
    void onAccessUnit(aribtlv::AccessUnit &&unit) override {
        mux->push(unit);
        if (unit.codec == aribtlv::Codec::AacLatm && unit.track_id == audio && unit.pts.timescale)
            audio_pts = unit.pts.value * 1000000 / unit.pts.timescale;
        int packet = requested_audio.load();
        if (packet >= 0 && audio_pts) {
            std::lock_guard<std::mutex> lock(audio_mutex);
            auto target = audio_tracks.find(static_cast<uint16_t>(packet));
            if (target != audio_tracks.end() && mux->switchAudioTrack(target->second, *audio_pts)) {
                audio = target->second;
                selected_audio_packet = packet;
                requested_audio = -1;
                switched_audio = packet;
            }
        }
    }
    void onError(const aribtlv::Error &err) override {
        if (!err.recoverable) throw std::runtime_error(err.message);
    }
    void onMseInit(tlvdemux::MseTrackInit &&init) override { output.push_back(std::move(init.data)); }
    void onMseSegment(tlvdemux::MseMediaSegment &&segment) override { output.push_back(std::move(segment.data)); }
};

struct seek_sink : aribtlv::Sink {
    std::optional<uint16_t> wanted;
    std::optional<uint64_t> track;
    int64_t target;
    std::optional<aribtlv::SeekPoint> point;
    seek_sink(std::optional<uint16_t> pid,int64_t t) : wanted(pid),target(t) {}
    void onService(const aribtlv::ServiceInfo &) override {}
    void onTrack(const aribtlv::TrackInfo &t) override {
        if (!track && t.kind==aribtlv::TrackKind::Video && (!wanted || t.packet_id==*wanted)) track=t.track_id;
    }
    void onAccessUnit(aribtlv::AccessUnit &&u) override {
        if (!track || u.track_id!=*track || !u.random_access || !u.pts.timescale) return;
        int64_t pts=u.pts.value*1000000/u.pts.timescale;
        if(pts<=target && (!point || pts>point->presentation_time.value))
            point=aribtlv::SeekPoint{{pts,1000000},u.restart_offset,u.input_offset,u.track_id,0};
    }
    void onError(const aribtlv::Error &e) override { if(!e.recoverable) throw std::runtime_error(e.message); }
};

extern "C" struct recorded_tlv *recorded_tlv_open(int fd) {
    try { return new recorded_tlv(fd); } catch (const std::exception &e) { std::fprintf(stderr,"recorded TLV open: %s\n",e.what()); return nullptr; }
}
extern "C" ssize_t recorded_tlv_read(struct recorded_tlv *s, void *dst, size_t size) {
    try {
        std::array<uint8_t,65536> buffer;
        while (s->output.empty() && !s->eof && !s->interrupted) {
            ssize_t n=s->read_at(buffer.data(),buffer.size(),s->offset);
            if (n<0) throw std::runtime_error("recording read failed");
            if (n) { s->offset+=n; if(s->raw_callback)s->raw_callback(s->raw_opaque,buffer.data(),static_cast<size_t>(n)); s->demux->push(buffer.data(),static_cast<size_t>(n)); }
            else { s->demux->flush(); s->mux->flush(); s->eof=true; }
        }
        if (s->output.empty()) return 0;
        auto &v=s->output.front(); size_t n=std::min(size,v.size()-s->cursor);
        std::memcpy(dst,v.data()+s->cursor,n); s->cursor+=n;
        if(s->cursor==v.size()) { s->output.pop_front(); s->cursor=0; }
        return static_cast<ssize_t>(n);
    } catch (const std::exception &e) { std::fprintf(stderr,"recorded TLV read: %s\n",e.what()); return -1; }
}
extern "C" int recorded_tlv_seek(struct recorded_tlv *s, double seconds) {
    try {
        if (s->index_state!=1) throw std::runtime_error("recording index not ready");
        int64_t target=static_cast<int64_t>((seconds+s->start)*1000000);
        uint64_t estimate=static_cast<uint64_t>(std::max(0.0,std::min(1.0,seconds/s->duration))*s->source_size);
        constexpr uint64_t chunk=4ULL*1024*1024, budget=64ULL*1024*1024;
        std::optional<aribtlv::SeekPoint> chosen;
        uint64_t used=0;
        for(uint64_t back=chunk; back<=budget && used<budget; back+=chunk) {
            uint64_t begin=estimate>back?estimate-back:0;
            seek_sink sink(s->video_pid,target); aribtlv::Demuxer demux(sink);
            std::array<uint8_t,65536> data;
            for(uint64_t pos=0;pos<std::min(chunk,s->source_size);) {
                ssize_t n=s->read_at(data.data(),data.size(),pos); if(n<=0)break;
                demux.push(data.data(),n);pos+=n;
            }
            sink.point.reset();
            demux.reposition({begin,true});
            uint64_t end=std::min(s->source_size,estimate+chunk);
            for(uint64_t pos=begin;pos<end && used<budget;) {
                size_t want=std::min<uint64_t>(data.size(),end-pos);
                ssize_t n=s->read_at(data.data(),want,pos);
                if(n<=0)break;
                demux.push(data.data(),n);pos+=n;used+=n;
            }
            if(sink.point && (!chosen || sink.point->presentation_time.value>chosen->presentation_time.value)) chosen=sink.point;
            if(chosen && target-chosen->presentation_time.value<=2000000)break;
            if(sink.point) {
                double elapsed=static_cast<double>(sink.point->presentation_time.value)/1000000-s->start;
                if(elapsed>0) {
                    uint64_t projected=static_cast<uint64_t>(sink.point->random_access_offset*seconds/elapsed);
                    estimate=std::min(s->source_size,projected);
                    back=0;
                }
            }
            if(begin==0 || used>=budget)break;
        }
        if (!chosen) throw std::runtime_error("no seek point in bounded range");
        s->offset=static_cast<int64_t>(chosen->signalling_offset);
        s->reset();
        s->interrupted=false;
        s->demux->reposition({chosen->signalling_offset,true});
        s->base=static_cast<double>(chosen->presentation_time.value)/chosen->presentation_time.timescale-s->start;
        std::fprintf(stderr,"TLV seek probe bytes=%llu target=%.3f RAP=%.3f\n",(unsigned long long)used,seconds,s->base);
        return 0;
    } catch (const std::exception &e) { std::fprintf(stderr,"recorded TLV seek: %s\n",e.what()); return -1; }
}
extern "C" double recorded_tlv_duration(struct recorded_tlv *s) { return s->index_state==1 ? s->duration : 0; }
extern "C" double recorded_tlv_position_base(struct recorded_tlv *s) { return s->base; }
extern "C" double recorded_tlv_clock_base(struct recorded_tlv *s) { return s->base + (s->index_state == 1 ? s->start : 0); }
extern "C" int recorded_tlv_seek_ready(struct recorded_tlv *s) { return s->index_state; }
extern "C" void recorded_tlv_interrupt(struct recorded_tlv *s) { s->interrupted=true; }
extern "C" void recorded_tlv_select_audio(struct recorded_tlv *s, uint16_t packet) { s->requested_audio=packet; }
extern "C" int recorded_tlv_next_audio(struct recorded_tlv *s) {
    std::lock_guard<std::mutex> lock(s->audio_mutex);
    if (s->audio_tracks.size() < 2) return 0;
    int current = s->requested_audio.load();
    if (current < 0) current = s->selected_audio_packet.load();
    auto next = s->audio_tracks.upper_bound(static_cast<uint16_t>(current));
    if (next == s->audio_tracks.end()) next = s->audio_tracks.begin();
    s->requested_audio = next->first;
    return 1;
}
extern "C" int recorded_tlv_audio_is_dual(struct recorded_tlv *s) {
    std::lock_guard<std::mutex> lock(s->audio_mutex);
    auto it = s->audio_dual.find(static_cast<uint16_t>(s->selected_audio_packet.load()));
    return it != s->audio_dual.end() && it->second;
}
extern "C" int recorded_tlv_audio_status(struct recorded_tlv *s, unsigned *index, unsigned *count) {
    std::lock_guard<std::mutex> lock(s->audio_mutex);
    *count = static_cast<unsigned>(s->audio_tracks.size());
    *index = 0;
    for (const auto& track : s->audio_tracks) {
        ++*index;
        if (track.first == s->selected_audio_packet.load()) return 1;
    }
    *index = 0;
    return 0;
}
extern "C" int recorded_tlv_audio_switched(struct recorded_tlv *s, uint16_t *packet) {
    int value=s->switched_audio.exchange(-1);
    if (value < 0) return 0;
    *packet=static_cast<uint16_t>(value);
    return 1;
}
extern "C" void recorded_tlv_set_raw_callback(struct recorded_tlv *s, void (*callback)(void *,const uint8_t *,size_t), void *opaque) { s->raw_callback=callback;s->raw_opaque=opaque; }
extern "C" void recorded_tlv_close(struct recorded_tlv *s) { delete s; }
