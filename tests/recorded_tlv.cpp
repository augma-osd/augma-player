#include "recorded_tlv.h"
#include <fcntl.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>

int main(int argc, char **argv)
{
    if (argc != 3) return 2;
    int fd=open(argv[1],O_RDONLY);
    auto *s=recorded_tlv_open(fd);
    close(fd);
    if (!s) return 1;
    while (recorded_tlv_seek_ready(s)==0) usleep(100000);
    if (recorded_tlv_seek_ready(s)<0 || recorded_tlv_seek(s,std::atof(argv[2]))<0) return 1;
    std::fprintf(stderr,"duration=%.3f base=%.3f\n",recorded_tlv_duration(s),recorded_tlv_position_base(s));
    char data[65536]; ssize_t n;
    while ((n=recorded_tlv_read(s,data,sizeof(data)))>0)
        if (std::fwrite(data,1,n,stdout)!=static_cast<size_t>(n)) break;
    recorded_tlv_close(s);
    return n<0;
}
