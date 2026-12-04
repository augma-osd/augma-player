#pragma once
#include <stdint.h>
#include <stddef.h>
#include <sys/uio.h>
#include <unistd.h>

enum sideband_type { SIDEBAND_CLOCK = 1, SIDEBAND_TLV_TRACK = 2,
	SIDEBAND_TLV_REMOVED = 3, SIDEBAND_TLV_AU = 4, SIDEBAND_TS = 5,
	SIDEBAND_B24 = 6, SIDEBAND_RESET = 7, SIDEBAND_FILE = 8,
	SIDEBAND_FILE_REMOVED = 9, SIDEBAND_FILES_RESET = 10, SIDEBAND_APP_ENTRY = 11,
	SIDEBAND_DIR_READY = 12, SIDEBAND_DIR_REMOVE = 13 };
struct sideband_file { uint32_t context, component, path_size, mime_size, data_size; };
struct sideband_b24 { int64_t pts_ms; };
struct sideband_header { uint32_t type, size; };
struct sideband_track { uint64_t id; char language[48]; };
struct sideband_au {
	uint64_t id;
	int64_t pts, reference_pts;
	uint32_t timescale, reference_timescale;
	uint32_t data_size, resource_count;
	uint8_t discontinuity, has_timing, timing, has_operation, operation, has_reference;
};
struct sideband_resource { uint32_t number, type, size; };
static inline void sideband_write(int fd, const void *data, size_t size)
{
	const unsigned char *p = data;
	while (size) {
		ssize_t n = write(fd, p, size);
		if (n <= 0) return;
		p += n;
		size -= n;
	}
}
