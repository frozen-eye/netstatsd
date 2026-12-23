/*
 * Link settings and driver-specific statistics using the ethtool ioctl. Only
 * ETHTOOL_G* (get) commands are issued; none of them needs privileges.
 */
#include "netstatsd/source.h"

#include <errno.h>
#include <linux/ethtool.h>
#include <linux/if.h>
#include <linux/sockios.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

/* Upper bound that protects against nonsensical driver replies. */
#define MAX_STATS 65536u
/*
 * Older kernels ignore the size announced by the caller and copy as many
 * entries as the driver reports at that moment. The count is checked before
 * every read; the reserve covers a change between check and read.
 */
#define reserve_for(n) ((size_t)(n) * 2 + 256)

struct ethtool_ctx {
	int fd;
	void *buf;
	size_t buf_len;
};

static int do_ioctl(const struct ethtool_ctx *c, const char *name, void *cmd)
{
	struct ifreq ifr;

	memset(&ifr, 0, sizeof(ifr));
	memcpy(ifr.ifr_name, name, strnlen(name, sizeof(ifr.ifr_name) - 1));
	ifr.ifr_data = cmd;
	return ioctl(c->fd, SIOCETHTOOL, &ifr) < 0 ? -errno : 0;
}

static int reserve(struct ethtool_ctx *c, size_t len)
{
	void *p;

	if (len <= c->buf_len)
		return 0;
	p = realloc(c->buf, len);
	if (!p)
		return -ENOMEM;
	c->buf = p;
	c->buf_len = len;
	return 0;
}

static int stats_count(const struct ethtool_ctx *c, const char *name,
		       uint32_t *count)
{
	union {
		struct ethtool_sset_info info;
		uint32_t raw[sizeof(struct ethtool_sset_info) / 4 + 1];
	} u;
	int err;

	memset(&u, 0, sizeof(u));
	u.info.cmd = ETHTOOL_GSSET_INFO;
	u.info.sset_mask = 1ull << ETH_SS_STATS;
	err = do_ioctl(c, name, &u);
	if (err)
		return err;
	*count = u.info.sset_mask ? u.raw[sizeof(struct ethtool_sset_info) / 4] : 0;
	return *count > MAX_STATS ? -E2BIG : 0;
}

static int et_discover(void *ctx, const struct ns_link *link,
		       struct ns_schema *schema)
{
	struct ethtool_ctx *c = ctx;
	struct ethtool_gstrings *gs;
	uint32_t count, i;
	int err = stats_count(c, link->name, &count);

	if (err)
		return err;
	if (!count)
		return -EOPNOTSUPP;
	err = reserve(c, sizeof(*gs) + reserve_for(count) * ETH_GSTRING_LEN);
	if (err)
		return err;
	gs = c->buf;
	/* Drivers need not fill in every entry. */
	memset(gs, 0, sizeof(*gs) + (size_t)count * ETH_GSTRING_LEN);
	gs->cmd = ETHTOOL_GSTRINGS;
	gs->string_set = ETH_SS_STATS;
	gs->len = count;
	err = do_ioctl(c, link->name, gs);
	if (err)
		return err;
	if (gs->len != count)
		return -EAGAIN;		/* changed in between, try again later */

	err = ns_schema_reserve(schema, count);
	if (err)
		return err;
	for (i = 0; i < count; i++) {
		const char *s = (const char *)gs->data + i * ETH_GSTRING_LEN;

		/* The strings need not be terminated. */
		memcpy(schema->names[i], s, strnlen(s, ETH_GSTRING_LEN));
	}
	return 0;
}

static int et_read(void *ctx, const struct ns_link *link, uint64_t *values,
		   uint32_t count)
{
	struct ethtool_ctx *c = ctx;
	struct ethtool_stats *st;
	uint32_t now;
	int err = stats_count(c, link->name, &now);

	if (err)
		return err;
	if (now != count)
		return -ESTALE;
	err = reserve(c, sizeof(*st) + reserve_for(count) * sizeof(uint64_t));
	if (err)
		return err;
	st = c->buf;
	memset(st, 0, sizeof(*st) + count * sizeof(*values));
	st->cmd = ETHTOOL_GSTATS;
	st->n_stats = count;
	err = do_ioctl(c, link->name, st);
	if (err)
		return err;
	if (st->n_stats != count)
		return -ESTALE;
	memcpy(values, st->data, count * sizeof(*values));
	return 0;
}

static int et_settings(void *ctx, struct ns_link *link)
{
	struct ethtool_ctx *c = ctx;
	struct ethtool_drvinfo drv = { .cmd = ETHTOOL_GDRVINFO };
	union {
		struct ethtool_link_settings s;
		/* three bitmaps, their length is an 8-bit signed number */
		uint32_t raw[sizeof(struct ethtool_link_settings) / 4 + 3 * 127];
	} u;
	int err, words;

	link->speed_mbps = 0;
	link->duplex = NS_DUPLEX_UNKNOWN;
	link->driver[0] = '\0';
	if (!do_ioctl(c, link->name, &drv)) {
		size_t len = strnlen(drv.driver, sizeof(link->driver) - 1);

		memcpy(link->driver, drv.driver, len);
		link->driver[len] = '\0';
	}

	/* The first call negotiates the length of the link mode bitmaps. */
	memset(&u, 0, sizeof(u));
	u.s.cmd = ETHTOOL_GLINKSETTINGS;
	err = do_ioctl(c, link->name, &u);
	if (err)
		return err == -EOPNOTSUPP ? 0 : err;
	words = u.s.link_mode_masks_nwords;
	if (words >= 0)
		return -EPROTO;
	memset(&u, 0, sizeof(u));
	u.s.cmd = ETHTOOL_GLINKSETTINGS;
	u.s.link_mode_masks_nwords = (int8_t)-words;
	err = do_ioctl(c, link->name, &u);
	if (err)
		return err;
	if (u.s.speed && u.s.speed < (uint32_t)INT32_MAX)
		link->speed_mbps = u.s.speed;
	if (u.s.duplex == DUPLEX_HALF)
		link->duplex = NS_DUPLEX_HALF;
	else if (u.s.duplex == DUPLEX_FULL)
		link->duplex = NS_DUPLEX_FULL;
	return 0;
}

int ns_ethtool_open(struct ns_ext_source *src)
{
	struct ethtool_ctx *c = calloc(1, sizeof(*c));
	int err;

	if (!c)
		return -ENOMEM;
	/* Any socket will do; AF_UNIX keeps the sandbox profile small. */
	c->fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (c->fd < 0)
		c->fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (c->fd < 0) {
		err = -errno;
		free(c);
		return err;
	}
	*src = (struct ns_ext_source){
		.name = "ethtool",
		.ctx = c,
		.settings = et_settings,
		.discover = et_discover,
		.read = et_read,
	};
	return 0;
}

void ns_ethtool_close(struct ns_ext_source *src)
{
	struct ethtool_ctx *c = src->ctx;

	if (!c)
		return;
	close(c->fd);
	free(c->buf);
	free(c);
	src->ctx = NULL;
}
