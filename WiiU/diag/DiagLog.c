// The diag log (diag builds only): every stdout/stderr line goes to the OS console (Cemu's log), to ppsspp/log.txt on
// the SD card and over UDP broadcast (WIIU_UDPLOG_PORT), tagged "[<WIIU_UDPLOG_TAG> +sec.ms #seq]".
#include <string.h>
#include <stdio.h>
#include <sys/iosupport.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <coreinit/debug.h>
#include <coreinit/mutex.h>
#include <coreinit/time.h>

#include "WiiU/diag/DiagLog.h"

#ifndef WIIU_UDPLOG_TAG
#define WIIU_UDPLOG_TAG "ppsspp"
#endif
#ifndef WIIU_UDPLOG_PORT
#define WIIU_UDPLOG_PORT 4405
#endif

static OSMutex log_mutex;
static int udp_socket = -1;
static char line[1024];
static int line_len;
static OSTime t0;
static unsigned seq;  // per-packet sequence number, so a lost burst shows as a gap
// every line also goes to the SD card (UDP can lose whole bursts): ppsspp/log.txt, rewritten each launch,
// flushed every 2 s and after result/exit lines. Opened lazily (the SD device may not be mounted yet at init).
static FILE *sd_log;
static char sd_buf[64 * 1024];
static OSTime sd_last_flush, sd_last_try;
static int sd_failed;

static void sd_write(const char *text, int len, uint64_t ms) {
	const OSTime now = OSGetTime();
	if (!sd_log && !sd_failed && now - sd_last_try > (OSTime)OSSecondsToTicks(1)) {
		sd_last_try = now;
		sd_log = fopen("fs:/vol/external01/wiiu/ppsspp/log.txt", "w");
		if (sd_log)
			setvbuf(sd_log, sd_buf, _IOFBF, sizeof(sd_buf));
		else if (OSTicksToSeconds(now - t0) > 30)
			sd_failed = 1;  // no card after 30 s: stop trying
	}
	if (!sd_log)
		return;
	fprintf(sd_log, "+%u.%03u #%u %.*s\n", (unsigned)(ms / 1000), (unsigned)(ms % 1000), seq, len, text);
	const int important = (len >= 12 && !strncmp(text, "diag: result", 12)) || (len >= 5 && !strncmp(text, "exit:", 5)) ||
	                      (len >= 10 && !strncmp(text, "diag: done", 10)) || (len >= 9 && !strncmp(text, "diag: wdo", 9) && strstr(text, "STUCK"));
	if (important || now - sd_last_flush > (OSTime)OSSecondsToTicks(2)) {
		sd_last_flush = now;
		fflush(sd_log);
		// fflush alone left log.txt at 0 bytes after console freezes: the size reaches the card
		// only with a flush of the FS file.
		fsync(fileno(sd_log));
	}
}

static void flush_line(void) {
	if (!line_len)
		return;
	char out[sizeof(line) + 1];
	memcpy(out, line, line_len);
	out[line_len] = '\n';
	OSConsoleWrite(out, line_len + 1);
	const uint64_t ms = OSTicksToMilliseconds(OSGetTime() - t0);
	sd_write(line, line_len, ms);
	if (udp_socket >= 0) {
		char pkt[1100];
		int n = snprintf(pkt, sizeof(pkt), "[" WIIU_UDPLOG_TAG " +%u.%03u #%u] %.*s\n", (unsigned)(ms / 1000),
			(unsigned)(ms % 1000), seq++, line_len, line);
		if (n > (int)sizeof(pkt) - 1)
			n = sizeof(pkt) - 1;
		struct sockaddr_in addr;
		memset(&addr, 0, sizeof(addr));
		addr.sin_family = AF_INET;
		addr.sin_port = htons(WIIU_UDPLOG_PORT);
		addr.sin_addr.s_addr = htonl(INADDR_BROADCAST);
		sendto(udp_socket, pkt, n, 0, (struct sockaddr *)&addr, sizeof(addr));
	}
	line_len = 0;
}

static ssize_t log_write(struct _reent *r, void *fd, const char *ptr, size_t len) {
	(void)r;
	(void)fd;
	OSLockMutex(&log_mutex);
	for (size_t i = 0; i < len; i++) {
		if (ptr[i] == '\n') {
			flush_line();
			continue;
		}
		if (line_len == (int)sizeof(line))
			flush_line();
		line[line_len++] = ptr[i];
	}
	OSUnlockMutex(&log_mutex);
	return len;
}

static int raw_socket = -1;
void WiiU_LogRaw(const char *text) {
	const int len = (int)strnlen(text, 900);
	char out[920];
	memcpy(out, text, len);
	out[len] = '\n';
	OSConsoleWrite(out, len + 1);
	if (raw_socket < 0)
		return;
	const uint64_t ms = OSTicksToMilliseconds(OSGetTime() - t0);
	char pkt[1000];
	int n = snprintf(pkt, sizeof(pkt), "[" WIIU_UDPLOG_TAG " +%u.%03u raw] %.*s\n", (unsigned)(ms / 1000),
		(unsigned)(ms % 1000), len, text);
	if (n > (int)sizeof(pkt) - 1)
		n = sizeof(pkt) - 1;
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(WIIU_UDPLOG_PORT);
	addr.sin_addr.s_addr = htonl(INADDR_BROADCAST);
	sendto(raw_socket, pkt, n, 0, (struct sockaddr *)&addr, sizeof(addr));
}
void *WiiU_LogMutexOwner(void) {
	return (void *)log_mutex.owner;
}
static const devoptab_t log_devoptab = {
	.name = "udplog",
	.write_r = log_write,
};

void WiiU_LogInit(void) {
	OSInitMutex(&log_mutex);
	t0 = OSGetTime();
	udp_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (udp_socket >= 0) {
		int one = 1;
		setsockopt(udp_socket, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
	}
	raw_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (raw_socket >= 0) {
		int one = 1;
		setsockopt(raw_socket, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
	}
	devoptab_list[STD_OUT] = &log_devoptab;
	devoptab_list[STD_ERR] = &log_devoptab;
	setvbuf(stdout, NULL, _IONBF, 0);
	setvbuf(stderr, NULL, _IONBF, 0);
}

void WiiU_LogDeinit(void) {
	fflush(stdout);
	fflush(stderr);
	OSLockMutex(&log_mutex);
	flush_line();
	if (sd_log) {
		fclose(sd_log);
		sd_log = NULL;
	}
	if (udp_socket >= 0) {
		close(udp_socket);
		udp_socket = -1;
	}
	OSUnlockMutex(&log_mutex);
}
