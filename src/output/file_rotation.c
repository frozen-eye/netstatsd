/*
 * Bounded, rotating dataset files.
 *
 *   netstatsd.jsonl      active file
 *   netstatsd.jsonl.1    most recent rotated file
 *   netstatsd.jsonl.N    oldest rotated file, N < max_files
 *
 * Records are buffered in memory and written in batches. fsync() is never
 * used; the kernel decides when data reaches the storage device. A power
 * failure may therefore truncate the end of the active file, which is repaired
 * when it is opened again.
 */
#include "netstatsd/output.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "netstatsd/logging.h"

#define BASENAME "netstatsd.jsonl"
#define BUFFER_SIZE 131072u
#define RETRY_NS NS_SEC

struct file_ctx {
	struct ns_file_options opt;
	char directory[256];
	int dir_fd;
	int fd;
	uint64_t size;			/* bytes in the active file */

	char *buf;
	size_t len, cap;
	uint64_t buf_records;
	uint64_t last_flush;
	uint64_t retry_at;		/* no attempts before, after a failure */

	struct ns_file_stats stats;
	uint64_t dropped_reported;
	bool announced;			/* the current failure was logged */
	struct ns_ratelimit rl;
};

static void slot_name(char out[48], unsigned int slot)
{
	if (slot)
		snprintf(out, 48, "%s.%u", BASENAME, slot);
	else
		snprintf(out, 48, "%s", BASENAME);
}

/* Slot number of a dataset file, -1 for unrelated files. */
static int slot_of(const char *name)
{
	size_t base = sizeof(BASENAME) - 1;
	char check[48];
	unsigned int slot;

	if (strncmp(name, BASENAME, base))
		return -1;
	if (!name[base])
		return 0;
	if (sscanf(name + base, ".%6u", &slot) != 1 || !slot)
		return -1;
	slot_name(check, slot);
	return strcmp(check, name) ? -1 : (int)slot;
}

/* ---- Failure tracking -------------------------------------------------- */

static int failed(struct file_ctx *c, const char *what, int err, uint64_t now)
{
	uint32_t suppressed;

	c->stats.failing = true;
	c->retry_at = now + RETRY_NS;
	if (ns_ratelimit_ok(&c->rl, now, &suppressed)) {
		c->announced = true;
		ns_log(NS_LOG_ERROR,
		       "dataset storage: %s in %s: %s, will retry (%u earlier messages suppressed)",
		       what, c->directory, strerror(-err),
		       (unsigned int)suppressed);
	}
	return err;
}

static void recovered(struct file_ctx *c)
{
	if (!c->stats.failing)
		return;
	c->stats.failing = false;
	if (c->announced)
		ns_log(NS_LOG_INFO,
		       "dataset storage recovered, %llu records were dropped",
		       (unsigned long long)(c->stats.records_dropped -
					    c->dropped_reported));
	c->announced = false;
	c->dropped_reported = c->stats.records_dropped;
}

/* ---- Files ------------------------------------------------------------- */

static void close_active(struct file_ctx *c)
{
	if (c->fd >= 0)
		close(c->fd);
	c->fd = -1;
}

static void close_directory(struct file_ctx *c)
{
	close_active(c);
	if (c->dir_fd >= 0)
		close(c->dir_fd);
	c->dir_fd = -1;
}

static int open_directory(struct file_ctx *c)
{
	int err;

	if (c->dir_fd >= 0)
		return 0;
	if (mkdir(c->directory, 0750) && errno != EEXIST)
		return -errno;
	c->dir_fd = open(c->directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (c->dir_fd < 0)
		return -errno;
	/* Not all filesystems support locks; only a conflict is an error. */
	if (flock(c->dir_fd, LOCK_EX | LOCK_NB) && errno == EWOULDBLOCK) {
		err = -EBUSY;
		close_directory(c);
		return err;
	}
	return 0;
}

/* Cut off an incomplete last record left behind by a crash. */
static int repair_tail(int fd, uint64_t *size)
{
	char chunk[4096];
	uint64_t end = *size;

	while (end) {
		size_t n = end < sizeof(chunk) ? (size_t)end : sizeof(chunk);
		ssize_t r = pread(fd, chunk, n, (off_t)(end - n));
		char *nl;

		if (r < 0)
			return -errno;
		if ((size_t)r != n)
			return -EIO;
		nl = memrchr(chunk, '\n', n);
		if (nl) {
			end = end - n + (uint64_t)(nl - chunk) + 1;
			break;
		}
		end -= n;
	}
	if (end != *size) {
		if (ftruncate(fd, (off_t)end))
			return -errno;
		ns_log(NS_LOG_WARNING,
		       "dataset storage: removed an incomplete record (%llu bytes)",
		       (unsigned long long)(*size - end));
		*size = end;
	}
	return 0;
}

static int open_active(struct file_ctx *c)
{
	struct stat st;
	int err;

	if (c->fd >= 0) {
		/* Deleted or moved away by someone else: do not keep filling it. */
		if (!fstat(c->fd, &st) && st.st_nlink)
			return 0;
		close_directory(c);
	}
	err = open_directory(c);
	if (err)
		return err;
	c->fd = openat(c->dir_fd, BASENAME,
		       O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW |
			       O_NONBLOCK,
		       0640);
	if (c->fd < 0) {
		err = -errno;
		close_directory(c);
		return err;
	}
	if (fstat(c->fd, &st))
		err = -errno;
	else if (!S_ISREG(st.st_mode))
		err = -EINVAL;
	if (!err) {
		c->size = (uint64_t)st.st_size;
		err = repair_tail(c->fd, &c->size);
	}
	if (err)
		close_active(c);
	return err;
}

static int rotate(struct file_ctx *c);

static int free_space(const struct file_ctx *c, uint64_t *bytes)
{
	struct statvfs vfs;

	if (fstatvfs(c->fd, &vfs))
		return -errno;
	*bytes = (uint64_t)vfs.f_bavail * vfs.f_frsize;
	return 0;
}

/* Write the whole buffer or nothing, as far as the active file goes. */
static int write_buffer(struct file_ctx *c)
{
	uint64_t avail = 0;
	size_t done = 0;
	int err = open_active(c);

	/* Files left by an earlier run may be fuller than expected. */
	if (!err && c->size && c->size + c->len > c->opt.max_file_size) {
		err = rotate(c);
		if (!err)
			err = open_active(c);
	}
	if (!err)
		err = free_space(c, &avail);
	if (err)
		return err;
	if (avail < c->opt.min_free_space + c->len)
		return -ENOSPC;

	while (done < c->len) {
		ssize_t n = write(c->fd, c->buf + done, c->len - done);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			err = n ? -errno : -EIO;
			break;
		}
		done += (size_t)n;
	}
	if (err) {
		/*
		 * Undo a partial write so that a retry neither duplicates nor
		 * splits records. If that is impossible, give up the buffer;
		 * the tail is repaired when the file is opened again.
		 */
		if (done && ftruncate(c->fd, (off_t)c->size)) {
			c->stats.records_dropped += c->buf_records;
			c->len = 0;
			c->buf_records = 0;
		}
		close_active(c);
		return err;
	}
	c->size += c->len;
	c->stats.records_written += c->buf_records;
	c->len = 0;
	c->buf_records = 0;
	return 0;
}

static int flush(struct file_ctx *c, uint64_t now, bool force)
{
	int err;

	if (!c->len)
		return 0;
	if (!force && c->retry_at && now < c->retry_at)
		return -EAGAIN;
	c->last_flush = now;
	err = write_buffer(c);
	if (err)
		return failed(c, "cannot write", err, now);
	c->retry_at = 0;
	recovered(c);
	return 0;
}

/* ---- Retention --------------------------------------------------------- */

/*
 * Delete rotated files that exceed the file count or the storage budget,
 * oldest first. `reserve` is the space the active file may still take up.
 */
static int enforce_retention(struct file_ctx *c, unsigned int last_slot,
			     uint64_t reserve)
{
	for (;;) {
		uint64_t total = reserve;
		int oldest = 0, fd;
		struct dirent *de;
		char name[48];
		DIR *dir;

		fd = openat(c->dir_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		dir = fd >= 0 ? fdopendir(fd) : NULL;
		if (!dir) {
			int err = -errno;

			if (fd >= 0)
				close(fd);
			return err;
		}
		while ((de = readdir(dir))) {
			int slot = slot_of(de->d_name);
			struct stat st;

			if (slot <= 0 || fstatat(c->dir_fd, de->d_name, &st,
						 AT_SYMLINK_NOFOLLOW))
				continue;
			total += (uint64_t)st.st_size;
			if (slot > oldest)
				oldest = slot;
		}
		closedir(dir);
		if (!oldest || ((unsigned int)oldest <= last_slot &&
				total <= c->opt.max_total_size))
			return 0;
		slot_name(name, (unsigned int)oldest);
		if (unlinkat(c->dir_fd, name, 0) && errno != ENOENT)
			return -errno;
		ns_log(NS_LOG_DEBUG, "dataset storage: removed %s", name);
	}
}

static int rotate(struct file_ctx *c)
{
	unsigned int slot;
	char from[48], to[48];
	int err;

	err = open_active(c);
	if (err)
		return err;
	if (c->opt.max_files == 1) {
		if (ftruncate(c->fd, 0))
			return -errno;
		c->size = 0;
		c->stats.rotations++;
		return 0;
	}
	/* Make room for the shift, and for a full-size active file. */
	err = enforce_retention(c, c->opt.max_files - 2,
				c->size + c->opt.max_file_size);
	if (err)
		return err;
	for (slot = c->opt.max_files - 1; slot > 0; slot--) {
		slot_name(from, slot - 1);
		slot_name(to, slot);
		if (renameat(c->dir_fd, from, c->dir_fd, to) && errno != ENOENT)
			return -errno;
	}
	close_active(c);
	/* The file just rotated may itself exceed a tight budget. */
	err = enforce_retention(c, c->opt.max_files - 1, c->opt.max_file_size);
	if (err)
		return err;
	c->size = 0;
	c->stats.rotations++;
	ns_log(NS_LOG_INFO, "dataset storage: rotated %s/%s", c->directory,
	       BASENAME);
	return 0;
}

/* ---- Sink interface ---------------------------------------------------- */

static int file_write(void *ctx, const char *data, size_t len, uint64_t now)
{
	struct file_ctx *c = ctx;

	if (len > c->opt.max_file_size)
		goto drop;
	if (c->size + c->len + len > c->opt.max_file_size) {
		int err;

		if (c->retry_at && now < c->retry_at)
			goto drop;
		if (flush(c, now, false))
			goto drop;
		err = rotate(c);
		if (err) {
			failed(c, "cannot rotate files", err, now);
			goto drop;
		}
	}
	if (c->len + len > c->cap && flush(c, now, false))
		goto drop;
	if (len > c->cap) {
		char *p = realloc(c->buf, len);

		if (!p)
			goto drop;
		c->buf = p;
		c->cap = len;
	}
	memcpy(c->buf + c->len, data, len);
	c->len += len;
	c->buf_records++;
	return 0;
drop:
	c->stats.records_dropped++;
	return 0;
}

static uint64_t file_tick(void *ctx, uint64_t now)
{
	struct file_ctx *c = ctx;
	uint64_t interval = c->opt.flush_interval_ms * NS_MSEC;

	if (!c->len) {
		c->last_flush = now;
		return NS_NO_DEADLINE;
	}
	if (now - c->last_flush >= interval)
		flush(c, now, false);
	return c->len ? c->last_flush + interval : NS_NO_DEADLINE;
}

static void file_close(void *ctx, uint64_t now)
{
	struct file_ctx *c = ctx;

	if (flush(c, now, true))
		c->stats.records_dropped += c->buf_records;
	if (c->stats.records_dropped)
		ns_log(NS_LOG_WARNING, "dataset storage: %llu records dropped in total",
		       (unsigned long long)c->stats.records_dropped);
	close_directory(c);
	free(c->buf);
	free(c);
}

int ns_file_open(struct ns_sink *sink, const struct ns_file_options *opt,
		 uint64_t now)
{
	struct file_ctx *c;
	int err;

	if (strlen(opt->directory) >= sizeof(c->directory))
		return -ENAMETOOLONG;
	c = calloc(1, sizeof(*c));
	if (!c)
		return -ENOMEM;
	c->opt = *opt;
	strcpy(c->directory, opt->directory);
	c->opt.directory = c->directory;
	c->dir_fd = c->fd = -1;
	c->last_flush = now;
	c->cap = BUFFER_SIZE;
	c->buf = malloc(c->cap);
	if (!c->buf) {
		free(c);
		return -ENOMEM;
	}

	err = open_active(c);
	if (!err)
		/* The limits may have been lowered since the last run. */
		err = enforce_retention(c, c->opt.max_files - 1,
					c->size > c->opt.max_file_size ?
						c->size :
						c->opt.max_file_size);
	if (err == -EBUSY) {
		free(c->buf);
		free(c);
		return err;
	}
	if (err)
		failed(c, "cannot open files", err, now);
	*sink = (struct ns_sink){ c, file_write, file_tick, file_close };
	return 0;
}

const struct ns_file_stats *ns_file_get_stats(const struct ns_sink *sink)
{
	return &((const struct file_ctx *)sink->ctx)->stats;
}
