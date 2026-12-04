#include "common/databroadcast.h"
#include "sideband.h"
#include "common/video_rect.h"
#include <glib.h>
#include <json-c/json.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

struct data_broadcast {
	GMutex mutex;
	GString *input, *output;
	GByteArray *ts;
	struct json_object *config;
	const char *socket_path;
	int fd;
	int control_fd;
	bool started, reset_rect;
	unsigned long session_seq;
	gint64 last_flush;
};

static void send_json(struct data_broadcast *d, struct json_object *o)
{
	g_string_append(d->output, json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN));
	g_string_append_c(d->output, '\n');
}
static void stop(struct data_broadcast *d)
{
	if (d->fd >= 0) {
		close(d->fd);
		int control = d->control_fd;
		if (control >= 0) {
			char msg[64];
			int n = snprintf(msg, sizeof(msg), "DATABROADCAST CLOSED %lu", d->session_seq);
			send(control, msg, n, MSG_DONTWAIT | MSG_NOSIGNAL);
		}
	}
	d->fd = -1;
	g_string_truncate(d->input, 0);
	g_string_truncate(d->output, 0);
	g_byte_array_set_size(d->ts, 0);
	if (d->config) json_object_put(d->config);
	d->config = NULL;
	d->started = false;
	d->reset_rect = true;
}
static void start_application(struct data_broadcast *d)
{
	struct json_object *o = json_object_new_object();
	json_object_object_add(o, "type", json_object_new_string("start"));
	json_object_object_add(o, "config", json_object_get(d->config));
	send_json(d, o);
	json_object_put(o);
	d->started = true;
}
static void flush_ts(struct data_broadcast *d)
{
	if (!d->ts->len) return;
	char *b64 = g_base64_encode(d->ts->data, d->ts->len);
	struct json_object *o = json_object_new_object();
	json_object_object_add(o, "type", json_object_new_string("chunk"));
	json_object_object_add(o, "base64", json_object_new_string(b64));
	send_json(d, o);
	json_object_put(o);
	g_free(b64);
	g_byte_array_set_size(d->ts, 0);
	d->last_flush = g_get_monotonic_time();
}
struct data_broadcast *data_broadcast_new(unsigned long session_seq, const char *socket_path, int control_fd)
{
	struct data_broadcast *d = g_new0(struct data_broadcast, 1);
	g_mutex_init(&d->mutex);
	d->fd = -1;
	d->session_seq = session_seq;
	d->control_fd = control_fd;
	d->socket_path = socket_path;
	d->input = g_string_new(NULL);
	d->output = g_string_new(NULL);
	d->ts = g_byte_array_new();
	return d;
}
void data_broadcast_free(struct data_broadcast *d)
{
	if (!d) return;
	stop(d);
	g_string_free(d->input, TRUE);
	g_string_free(d->output, TRUE);
	g_byte_array_unref(d->ts);
	g_mutex_clear(&d->mutex);
	g_free(d);
}
void data_broadcast_event(struct data_broadcast *d, uint32_t type, const void *data, size_t size)
{
	if (!d) return;
	g_mutex_lock(&d->mutex);
	if (type == SIDEBAND_TS && d->fd >= 0) {
		g_byte_array_append(d->ts, data, size);
		if (d->ts->len >= 188 * 64) flush_ts(d);
	}

	g_mutex_unlock(&d->mutex);
}
void data_broadcast_command(struct data_broadcast *d, const char *command)
{
	if (!d) return;
	g_mutex_lock(&d->mutex);
	if (!strncmp(command, "OPEN b24 ", 9)) {
		stop(d);
		d->config = json_tokener_parse(command + 9);
		d->fd = socket(AF_UNIX, SOCK_STREAM, 0);
		struct sockaddr_un addr = {.sun_family = AF_UNIX};
		g_strlcpy(addr.sun_path, d->socket_path, sizeof(addr.sun_path));
		if (d->fd < 0 || connect(d->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
			stop(d); goto done;
		}
		send(d->fd, "b24\n", 4, MSG_NOSIGNAL);
		fcntl(d->fd, F_SETFL, fcntl(d->fd, F_GETFL) | O_NONBLOCK);
		start_application(d);
	} else if (!strcmp(command, "CLOSE")) {
		stop(d);
	} else if (!strncmp(command, "KEY ", 4) && d->fd >= 0 && d->started) {
		struct json_object *o = json_object_new_object();
		json_object_object_add(o, "type", json_object_new_string("key"));
		json_object_object_add(o, "key", json_object_new_string(command + 4));
		send_json(d, o); json_object_put(o);
	}
done:
	g_mutex_unlock(&d->mutex);
}
void data_broadcast_pump(struct data_broadcast *d, struct video_rect *rect)
{
	if (!d) return;
	g_mutex_lock(&d->mutex);
	if (d->reset_rect) { video_rect_parse("VIDEO_RECT RESET", rect); d->reset_rect = false; }
	if (d->fd < 0) goto done;
	if (d->ts->len && g_get_monotonic_time() - d->last_flush >= 100000) flush_ts(d);
	if (d->output->len) {
		ssize_t n = send(d->fd, d->output->str, d->output->len, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (n > 0) g_string_erase(d->output, 0, n);
		else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) { stop(d); goto done; }
	}
	char buf[4096];
	ssize_t n = recv(d->fd, buf, sizeof(buf), MSG_DONTWAIT);
	if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) goto done;
	if (n <= 0) { stop(d); goto done; }
	g_string_append_len(d->input, buf, n);
	char *line = d->input->str, *end;
	while ((end = strchr(line, '\n'))) {
		*end = 0;
		video_rect_parse(line, rect);
		line = end + 1;
	}
	g_string_erase(d->input, 0, line - d->input->str);
done:
	g_mutex_unlock(&d->mutex);
}
