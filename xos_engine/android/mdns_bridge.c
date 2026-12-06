// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * AWDL service discovery to mDNS bridge (see mdns_bridge.h).
 *
 * Service Response TLV value: le16 name length, the record name in AWDL's
 * compressed form, u8 DNS type, le16 data length, le16 (unknown), data.
 * Names are DNS labels, optionally ending in a two-byte 0xC0nn reference to a
 * fixed dictionary of common suffixes. Behaviour follows the stock library:
 * only AirDrop records are kept; every action frame from a peer with cached
 * records replays them (TTL 120); an empty Service Response sends a goodbye
 * (TTL 0) and clears the cache. Our own records go out the same way, with
 * the AirDrop bits and a new update indicator in the Service Parameters TLV,
 * which is what makes macOS take them; withdrawing clears the bits.
 */
#include "mdns_bridge.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "core.h"
#include "log.h"
#include "netutils.h"

#define MAX_PEERS 16
#define MAX_PTR 10
#define NAME_MAX_LEN 256
#define TXT_MAX 512
#define TTL 120

#define DNS_A 1
#define DNS_PTR 12
#define DNS_TXT 16
#define DNS_AAAA 28
#define DNS_SRV 33
#define DNS_CLASS_IN_FLUSH 0x8001

/* AWDL name compression dictionary, indexed by (pointer - 0xC000). Index 0
 * is the record's own name (Apple devices end PTR targets with it). */
static const char *const dictionary[] = {
	NULL, "_airplay._tcp.local", "_airplay._udp.local", "_airplay",
	"_raop._tcp.local", "_raop._udp.local", "_raop",
	"_airdrop._tcp.local", "_airdrop._udp.local", "_airdrop",
	"_tcp.local", "_udp.local", "local", "ip6.arpa", "ip4.arpa",
};

struct records {
	bool used;
	bool pending;  /* replay after the current frame */
	bool goodbye;  /* empty service response seen in the current frame */
	struct ether_addr addr;
	bool has_txt, has_srv, has_aaaa;
	char txt_name[NAME_MAX_LEN];
	uint8_t txt[TXT_MAX];
	uint16_t txt_len;
	char srv_name[NAME_MAX_LEN];
	uint16_t priority, weight, port;
	char srv_target[NAME_MAX_LEN];
	char ptr_name[NAME_MAX_LEN];
	char ptr_target[MAX_PTR][NAME_MAX_LEN];
	int ptr_count;
	char aaaa_name[NAME_MAX_LEN];
	struct in6_addr aaaa;
};

static struct records peers[MAX_PEERS];

static struct records *lookup(const struct ether_addr *addr, bool create) {
	struct records *free_slot = NULL;
	for (int i = 0; i < MAX_PEERS; i++) {
		if (peers[i].used && !memcmp(&peers[i].addr, addr, sizeof(*addr)))
			return &peers[i];
		if (!peers[i].used && !free_slot)
			free_slot = &peers[i];
	}
	if (!create || !free_slot)
		return NULL;
	memset(free_slot, 0, sizeof(*free_slot));
	free_slot->used = true;
	free_slot->addr = *addr;
	return free_slot;
}

static bool has_records(const struct records *r) {
	return r->has_txt || r->has_srv || r->ptr_count;
}

static void clear_records(struct records *r) {
	struct ether_addr addr = r->addr;
	memset(r, 0, sizeof(*r));
	r->used = true;
	r->addr = addr;
}

/* Decodes an AWDL-compressed name at @off (@owner: the record name, for
 * 0xC000); returns bytes consumed or -1. */
static int decode_name(const uint8_t *data, int len, int off, char *out, const char *owner) {
	int pos = off, used = 0;
	out[0] = '\0';
	while (pos < len) {
		uint8_t b = data[pos];
		if ((b & 0xc0) == 0xc0) {
			if (pos + 1 >= len)
				return -1;
			unsigned index = ((b << 8) | data[pos + 1]) - 0xc000;
			if (index >= sizeof(dictionary) / sizeof(dictionary[0])) {
				log_debug("mdns bridge: unknown name reference 0x%04x", index + 0xc000);
				return -1;
			}
			const char *suffix = index ? dictionary[index] : owner;
			if (!suffix)
				return -1;
			int n = snprintf(out + used, NAME_MAX_LEN - used, "%s%s", used ? "." : "", suffix);
			if (n < 0 || used + n >= NAME_MAX_LEN)
				return -1;
			return pos + 2 - off;
		}
		if (b == 0)
			return pos + 1 - off;
		if (b > 63 || pos + 1 + b > len || used + b + 2 >= NAME_MAX_LEN)
			return -1;
		if (used)
			out[used++] = '.';
		memcpy(out + used, data + pos + 1, b);
		used += b;
		out[used] = '\0';
		pos += 1 + b;
	}
	return pos - off;
}

static void own_reset(void);

void bridge_reset(void) {
	memset(peers, 0, sizeof(peers));
	own_reset();
}

void bridge_service_response(struct awdl_peer *peer, const struct buf *val) {
	const uint8_t *data = buf_data(val);
	int len = buf_len(val);
	struct records *r = lookup(&peer->addr, true);
	char name[NAME_MAX_LEN];
	if (!r)
		return;
	if (len == 0) {
		r->goodbye = true;
		return;
	}
	if (len < 6)
		return;
	int name_len = data[0] | data[1] << 8;
	if (name_len < 2 || name_len + 2 > len) {
		log_debug("mdns bridge: bad name length %d (tlv %d)", name_len, len);
		return;
	}
	int n = decode_name(data, len, 2, name, NULL);
	if (n < 0 || 2 + n + 5 > len) {
		log_debug("mdns bridge: undecodable name (tlv %d: %02x %02x %02x %02x %02x %02x)", len,
		          data[2], data[3], data[4], data[5], len > 6 ? data[6] : 0, len > 7 ? data[7] : 0);
		return;
	}
	int pos = 2 + n;
	uint8_t type = data[pos];
	int data_len = data[pos + 1] | data[pos + 2] << 8;
	pos += 5; /* type, data length, unknown */
	if (pos + data_len > len)
		data_len = len - pos;
	log_debug("mdns bridge: service response %s type %u len %d from %s", name, type, data_len,
	          ether_ntoa(&r->addr));
	if (!strstr(name, "airdrop"))
		return;
	const uint8_t *rdata = data + pos;

	switch (type) {
		case DNS_PTR: {
			int off = 0;
			strncpy(r->ptr_name, name, NAME_MAX_LEN - 1);
			r->ptr_count = 0;
			while (off < data_len && r->ptr_count < MAX_PTR) {
				int m = decode_name(rdata, data_len, off, r->ptr_target[r->ptr_count], name);
				if (m <= 0)
					break;
				r->ptr_count++;
				off += m;
			}
			break;
		}
		case DNS_SRV:
			if (data_len < 6)
				return;
			r->priority = rdata[0] << 8 | rdata[1];
			r->weight = rdata[2] << 8 | rdata[3];
			r->port = rdata[4] << 8 | rdata[5];
			strncpy(r->srv_name, name, NAME_MAX_LEN - 1);
			if (decode_name(rdata, data_len, 6, r->srv_target, name) <= 0)
				strncpy(r->srv_target, name, NAME_MAX_LEN - 1);
			r->has_srv = true;
			/* The target host is reached at the peer's AWDL link-local address. */
			strncpy(r->aaaa_name, r->srv_target, NAME_MAX_LEN - 1);
			rfc4291_addr(&r->addr, &r->aaaa);
			r->has_aaaa = true;
			break;
		case DNS_TXT:
			if (data_len > TXT_MAX)
				return;
			memcpy(r->txt, rdata, data_len);
			r->txt_len = data_len;
			strncpy(r->txt_name, name, NAME_MAX_LEN - 1);
			r->has_txt = true;
			break;
		default:
			return;
	}
	log_debug("mdns bridge: %s type %u from %s", name, type, ether_ntoa(&r->addr));
}

/* --- mDNS packet construction --- */

struct packet {
	uint8_t buf[1500];
	int len;
	bool overflow;
};

static void put(struct packet *p, const void *data, int n) {
	if (p->len + n > (int) sizeof(p->buf)) {
		p->overflow = true;
		return;
	}
	memcpy(p->buf + p->len, data, n);
	p->len += n;
}

static void put16(struct packet *p, uint16_t v) {
	uint8_t b[2] = {v >> 8, v & 0xff};
	put(p, b, 2);
}

static void put32(struct packet *p, uint32_t v) {
	put16(p, v >> 16);
	put16(p, v & 0xffff);
}

static void put_name(struct packet *p, const char *name) {
	const char *label = name;
	while (*label) {
		const char *dot = strchr(label, '.');
		int n = dot ? (int) (dot - label) : (int) strlen(label);
		uint8_t len = n;
		put(p, &len, 1);
		put(p, label, n);
		label += n;
		if (*label == '.')
			label++;
	}
	put(p, "", 1);
}

/* Record header; returns the offset of the RDLENGTH field. */
static int put_rr(struct packet *p, const char *name, uint16_t type, uint32_t ttl) {
	put_name(p, name);
	put16(p, type);
	put16(p, DNS_CLASS_IN_FLUSH);
	put32(p, ttl);
	int at = p->len;
	put16(p, 0);
	return at;
}

static void end_rr(struct packet *p, int at) {
	int n = p->len - at - 2;
	if (!p->overflow) {
		p->buf[at] = n >> 8;
		p->buf[at + 1] = n & 0xff;
	}
}

static uint16_t udp6_checksum(const struct in6_addr *src, const struct in6_addr *dst, const uint8_t *udp, int len) {
	uint32_t sum = 0;
	for (int i = 0; i < 16; i += 2) {
		sum += src->s6_addr[i] << 8 | src->s6_addr[i + 1];
		sum += dst->s6_addr[i] << 8 | dst->s6_addr[i + 1];
	}
	sum += len;
	sum += 17; /* next header: UDP */
	for (int i = 0; i + 1 < len; i += 2)
		sum += udp[i] << 8 | udp[i + 1];
	if (len & 1)
		sum += udp[len - 1] << 8;
	while (sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	uint16_t c = ~sum;
	return c ? c : 0xffff;
}

static void send_records(const struct io_state *io, const struct records *r, uint32_t ttl) {
	static const uint8_t mcast_mac[6] = {0x33, 0x33, 0x00, 0x00, 0x00, 0xfb};
	struct in6_addr src, dst = {{{0xff, 0x02, [15] = 0xfb}}};
	struct packet p = {.len = 0};
	int answers = r->has_txt + r->has_srv + r->ptr_count;
	int additional = r->has_aaaa;

	rfc4291_addr(&r->addr, &src);
	/* Ethernet */
	put(&p, mcast_mac, 6);
	put(&p, &r->addr, 6);
	put16(&p, 0x86dd);
	/* IPv6: version 6, payload length filled in below, UDP, hop limit 255 */
	int ip = p.len;
	put32(&p, 0x60000000);
	put16(&p, 0);
	uint8_t nh_hop[2] = {17, 255};
	put(&p, nh_hop, 2);
	put(&p, &src, 16);
	put(&p, &dst, 16);
	/* UDP */
	int udp = p.len;
	put16(&p, 5353);
	put16(&p, 5353);
	put16(&p, 0);
	put16(&p, 0);
	/* DNS: authoritative response */
	put16(&p, 0);
	put16(&p, 0x8400);
	put16(&p, 0);
	put16(&p, answers);
	put16(&p, 0);
	put16(&p, additional);
	int at;
	if (r->has_txt) {
		at = put_rr(&p, r->txt_name, DNS_TXT, ttl);
		put(&p, r->txt, r->txt_len);
		end_rr(&p, at);
	}
	if (r->has_srv) {
		at = put_rr(&p, r->srv_name, DNS_SRV, ttl);
		put16(&p, r->priority);
		put16(&p, r->weight);
		put16(&p, r->port);
		put_name(&p, r->srv_target);
		end_rr(&p, at);
	}
	for (int i = 0; i < r->ptr_count; i++) {
		at = put_rr(&p, r->ptr_name, DNS_PTR, ttl);
		put_name(&p, r->ptr_target[i]);
		end_rr(&p, at);
	}
	if (r->has_aaaa) {
		at = put_rr(&p, r->aaaa_name, DNS_AAAA, ttl);
		put(&p, &r->aaaa, 16);
		end_rr(&p, at);
	}
	if (p.overflow) {
		log_warn("mdns bridge: records of %s exceed one packet", ether_ntoa(&r->addr));
		return;
	}
	int udp_len = p.len - udp;
	p.buf[ip + 4] = udp_len >> 8;
	p.buf[ip + 5] = udp_len & 0xff;
	p.buf[udp + 4] = udp_len >> 8;
	p.buf[udp + 5] = udp_len & 0xff;
	uint16_t sum = udp6_checksum(&src, &dst, p.buf + udp, udp_len);
	p.buf[udp + 6] = sum >> 8;
	p.buf[udp + 7] = sum & 0xff;
	host_send(io, p.buf, p.len);
}

void bridge_flush(const struct io_state *io) {
	for (int i = 0; i < MAX_PEERS; i++) {
		struct records *r = &peers[i];
		if (!r->used)
			continue;
		if (r->goodbye) {
			if (has_records(r)) {
				log_info("mdns bridge: %s stopped advertising, sending goodbye", ether_ntoa(&r->addr));
				send_records(io, r, 0);
				clear_records(r);
			}
			r->goodbye = false;
		} else if (r->pending && has_records(r)) {
			send_records(io, r, TTL);
		}
		r->pending = false;
	}
}

/* Marks @addr's records for replay after the frame being processed. */
void bridge_frame_from(const struct ether_addr *addr) {
	struct records *r = lookup(addr, false);
	if (r)
		r->pending = true;
}

void bridge_peer_removed(const struct ether_addr *addr) {
	struct records *r = lookup(addr, false);
	if (r)
		r->used = false;
}

/* --- Own records: host mDNS -> our Service Response TLVs --- */

/* AWDL name compression codes for the transmit side (stock library table). */
static const struct {
	const char *suffix;
	uint16_t code;
} compression[] = {
	{"_airplay._tcp.local", 0xc001}, {"_airplay._udp.local", 0xc002},
	{"_raop._tcp.local", 0xc004},    {"_raop._udp.local", 0xc005},
	{"_airdrop._tcp.local", 0xc007}, {"_airdrop._udp.local", 0xc008},
	{"_tcp.local", 0xc00a},          {"_udp.local", 0xc00b},
	{"local", 0xc00c},
};

static struct {
	bool has_txt, has_srv, has_ptr;
	bool advertised; /* records went out in a TLV; withdraw them when they go */
	uint16_t sui;    /* service update indicator, bumped on every change */
	char txt_name[NAME_MAX_LEN];
	uint8_t txt[TXT_MAX];
	uint16_t txt_len;
	char srv_name[NAME_MAX_LEN];
	uint16_t priority, weight, port;
	char srv_target[NAME_MAX_LEN];
	char ptr_name[NAME_MAX_LEN];
	char ptr_target[NAME_MAX_LEN];
} own;

/* Labels of @name, ending in a dictionary code when a suffix matches. */
static int encode_compressed(const char *name, uint8_t *out, int room) {
	int len = strlen(name), used = 0, prefix = len;
	uint16_t code = 0;
	for (unsigned i = 0; i < sizeof(compression) / sizeof(compression[0]); i++) {
		int n = strlen(compression[i].suffix);
		if (n <= len && !strcmp(name + len - n, compression[i].suffix) &&
		    (n == len || name[len - n - 1] == '.')) {
			prefix = n == len ? 0 : len - n - 1;
			code = compression[i].code;
			break;
		}
	}
	for (int pos = 0; pos < prefix;) {
		const char *dot = memchr(name + pos, '.', prefix - pos);
		int n = dot ? (int) (dot - (name + pos)) : prefix - pos;
		if (n > 63 || used + 1 + n >= room)
			return -1;
		out[used++] = n;
		memcpy(out + used, name + pos, n);
		used += n;
		pos += n + 1;
	}
	if (code) {
		if (used + 2 > room)
			return -1;
		out[used++] = code >> 8;
		out[used++] = code & 0xff;
	} else {
		if (used + 1 > room)
			return -1;
		out[used++] = 0;
	}
	return used;
}

/* Service Response TLV: type 2, le16 length, le16 (name length + 1), name,
 * u8 type, le16 data length, 2 zero bytes, data. */
static int put_service_tlv(uint8_t *out, int room, const char *name, uint8_t type,
                           const uint8_t *data, int data_len) {
	uint8_t enc[NAME_MAX_LEN];
	int n = encode_compressed(name, enc, sizeof(enc));
	int value = 2 + n + 5 + data_len;
	if (n < 0 || 3 + value > room)
		return 0;
	out[0] = 2;
	out[1] = value & 0xff;
	out[2] = value >> 8;
	out[3] = (n + 1) & 0xff;
	out[4] = (n + 1) >> 8;
	memcpy(out + 5, enc, n);
	out[5 + n] = type;
	out[6 + n] = data_len & 0xff;
	out[7 + n] = data_len >> 8;
	out[8 + n] = 0;
	out[9 + n] = 0;
	memcpy(out + 10 + n, data, data_len);
	return 3 + value;
}

int bridge_append_tlvs(uint8_t *out, int room) {
	int used = 0;
	uint8_t data[NAME_MAX_LEN + 6];
	if (own.has_txt && own.txt_len)
		used += put_service_tlv(out + used, room - used, own.txt_name, DNS_TXT, own.txt, own.txt_len);
	if (own.has_srv) {
		data[0] = own.priority >> 8;
		data[1] = own.priority & 0xff;
		data[2] = own.weight >> 8;
		data[3] = own.weight & 0xff;
		data[4] = own.port >> 8;
		data[5] = own.port & 0xff;
		int n = encode_compressed(own.srv_target, data + 6, sizeof(data) - 6);
		used += put_service_tlv(out + used, room - used, own.srv_name, DNS_SRV, data, 6 + (n > 0 ? n : 0));
	}
	if (own.has_ptr) {
		/* As Apple devices: the instance label, then 0xC000 for the record name. */
		int plen = strlen(own.ptr_target), olen = strlen(own.ptr_name), n = -1;
		if (plen > olen + 1 && own.ptr_target[plen - olen - 1] == '.' &&
		    !strcmp(own.ptr_target + plen - olen, own.ptr_name) && plen - olen - 1 <= 63) {
			n = plen - olen - 1;
			data[0] = n;
			memcpy(data + 1, own.ptr_target, n);
			data[n + 1] = 0xc0;
			data[n + 2] = 0x00;
			n += 3;
		} else {
			n = encode_compressed(own.ptr_target, data, sizeof(data));
		}
		if (n > 0)
			used += put_service_tlv(out + used, room - used, own.ptr_name, DNS_PTR, data, n);
	}
	if (used)
		own.advertised = true;
	return used;
}

/* Bloom filter bits (i * 8 + j) of the AirDrop service type in the Service
 * Parameters TLV, as iPhones advertise _airdrop._tcp. */
#define AIRDROP_BLOOM_A 158
#define AIRDROP_BLOOM_B 226

bool bridge_no_bloom; /* research: debug.miairdrop.xos_nobloom=1 */

int bridge_service_params(uint8_t *out) {
	/* 3 unknown bytes, le16 SUI, le32 mask of non-zero filter bytes, those
	 * bytes in mask order. */
	/* Only a complete set: macOS builds its discovery result from the first
	 * records it takes and AirDrop needs the TXT record before it connects. */
	bool airdrop = own.has_ptr && own.has_srv && own.has_txt && core_awdl_ready() && !bridge_no_bloom;
	static bool advertised_airdrop;
	if (airdrop != advertised_airdrop) {
		advertised_airdrop = airdrop;
		own.sui++;
	}
	uint32_t mask = airdrop ? 1u << (AIRDROP_BLOOM_A / 8) | 1u << (AIRDROP_BLOOM_B / 8) : 0;
	int n = 0;
	out[n++] = 0;
	out[n++] = 0;
	out[n++] = 0;
	out[n++] = own.sui & 0xff;
	out[n++] = own.sui >> 8;
	out[n++] = mask & 0xff;
	out[n++] = mask >> 8 & 0xff;
	out[n++] = mask >> 16 & 0xff;
	out[n++] = mask >> 24;
	if (airdrop) {
		out[n++] = 1u << (AIRDROP_BLOOM_A % 8);
		out[n++] = 1u << (AIRDROP_BLOOM_B % 8);
	}
	return n;
}

bool bridge_withdraw(void) {
	if (own.has_txt || own.has_srv || own.has_ptr)
		own.sui++;
	own.has_txt = own.has_srv = own.has_ptr = false;
	return own.advertised;
}

/* Standard DNS name with compression pointers; returns the next offset or -1. */
static int dns_name(const uint8_t *msg, int len, int off, char *out) {
	int used = 0, next = -1, hops = 0;
	out[0] = '\0';
	while (off < len) {
		uint8_t b = msg[off];
		if ((b & 0xc0) == 0xc0) {
			if (off + 1 >= len || ++hops > 16)
				return -1;
			if (next < 0)
				next = off + 2;
			off = ((b & 0x3f) << 8) | msg[off + 1];
			continue;
		}
		if (b == 0)
			return next >= 0 ? next : off + 1;
		if (b > 63 || off + 1 + b > len || used + b + 2 >= NAME_MAX_LEN)
			return -1;
		if (used)
			out[used++] = '.';
		memcpy(out + used, msg + off + 1, b);
		used += b;
		out[used] = '\0';
		off += 1 + b;
	}
	return -1;
}

/* Our TXT value outlives a session (and, in TXT_CACHE_FILE, a reboot): it does
 * not depend on the instance name, and a probe (which carries no TXT) can then
 * publish a complete set at once. */
#define TXT_CACHE_FILE "/data/adb/miairdrop/xos_txt"
static struct {
	uint8_t txt[TXT_MAX];
	uint16_t len;
	bool valid, loaded;
} txt_cache;

static void txt_cache_load(void) {
	if (txt_cache.loaded)
		return;
	txt_cache.loaded = true;
	FILE *f = fopen(TXT_CACHE_FILE, "rb");
	if (!f)
		return;
	size_t n = fread(txt_cache.txt, 1, sizeof(txt_cache.txt), f);
	fclose(f);
	if (n > 0) {
		txt_cache.len = n;
		txt_cache.valid = true;
	}
}

static void txt_cache_store(const uint8_t *txt, int len) {
	if (txt_cache.valid && txt_cache.len == len && !memcmp(txt_cache.txt, txt, len))
		return;
	memcpy(txt_cache.txt, txt, len);
	txt_cache.len = len;
	txt_cache.valid = true;
	mkdir("/data/adb/miairdrop", 0700);
	FILE *f = fopen(TXT_CACHE_FILE ".tmp", "wb");
	if (!f)
		return;
	bool ok = fwrite(txt, 1, len, f) == (size_t) len;
	ok = fclose(f) == 0 && ok;
	if (ok)
		rename(TXT_CACHE_FILE ".tmp", TXT_CACHE_FILE);
}

/* Hash of what peers see of our records (not the indicator itself). */
static uint32_t own_hash(void) {
	uint32_t h = 2166136261u;
	const uint8_t *b = (const uint8_t *) &own;
	size_t skip = offsetof(__typeof__(own), sui), end = sizeof(own);
	for (size_t i = 0; i < end; i++) {
		if (i >= skip && i < skip + sizeof(own.sui))
			continue;
		if (i == offsetof(__typeof__(own), advertised))
			continue;
		h = (h ^ b[i]) * 16777619u;
	}
	return h;
}

void bridge_host_packet(const uint8_t *frame, int len) {
	/* Ethernet + IPv6 + UDP to port 5353 */
	if (len < 14 + 40 + 8 + 12 || frame[12] != 0x86 || frame[13] != 0xdd || frame[14 + 6] != 17)
		return;
	const uint8_t *udp = frame + 14 + 40;
	if ((udp[2] << 8 | udp[3]) != 5353)
		return;
	const uint8_t *msg = udp + 8;
	int mlen = len - (14 + 40 + 8);
	/* Responses (announcements), and probes: a probe's authority section
	 * already holds the SRV and TXT records about a second before they are
	 * announced. A query's answers are known answers about other devices. */
	bool probe = !(msg[2] & 0x80);
	int qd = msg[4] << 8 | msg[5];
	int an = msg[6] << 8 | msg[7], ns = msg[8] << 8 | msg[9], ar = msg[10] << 8 | msg[11];
	if (probe && !ns)
		return;
	int rr = probe ? ns : an + ns + ar;
	int off = 12;
	char name[NAME_MAX_LEN];
	for (int i = 0; i < qd && off >= 0; i++) {
		off = dns_name(msg, mlen, off, name);
		if (off >= 0)
			off += 4;
	}
	for (int i = 0; probe && i < an && off >= 0 && off + 10 <= mlen; i++) {
		off = dns_name(msg, mlen, off, name);
		if (off < 0 || off + 10 > mlen)
			return;
		off += 10 + (msg[off + 8] << 8 | msg[off + 9]);
	}
	bool changed = false;
	uint32_t before = own_hash();
	for (int i = 0; i < rr && off >= 0 && off < mlen; i++) {
		off = dns_name(msg, mlen, off, name);
		if (off < 0 || off + 10 > mlen)
			return;
		uint16_t type = msg[off] << 8 | msg[off + 1];
		uint32_t ttl = (uint32_t) msg[off + 4] << 24 | msg[off + 5] << 16 | msg[off + 6] << 8 | msg[off + 7];
		int rdlen = msg[off + 8] << 8 | msg[off + 9];
		int rd = off + 10;
		off = rd + rdlen;
		if (off > mlen)
			return;
		if (!strstr(name, "_airdrop._tcp.local"))
			continue;
		if (type == DNS_PTR) {
			if (ttl == 0) {
				own.has_ptr = false;
			} else if (dns_name(msg, mlen, rd, own.ptr_target) > 0) {
				strncpy(own.ptr_name, name, NAME_MAX_LEN - 1);
				own.has_ptr = true;
			}
			changed = true;
		} else if (type == DNS_SRV && rdlen >= 6) {
			if (ttl == 0) {
				own.has_srv = false;
			} else {
				own.priority = msg[rd] << 8 | msg[rd + 1];
				own.weight = msg[rd + 2] << 8 | msg[rd + 3];
				own.port = msg[rd + 4] << 8 | msg[rd + 5];
				dns_name(msg, mlen, rd + 6, own.srv_target);
				/* macOS matches the host to its AWDL datapath case-sensitively,
				 * against a lowercased name. */
				for (char *c = own.srv_target; *c; c++)
					if (*c >= 'A' && *c <= 'Z')
						*c += 'a' - 'A';
				strncpy(own.srv_name, name, NAME_MAX_LEN - 1);
				own.has_srv = true;
				const char *type = strchr(name, '.');
				if (probe && type) {
					/* Probes carry no PTR: it follows from the instance name. */
					strncpy(own.ptr_name, type + 1, NAME_MAX_LEN - 1);
					strncpy(own.ptr_target, name, NAME_MAX_LEN - 1);
					own.has_ptr = true;
					txt_cache_load();
					if (!own.has_txt && txt_cache.valid) {
						memcpy(own.txt, txt_cache.txt, txt_cache.len);
						own.txt_len = txt_cache.len;
						memset(own.txt_name, 0, sizeof(own.txt_name));
						strncpy(own.txt_name, name, NAME_MAX_LEN - 1);
						own.has_txt = true;
					}
				}
			}
			changed = true;
		} else if (type == DNS_TXT && rdlen <= TXT_MAX) {
			if (ttl == 0) {
				own.has_txt = false;
			} else {
				memcpy(own.txt, msg + rd, rdlen);
				own.txt_len = rdlen;
				memset(own.txt_name, 0, sizeof(own.txt_name));
				strncpy(own.txt_name, name, NAME_MAX_LEN - 1);
				own.has_txt = true;
				txt_cache_store(msg + rd, rdlen);
			}
			changed = true;
		}
	}
	if (changed) {
		uint32_t now = own_hash();
		if (now == before)
			return;
		own.sui++;
	}
	if (changed)
		log_info("mdns bridge: own AirDrop records ptr=%d srv=%d (port %u) txt=%d%s", own.has_ptr,
		         own.has_srv, own.port, own.has_txt,
		         !own.has_ptr && !own.has_srv && !own.has_txt && own.advertised ? ", withdrawing" : "");
}

static void own_reset(void) {
	uint16_t sui = own.sui;
	memset(&own, 0, sizeof(own));
	/* A new session continues the indicator, so peers see a change. */
	own.sui = sui + 1;
}

int bridge_own_goodbye(uint8_t *out, int room, const struct ether_addr *self,
                       const struct ether_addr *peer) {
	static const uint8_t mcast_mac[6] = {0x33, 0x33, 0x00, 0x00, 0x00, 0xfb};
	struct in6_addr src, dst = {{{0xff, 0x02, [15] = 0xfb}}};
	struct packet p = {.len = 0};
	bool aaaa = own.has_srv && own.srv_target[0];
	int answers = own.has_txt + own.has_srv + own.has_ptr + aaaa;
	if (!answers)
		return 0;
	rfc4291_addr(self, &src);
	if (peer)
		rfc4291_addr(peer, &dst);
	put(&p, peer ? (const void *) peer : mcast_mac, 6);
	put(&p, self, 6);
	put16(&p, 0x86dd);
	int ip = p.len;
	put32(&p, 0x60000000);
	put16(&p, 0);
	uint8_t nh_hop[2] = {17, 255};
	put(&p, nh_hop, 2);
	put(&p, &src, 16);
	put(&p, &dst, 16);
	int udp = p.len;
	put16(&p, 5353);
	put16(&p, 5353);
	put16(&p, 0);
	put16(&p, 0);
	put16(&p, 0);
	put16(&p, 0x8400);
	put16(&p, 0);
	put16(&p, answers);
	put16(&p, 0);
	put16(&p, 0);
	int at;
	if (own.has_ptr) {
		/* Shared record: no cache-flush bit. */
		put_name(&p, own.ptr_name);
		put16(&p, DNS_PTR);
		put16(&p, 1);
		put32(&p, 0);
		at = p.len;
		put16(&p, 0);
		put_name(&p, own.ptr_target);
		end_rr(&p, at);
	}
	if (own.has_srv) {
		at = put_rr(&p, own.srv_name, DNS_SRV, 0);
		put16(&p, own.priority);
		put16(&p, own.weight);
		put16(&p, own.port);
		put_name(&p, own.srv_target);
		end_rr(&p, at);
	}
	if (own.has_txt) {
		at = put_rr(&p, own.txt_name, DNS_TXT, 0);
		put(&p, own.txt, own.txt_len);
		end_rr(&p, at);
	}
	if (aaaa) {
		/* The host name stays across sessions but this address does not (the
		 * driver picks a new MAC each session): peers must not reuse it. */
		at = put_rr(&p, own.srv_target, DNS_AAAA, 0);
		put(&p, &src, 16);
		end_rr(&p, at);
	}
	if (p.overflow || p.len > room)
		return 0;
	int udp_len = p.len - udp;
	p.buf[ip + 4] = udp_len >> 8;
	p.buf[ip + 5] = udp_len & 0xff;
	p.buf[udp + 4] = udp_len >> 8;
	p.buf[udp + 5] = udp_len & 0xff;
	uint16_t sum = udp6_checksum(&src, &dst, p.buf + udp, udp_len);
	p.buf[udp + 6] = sum >> 8;
	p.buf[udp + 7] = sum & 0xff;
	memcpy(out, p.buf, p.len);
	return p.len;
}
