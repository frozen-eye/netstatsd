#include "netstatsd/collector.h"

#include <errno.h>
#include <linux/if_arp.h>
#include <stdlib.h>
#include <string.h>

#include "netstatsd/counters.h"
#include "netstatsd/profile.h"
#include "netstatsd/timeutil.h"

enum { STD, EXT };

/* ---- Helpers ----------------------------------------------------------- */

bool ns_link_physical(const struct ns_link *l)
{
	return l->type == ARPHRD_ETHER && l->has_parent &&
	       (!l->kind[0] || !strcmp(l->kind, "dsa"));
}

/* Paravirtual devices report nominal speeds that do not limit throughput. */
static bool speed_is_limit(const struct ns_link *l)
{
	return ns_link_physical(l) && strcmp(l->parent_bus, "virtio") &&
	       strcmp(l->parent_bus, "vmbus") && strcmp(l->parent_bus, "xen");
}

const char *ns_validity_name(enum ns_validity v)
{
	static const char *const n[] = {
		[NS_VALID] = "ok",
		[NS_INVALID_ABSENT] = "interface_absent",
		[NS_INVALID_BACKEND_ERROR] = "backend_error",
		[NS_INVALID_NO_BASELINE] = "no_baseline",
		[NS_INVALID_DISCONTINUITY] = "discontinuity",
	};

	return n[v];
}

const char *ns_backend_status_name(enum ns_backend_status s)
{
	static const char *const n[] = {
		[NS_BACKEND_DISABLED] = "disabled",
		[NS_BACKEND_UNSUPPORTED] = "unsupported",
		[NS_BACKEND_ERROR] = "error",
		[NS_BACKEND_OK] = "ok",
	};

	return n[s];
}

static bool selected(const struct ns_config *cfg, const struct ns_link *l)
{
	bool physical = ns_link_physical(l);

	if (ns_patterns_match(&cfg->exclude, l->name))
		return false;
	/* An explicit list overrides the loopback default, not the class. */
	if (cfg->interfaces.count) {
		if (!ns_patterns_match(&cfg->interfaces, l->name))
			return false;
	} else if (l->type == ARPHRD_LOOPBACK && !cfg->include_loopback) {
		return false;
	}
	return cfg->iface_class == NS_CLASS_ANY ||
	       physical == (cfg->iface_class == NS_CLASS_PHYSICAL);
}

/* ---- Interface table --------------------------------------------------- */

static struct ns_iface *add_iface(struct ns_collector *c, const char *name)
{
	struct ns_iface *ifc;
	uint32_t n;

	if (c->n_ifaces >= NS_MAX_INTERFACES)
		return NULL;
	if (c->n_ifaces == c->cap_ifaces) {
		uint32_t cap = c->cap_ifaces ? c->cap_ifaces * 2 : 16;
		void *p = realloc(c->ifaces, cap * sizeof(*c->ifaces));

		if (!p)
			return NULL;
		c->ifaces = p;
		c->cap_ifaces = cap;
	}
	ifc = calloc(1, sizeof(*ifc));
	if (!ifc)
		return NULL;
	n = (uint32_t)strnlen(name, NS_IFNAME_LEN - 1);
	memcpy(ifc->link.name, name, n);
	ifc->link.carrier = -1;
	c->ifaces[c->n_ifaces++] = ifc;
	return ifc;
}

static void free_iface(struct ns_iface *ifc)
{
	ns_group_free(&ifc->standard);
	ns_group_free(&ifc->extended);
	ns_schema_free(&ifc->standard.schema);
	ns_schema_free(&ifc->extended.schema);
	free(ifc);
}

/* Forget everything learned about the device behind an entry. */
static void reset_iface(struct ns_iface *ifc)
{
	ns_group_reset(&ifc->standard);
	ns_group_reset(&ifc->extended);
	ifc->standard.schema.count = 0;
	ifc->extended.schema.count = 0;
	ifc->extended.schema.profile = NULL;
	ifc->metrics_group = NULL;
	ifc->last_speed = 0;
	ifc->t_settings = 0;
	ifc->t_schema = 0;
	ifc->refresh = true;
	ifc->deleted = false;
}

static struct ns_iface *find_by_name(struct ns_collector *c, const char *name)
{
	uint32_t i;

	for (i = 0; i < c->n_ifaces; i++)
		if (!strcmp(c->ifaces[i]->link.name, name))
			return c->ifaces[i];
	return NULL;
}

static struct ns_iface *find_by_index(struct ns_collector *c, int ifindex)
{
	uint32_t i;

	for (i = 0; i < c->n_ifaces; i++)
		if (c->ifaces[i]->present && c->ifaces[i]->link.ifindex == ifindex)
			return c->ifaces[i];
	return NULL;
}

/* ---- Discovery --------------------------------------------------------- */

static void scan_cb(void *arg, const struct ns_link *link)
{
	struct ns_collector *c = arg;

	if (!selected(c->cfg, link))
		return;
	if (c->n_scan == c->cap_scan) {
		uint32_t cap = c->cap_scan ? c->cap_scan * 2 : 16;
		void *p = realloc(c->scan, cap * sizeof(*c->scan));

		if (!p) {
			c->scan_err = -ENOMEM;
			return;
		}
		c->scan = p;
		c->cap_scan = cap;
	}
	c->scan[c->n_scan++] = *link;
}

static void adopt_link(struct ns_collector *c, const struct ns_link *link)
{
	struct ns_iface *ifc = find_by_name(c, link->name);
	uint32_t suppressed;

	if (!ifc) {
		ifc = add_iface(c, link->name);
		if (!ifc) {
			if (ns_ratelimit_ok(&c->limit_rl, c->clock.mono(),
					    &suppressed))
				ns_log(NS_LOG_WARNING,
				       "%s: not monitored, interface limit or memory exhausted",
				       link->name);
			return;
		}
	}
	ifc->seen = true;
	if (ifc->present && !ifc->deleted &&
	    ifc->link.ifindex == link->ifindex)
		return;

	if (ifc->present)
		ns_log(NS_LOG_INFO,
		       "%s: interface was recreated (ifindex %d -> %d), counters restart",
		       link->name, ifc->link.ifindex, link->ifindex);
	else
		ns_log(NS_LOG_INFO, "%s: interface detected (ifindex %d%s%s)",
		       link->name, link->ifindex, link->kind[0] ? ", " : "",
		       link->kind);
	reset_iface(ifc);
	ifc->link = *link;
	ifc->physical = ns_link_physical(link);
	ifc->present = true;
}

static int rescan(struct ns_collector *c)
{
	uint32_t i, kept = 0, suppressed;
	int err;

	c->n_scan = 0;
	c->scan_err = 0;
	err = c->links->list(c->links->ctx, scan_cb, c);
	if (!err)
		err = c->scan_err;
	if (err) {
		if (ns_ratelimit_ok(&c->scan_rl, c->clock.mono(), &suppressed))
			ns_log(NS_LOG_WARNING, "interface discovery failed: %s",
			       strerror(-err));
		return err;
	}

	for (i = 0; i < c->n_ifaces; i++)
		c->ifaces[i]->seen = false;
	for (i = 0; i < c->n_scan; i++)
		adopt_link(c, &c->scan[i]);

	for (i = 0; i < c->n_ifaces; i++) {
		struct ns_iface *ifc = c->ifaces[i];

		if (!ifc->seen) {
			if (ifc->present) {
				ns_log(NS_LOG_INFO, "%s: interface removed",
				       ifc->link.name);
				reset_iface(ifc);
				ifc->present = false;
			}
			if (!ifc->literal) {
				free_iface(ifc);
				continue;
			}
		}
		c->ifaces[kept++] = ifc;
	}
	c->n_ifaces = kept;
	c->rescan = false;
	c->synced = true;
	return 0;
}

static void event_cb(void *arg, enum ns_link_event ev, int ifindex,
		     const char *name)
{
	struct ns_collector *c = arg;
	struct ns_iface *ifc = find_by_index(c, ifindex);

	if (ev == NS_LINK_DEL) {
		if (ifc) {
			ifc->deleted = true;
			c->rescan = true;
		}
	} else if (ifc && !strcmp(ifc->link.name, name)) {
		ifc->refresh = true;
	} else {
		c->rescan = true;
	}
}

int ns_collector_sync(struct ns_collector *c)
{
	int err = c->links->events(c->links->ctx, event_cb, c);
	uint32_t i;

	if (err) {
		/*
		 * Without a complete event history a recreated interface can
		 * be indistinguishable from the old one: start over.
		 */
		if (err == -ENOBUFS)
			for (i = 0; i < c->n_ifaces; i++)
				c->ifaces[i]->deleted = true;
		c->rescan = true;
	}
	return c->rescan ? rescan(c) : 0;
}

/* ---- Sampling ---------------------------------------------------------- */

static void report_backend(struct ns_collector *c, struct ns_iface *ifc,
			   int which)
{
	struct ns_group *g = which == STD ? &ifc->standard : &ifc->extended;
	const char *backend = which == STD ? c->links->name : c->ext->name;
	struct ns_ratelimit *rl = &ifc->fail_rl[which];
	uint32_t suppressed;

	if (g->status == NS_BACKEND_ERROR) {
		g->n_fail++;
		ifc->failing[which] = true;
		if (ns_ratelimit_ok(rl, c->clock.mono(), &suppressed)) {
			ifc->announced[which] = true;
			ns_log(NS_LOG_WARNING,
			       "%s: %s sampling failed: %s (%u earlier messages suppressed)",
			       ifc->link.name, backend, strerror(-g->err),
			       (unsigned int)suppressed);
		}
	} else if (ifc->failing[which]) {
		ifc->failing[which] = false;
		/* Silent when the matching failure message was suppressed. */
		if (ifc->announced[which])
			ns_log(NS_LOG_INFO, "%s: %s sampling recovered",
			       ifc->link.name, backend);
		ifc->announced[which] = false;
	}
}

static void account(struct ns_group *g)
{
	g->n_ok++;
	g->dur_sum += g->duration_ns;
	if (g->n_ok == 1 || g->duration_ns < g->dur_min)
		g->dur_min = g->duration_ns;
	if (g->duration_ns > g->dur_max)
		g->dur_max = g->duration_ns;
}

static int set_standard_schema(struct ns_group *g, uint32_t count)
{
	uint32_t i;
	int err;

	if (g->schema.count == count && g->cap >= count)
		return 0;
	err = ns_schema_reserve(&g->schema, count);
	if (!err)
		err = ns_group_reserve(g);
	if (err) {
		g->schema.count = 0;
		return err;
	}
	for (i = 0; i < count; i++) {
		strncpy(g->schema.names[i], ns_standard_desc[i].raw,
			NS_STAT_NAME_LEN - 1);
		g->schema.desc[i] = &ns_standard_desc[i];
	}
	ns_group_reset(g);
	return 0;
}

/* Metadata and generic statistics come with the same request. */
static int read_standard(struct ns_collector *c, struct ns_iface *ifc)
{
	struct ns_group *g = &ifc->standard;
	struct ns_link link = ifc->link;
	uint64_t stats[64];
	uint32_t count = 0;
	int err;

	g->t_cur = c->clock.mono();
	err = c->links->read(c->links->ctx, link.ifindex, &link, stats, &count);
	g->duration_ns = c->clock.mono() - g->t_cur;
	if (!err && strcmp(link.name, ifc->link.name))
		err = -ENODEV;		/* renamed: a different identity */
	if (err) {
		if (err == -ENODEV)
			c->rescan = true;
		g->status = NS_BACKEND_ERROR;
		g->err = err;
		return err;
	}

	if (link.carrier != ifc->link.carrier)
		ifc->refresh = true;
	ifc->link = link;
	if (!c->cfg->rtnetlink) {
		g->status = NS_BACKEND_DISABLED;
		return 0;
	}
	if (!count) {
		g->status = NS_BACKEND_UNSUPPORTED;
		return 0;
	}
	err = set_standard_schema(g, count);
	if (err) {
		g->status = NS_BACKEND_ERROR;
		g->err = err;
		return 0;		/* the link itself is fine */
	}
	memcpy(g->cur, stats, count * sizeof(*stats));
	g->status = NS_BACKEND_OK;
	return 0;
}

static void refresh_settings(struct ns_collector *c, struct ns_iface *ifc)
{
	uint64_t now = c->clock.mono();

	if (!ifc->refresh && ifc->t_settings &&
	    now - ifc->t_settings < NS_SETTINGS_REFRESH_NS)
		return;
	ifc->t_settings = now;
	if (c->ext->settings(c->ext->ctx, &ifc->link)) {
		ifc->link.speed_mbps = 0;
		ifc->link.duplex = NS_DUPLEX_UNKNOWN;
	}
	/* Some drivers keep reporting the last speed of a dead link. */
	if (!ifc->link.carrier) {
		ifc->link.speed_mbps = 0;
		ifc->link.duplex = NS_DUPLEX_UNKNOWN;
	}
}

/* Discover statistic names; keeps all state when nothing has changed. */
static int refresh_schema(struct ns_collector *c, struct ns_iface *ifc)
{
	struct ns_group *g = &ifc->extended;
	struct ns_schema old = g->schema;
	int err;

	err = c->ext->discover(c->ext->ctx, &ifc->link, &c->scratch);
	if (!err && !c->scratch.count)
		err = -EOPNOTSUPP;
	if (!err)
		err = ns_schema_uniquify(&c->scratch);
	if (err)
		return err;
	ifc->t_schema = c->clock.mono();
	if (old.count && ns_schema_same_names(&old, &c->scratch))
		return 0;

	if (c->cfg->profiles)
		ns_profile_apply(&c->scratch, ifc->link.driver);
	g->schema = c->scratch;
	c->scratch = old;
	err = ns_group_reserve(g);
	if (err) {
		g->schema.count = 0;
		return err;
	}
	ns_group_reset(g);
	if (old.count)
		ns_log(NS_LOG_INFO,
		       "%s: statistics schema changed (%u -> %u counters), counters restart",
		       ifc->link.name, (unsigned int)old.count,
		       (unsigned int)g->schema.count);
	else
		ns_log(NS_LOG_INFO, "%s: %u extended counters, profile %s",
		       ifc->link.name, (unsigned int)g->schema.count,
		       g->schema.profile ? g->schema.profile->name : "none");
	return 0;
}

static void read_extended(struct ns_collector *c, struct ns_iface *ifc)
{
	struct ns_group *g = &ifc->extended;
	uint64_t now = c->clock.mono();
	bool stale = ifc->refresh || !ifc->t_schema ||
		     now - ifc->t_schema >= NS_SCHEMA_REFRESH_NS;
	int err = 0, attempt;

	if (!c->cfg->ethtool) {
		g->status = NS_BACKEND_DISABLED;
		return;
	}
	/* An unsupported interface is only probed again on a refresh. */
	if (!stale && g->status == NS_BACKEND_UNSUPPORTED)
		return;

	for (attempt = 0; attempt < 2; attempt++) {
		if (stale || !g->schema.count)
			err = refresh_schema(c, ifc);
		if (err)
			break;
		g->t_cur = c->clock.mono();
		err = c->ext->read(c->ext->ctx, &ifc->link, g->cur,
				   g->schema.count);
		g->duration_ns = c->clock.mono() - g->t_cur;
		if (err != -ESTALE)
			break;
		stale = true;
		if (!attempt)
			err = 0;
	}
	if (err == -EOPNOTSUPP) {
		g->status = NS_BACKEND_UNSUPPORTED;
		g->schema.count = 0;
		g->schema.profile = NULL;
		ns_group_reset(g);
		ifc->t_schema = now ? now : 1;
	} else if (err) {
		g->status = NS_BACKEND_ERROR;
		g->err = err;
		if (err == -ENODEV)
			c->rescan = true;
	} else {
		g->status = NS_BACKEND_OK;
	}
}

static void process_group(struct ns_group *g, uint32_t speed)
{
	g->has_delta = false;
	g->discontinuity = false;
	if (g->status == NS_BACKEND_OK) {
		account(g);
		ns_group_process(g, speed);
	}
}

static void evaluate(struct ns_collector *c, struct ns_iface *ifc,
		     uint32_t old_speed)
{
	const struct ns_group *s = &ifc->standard, *e = &ifc->extended;
	uint32_t speed = ifc->link.speed_mbps, bound = 0, util = 0;

	/* Allow for the faster of the speeds before and after a change. */
	if (c->cfg->plausibility_check && speed_is_limit(&ifc->link)) {
		bound = speed ? speed : ifc->last_speed;
		if (ifc->last_speed > bound)
			bound = ifc->last_speed;
	}
	if (speed)
		ifc->last_speed = speed;
	process_group(&ifc->standard, bound);
	process_group(&ifc->extended, bound);

	/*
	 * One source per interface, chosen by capability. A temporary failure
	 * does not switch it: the counters have different semantics.
	 */
	if (e->schema.count && e->schema.profile)
		ifc->metrics_group = e;
	else if (c->cfg->rtnetlink)
		ifc->metrics_group = s;
	else
		ifc->metrics_group = NULL;

	if (speed && speed == old_speed && ifc->link.carrier == 1 &&
	    (ifc->physical || !strcmp(ifc->link.kind, "bond")))
		util = speed;
	ns_metrics_compute(ifc->metrics_group, util, &ifc->metrics);

	if (s->status == NS_BACKEND_ERROR || e->status == NS_BACKEND_ERROR)
		ifc->validity = NS_INVALID_BACKEND_ERROR;
	else if ((s->status == NS_BACKEND_OK && !s->has_delta) ||
		 (e->status == NS_BACKEND_OK && !e->has_delta) ||
		 (s->status != NS_BACKEND_OK && e->status != NS_BACKEND_OK))
		ifc->validity = NS_INVALID_NO_BASELINE;
	else if (s->discontinuity || e->discontinuity)
		ifc->validity = NS_INVALID_DISCONTINUITY;
	else
		ifc->validity = NS_VALID;
}

static void mark_unavailable(struct ns_iface *ifc, int err)
{
	struct ns_group *g[2] = { &ifc->standard, &ifc->extended };
	int i;

	for (i = 0; i < 2; i++) {
		g[i]->status = NS_BACKEND_ERROR;
		g[i]->err = err;
		g[i]->has_delta = false;
		g[i]->discontinuity = false;
		g[i]->duration_ns = 0;
		g[i]->elapsed_ns = 0;
	}
	memset(&ifc->metrics, 0, sizeof(ifc->metrics));
}

static void sample_iface(struct ns_collector *c, struct ns_iface *ifc)
{
	uint32_t old_speed = ifc->link.speed_mbps;
	int err;

	ifc->wall_ns = c->clock.wall();
	ifc->mono_ns = c->clock.mono();
	ifc->collection_ns = 0;
	if (!ifc->present) {
		mark_unavailable(ifc, -ENODEV);
		ifc->validity = NS_INVALID_ABSENT;
		c->samples_failed++;
		return;
	}

	err = read_standard(c, ifc);
	if (err) {
		mark_unavailable(ifc, err);
		ifc->validity = err == -ENODEV ? NS_INVALID_ABSENT :
						 NS_INVALID_BACKEND_ERROR;
	} else {
		refresh_settings(c, ifc);
		read_extended(c, ifc);
		if (ifc->extended.status != NS_BACKEND_ERROR)
			ifc->refresh = false;
		evaluate(c, ifc, old_speed);
	}
	ifc->collection_ns = c->clock.mono() - ifc->mono_ns;
	report_backend(c, ifc, STD);
	if (!err)
		report_backend(c, ifc, EXT);
	if (ifc->standard.status == NS_BACKEND_ERROR ||
	    ifc->extended.status == NS_BACKEND_ERROR)
		c->samples_failed++;
	else
		c->samples_ok++;
}

void ns_collector_cycle(struct ns_collector *c)
{
	uint64_t start = c->clock.mono();
	uint32_t i;

	ns_collector_sync(c);
	for (i = 0; i < c->n_ifaces; i++)
		sample_iface(c, c->ifaces[i]);
	c->sequence++;
	c->cycle_ns = c->clock.mono() - start;
}

/* ---- Lifecycle --------------------------------------------------------- */

int ns_collector_init(struct ns_collector *c, const struct ns_config *cfg,
		      const struct ns_link_source *links,
		      const struct ns_ext_source *ext,
		      const struct ns_clock *clock)
{
	uint32_t i;

	memset(c, 0, sizeof(*c));
	c->cfg = cfg;
	c->links = links;
	c->ext = ext;
	c->clock.mono = clock ? clock->mono : ns_mono_ns;
	c->clock.wall = clock ? clock->wall : ns_wall_ns;
	c->rescan = true;

	/* Exact names are tracked even while the interface does not exist. */
	for (i = 0; i < cfg->interfaces.count; i++) {
		const char *name = cfg->interfaces.item[i];
		struct ns_iface *ifc;

		if (!ns_pattern_is_literal(name) || find_by_name(c, name) ||
		    ns_patterns_match(&cfg->exclude, name))
			continue;
		ifc = add_iface(c, name);
		if (!ifc) {
			ns_collector_free(c);
			return -ENOMEM;
		}
		ifc->literal = true;
	}
	return 0;
}

void ns_collector_free(struct ns_collector *c)
{
	uint32_t i;

	for (i = 0; i < c->n_ifaces; i++)
		free_iface(c->ifaces[i]);
	free(c->ifaces);
	free(c->scan);
	ns_schema_free(&c->scratch);
	memset(c, 0, sizeof(*c));
}

uint64_t ns_collector_counters(const struct ns_collector *c)
{
	uint64_t n = 0;
	uint32_t i;

	for (i = 0; i < c->n_ifaces; i++)
		n += c->ifaces[i]->standard.schema.count +
		     c->ifaces[i]->extended.schema.count;
	return n;
}
