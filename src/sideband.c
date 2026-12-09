#include "sideband.h"
#include <augma/protocol/sideband.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
typedef CRITICAL_SECTION sideband_mutex;
#define sideband_mutex_init(m) InitializeCriticalSection(m)
#define sideband_mutex_destroy(m) DeleteCriticalSection(m)
#define sideband_mutex_lock(m) EnterCriticalSection(m)
#define sideband_mutex_unlock(m) LeaveCriticalSection(m)
#else
#include <pthread.h>
typedef pthread_mutex_t sideband_mutex;
#define sideband_mutex_init(m) pthread_mutex_init((m), NULL)
#define sideband_mutex_destroy(m) pthread_mutex_destroy(m)
#define sideband_mutex_lock(m) pthread_mutex_lock(m)
#define sideband_mutex_unlock(m) pthread_mutex_unlock(m)
#endif

struct section {
    uint8_t	    b[4096];
    size_t	    n, want;
};
struct ts_sideband {
    int		    fd;
    unsigned	    sid, program, pmt, caption, pcr, video;
    uint8_t	    data[1024];
    struct section  pat, map, eit;
    uint8_t	    packet[188];
    size_t	    fill;
    sideband_mutex mutex;
    int reset_pending;
    unsigned	    audio[16], tags[16], dual[16], audio_count;
    uint8_t	    pes[65536];
    size_t	    pn, expected;
    int		    cc;
    int64_t	    epoch;
    uint64_t	    last;
    int		    have_pts;
    uint64_t	    av_clear_pkts;
    uint64_t	    av_scrambled_pkts;
    void	    (*broadcast) (void *, const uint8_t *, size_t);
    void	   *opaque;
};
static uint64_t pts(const uint8_t * p){
    return ((uint64_t) (p[9] & 14) << 29) | ((uint64_t) p[10] << 22) | ((uint64_t) (p[11] & 254) << 14) | ((uint64_t) p[12] << 7) | ((p[13] & 254) >> 1);
}
static void
emit(struct ts_sideband *s)
{
    if (s->pn < 14 || s->pes[0] || s->pes[1] || s->pes[2] != 1 || !(s->pes[7] & 128) || 9u + s->pes[8] >= s->pn)
	return;
    uint64_t	    p = pts(s->pes);
    int64_t	    e = s->epoch;
    if (s->have_pts) {
	if (p + (1ULL << 32) < s->last)
	    e += 1LL << 33;
	else if (s->last + (1ULL << 32) < p)
	    e -= 1LL << 33;
    }
    size_t	    off = 9 + s->pes[8];
    AugmaSbB24      b = {(int64_t)((p + e) / 90)};
    AugmaSidebandHdr h = {AUGMA_SB_B24, (uint32_t)(sizeof(b) + s->pn - off)};
    (void)augma_sideband_write(s->fd, &h, sizeof(h));
    (void)augma_sideband_write(s->fd, &b, sizeof(b));
    (void)augma_sideband_write(s->fd, s->pes + off, s->pn - off);
}
static int
caption_priority(unsigned tag)
{
    if (tag == 0x30)
	return 3;
    if (tag >= 0x31 && tag <= 0x37)
	return 2;
    if (tag == 0xff)
	return 1;
    return 0;
}
static void
section_complete(struct ts_sideband *s, struct section *b, int map)
{
    uint8_t	   *p = b->b;
    if (b->want < 4)
	return;
    size_t	    end = b->want - 4;
    if (map == 2) {
	if (p[0] != 0x4e || end < 26 || ((p[3] << 8) | p[4]) != s->program || p[6])
	    return;
	size_t		pos = 14;
	while (pos + 12 <= end) {
	    unsigned	    status = p[pos + 10] >> 5;
	    size_t	    len = ((p[pos + 10] & 15) << 8) | p[pos + 11];
	    pos += 12;
	    if (pos + len > end)
		return;
	    if (status == 4) {
		memset(s->dual, 0, sizeof(s->dual));
		for (size_t j = pos; j + 2 <= pos + len;) {
		    unsigned	    l = p[j + 1];
		    if (j + 2 + l > pos + len)
			break;
		    if (p[j] == 0xc4 && l >= 3)
			for (unsigned k = 0; k < s->audio_count; k++)
			    if (s->tags[k] == p[j + 4])
				s->dual[k] = (p[j + 3] & 31) == 2;
		    j += 2 + l;
		} return;
	    } pos += len;
	} return;
    }
    if (!map) {
	if (p[0] != 0 || end < 8)
	    return;
	unsigned	chosen = 0, pid = 0;
	for (size_t i = 8; i + 4 <= end; i += 4) {
	    unsigned	    prog = p[i] * 256 + p[i + 1];
	    if (!prog)
		continue;
	    if (!chosen || prog == s->sid) {
		chosen = prog;
		pid = ((p[i + 2] & 31) << 8) | p[i + 3];
	    } if (prog == s->sid)
		break;
	} if (chosen && (!s->sid || chosen == s->sid)) {
	    if (s->program != chosen || s->pmt != pid) {
		s->map.n = s->map.want = 0;
		s->caption = s->video = s->pcr = 0;
		s->pn = s->expected = 0;
		s->cc = -1;
		s->av_clear_pkts = s->av_scrambled_pkts = 0;
		memset(s->data, 0, sizeof(s->data));
	    } s->program = chosen;
	    s->pmt = pid;
	} return;
    }
    if (p[0] != 2 || end < 12 || ((p[3] << 8) | p[4]) != s->program)
	return;
    unsigned	    video = 0, caption = 0, audio[16], tags[16], count = 0;
    int		    caption_prio = 0;
    uint8_t	    data[1024] = {0};
    size_t	    i = 12 + ((p[10] & 15) << 8) + p[11];
    for (; i + 5 <= end;) {
	unsigned	type = p[i], pid = ((p[i + 1] & 31) << 8) | p[i + 2],
			tag = 0xff;
	int		is_b24 = 0;
	size_t		n = ((p[i + 3] & 15) << 8) | p[i + 4];
	i += 5;
	if (i + n > end)
	    return;
	if (type >= 11 && type <= 13)
	    data[pid >> 3] |= 1 << (pid & 7);
	for (size_t j = i; j + 2 <= i + n;) {
	    unsigned	    len = p[j + 1];
	    if (j + 2 + len > i + n)
		return;
	    if (p[j] == 0x52 && len >= 1)
		tag = p[j + 2];
	    if (type == 6 && p[j] == 0xfd && len >= 2 && p[j + 2] == 0 && p[j + 3] == 8)
		is_b24 = 1;
	    j += 2 + len;
	}
	if (is_b24) {
	    int		    prio = caption_priority(tag);
	    if (prio > caption_prio) {
		caption = pid;
		caption_prio = prio;
	    }
	}
	if ((type == 2 || type == 27) && (!video || tag == 0))
	    video = pid;
	if (type == 0x0f && count < 16) {
	    audio[count] = pid;
	    tags[count++] = tag;
	} i += n;
    }
    if (!(p[5] & 1) || i != end)
	return;
    s->pcr = ((p[8] & 31) << 8) | p[9];
    memcpy(s->data, data, sizeof(data));
    s->video = video;
    if (count != s->audio_count || memcmp(s->audio, audio, count * sizeof(*audio)))
	memset(s->dual, 0, sizeof(s->dual));
    memcpy(s->audio, audio, count * sizeof(*audio));
    memcpy(s->tags, tags, count * sizeof(*tags));
    s->audio_count = count;
    if (s->caption != caption) {
	s->caption = caption;
	s->pn = s->expected = 0;
	s->cc = -1;
    }
}
static void
section_feed(struct ts_sideband *s, struct section *b, const uint8_t * p, size_t n, int start, int map)
{
    if (start) {
	if (!n)
	    return;
	size_t		skip = p[0];
	p++;
	n--;
	if (skip > n)
	    return;
	if (b->n && skip)
	    section_feed(s, b, p, skip, 0, map);
	p += skip;
	n -= skip;
	b->n = b->want = 0;
    }
    while (n) {
	if (!b->n && *p == 0xff)
	    return;
	if (b->n >= sizeof(b->b))
	    return;
	b->b[b->n++] = *p++;
	n--;
	if (b->n == 3)
	    b->want = 3 + ((b->b[1] & 15) << 8) + b->b[2];
	if (b->want > sizeof(b->b) || (b->want && b->want < 4)) {
	    b->n = b->want = 0;
	    return;
	} if (b->want && b->n == b->want) {
	    section_complete(s, b, map);
	    b->n = b->want = 0;
	}
    }
}
static void
packet(struct ts_sideband *s, const uint8_t * p)
{
    if (p[0] != 0x47 || (p[1] & 128))
	return;
    unsigned	    pid = ((p[1] & 31) << 8) | p[2], af = (p[3] >> 4) & 3;
    int		    start = p[1] & 64;
    int		    psi = pid == 0 || pid == s->pmt || (pid >= 0x10 && pid <= 0x14) || pid == 0x24 || pid == 0x1f || (s->data[pid >> 3] & (1 << (pid & 7)));
    int		    pcr = pid == s->pcr && s->pcr && (af & 2) && p[4] >= 7 && p[4] <= 183 && (p[5] & 16);
    if (psi || pcr) {
	uint8_t		q[188];
	memcpy(q, p, 188);
	if (!psi) {
	    memset(q + 5 + q[4], 255, 183 - q[4]);
	    q[1] &= ~64;
	    q[3] = (q[3] & 15) | 32;
	    q[4] = 183;
	} if (s->broadcast)
	    s->broadcast(s->opaque, q, 188);
	if (pid == 0x14 && s->fd >= 0) {
	    AugmaSidebandHdr h = {AUGMA_SB_TS, 188};
	    (void)augma_sideband_write(s->fd, &h, sizeof(h));
	    (void)augma_sideband_write(s->fd, q, 188);
	}
    }
    if (!(af & 1))
	return;
    {
	int		    is_av = (s->video && pid == s->video);
	for (unsigned k = 0; !is_av && k < s->audio_count; k++)
	    if (pid == s->audio[k])
		is_av = 1;
	if (is_av) {
	    unsigned	    tsc = (p[3] >> 6) & 3u;
	    if (tsc >= 2u)
		s->av_scrambled_pkts++;
	    else if (tsc == 0u)
		s->av_clear_pkts++;
	}
    }
    size_t	    off = 4;
    if (af == 3)
	off += 1 + p[4];
    if (off >= 188)
	return;
    const	    uint8_t *v = p + off;
    size_t	    n = 188 - off;
    if (pid == 0)
	section_feed(s, &s->pat, v, n, start, 0);
    else if (pid == s->pmt)
	section_feed(s, &s->map, v, n, start, 1);
    else if (pid == 0x12)
	section_feed(s, &s->eit, v, n, start, 2);
    if (pid == s->video && start && n >= 14 && !v[0] && !v[1] && v[2] == 1 && (v[7] & 128)) {
	uint64_t	x = pts(v);
	if (s->have_pts) {
	    if (x + (1ULL << 32) < s->last)
		s->epoch += 1LL << 33;
	    else if (s->last + (1ULL << 32) < x)
		s->epoch -= 1LL << 33;
	} s->last = x;
	s->have_pts = 1;
    }
    if (pid != s->caption || !s->caption || s->fd < 0)
	return;
    int		    cc = p[3] & 15;
    if (af == 3 && p[4] && (p[5] & 128))
	s->cc = -1;
    if (cc == s->cc)
	return;
    if (s->cc >= 0 && cc != ((s->cc + 1) & 15))
	s->pn = s->expected = 0;
    s->cc = cc;
    if (start) {
	if (s->pn && !s->expected)
	    emit(s);
	s->pn = s->expected = 0;
    } else if (!s->pn)
	return;
    while (n) {
	size_t		k = s->pn < 6 ? 6 - s->pn : n;
	if (k > n)
	    k = n;
	if (s->expected && k > s->expected - s->pn)
	    k = s->expected - s->pn;
	if (k > sizeof(s->pes) - s->pn) {
	    s->pn = 0;
	    return;
	} memcpy(s->pes + s->pn, v, k);
	s->pn += k;
	v += k;
	n -= k;
	if (s->pn == 6 && !s->expected) {
	    size_t	    l = (s->pes[4] << 8) | s->pes[5];
	    s->expected = l ? l + 6 : 0;
	} if (s->expected && s->pn == s->expected) {
	    emit(s);
	    s->pn = s->expected = 0;
	    break;
	}
    }
}
struct ts_sideband *ts_sideband_create(int fd, unsigned sid, void (*broadcast) (void *, const uint8_t *, size_t), void *opaque){
    struct ts_sideband *s = calloc(1, sizeof(*s));
    if (s) {
	sideband_mutex_init(&s->mutex);
	s->fd = fd;
	s->sid = sid;
	s->cc = -1;
	s->broadcast = broadcast;
	s->opaque = opaque;
    } return s;
}
void		ts_sideband_feed(struct ts_sideband *s, const uint8_t * p, size_t n){
    sideband_mutex_lock(&s->mutex);
    if (s->reset_pending) {
        uint16_t sid = (uint16_t)s->sid;
        AugmaSidebandHdr h = {AUGMA_SB_RESET, sizeof(sid)};
        if (s->fd >= 0) {
            (void)augma_sideband_write(s->fd, &h, sizeof(h));
            (void)augma_sideband_write(s->fd, &sid, sizeof(sid));
        }
        memset(&s->pat, 0, sizeof(s->pat));
        memset(&s->map, 0, sizeof(s->map));
        memset(&s->eit, 0, sizeof(s->eit));
        s->program = s->pmt = s->caption = s->pcr = s->video = 0;
        s->audio_count = 0;
        memset(s->data, 0, sizeof(s->data));
        s->pn = s->expected = s->fill = 0;
        s->cc = -1;
        s->have_pts = 0;
        s->epoch = 0;
        s->reset_pending = 0;
    }
    while (n) {
	if (!s->fill && *p != 0x47) {
	    p++;
	    n--;
	    continue;
	} size_t	k = 188 - s->fill;
	if (k > n)
	    k = n;
	memcpy(s->packet + s->fill, p, k);
	s->fill += k;
	p += k;
	n -= k;
	if (s->fill == 188) {
	    packet(s, s->packet);
	    s->fill = 0;
	}
    } sideband_mutex_unlock(&s->mutex);
}
void ts_sideband_catch_up(struct ts_sideband *s, unsigned service_id)
{
    sideband_mutex_lock(&s->mutex);
    s->sid = service_id;
    s->reset_pending = 1;
    sideband_mutex_unlock(&s->mutex);
}
void		ts_sideband_destroy(struct ts_sideband *s){
    if (s && s->pn && !s->expected && s->fd >= 0)
	emit(s);
    if (s)
	sideband_mutex_destroy(&s->mutex);
    free(s);
}
int		ts_sideband_audio(struct ts_sideband *s, int index, int *pid, int *dual){
    sideband_mutex_lock(&s->mutex);
    int		    count = s->audio_count;
    if (index >= 0 && index < count) {
	if (pid)
	    *pid = s->audio[index];
	if (dual)
	    *dual = s->dual[index];
    } sideband_mutex_unlock(&s->mutex);
    return count;
}
int ts_sideband_pmt_pid(struct ts_sideband *s)
{
    sideband_mutex_lock(&s->mutex);
    int pid = (int)s->pmt;
    sideband_mutex_unlock(&s->mutex);
    return pid;
}
int		ts_sideband_video_pts(struct ts_sideband *s, int64_t * pts_us){
    sideband_mutex_lock(&s->mutex);
    int		    valid = s->have_pts;
    if (valid)
	*pts_us = (s->epoch + (int64_t) s->last) * 100 / 9;
    sideband_mutex_unlock(&s->mutex);
    return valid;
}
int		ts_sideband_video_pid(struct ts_sideband *s){
    sideband_mutex_lock(&s->mutex);
    int		    pid = s->video;
    sideband_mutex_unlock(&s->mutex);
    return pid;
}
void		ts_sideband_scrambling(struct ts_sideband *s, uint64_t *scrambled_pkts, uint64_t *clear_pkts){
    sideband_mutex_lock(&s->mutex);
    if (scrambled_pkts)
	*scrambled_pkts = s->av_scrambled_pkts;
    if (clear_pkts)
	*clear_pkts = s->av_clear_pkts;
    sideband_mutex_unlock(&s->mutex);
}
