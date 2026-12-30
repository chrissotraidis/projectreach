/*
 * port/halo2/h2_apple_compat.c: dynamic-base replacement for upstream
 * port/macos/host/compat.c (works on Mac Catalyst, iOS Simulator, and iOS devices).
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include "sockets.h"
#include "window.h"

extern uint64_t h2_guest_base;
extern void port_mac_metal_inline(void) __attribute__((weak));

static struct timespec left_until(clockid_t clock, const struct timespec *until)
{
	struct timespec now, rest;
	clock_gettime(clock, &now);
	rest.tv_sec = until->tv_sec - now.tv_sec;
	rest.tv_nsec = until->tv_nsec - now.tv_nsec;
	if (rest.tv_nsec < 0)
	{
		rest.tv_nsec += 1000000000;
		rest.tv_sec -= 1;
	}
	if (rest.tv_sec < 0)
		rest.tv_sec = rest.tv_nsec = 0;
	return rest;
}

int port_mac_cond_clockwait(pthread_cond_t *c, pthread_mutex_t *m, clockid_t clock, const struct timespec *until)
{
	struct timespec rest = left_until(clock, until);
	return pthread_cond_timedwait_relative_np(c, m, &rest);
}

int port_mac_mutex_clocklock(pthread_mutex_t *m, clockid_t clock, const struct timespec *until)
{
	for (;;)
	{
		int status = pthread_mutex_trylock(m);
		if (status != EBUSY)
			return status;
		struct timespec rest = left_until(clock, until);
		if (!rest.tv_sec && !rest.tv_nsec)
			return ETIMEDOUT;
		usleep(500);
	}
}

static pthread_key_t h2_kqueue_key;
static pthread_once_t h2_kqueue_once = PTHREAD_ONCE_INIT;
static mach_timebase_info_data_t h2_timebase;

static void h2_close_kqueue_fd(void *value)
{
	int fd = (int)(intptr_t)value - 1;
	if (fd >= 0)
		close(fd);
}

static void h2_init_kqueue_key(void)
{
	mach_timebase_info(&h2_timebase);
	pthread_key_create(&h2_kqueue_key, h2_close_kqueue_fd);
}

static int h2_thread_kqueue(void)
{
	pthread_once(&h2_kqueue_once, h2_init_kqueue_key);
	void *raw = pthread_getspecific(h2_kqueue_key);
	if (raw)
		return (int)(intptr_t)raw - 1;
	int fd = kqueue();
	if (fd >= 0)
	{
		fcntl(fd, F_SETFD, FD_CLOEXEC);
		if (pthread_setspecific(h2_kqueue_key, (void *)(intptr_t)(fd + 1)) != 0)
		{
			close(fd);
			return -1;
		}
	}
	return fd;
}

int port_mac_clock_nanosleep(clockid_t clock, int flags, const struct timespec *asked, struct timespec *unslept)
{
	struct timespec rest = flags ? left_until(clock, asked) : *asked;
	int queue = h2_thread_kqueue();
	uint64_t ns = (uint64_t)rest.tv_sec * 1000000000u + (uint64_t)rest.tv_nsec;
	if (queue >= 0 && ns)
	{
		struct kevent64_s timer, fired;
		EV_SET64(&timer, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT,
			NOTE_ABSOLUTE | NOTE_MACHTIME | NOTE_CRITICAL | NOTE_LEEWAY,
			mach_absolute_time() + ns * h2_timebase.denom / h2_timebase.numer, 0, 0, 0);
		if (kevent64(queue, &timer, 1, &fired, 1, 0, NULL) == 1 && !(fired.flags & EV_ERROR))
			return 0;
		if (errno == EINTR)
		{
			if (unslept && !flags)
				*unslept = rest;
			return EINTR;
		}
	}
	return nanosleep(&rest, unslept) ? errno : 0;
}

int port_mac_getcpuclockid(pthread_t thread, clockid_t *clock)
{
	(void)thread; (void)clock;
	return ENOTSUP;
}

int port_mac_fallocate(int file, int mode, long long at, long long size)
{
	(void)file; (void)mode; (void)at; (void)size;
	errno = EOPNOTSUPP;
	return -1;
}

int port_mac_socket(int family, int kind, int protocol)
{
	int s = socket(family, kind & ~PORT_MAC_SOCK_CLOEXEC, protocol), on = 1;
	if (s >= 0)
	{
		if (kind & PORT_MAC_SOCK_CLOEXEC)
			fcntl(s, F_SETFD, FD_CLOEXEC);
		setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
	}
	return s;
}

#define PARTS_MOST 2
static struct msghdr message_with_host_addresses(const struct msghdr *message, struct iovec *parts)
{
	struct msghdr copy = *message;
	if (copy.msg_iovlen > PARTS_MOST)
		abort();
	for (int i = 0; i < copy.msg_iovlen; ++i)
	{
		parts[i] = message->msg_iov[i];
		uint64_t at = (uint64_t)parts[i].iov_base;
		if (at && at < 0x100000000ULL)
			parts[i].iov_base = (void *)(h2_guest_base | at);
	}
	copy.msg_iov = parts;
	return copy;
}

ssize_t port_mac_sendmsg(int s, const struct msghdr *message, int flags)
{
	struct iovec parts[PARTS_MOST];
	struct msghdr copy = message_with_host_addresses(message, parts);
	return sendmsg(s, &copy, flags);
}

ssize_t port_mac_recvmsg(int s, struct msghdr *message, int flags)
{
	struct iovec parts[PARTS_MOST];
	struct msghdr copy = message_with_host_addresses(message, parts);
	ssize_t n = recvmsg(s, &copy, flags);
	message->msg_namelen = copy.msg_namelen;
	message->msg_flags = copy.msg_flags;
	return n;
}

/* ---- Threads with stacks inside h2_guest_base ---- */

#define JOINABLE_MOST 32
static struct { pthread_t thread; void *stack; } joinable[JOINABLE_MOST];
static pthread_mutex_t joinable_lock = PTHREAD_MUTEX_INITIALIZER;

static void stack_note(pthread_t thread, void *stack)
{
	pthread_mutex_lock(&joinable_lock);
	for (int i = 0; i < JOINABLE_MOST; ++i)
		if (!joinable[i].stack)
		{
			joinable[i].thread = thread;
			joinable[i].stack = stack;
			break;
		}
	pthread_mutex_unlock(&joinable_lock);
}

static void *stack_take(pthread_t thread)
{
	void *stack = NULL;
	pthread_mutex_lock(&joinable_lock);
	for (int i = 0; i < JOINABLE_MOST && !stack; ++i)
		if (joinable[i].stack && pthread_equal(joinable[i].thread, thread))
		{
			stack = joinable[i].stack;
			joinable[i].stack = NULL;
		}
	pthread_mutex_unlock(&joinable_lock);
	return stack;
}

extern uint64_t window_round_up(uint64_t size);

int port_mac_thread_create(pthread_t *thread, const pthread_attr_t *asked, void *(*start)(void *), void *argument)
{
	size_t size = 0;
	int detached = PTHREAD_CREATE_JOINABLE;
	if (asked)
	{
		pthread_attr_getstacksize(asked, &size);
		pthread_attr_getdetachstate(asked, &detached);
	}
	const size_t minimum = 1024 * 1024;
	size = window_round_up(size < minimum ? minimum : size);
	void *stack = window_pages(size, 0);
	if (!stack)
		return EAGAIN;
	pthread_attr_t attributes;
	pthread_attr_init(&attributes);
	pthread_attr_setstack(&attributes, stack, size);
	pthread_attr_setdetachstate(&attributes, detached);
	int status = pthread_create(thread, &attributes, start, argument);
	pthread_attr_destroy(&attributes);
	if (status)
		window_release(stack);
	else if (detached == PTHREAD_CREATE_JOINABLE)
		stack_note(*thread, stack);
	return status;
}

int port_mac_thread_join(pthread_t thread, void **result)
{
	void *stack = stack_take(thread);
	int status = pthread_join(thread, result);
	if (!status && stack)
		window_release(stack);
	return status;
}

int port_mac_thread_detach(pthread_t thread)
{
	stack_take(thread);
	return pthread_detach(thread);
}

/* ---- Heap calls inside h2_guest_base ---- */

void *port_mac_malloc(size_t size) { return window_alloc(size, 0); }
void *port_mac_calloc(size_t count, size_t size)
{
	size_t total = 0;
	if (__builtin_mul_overflow(count, size, &total))
		return NULL;
	return window_alloc(total, 1);
}

char *port_mac_strdup(const char *text)
{
	size_t size = strlen(text) + 1;
	char *copy = window_alloc(size, 0);
	if (copy) memcpy(copy, text, size);
	return copy;
}

/* ---- Dynamic library resolution (MoltenVK + optional FFmpeg) ---- */

void *port_mac_dlopen(const char *name, int mode)
{
	char path[PATH_MAX];
	if (name && !strcmp(name, "libvulkan.so.1"))
	{
		if (port_mac_metal_inline)
			port_mac_metal_inline();
		const char *other = getenv("HALO2_PORT_MACOS_VULKAN");
		name = (other && *other) ? other : "/opt/homebrew/lib/libMoltenVK.dylib";
		setenv("MVK_CONFIG_SHADER_CONVERSION_FLIP_VERTEX_Y", "1", 0);
		setenv("MVK_CONFIG_FAST_MATH_ENABLED", "1", 0);
		setenv("MVK_CONFIG_FULL_IMAGE_VIEW_SWIZZLE", "1", 0);
		setenv("MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS", "1", 0);
		setenv("MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM", "1", 0);
		void *h = dlopen(name, mode);
		if (!h)
			h = dlopen("@rpath/MoltenVK.framework/MoltenVK", mode);
		if (!h)
			h = dlopen(NULL, mode); /* static-linked MoltenVK symbols in main executable (iOS) */
		return h;
	}
	if (name && !strncmp(name, "libav", 5))
	{
		const char *dot = strstr(name, ".so.");
		size_t base_len = dot ? (size_t)(dot - name) : strlen(name);
		const char *folder = getenv("HALO2_PORT_MACOS_LIBRARIES");
		/* 1. Bundled Mac Catalyst dylib (Contents/Frameworks/libavcodec.61.dylib) */
		if (dot && folder && *folder)
		{
			snprintf(path, sizeof(path), "%s/%.*s.%s.dylib", folder, (int)base_len, name, dot + 4);
			void *h = dlopen(path, mode);
			if (h) return h;
		}
		/* 2. Bundled iOS / iOS Simulator dynamic framework (@rpath/libavcodec.framework/libavcodec) */
		snprintf(path, sizeof(path), "@rpath/%.*s.framework/%.*s", (int)base_len, name, (int)base_len, name);
		void *h = dlopen(path, mode);
		if (h) return h;
		if (folder && *folder)
		{
			snprintf(path, sizeof(path), "%s/%.*s.framework/%.*s", folder, (int)base_len, name, (int)base_len, name);
			h = dlopen(path, mode);
			if (h) return h;
		}
		/* 3. Optional local Homebrew fallback when running outside an app bundle */
		if (dot && (!folder || !*folder))
		{
			snprintf(path, sizeof(path), "/opt/homebrew/lib/%.*s.%s.dylib", (int)base_len, name, dot + 4);
			return dlopen(path, mode);
		}
		return NULL;
	}
	return dlopen(name, mode);
}

/* ---- Zero-spawn Apple replacements for upstream port/link/ask_player.c ----
   HaloPad imports discs through UIKit and passes HALO2_PORT_DRIVE_D / HALO2_PORT_XBE
   directly, so upstream's zenity/kdialog posix_spawnp helper is never needed. */

void port_bare_name(char *name)
{
	if (!name) return;
	size_t length = strlen(name), first = 0;
	while (length && strchr(" \t\r\n", name[length - 1]))
		length--;
	while (first < length && strchr(" \t", name[first]))
		first++;
	if (length - first >= 2 && (name[first] == '"' || name[first] == '\'') && name[length - 1] == name[first])
		first++, length--;
	if (length - first > 7 && strncmp(name + first, "file://", 7) == 0)
		first += 7;
	memmove(name, name + first, length - first);
	name[length - first] = '\0';
}

int port_ask_for_copy(const char *text, char *name, size_t size)
{
	(void)text;
	if (name && size) name[0] = '\0';
	return 2; /* PORT_ANSWER_NO_WAY */
}

int port_ask_to_copy(const char *text)
{
	(void)text;
	return -1;
}

void port_progress_begin(const char *text) { (void)text; }
int port_progress_say(int hundredths) { (void)hundredths; return 0; }
void port_progress_end(void) {}
