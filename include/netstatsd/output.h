/*
 * Output pipeline: an ns_output formats samples, an ns_sink stores bytes.
 * Neither knows anything about statistics sources.
 */
#ifndef NETSTATSD_OUTPUT_H
#define NETSTATSD_OUTPUT_H

#include <signal.h>

#include "netstatsd/collector.h"

#define NS_NO_DEADLINE UINT64_MAX
#define NS_ID_LEN 40

struct ns_record_meta {
	char boot_id[NS_ID_LEN];
	char session_id[NS_ID_LEN];
	uint64_t sequence;
	uint64_t skipped;	/* sampling deadlines skipped so far */
	bool include_mac;
};

/* Byte sink. write() receives one complete record including its newline. */
struct ns_sink {
	void *ctx;
	/* 0: accepted or intentionally dropped. <0: fatal, stop the daemon. */
	int (*write)(void *ctx, const char *data, size_t len, uint64_t now_ns);
	/* Periodic work; returns the next deadline or NS_NO_DEADLINE. */
	uint64_t (*tick)(void *ctx, uint64_t now_ns);
	void (*close)(void *ctx, uint64_t now_ns);
};

struct ns_output {
	void *ctx;
	int (*write)(void *ctx, const struct ns_record_meta *meta,
		     const struct ns_iface *iface, uint64_t now_ns);
	uint64_t (*tick)(void *ctx, uint64_t now_ns);
	void (*close)(void *ctx, uint64_t now_ns);
};

/* ---- JSON serialization ------------------------------------------------ */

struct ns_buf {
	char *data;
	size_t len, cap;
	bool failed;		/* out of memory; content is incomplete */
};

void ns_buf_free(struct ns_buf *b);
void ns_buf_puts(struct ns_buf *b, const char *s);
void ns_buf_u64(struct ns_buf *b, uint64_t v);
/* Fixed-point with trailing zeros removed; null for NaN and Infinity. */
void ns_buf_double(struct ns_buf *b, double v, int decimals);
/* Quoted, escaped string. Invalid UTF-8 bytes become \u00XX. */
void ns_buf_json_string(struct ns_buf *b, const char *s);
/* Append one record, terminated by a newline. */
void ns_jsonl_format(struct ns_buf *b, const struct ns_record_meta *meta,
		     const struct ns_iface *iface);

/* JSONL output. Takes ownership of the sink. */
int ns_jsonl_open(struct ns_output *out, const struct ns_sink *sink);

/* ---- Sinks ------------------------------------------------------------- */

/*
 * Standard output. wait_mask is the signal mask to use while waiting, so that
 * a stalled reader cannot delay shutdown; *stop is checked after interruption.
 */
int ns_stdout_open(struct ns_sink *sink, const sigset_t *wait_mask,
		   const volatile sig_atomic_t *stop);

struct ns_file_options {
	const char *directory;
	uint64_t max_file_size;
	uint32_t max_files;
	uint64_t max_total_size;
	uint64_t min_free_space;
	uint32_t flush_interval_ms;
};

struct ns_file_stats {
	uint64_t records_written;
	uint64_t records_dropped;
	uint64_t rotations;
	bool failing;
};

/*
 * Rotating files. Storage problems are not fatal: the sink keeps retrying and
 * drops records once its buffer is full. Returns -EBUSY when another process
 * writes to the same directory.
 */
int ns_file_open(struct ns_sink *sink, const struct ns_file_options *opt,
		 uint64_t now_ns);
const struct ns_file_stats *ns_file_get_stats(const struct ns_sink *sink);

#endif
