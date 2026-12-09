#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef _WIN32
#include <BaseTsd.h>
typedef SSIZE_T ssize_t;
#else
#include <sys/types.h>
#endif
#ifdef __cplusplus
extern "C" {
#endif
struct recorded_tlv;
struct recorded_tlv *recorded_tlv_open(int fd);
ssize_t recorded_tlv_read(struct recorded_tlv *, void *, size_t);
int recorded_tlv_seek(struct recorded_tlv *, double seconds);
double recorded_tlv_duration(struct recorded_tlv *);
double recorded_tlv_position_base(struct recorded_tlv *);
double recorded_tlv_clock_base(struct recorded_tlv *);
int recorded_tlv_seek_ready(struct recorded_tlv *);
void recorded_tlv_interrupt(struct recorded_tlv *);
void recorded_tlv_select_audio(struct recorded_tlv *, uint16_t packet_id);
int recorded_tlv_next_audio(struct recorded_tlv *);
int recorded_tlv_audio_is_dual(struct recorded_tlv *);
int recorded_tlv_audio_status(struct recorded_tlv *, unsigned *index, unsigned *count);
int recorded_tlv_audio_switched(struct recorded_tlv *, uint16_t *packet_id);
void recorded_tlv_set_raw_callback(struct recorded_tlv *, void (*callback)(void *, const uint8_t *, size_t), void *opaque);
void recorded_tlv_close(struct recorded_tlv *);
#ifdef __cplusplus
}
#endif
