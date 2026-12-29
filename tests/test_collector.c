#include "check.h"

#include <errno.h>
#include <linux/if.h>
#include <linux/if_arp.h>
#include <stdlib.h>

#include "netstatsd/collector.h"
#include "netstatsd/counters.h"
#include "netstatsd/output.h"
#include "netstatsd/profile.h"

#define FAKE_LINKS 8
#define FAKE_EVENTS 8

struct fake_link {
	struct ns_link link;
	uint64_t rx_bytes, rx_packets;
	const char *const *stat_names;	/* NULL: no extended statistics */
	uint32_t n_stats;
	uint64_t stats[8];
};

static struct {
	struct fake_link links[FAKE_LINKS];
	int n_links;
	struct { enum ns_link_event ev; int ifindex; char name[16]; } events[FAKE_EVENTS];
	int n_events;
	int list_err, events_err, read_err, ext_err, discover_err;
	int n_list, n_settings, n_discover;
} fake;

static uint64_t mock_now = NS_SEC;

static uint64_t mock_mono(void)
{
	return mock_now += 1000;
}

static uint64_t mock_wall(void)
{
	return 1700000000 * NS_SEC;
}

static struct fake_link *by_index(int ifindex)
{
	int i;

	for (i = 0; i < fake.n_links; i++)
		if (fake.links[i].link.ifindex == ifindex)
			return &fake.links[i];
	return NULL;
}

static int fake_list(void *ctx, ns_link_cb cb, void *arg)
{
	int i;

	(void)ctx;
	fake.n_list++;
	if (fake.list_err)
		return fake.list_err;
	for (i = 0; i < fake.n_links; i++) {
		struct ns_link l = fake.links[i].link;

		l.speed_mbps = 0;
		l.driver[0] = '\0';
		cb(arg, &l);
	}
	return 0;
}

static int fake_events(void *ctx, ns_event_cb cb, void *arg)
{
	int i, err = fake.events_err;

	(void)ctx;
	for (i = 0; i < fake.n_events; i++)
		cb(arg, fake.events[i].ev, fake.events[i].ifindex,
		   fake.events[i].name);
	fake.n_events = 0;
	fake.events_err = 0;
	return err;
}

static int fake_read(void *ctx, int ifindex, struct ns_link *link,
		     uint64_t *stats, uint32_t *count)
{
	struct fake_link *f = by_index(ifindex);
	uint32_t speed = link->speed_mbps;
	uint8_t duplex = link->duplex;
	char driver[32];

	(void)ctx;
	if (fake.read_err)
		return fake.read_err;
	if (!f)
		return -ENODEV;
	memcpy(driver, link->driver, sizeof(driver));
	*link = f->link;
	link->speed_mbps = speed;
	link->duplex = duplex;
	memcpy(link->driver, driver, sizeof(driver));
	memset(stats, 0, ns_standard_count * sizeof(*stats));
	stats[0] = f->rx_packets;
	stats[2] = f->rx_bytes;
	*count = ns_standard_count - 1;		/* an older kernel */
	return 0;
}

static int fake_settings(void *ctx, struct ns_link *link)
{
	struct fake_link *f = by_index(link->ifindex);

	(void)ctx;
	fake.n_settings++;
	if (!f)
		return -ENODEV;
	link->speed_mbps = f->link.speed_mbps;
	link->duplex = f->link.duplex;
	memcpy(link->driver, f->link.driver, sizeof(link->driver));
	return 0;
}

static int fake_discover(void *ctx, const struct ns_link *link,
			 struct ns_schema *schema)
{
	struct fake_link *f = by_index(link->ifindex);
	uint32_t i;

	(void)ctx;
	fake.n_discover++;
	if (fake.discover_err)
		return fake.discover_err;
	if (!f || !f->stat_names)
		return -EOPNOTSUPP;
	if (ns_schema_reserve(schema, f->n_stats))
		return -ENOMEM;
	for (i = 0; i < f->n_stats; i++)
		strcpy(schema->names[i], f->stat_names[i]);
	return 0;
}

static int fake_ext_read(void *ctx, const struct ns_link *link, uint64_t *values,
			 uint32_t count)
{
	struct fake_link *f = by_index(link->ifindex);

	(void)ctx;
	if (fake.ext_err)
		return fake.ext_err;
	if (!f)
		return -ENODEV;
	if (f->n_stats != count)
		return -ESTALE;
	memcpy(values, f->stats, count * sizeof(*values));
	return 0;
}

static const struct ns_link_source links = {
	.name = "mock", .list = fake_list, .events = fake_events, .read = fake_read,
};
static const struct ns_ext_source ext = {
	.name = "mock-ext", .settings = fake_settings,
	.discover = fake_discover, .read = fake_ext_read,
};
static const struct ns_clock mock_clock = { mock_mono, mock_wall };

static const char *const generic_names[] = { "queue_a", "queue_b", "queue_c" };
static const char *const reordered_names[] = { "queue_b", "queue_a" };
static const char *const switch_names[] = {
	"rx_bytes", "in_good_octets", "in_fcs_error", "out_octets",
	"hist_1024_max_bytes",
};
static const char *const sparx5_names[] = {
	"rx_in_bytes_cnt", "rx_port_policer_drop", "tx_local_drop",
};

static struct ns_config cfg;
static struct ns_collector col;

static struct fake_link *add_link(const char *name, int ifindex)
{
	struct fake_link *f = &fake.links[fake.n_links++];

	memset(f, 0, sizeof(*f));
	strcpy(f->link.name, name);
	strcpy(f->link.driver, "mockdrv");
	f->link.ifindex = ifindex;
	f->link.type = ARPHRD_ETHER;
	f->link.flags = IFF_UP;
	f->link.has_parent = true;
	f->link.carrier = 1;
	f->link.speed_mbps = 100;
	f->link.duplex = NS_DUPLEX_FULL;
	f->link.mtu = 1500;
	f->rx_bytes = 1000;
	f->rx_packets = 10;
	f->stat_names = generic_names;
	f->n_stats = 2;
	f->stats[0] = 5;
	f->stats[1] = 6;
	return f;
}

static void event(enum ns_link_event ev, int ifindex, const char *name)
{
	fake.events[fake.n_events].ev = ev;
	fake.events[fake.n_events].ifindex = ifindex;
	strcpy(fake.events[fake.n_events++].name, name);
}

static void begin(const char *interfaces)
{
	char err[NS_ERR_LEN];

	memset(&fake, 0, sizeof(fake));
	ns_config_defaults(&cfg);
	if (interfaces)
		CHECK(!ns_config_set(&cfg, "collector", "interfaces", interfaces, err));
}

static void start(void)
{
	CHECK(!ns_collector_init(&col, &cfg, &links, &ext, &mock_clock));
}

static void cycle(void)
{
	mock_now += NS_SEC;
	ns_collector_cycle(&col);
}

static struct ns_iface *get(const char *name)
{
	uint32_t i;

	for (i = 0; i < col.n_ifaces; i++)
		if (!strcmp(col.ifaces[i]->link.name, name))
			return col.ifaces[i];
	return NULL;
}

/* Every record produced in any state must at least be formattable. */
static void format_all(void)
{
	struct ns_record_meta meta = { .boot_id = "b", .session_id = "s" };
	struct ns_buf b = { 0 };
	uint32_t i;

	for (i = 0; i < col.n_ifaces; i++)
		ns_jsonl_format(&b, &meta, col.ifaces[i]);
	CHECK(!b.failed);
	ns_buf_free(&b);
}

static void discovery_and_selection(void)
{
	begin(NULL);
	add_link("lan0", 2);
	add_link("lan1", 3);
	add_link("lo", 1)->link.type = ARPHRD_LOOPBACK;
	strcpy(add_link("br0", 4)->link.kind, "bridge");
	fake.links[3].link.has_parent = false;
	start();
	cycle();
	CHECK_U64(col.n_ifaces, 3);
	CHECK(!get("lo"));
	ns_collector_free(&col);

	cfg.iface_class = NS_CLASS_PHYSICAL;
	start();
	cycle();
	CHECK_U64(col.n_ifaces, 2);
	CHECK(!get("br0"));
	ns_collector_free(&col);

	begin("lan*,missing0");
	add_link("lan0", 2);
	add_link("lan1", 3);
	add_link("eth0", 4);
	strcpy(cfg.exclude.item[0], "lan1");
	cfg.exclude.count = 1;
	start();
	cycle();
	CHECK_U64(col.n_ifaces, 2);
	CHECK(get("lan0") && get("lan0")->present);
	CHECK(get("missing0") && !get("missing0")->present);
	CHECK_U64(get("missing0")->validity, NS_INVALID_ABSENT);
	format_all();
	ns_collector_free(&col);
}

static void normal_operation(void)
{
	struct ns_iface *i;

	begin(NULL);
	add_link("lan0", 2);
	start();
	cycle();
	i = get("lan0");
	CHECK_U64(i->validity, NS_INVALID_NO_BASELINE);
	CHECK_U64(i->standard.cur[2], 1000);
	CHECK_U64(i->standard.schema.count, ns_standard_count - 1);
	CHECK(!i->metrics.valid[NS_M_RX_BPS]);

	fake.links[0].rx_bytes += 125000;
	fake.links[0].stats[0] += 3;
	cycle();
	CHECK_U64(i->validity, NS_VALID);
	CHECK_U64(i->standard.delta[2], 125000);
	CHECK_U64(i->extended.delta[0], 3);
	CHECK(i->metrics.valid[NS_M_RX_UTILIZATION_PCT]);
	CHECK(fabs(i->metrics.value[NS_M_RX_UTILIZATION_PCT] - 1.0) < 0.01);
	/* No needless discovery work in the steady state. */
	CHECK_U64(fake.n_list, 1);
	cycle();
	CHECK_U64(fake.n_list, 1);
	CHECK_U64(fake.n_discover, 1);
	CHECK_U64(fake.n_settings, 1);
	format_all();
	ns_collector_free(&col);
}

static void removal_and_recreation(void)
{
	begin("lan0,vlan*");
	add_link("lan0", 2);
	add_link("vlan7", 3);
	start();
	cycle();
	cycle();
	CHECK_U64(get("lan0")->validity, NS_VALID);

	/* Both disappear: the literal stays as absent, the match is dropped. */
	fake.n_links = 0;
	event(NS_LINK_DEL, 2, "lan0");
	event(NS_LINK_DEL, 3, "vlan7");
	cycle();
	CHECK_U64(col.n_ifaces, 1);
	CHECK_U64(get("lan0")->validity, NS_INVALID_ABSENT);
	format_all();

	add_link("lan0", 9)->rx_bytes = 5000000;
	event(NS_LINK_NEW, 9, "lan0");
	cycle();
	CHECK_U64(get("lan0")->link.ifindex, 9);
	CHECK_U64(get("lan0")->validity, NS_INVALID_NO_BASELINE);
	fake.links[0].rx_bytes += 10;
	cycle();
	CHECK_U64(get("lan0")->validity, NS_VALID);
	CHECK_U64(get("lan0")->standard.delta[2], 10);
	ns_collector_free(&col);
}

/* Without any notification the failing read must trigger the rescan. */
static void removal_without_event(void)
{
	begin("lan0");
	add_link("lan0", 2);
	start();
	cycle();
	fake.n_links = 0;
	cycle();
	CHECK_U64(get("lan0")->validity, NS_INVALID_ABSENT);
	format_all();
	cycle();
	CHECK(!get("lan0")->present);
	ns_collector_free(&col);
}

static void ifindex_reuse(void)
{
	begin(NULL);
	add_link("lan0", 2);
	start();
	cycle();
	cycle();
	/* Deleted and created again between two cycles, same name and index. */
	fake.links[0].rx_bytes = 900000;
	event(NS_LINK_DEL, 2, "lan0");
	event(NS_LINK_NEW, 2, "lan0");
	cycle();
	CHECK_U64(get("lan0")->validity, NS_INVALID_NO_BASELINE);

	/* The index now belongs to an interface with another name. */
	strcpy(fake.links[0].link.name, "other0");
	event(NS_LINK_DEL, 2, "lan0");
	event(NS_LINK_NEW, 2, "other0");
	cycle();
	CHECK(!get("lan0"));
	CHECK(get("other0") && !get("other0")->standard.has_delta);
	ns_collector_free(&col);
}

static void lost_notifications(void)
{
	begin(NULL);
	add_link("lan0", 2);
	start();
	cycle();
	cycle();
	fake.events_err = -ENOBUFS;
	cycle();
	CHECK_U64(get("lan0")->validity, NS_INVALID_NO_BASELINE);
	cycle();
	CHECK_U64(get("lan0")->validity, NS_VALID);
	ns_collector_free(&col);
}

static void link_state_change(void)
{
	struct ns_iface *i;

	begin(NULL);
	add_link("lan0", 2);
	start();
	cycle();
	i = get("lan0");
	CHECK_U64(i->link.speed_mbps, 100);
	fake.links[0].link.carrier = 0;
	cycle();
	CHECK_U64(i->link.carrier, 0);
	CHECK_U64(i->link.speed_mbps, 0);
	CHECK(!i->metrics.valid[NS_M_RX_UTILIZATION_PCT]);
	CHECK(i->metrics.valid[NS_M_RX_BPS]);
	fake.links[0].link.carrier = 1;
	fake.links[0].link.speed_mbps = 10;
	fake.links[0].link.duplex = NS_DUPLEX_HALF;
	cycle();
	CHECK_U64(i->link.speed_mbps, 10);
	CHECK_U64(i->link.duplex, NS_DUPLEX_HALF);
	/* Speed was not constant during this interval. */
	CHECK(!i->metrics.valid[NS_M_RX_UTILIZATION_PCT]);
	cycle();
	CHECK(i->metrics.valid[NS_M_RX_UTILIZATION_PCT]);
	ns_collector_free(&col);
}

static void schema_change(void)
{
	struct ns_iface *i;

	begin(NULL);
	add_link("lan0", 2);
	start();
	cycle();
	cycle();
	i = get("lan0");
	/* Different count: noticed by the read itself. */
	fake.links[0].n_stats = 3;
	cycle();
	CHECK_U64(i->extended.schema.count, 3);
	CHECK_U64(i->extended.status, NS_BACKEND_OK);
	CHECK(!i->extended.has_delta);
	CHECK(i->standard.has_delta);
	CHECK_U64(i->validity, NS_INVALID_NO_BASELINE);
	/* Back to two, then same count with other names: needs a refresh. */
	fake.links[0].n_stats = 2;
	cycle();
	cycle();
	CHECK_U64(i->validity, NS_VALID);
	fake.links[0].stat_names = reordered_names;
	event(NS_LINK_NEW, 2, "lan0");
	cycle();
	CHECK_STR(i->extended.schema.names[0], "queue_b");
	CHECK(!i->extended.has_delta);
	ns_collector_free(&col);
}

static void backend_failure_and_recovery(void)
{
	struct ns_iface *i;

	begin(NULL);
	add_link("lan0", 2);
	start();
	cycle();
	cycle();
	i = get("lan0");
	fake.ext_err = -EIO;
	fake.links[0].rx_bytes += 100;
	cycle();
	CHECK_U64(i->validity, NS_INVALID_BACKEND_ERROR);
	CHECK_U64(i->extended.status, NS_BACKEND_ERROR);
	CHECK_U64(i->standard.delta[2], 100);	/* keeps working */
	format_all();
	fake.links[0].stats[0] += 20;
	fake.ext_err = 0;
	cycle();
	/* The delta spans the gap and so does its interval. */
	CHECK_U64(i->validity, NS_VALID);
	CHECK_U64(i->extended.delta[0], 20);
	CHECK(i->extended.elapsed_ns >= 2 * NS_SEC);

	fake.read_err = -ETIMEDOUT;
	cycle();
	CHECK_U64(i->validity, NS_INVALID_BACKEND_ERROR);
	fake.read_err = 0;
	cycle();
	CHECK_U64(i->validity, NS_VALID);
	CHECK_U64(col.samples_failed, 2);
	ns_collector_free(&col);

	/* Discovery failing at first must be retried. */
	begin(NULL);
	add_link("lan0", 2);
	fake.list_err = -EINTR;
	start();
	cycle();
	CHECK_U64(col.n_ifaces, 0);
	fake.list_err = 0;
	fake.discover_err = -EBUSY;
	cycle();
	CHECK_U64(get("lan0")->extended.status, NS_BACKEND_ERROR);
	fake.discover_err = 0;
	cycle();
	CHECK_U64(get("lan0")->extended.status, NS_BACKEND_OK);
	ns_collector_free(&col);
}

static void no_extended_statistics(void)
{
	struct ns_iface *i;

	begin(NULL);
	add_link("veth0", 2)->stat_names = NULL;
	start();
	cycle();
	fake.links[0].rx_bytes += 100;
	cycle();
	i = get("veth0");
	CHECK_U64(i->extended.status, NS_BACKEND_UNSUPPORTED);
	CHECK_U64(i->validity, NS_VALID);
	CHECK(i->metrics_group == &i->standard);
	cycle();
	CHECK_U64(fake.n_discover, 1);
	format_all();
	ns_collector_free(&col);
}

static void hardware_metrics_source(void)
{
	struct ns_iface *i;
	struct fake_link *f;

	begin(NULL);
	f = add_link("lan0", 2);
	strcpy(f->link.kind, "dsa");
	strcpy(f->link.driver, "dsa");
	f->stat_names = switch_names;
	f->n_stats = 5;
	start();
	cycle();
	f->stats[1] += 125000;
	f->rx_bytes += 64;
	cycle();
	i = get("lan0");
	CHECK(i->metrics_group == &i->extended);
	CHECK(fabs(i->metrics.value[NS_M_RX_BYTES_PER_S] - 125000) < 100);
	/* A failure must not switch to counters of a different meaning. */
	fake.ext_err = -EIO;
	cycle();
	CHECK(i->metrics_group == &i->extended);
	CHECK(!i->metrics.valid[NS_M_RX_BPS]);
	format_all();
	/* Recreated while unreadable: no profile is known at that point. */
	event(NS_LINK_DEL, 2, "lan0");
	fake.read_err = -EIO;
	cycle();
	format_all();
	ns_collector_free(&col);
}

/* The profile describes the port but its metrics come from standard counters. */
static void standard_metrics_profile(void)
{
	struct ns_record_meta meta = { .boot_id = "b", .session_id = "s" };
	struct ns_buf b = { 0 };
	struct ns_iface *i;
	struct fake_link *f;
	char line[8192];

	begin(NULL);
	f = add_link("eth0", 2);
	strcpy(f->link.driver, "sparx5-switch");
	f->stat_names = sparx5_names;
	f->n_stats = 3;
	start();
	cycle();
	f->rx_bytes += 125000;
	cycle();
	i = get("eth0");
	CHECK(i->extended.schema.profile != NULL);
	CHECK(i->metrics_group == &i->standard);
	CHECK(fabs(i->metrics.value[NS_M_RX_BYTES_PER_S] - 125000) < 100);
	ns_jsonl_format(&b, &meta, i);
	CHECK(!b.failed);
	snprintf(line, sizeof(line), "%.*s", (int)b.len, b.data);
	CHECK(strstr(line, "\"metrics_source\":\"standard\","
		     "\"metrics_profile\":\"sparx5\","
		     "\"metrics_scope\":\"port\"") != NULL);
	ns_buf_free(&b);
	ns_collector_free(&col);
}

int main(void)
{
	ns_log_init(NS_LOG_ERROR);
	RUN(discovery_and_selection);
	RUN(normal_operation);
	RUN(removal_and_recreation);
	RUN(removal_without_event);
	RUN(ifindex_reuse);
	RUN(lost_notifications);
	RUN(link_state_change);
	RUN(schema_change);
	RUN(backend_failure_and_recovery);
	RUN(no_extended_statistics);
	RUN(hardware_metrics_source);
	RUN(standard_metrics_profile);
	return TEST_RESULT();
}
