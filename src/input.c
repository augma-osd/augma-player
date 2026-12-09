#include "input.h"
#include "playback.h"
#include <augma/protocol/player_ctl.h>
#include <unistd.h>
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <strings.h>
#include <time.h>

struct http_input {
	CURL *easy;
	CURLM *multi;
	struct curl_slist *headers;
	unsigned char data[CURL_MAX_WRITE_SIZE];
	size_t offset, length;
	unsigned char *dest;
	size_t capacity, written;
	int paused, done, failed, error_sent;
	int fd, control_fd;
	int format_error;
	char expected[64];
	uint32_t seq;
	size_t total;
	int notified;
	int timeout_seconds;
	struct timespec started;
	CURLcode result;
};

static size_t header(char *p, size_t s, size_t n, void *opaque)
{
	struct http_input *h = opaque;
	size_t len = s * n;
	if (h->expected[0] && len > 13 && !strncasecmp(p, "Content-Type:", 13)) {
		char *v = p + 13;
		while (*v == ' ' || *v == '\t') v++;
		if (strncasecmp(v, h->expected, strlen(h->expected)) &&
		    strncasecmp(v, "application/octet-stream", 24)) {
			h->failed = 1;
			h->format_error = 1;
			return 0;
		}
	}
	return len;
}

static size_t receive(char *p, size_t s, size_t n, void *opaque)
{
	struct http_input *h = opaque;
	size_t len = s * n;
	if (len <= h->capacity - h->written) {
		memcpy(h->dest + h->written, p, len);
		h->written += len;
	} else if (h->written) {
		h->paused = 1;
		return CURL_WRITEFUNC_PAUSE;
	} else {
		if (len - h->capacity > sizeof(h->data)) return 0;
		memcpy(h->dest, p, h->capacity);
		h->written = h->capacity;
		h->length = len - h->capacity;
		memcpy(h->data, p + h->capacity, h->length);
		h->offset = 0;
	}
	return len;
}

struct http_input *input_open_fd(int fd, uint32_t seq, int reply_fd)
{
	struct http_input *h = calloc(1, sizeof(*h));
	if (!h) return NULL;
	h->seq = seq;
	h->fd = fd;
	h->control_fd = reply_fd;
	return h;
}

struct http_input *input_open_url(const char *url, const char *expect_mime,
                                  const char *const *headers, uint16_t n_headers,
                                  uint32_t seq, int reply_fd)
{
	if (!url || !url[0]) return NULL;
	struct http_input *h = calloc(1, sizeof(*h));
	if (!h) return NULL;
	h->seq = seq;
	h->fd = -1;
	h->control_fd = reply_fd;
	h->easy = curl_easy_init();
	h->multi = curl_multi_init();
	char *url_copy = strdup(url);
	if (!url_copy || !h->easy || !h->multi) {
		free(url_copy);
		input_close(h);
		return NULL;
	}
	const char *expected = expect_mime ? expect_mime : "";
	snprintf(h->expected, sizeof(h->expected), "%s", expected);
	int local = !strncmp(url_copy, "unix://", 7) || !strncmp(url_copy, "http://127.0.0.1", 16)
		|| !strncmp(url_copy, "http://localhost", 16) || !strncmp(url_copy, "http://[::1]", 12);
	h->timeout_seconds = local ? (!strcmp(expected, "video/mp2t") ? 2 : 3) : 5;
	clock_gettime(CLOCK_MONOTONIC, &h->started);
	if (!strncmp(url_copy, "unix://", 7)) {
		char *path = url_copy + 7, *sep = strstr(path, "/api/");
		if (!sep) {
			char *dot = strstr(path, ".sock");
			if (dot) sep = dot + 5;
		}
		if (!sep) {
			free(url_copy);
			input_close(h);
			return NULL;
		}
		char tail[768];
		snprintf(tail, sizeof(tail), "%s", *sep ? sep : "/");
		*sep = 0;
		char tmp[1024];
		snprintf(tmp, sizeof(tmp), "http://localhost%s", tail);
		curl_easy_setopt(h->easy, CURLOPT_UNIX_SOCKET_PATH, path);
		curl_easy_setopt(h->easy, CURLOPT_URL, tmp);
	} else {
		curl_easy_setopt(h->easy, CURLOPT_URL, url_copy);
	}
	free(url_copy);
	for (uint16_t i = 0; i < n_headers; i++) {
		if (headers && headers[i] && headers[i][0])
			h->headers = curl_slist_append(h->headers, headers[i]);
	}
	curl_easy_setopt(h->easy, CURLOPT_HTTPHEADER, h->headers);
	curl_easy_setopt(h->easy, CURLOPT_WRITEFUNCTION, receive);
	curl_easy_setopt(h->easy, CURLOPT_WRITEDATA, h);
	curl_easy_setopt(h->easy, CURLOPT_HEADERFUNCTION, header);
	curl_easy_setopt(h->easy, CURLOPT_HEADERDATA, h);
	curl_easy_setopt(h->easy, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(h->easy, CURLOPT_CONNECTTIMEOUT_MS, local ? 1500L : 4000L);
	curl_easy_setopt(h->easy, CURLOPT_FAILONERROR, 1L);
	curl_multi_add_handle(h->multi, h->easy);
	return h;
}

ssize_t input_read(struct http_input *h, void *buf, size_t size)
{
	if (h->fd >= 0) {
		ssize_t n = read(h->fd, buf, size);
		if (n > 0) {
			h->total += (size_t)n;
			if (!h->notified && h->total >= 188 * 1024) {
				uint64_t bytes_in = (uint64_t)h->total;
				(void)augma_reply_send(h->control_fd, AUGMA_PCTL_BYTES, h->seq, &bytes_in, sizeof(bytes_in));
				h->notified = 1;
			}
		}
		return n;
	}
	h->dest = buf;
	h->capacity = size;
	h->written = 0;
	if (h->length) {
		h->written = h->length < size ? h->length : size;
		memcpy(buf, h->data + h->offset, h->written);
		h->offset += h->written;
		h->length -= h->written;
	}
	if (!h->written && h->paused) {
		h->paused = 0;
		curl_easy_pause(h->easy, CURLPAUSE_CONT);
	}
	while (!h->written && !h->done) {
		int running;
		curl_multi_perform(h->multi, &running);
		int left;
		CURLMsg *msg;
		while ((msg = curl_multi_info_read(h->multi, &left))) {
			if (msg->msg == CURLMSG_DONE) {
				h->done = 1;
				h->failed |= msg->data.result != CURLE_OK;
				h->result = msg->data.result;
			}
		}
		if (!h->written && !h->done) {
			struct timespec now;
			clock_gettime(CLOCK_MONOTONIC, &now);
			if (!h->total && now.tv_sec - h->started.tv_sec >= h->timeout_seconds) {
				h->done = h->failed = 1;
				h->result = CURLE_OPERATION_TIMEDOUT;
			} else curl_multi_poll(h->multi, NULL, 0, 100, NULL);
		}
	}
	h->dest = NULL;
	if (!h->written) {
		long status = 0;
		curl_off_t connect_us = 0;
		curl_easy_getinfo(h->easy, CURLINFO_RESPONSE_CODE, &status);
		curl_easy_getinfo(h->easy, CURLINFO_CONNECT_TIME_T, &connect_us);
		int no_signal = !h->format_error && h->total == 0 && (status == 200 || connect_us > 0) &&
			(!h->failed || h->result == CURLE_OPERATION_TIMEDOUT);
		if (no_signal) {
			h->failed = 1;
			if (!h->error_sent) {
				h->error_sent = 1;
				AugmaPctlError err;
				memset(&err, 0, sizeof(err));
				snprintf(err.code, sizeof(err.code), "ERR_NO_SIGNAL");
				snprintf(err.detail, sizeof(err.detail), "no broadcast data received from tuner");
				(void)augma_reply_send(h->control_fd, AUGMA_PCTL_STREAM_ERROR, h->seq, &err, sizeof(err));
			}
			errno = EIO;
			return -1;
		}
		if (h->failed) {
			if (!h->error_sent) {
				h->error_sent = 1;
				const char *code = h->format_error ? "ERR_STREAM_FORMAT_UNSUPPORTED" :
					status == 503 ? "ERR_NO_TUNER_AVAILABLE" :
					status == 404 ? "ERR_CH_NOT_FOUND" :
					status >= 400 ? "ERR_TUNER_HTTP" :
					(h->result == CURLE_COULDNT_CONNECT || h->result == CURLE_COULDNT_RESOLVE_HOST ||
					 (h->result == CURLE_OPERATION_TIMEDOUT && status != 200)) ? "ERR_TUNER_UNREACHABLE" : "ERR_STREAM_OPEN";
				AugmaPctlError err;
				memset(&err, 0, sizeof(err));
				snprintf(err.code, sizeof(err.code), "%s", code);
				snprintf(err.detail, sizeof(err.detail), "HTTP %ld %s", status, curl_easy_strerror(h->result));
				(void)augma_reply_send(h->control_fd, AUGMA_PCTL_STREAM_ERROR, h->seq, &err, sizeof(err));
			}
			errno = EIO;
			return -1;
		}
		return 0;
	}
	size_t n = h->written;
	h->total += n;
	if (!h->notified && h->total >= 188 * 1024) {
		uint64_t bytes_in = (uint64_t)h->total;
		(void)augma_reply_send(h->control_fd, AUGMA_PCTL_BYTES, h->seq, &bytes_in, sizeof(bytes_in));
		h->notified = 1;
	}
	return (ssize_t)n;
}

size_t input_bytes_received(const struct http_input *h)
{
	return h ? h->total : 0;
}

int input_has_error(const struct http_input *h)
{
	return h ? h->failed : 0;
}

void input_close(struct http_input *h)
{
	if (!h) return;
	if (h->fd >= 0) close(h->fd);
	if (h->multi && h->easy) curl_multi_remove_handle(h->multi, h->easy);
	if (h->easy) curl_easy_cleanup(h->easy);
	if (h->multi) curl_multi_cleanup(h->multi);
	curl_slist_free_all(h->headers);
	free(h);
}
