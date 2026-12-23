/*
 * Interface discovery, metadata, change notifications and generic statistics
 * using rtnetlink. Only RTM_GETLINK requests are ever sent.
 */
#include "netstatsd/source.h"

#include <errno.h>
#include <linux/if.h>
#include <linux/if_link.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "netstatsd/profile.h"

/* Introduced in Linux 5.14; the numbers are stable kernel ABI. */
#define ATTR_PARENT_DEV_NAME 56
#define ATTR_PARENT_DEV_BUS_NAME 57
#ifndef RTEXT_FILTER_SKIP_STATS
#define RTEXT_FILTER_SKIP_STATS (1 << 3)
#endif

#define RX_BUF_INITIAL 32768u
#define RX_BUF_MAX (4u << 20)
#define DUMP_ATTEMPTS 5

struct rtnl_ctx {
	int query_fd;
	int event_fd;
	uint32_t seq;
	char *buf;
	size_t buf_len;
};

/* NLMSG_OK with a signed length: NLMSG_NEXT may take the rest below zero. */
static bool message_ok(const struct nlmsghdr *nh, int len)
{
	return len >= (int)sizeof(*nh) && nh->nlmsg_len >= sizeof(*nh) &&
	       nh->nlmsg_len <= (uint32_t)len;
}

static void copy_string(char *dst, size_t size, const struct rtattr *a)
{
	size_t len = strnlen(RTA_DATA(a), RTA_PAYLOAD(a));

	if (len >= size)
		len = size - 1;
	memcpy(dst, RTA_DATA(a), len);
	dst[len] = '\0';
}

static uint32_t get_u32(const struct rtattr *a)
{
	uint32_t v = 0;

	if (RTA_PAYLOAD(a) >= sizeof(v))
		memcpy(&v, RTA_DATA(a), sizeof(v));
	return v;
}

static uint8_t get_u8(const struct rtattr *a)
{
	return RTA_PAYLOAD(a) >= 1 ? *(const uint8_t *)RTA_DATA(a) : 0;
}

static void parse_linkinfo(const struct rtattr *info, struct ns_link *link)
{
	const struct rtattr *a = RTA_DATA(info);
	int len = (int)RTA_PAYLOAD(info);

	for (; RTA_OK(a, len); a = RTA_NEXT(a, len))
		if ((a->rta_type & NLA_TYPE_MASK) == IFLA_INFO_KIND)
			copy_string(link->kind, sizeof(link->kind), a);
}

static void parse_stats(const struct rtattr *a, uint64_t *stats, uint32_t *count)
{
	/* Older kernels provide fewer members, newer ones may provide more. */
	uint32_t n = (uint32_t)(RTA_PAYLOAD(a) / sizeof(uint64_t));

	if (n > ns_standard_count)
		n = ns_standard_count;
	memcpy(stats, RTA_DATA(a), n * sizeof(*stats));
	*count = n;
}

/* Parse RTM_NEWLINK / RTM_DELLINK. Returns false for malformed messages. */
static bool parse_link(const struct nlmsghdr *nh, struct ns_link *link,
		       uint64_t *stats, uint32_t *count)
{
	const struct ifinfomsg *ifi = NLMSG_DATA(nh);
	const struct rtattr *a;
	int len;

	if (nh->nlmsg_len < NLMSG_LENGTH(sizeof(*ifi)))
		return false;
	len = (int)(nh->nlmsg_len - NLMSG_LENGTH(sizeof(*ifi)));

	link->ifindex = ifi->ifi_index;
	link->type = ifi->ifi_type;
	link->flags = ifi->ifi_flags;
	link->carrier = -1;
	link->operstate = 0;
	link->mac_len = 0;
	link->kind[0] = '\0';
	link->parent_bus[0] = '\0';
	link->has_parent = false;

	for (a = IFLA_RTA(ifi); RTA_OK(a, len); a = RTA_NEXT(a, len)) {
		switch (a->rta_type & NLA_TYPE_MASK) {
		case IFLA_IFNAME:
			copy_string(link->name, sizeof(link->name), a);
			break;
		case IFLA_MTU:
			link->mtu = get_u32(a);
			break;
		case IFLA_OPERSTATE:
			link->operstate = get_u8(a);
			break;
		case IFLA_CARRIER:
			link->carrier = get_u8(a) ? 1 : 0;
			break;
		case IFLA_ADDRESS:
			if (RTA_PAYLOAD(a) <= sizeof(link->mac)) {
				link->mac_len = (uint8_t)RTA_PAYLOAD(a);
				memcpy(link->mac, RTA_DATA(a), link->mac_len);
			}
			break;
		case IFLA_LINKINFO:
			parse_linkinfo(a, link);
			break;
		case ATTR_PARENT_DEV_NAME:
			link->has_parent = true;
			break;
		case ATTR_PARENT_DEV_BUS_NAME:
			copy_string(link->parent_bus, sizeof(link->parent_bus), a);
			break;
		case IFLA_STATS64:
			if (stats)
				parse_stats(a, stats, count);
			break;
		default:
			break;
		}
	}
	return link->name[0] != '\0';
}

/* Fallback for kernels that do not report the parent device (before 5.14). */
static void complete_parent(struct ns_link *link)
{
	char path[64] = "/sys/class/net/";

	if (link->has_parent || strchr(link->name, '/'))
		return;
	strcat(path, link->name);
	strcat(path, "/device");
	link->has_parent = access(path, F_OK) == 0;
}

/*
 * Receive one datagram from the kernel, enlarging the buffer when necessary.
 * Returns its length or a negative errno.
 */
static ssize_t receive(struct rtnl_ctx *c, int fd, int flags)
{
	for (;;) {
		struct sockaddr_nl from = { 0 };
		struct iovec iov = { c->buf, c->buf_len };
		struct msghdr msg = {
			.msg_name = &from,
			.msg_namelen = sizeof(from),
			.msg_iov = &iov,
			.msg_iovlen = 1,
		};
		ssize_t n = recvmsg(fd, &msg, flags | MSG_PEEK | MSG_TRUNC);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -errno;
		}
		if ((size_t)n > c->buf_len) {
			size_t len = c->buf_len;
			char *p;

			while (len < (size_t)n)
				len *= 2;
			if (len > RX_BUF_MAX)
				return -EMSGSIZE;
			p = realloc(c->buf, len);
			if (!p)
				return -ENOMEM;
			c->buf = p;
			c->buf_len = len;
			continue;
		}
		n = recvmsg(fd, &msg, flags);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -errno;
		}
		if (from.nl_pid)
			continue;	/* not sent by the kernel */
		return n;
	}
}

static int send_getlink(struct rtnl_ctx *c, int ifindex, bool dump)
{
	struct {
		struct nlmsghdr nh;
		struct ifinfomsg ifi;
		struct rtattr attr;
		uint32_t mask;
	} req = {
		.nh = {
			.nlmsg_len = sizeof(req),
			.nlmsg_type = RTM_GETLINK,
			.nlmsg_flags = NLM_F_REQUEST | (dump ? NLM_F_DUMP : 0),
			.nlmsg_seq = ++c->seq,
		},
		.ifi = { .ifi_family = AF_UNSPEC, .ifi_index = ifindex },
		.attr = { .rta_len = RTA_LENGTH(4), .rta_type = IFLA_EXT_MASK },
		.mask = dump ? RTEXT_FILTER_SKIP_STATS : 0,
	};
	struct sockaddr_nl to = { .nl_family = AF_NETLINK };

	if (sendto(c->query_fd, &req, sizeof(req), 0, (struct sockaddr *)&to,
		   sizeof(to)) < 0)
		return -errno;
	return 0;
}

static int message_error(const struct nlmsghdr *nh)
{
	const struct nlmsgerr *e = NLMSG_DATA(nh);

	if (nh->nlmsg_len < NLMSG_LENGTH(sizeof(*e)))
		return -EPROTO;
	return e->error ? e->error : -EPROTO;
}

static int dump_once(struct rtnl_ctx *c, ns_link_cb cb, void *arg)
{
	bool interrupted = false;
	int err = send_getlink(c, 0, true);

	if (err)
		return err;
	for (;;) {
		const struct nlmsghdr *nh;
		ssize_t n = receive(c, c->query_fd, 0);
		int len;

		if (n < 0)
			return (int)n;
		len = (int)n;
		for (nh = (void *)c->buf; message_ok(nh, len);
		     nh = NLMSG_NEXT(nh, len)) {
			struct ns_link link = { 0 };

			if (nh->nlmsg_seq != c->seq)
				continue;	/* reply to an abandoned request */
			if (nh->nlmsg_flags & NLM_F_DUMP_INTR)
				interrupted = true;
			if (nh->nlmsg_type == NLMSG_DONE)
				return interrupted ? -EINTR : 0;
			if (nh->nlmsg_type == NLMSG_ERROR)
				return message_error(nh);
			if (nh->nlmsg_type != RTM_NEWLINK || !cb)
				continue;
			if (parse_link(nh, &link, NULL, NULL)) {
				complete_parent(&link);
				cb(arg, &link);
			}
		}
	}
}

static int rtnl_list(void *ctx, ns_link_cb cb, void *arg)
{
	int err = -EINTR, i;

	/*
	 * An interrupted dump may be missing entries. Repeating it is safe:
	 * the caller treats a link that is delivered twice as the same link.
	 */
	for (i = 0; i < DUMP_ATTEMPTS && err == -EINTR; i++)
		err = dump_once(ctx, cb, arg);
	return err;
}

static int rtnl_read(void *ctx, int ifindex, struct ns_link *link,
		     uint64_t *stats, uint32_t *count)
{
	struct rtnl_ctx *c = ctx;
	int err = send_getlink(c, ifindex, false);

	*count = 0;
	while (!err) {
		const struct nlmsghdr *nh;
		ssize_t n = receive(c, c->query_fd, 0);
		int len;

		if (n < 0)
			return (int)n;
		len = (int)n;
		for (nh = (void *)c->buf; message_ok(nh, len);
		     nh = NLMSG_NEXT(nh, len)) {
			bool had_parent = link->has_parent;

			if (nh->nlmsg_seq != c->seq)
				continue;
			if (nh->nlmsg_type == NLMSG_ERROR)
				return message_error(nh);
			if (nh->nlmsg_type != RTM_NEWLINK)
				continue;
			if (!parse_link(nh, link, stats, count))
				return -EPROTO;
			/* Keep what discovery found out on older kernels. */
			link->has_parent |= had_parent;
			return 0;
		}
	}
	return err;
}

static int rtnl_events(void *ctx, ns_event_cb cb, void *arg)
{
	struct rtnl_ctx *c = ctx;

	if (c->event_fd < 0)
		return -EOPNOTSUPP;
	for (;;) {
		const struct nlmsghdr *nh;
		ssize_t n = receive(c, c->event_fd, MSG_DONTWAIT);
		int len;

		if (n < 0)
			return n == -EAGAIN ? 0 : (int)n;
		len = (int)n;
		for (nh = (void *)c->buf; message_ok(nh, len);
		     nh = NLMSG_NEXT(nh, len)) {
			const struct ifinfomsg *ifi = NLMSG_DATA(nh);
			struct ns_link link = { 0 };

			if (nh->nlmsg_type != RTM_NEWLINK &&
			    nh->nlmsg_type != RTM_DELLINK)
				continue;
			if (!parse_link(nh, &link, NULL, NULL))
				continue;
			/*
			 * Bridges announce a removed port with an AF_BRIDGE
			 * DELLINK. The interface itself still exists.
			 */
			if (ifi->ifi_family != AF_UNSPEC)
				continue;
			cb(arg,
			   nh->nlmsg_type == RTM_NEWLINK ? NS_LINK_NEW :
							   NS_LINK_DEL,
			   link.ifindex, link.name);
		}
	}
}

int ns_rtnetlink_open(struct ns_link_source *src)
{
	struct rtnl_ctx *c = calloc(1, sizeof(*c));
	struct sockaddr_nl addr = { .nl_family = AF_NETLINK,
				    .nl_groups = RTMGRP_LINK };
	struct timeval timeout = { .tv_sec = 2 };
	int err;

	if (!c)
		return -ENOMEM;
	c->event_fd = -1;
	c->buf_len = RX_BUF_INITIAL;
	c->buf = malloc(c->buf_len);
	c->query_fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
	if (!c->buf || c->query_fd < 0) {
		err = c->buf ? -errno : -ENOMEM;
		goto fail;
	}
	/* Never let a lost reply block the sampling loop for good. */
	setsockopt(c->query_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout,
		   sizeof(timeout));

	c->event_fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
	if (c->event_fd >= 0 &&
	    bind(c->event_fd, (struct sockaddr *)&addr, sizeof(addr))) {
		/* Discovery then falls back to a scan in every cycle. */
		close(c->event_fd);
		c->event_fd = -1;
	}

	*src = (struct ns_link_source){
		.name = "rtnetlink",
		.ctx = c,
		.list = rtnl_list,
		.events = rtnl_events,
		.read = rtnl_read,
	};
	return 0;
fail:
	if (c->query_fd >= 0)
		close(c->query_fd);
	free(c->buf);
	free(c);
	return err;
}

void ns_rtnetlink_close(struct ns_link_source *src)
{
	struct rtnl_ctx *c = src->ctx;

	if (!c)
		return;
	close(c->query_fd);
	if (c->event_fd >= 0)
		close(c->event_fd);
	free(c->buf);
	free(c);
	src->ctx = NULL;
}
