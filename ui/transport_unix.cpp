#ifndef _WIN32
#include "transport.h"
#include <sys/socket.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstdlib>
#include <signal.h>
#include <cstring>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <cerrno>
struct Transport::Impl { int fd=-1, events=-1; pid_t pid=-1; unsigned seq=0; };
Transport::Transport():p(new Impl) {}
Transport::~Transport() {
    if(p->pid>0) { kill(p->pid,SIGTERM); while(waitpid(p->pid,nullptr,0)<0 && errno==EINTR) {} }
    if(p->fd>=0) close(p->fd);
    if(p->events>=0) close(p->events);
    delete p;
}
bool Transport::start(const char *argv0) {
    int pair[2]; if(socketpair(AF_UNIX,SOCK_DGRAM,0,pair)) return false;
    std::string exe=(std::filesystem::path(argv0).parent_path()/"augma-player").string();
    std::string fd=std::to_string(pair[1]);
    p->pid=fork();
    if(!p->pid) { close(pair[0]); setenv("AUGMA_CONTROL_FD",fd.c_str(),1); setenv("AUGMA_PLAYER_DESKTOP","1",1);
        execlp(exe.c_str(),exe.c_str(),"--resident",(char*)nullptr); _exit(127); }
    close(pair[1]); p->fd=pair[0]; return p->pid>0;
}
bool Transport::play(const std::string &s, const std::string &format) {
    bool url=s.find("://")!=std::string::npos;
    std::string fmt=media_format(s, format);
    std::string cmd=(url?"PLAYURL ":"PLAY ")+std::to_string(++p->seq)+" "+fmt;
    int fd=-1, events=-1;
    if(url) { int pair[2]; if(socketpair(AF_UNIX,SOCK_STREAM,0,pair)) return false;
        events=pair[0]; fd=pair[1]; cmd+=" 0\n"+s+"\n"; }
    else if ((fd=open(s.c_str(),O_RDONLY))<0) return false;
    struct iovec io{cmd.data(),cmd.size()}; alignas(cmsghdr) char ancillary[CMSG_SPACE(sizeof(int))]={};
    struct msghdr msg{}; msg.msg_iov=&io;msg.msg_iovlen=1;msg.msg_control=ancillary;msg.msg_controllen=sizeof ancillary;
    auto c=CMSG_FIRSTHDR(&msg); c->cmsg_level=SOL_SOCKET;c->cmsg_type=SCM_RIGHTS;c->cmsg_len=CMSG_LEN(sizeof fd); memcpy(CMSG_DATA(c),&fd,sizeof fd);
    bool ok=sendmsg(p->fd,&msg,0)==(ssize_t)cmd.size(); close(fd);
    if(p->events>=0) close(p->events);
    p->events=events;
    return ok;
}
bool Transport::stop(){auto s="STOP "+std::to_string(++p->seq);return send(p->fd,s.data(),s.size(),0)==(ssize_t)s.size();}
bool Transport::audio(){return send(p->fd,"AUDIO_NEXT",10,0)==10;}
std::string Transport::poll(){
    char buf[8192]; if(p->events>=0) while(recv(p->events,buf,sizeof buf,MSG_DONTWAIT)>0){}
    std::string event;
    for(ssize_t n;(n=recv(p->fd,buf,sizeof buf,MSG_DONTWAIT))>0;){
        std::string s(buf,n); if(visible_event(s, p->seq) && (event.rfind("STREAM_ERROR ",0)!=0 || s.rfind("ERROR ",0)!=0)) event=s;
    }
    return event;
}
#endif
