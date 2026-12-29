/* The network stack: Ethernet, ARP, IPv4, ICMP (ping), UDP, a DHCP client
   (to get an address) and a DNS client (to look up names). TCP is in tcp.c.

   A kernel task, "net", checks the card every 10 ms, handles what arrived
   and runs the timers. The state is only touched with interrupts off, so the
   task and programs' system calls never see it half changed. Everything that
   arrives is untrusted: each length is checked before it is used. */
#include "e1000.h"
#include "io.h"
#include "kstring.h"
#include "net.h"
#include "netlow.h"
#include "task.h"
#include "timer.h"

#define BROADCAST 0xFFFFFFFFu

enum { ETH = 14, IP = 20, ICMP = 1, UDP = 17 };
enum { DHCP_CLIENT = 68, DHCP_SERVER = 67, DNS_PORT = 0xD5D5, PING_ID = 0x5944 };
enum { DHCP_START, DHCP_DISCOVERING, DHCP_REQUESTING, DHCP_BOUND };
enum { ARP_ENTRIES = 8 };

static struct {
    uint8_t card, mac[6];
    uint32_t ip, mask, gateway, dns;

    struct { uint32_t ip; uint8_t mac[6]; } arp[ARP_ENTRIES];
    unsigned arp_next;
    uint32_t arp_asked, arp_asked_at; /* the last request, to not flood */

    uint16_t ip_id;
    uint32_t frame_length; /* of the packet being built */

    uint32_t dhcp_xid, dhcp_offer, dhcp_server, dhcp_sent;
    int dhcp_state;

    uint16_t ping_sequence;
    uint32_t ping_sent, ping_round_trip; /* + 1; 0 = no reply yet */

    uint16_t dns_id;
    int dns_busy, dns_done;
    uint32_t dns_answer; /* 0: the name doesn't exist */
} net;

/* ---- bytes --------------------------------------------------------------- */

uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

uint32_t get32(const uint8_t *p)
{
    return (uint32_t)get16(p) << 16 | get16(p + 2);
}

void put16(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

void put32(uint8_t *p, uint32_t value)
{
    put16(p, value >> 16);
    put16(p + 2, value);
}

/* The ones' complement of the ones' complement sum of 16-bit words. */
uint16_t net_checksum(const uint8_t *data, uint32_t length, uint32_t sum)
{
    for (uint32_t i = 0; i < length; i += 2)
        sum += (uint32_t)data[i] << 8 | (i + 1 < length ? data[i + 1] : 0);
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

uint32_t net_pseudo_sum(uint32_t src, uint32_t dst, uint32_t protocol, uint32_t length)
{
    return (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + protocol + length;
}

uint32_t net_our_ip(void)
{
    return net.ip;
}

/* ---- sending ------------------------------------------------------------- */

/* Fills in an Ethernet header; returns where the `length` bytes after it go. */
static uint8_t *frame_begin(const uint8_t to[6], uint32_t kind, uint32_t length)
{
    uint8_t *buffer = net.card ? e1000_send_buffer() : 0;
    if (!buffer)
        return 0;
    memcpy(buffer, to, 6);
    memcpy(buffer + 6, net.mac, 6);
    put16(buffer + 12, kind);
    net.frame_length = ETH + length;
    return buffer + ETH;
}

static const uint8_t *arp_lookup(uint32_t ip)
{
    for (unsigned i = 0; i < ARP_ENTRIES; i++) {
        if (ip && net.arp[i].ip == ip)
            return net.arp[i].mac;
    }
    return 0;
}

static void arp_learn(uint32_t ip, const uint8_t mac[6])
{
    if (!ip)
        return;
    unsigned i = 0;
    while (i < ARP_ENTRIES && net.arp[i].ip != ip)
        i++;
    if (i == ARP_ENTRIES) {
        i = net.arp_next;
        net.arp_next = (i + 1) % ARP_ENTRIES;
    }
    net.arp[i].ip = ip;
    memcpy(net.arp[i].mac, mac, 6);
}

static const uint8_t everyone[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static void arp_send(uint8_t op, const uint8_t to_mac[6], uint32_t to_ip)
{
    static const uint8_t start[7] = { 0, 1, 8, 0, 6, 4, 0 }; /* Ethernet, IPv4 */
    uint8_t *p = frame_begin(op == 1 ? everyone : to_mac, 0x0806, 28);
    if (!p)
        return;
    memcpy(p, start, 7);
    p[7] = op;
    memcpy(p + 8, net.mac, 6);
    put32(p + 14, net.ip);
    memcpy(p + 18, to_mac, 6);
    put32(p + 24, to_ip);
    e1000_send(net.frame_length);
}

/* Asks who has `ip` (at most once every 200 ms for the same address). */
static void arp_ask(uint32_t ip)
{
    static const uint8_t unknown[6];
    uint32_t t = timer_milliseconds();
    if (net.arp_asked == ip && t - net.arp_asked_at <= 200)
        return;
    net.arp_asked = ip;
    net.arp_asked_at = t;
    arp_send(1, unknown, ip);
}

uint8_t *net_ip_begin(uint32_t dst, uint8_t protocol, uint32_t length)
{
    const uint8_t *to = everyone;
    if (dst != BROADCAST) {
        uint32_t hop = (dst ^ net.ip) & net.mask ? net.gateway : dst;
        to = arp_lookup(hop);
        if (!to) {
            arp_ask(hop);
            return 0;
        }
    }
    uint8_t *p = frame_begin(to, 0x0800, IP + length);
    if (!p)
        return 0;
    memset(p, 0, IP);
    p[0] = 0x45;
    put16(p + 2, IP + length);
    put16(p + 4, ++net.ip_id);
    p[6] = 0x40; /* don't fragment */
    p[8] = 64;   /* time to live */
    p[9] = protocol;
    put32(p + 12, net.ip);
    put32(p + 16, dst);
    put16(p + 10, net_checksum(p, IP, 0));
    return p + IP;
}

void net_ip_send(void)
{
    e1000_send(net.frame_length);
}

static uint8_t *udp_begin(uint32_t dst, uint32_t src_port, uint32_t dst_port, uint32_t length)
{
    uint8_t *p = net_ip_begin(dst, UDP, 8 + length);
    if (!p)
        return 0;
    put16(p, src_port);
    put16(p + 2, dst_port);
    put16(p + 4, 8 + length);
    put16(p + 6, 0);
    return p + 8;
}

static void udp_send(uint8_t *body, uint32_t dst, uint32_t length)
{
    uint8_t *p = body - 8;
    uint16_t sum = net_checksum(p, 8 + length, net_pseudo_sum(net.ip, dst, UDP, 8 + length));
    put16(p + 6, sum ? sum : 0xFFFF);
    net_ip_send();
}

/* ---- DHCP: asking the network for an address ------------------------------ */

static void dhcp_send(uint8_t kind) /* 1 discover, 3 request */
{
    static const uint8_t options[] = { 99, 130, 83, 99, 53, 1, 0, 55, 3, 1, 3, 6 }; /* magic, type, want: mask, router, DNS */
    net.dhcp_sent = timer_milliseconds();
    uint8_t *p = udp_begin(BROADCAST, DHCP_CLIENT, DHCP_SERVER, 300);
    if (!p)
        return;
    memset(p, 0, 300);
    p[0] = 1; /* a request, from an Ethernet address of 6 bytes */
    p[1] = 1;
    p[2] = 6;
    put32(p + 4, net.dhcp_xid);
    put16(p + 10, 0x8000); /* answer by broadcast: we have no address yet */
    memcpy(p + 28, net.mac, 6);
    uint8_t *o = p + 236;
    memcpy(o, options, sizeof options);
    o[6] = kind;
    o += sizeof options;
    if (kind == 3) {
        o[0] = 50;
        o[1] = 4;
        put32(o + 2, net.dhcp_offer);
        o[6] = 54;
        o[7] = 4;
        put32(o + 8, net.dhcp_server);
        o += 12;
    }
    *o = 255;
    udp_send(p, BROADCAST, 300);
}

static void dhcp_receive(const uint8_t *m, uint32_t length)
{
    if (length < 240 || m[0] != 2 || get32(m + 4) != net.dhcp_xid || get32(m + 236) != 0x63825363)
        return;
    uint32_t kind = 0, server = 0, mask = 0, router = 0, dns = 0;
    for (uint32_t o = 240; o + 1 < length && m[o] != 255;) {
        if (m[o] == 0) {
            o++;
            continue;
        }
        uint32_t size = m[o + 1];
        if (o + 2 + size > length)
            break;
        uint32_t first = size >= 4 ? get32(m + o + 2) : 0;
        switch (m[o]) {
        case 53: kind = size ? m[o + 2] : 0; break;
        case 54: server = first; break;
        case 1: mask = first; break;
        case 3: router = first; break;
        case 6: dns = first; break;
        default: break;
        }
        o += 2 + size;
    }
    uint32_t offered = get32(m + 16);
    if (kind == 2 && net.dhcp_state == DHCP_DISCOVERING) {
        net.dhcp_offer = offered;
        net.dhcp_server = server;
        net.dhcp_state = DHCP_REQUESTING;
        dhcp_send(3);
    } else if (kind == 5 && net.dhcp_state == DHCP_REQUESTING) {
        net.ip = offered;
        net.mask = mask;
        net.gateway = router;
        net.dns = dns;
        net.dhcp_state = DHCP_BOUND;
        arp_ask(router); /* most traffic goes through it */
    } else if (kind == 6) {
        net.dhcp_state = DHCP_START; /* refused: start again */
    }
}

/* ---- DNS: names to addresses ---------------------------------------------- */

static int dns_send(const char *name, uint32_t length)
{
    uint8_t *p = udp_begin(net.dns, DNS_PORT, 53, 12 + length + 2 + 4);
    if (!p)
        return 0;
    memset(p, 0, 12);
    put16(p, net.dns_id);
    p[2] = 1; /* recursion please */
    p[5] = 1; /* one question */
    /* each dot becomes the length of the label after it */
    uint8_t *size = p + 12, *o = size + 1;
    for (uint32_t i = 0; i < length; i++) {
        if (name[i] == '.') {
            *size = (uint8_t)(o - size - 1);
            size = o++;
        } else {
            *o++ = (uint8_t)name[i];
        }
    }
    *size = (uint8_t)(o - size - 1);
    memcpy(o, "\0\0\1\0\1", 5); /* end of name, type A, class IN */
    udp_send(p, net.dns, 12 + length + 2 + 4);
    return 1;
}

/* Where a name ends: labels, ending in 0 or a 2-byte pointer to another name. */
static uint32_t dns_skip(const uint8_t *m, uint32_t length, uint32_t o)
{
    while (o < length) {
        if (m[o] == 0)
            return o + 1;
        if ((m[o] & 0xC0) == 0xC0)
            return o + 2;
        o += 1u + m[o];
    }
    return length;
}

static void dns_receive(const uint8_t *m, uint32_t length)
{
    if (length < 12 || get16(m) != net.dns_id || !(m[2] & 0x80) || !net.dns_busy || net.dns_done)
        return;
    uint32_t o = 12, found = 0;
    for (uint32_t n = get16(m + 4); n && o < length; n--)
        o = dns_skip(m, length, o) + 4;
    for (uint32_t n = get16(m + 6); n; n--) {
        o = dns_skip(m, length, o);
        if (o + 10 > length)
            break;
        uint32_t size = get16(m + o + 8);
        if (get16(m + o) == 1 && size == 4 && o + 14 <= length) {
            found = get32(m + o + 10);
            break;
        }
        o += 10 + size;
    }
    net.dns_answer = found;
    net.dns_done = 1;
}

/* ---- receiving ------------------------------------------------------------ */

static void icmp_receive(uint32_t src, const uint8_t *m, uint32_t length)
{
    if (length < 8 || net_checksum(m, length, 0) != 0)
        return;
    if (m[0] == 8 && net.ip) {
        /* someone pings us: send the same thing back as a reply */
        if (length > NET_MTU - IP)
            return;
        uint8_t *p = net_ip_begin(src, ICMP, length);
        if (!p)
            return;
        memcpy(p, m, length);
        p[0] = 0;
        put16(p + 2, 0);
        put16(p + 2, net_checksum(p, length, 0));
        net_ip_send();
    } else if (m[0] == 0 && get16(m + 4) == PING_ID && get16(m + 6) == net.ping_sequence && !net.ping_round_trip) {
        net.ping_round_trip = timer_milliseconds() - net.ping_sent + 1;
    }
}

static void ip_receive(const uint8_t *p, uint32_t length)
{
    if (length < IP || p[0] >> 4 != 4)
        return;
    uint32_t header = (p[0] & 15u) * 4, total = get16(p + 2);
    uint32_t src = get32(p + 12), dst = get32(p + 16);
    if (total > length)
        total = length;
    int fragment = (get16(p + 6) & 0x3FFF) != 0;
    int for_us = dst == net.ip || dst == BROADCAST || !net.ip || dst == (net.ip | ~net.mask);
    if (header < IP || total < header || fragment || !for_us || net_checksum(p, header, 0) != 0)
        return;
    const uint8_t *data = p + header;
    uint32_t size = total - header;
    if (p[9] == ICMP) {
        icmp_receive(src, data, size);
    } else if (p[9] == PROTOCOL_TCP) {
        tcp_segment(src, data, size);
    } else if (p[9] == UDP && size >= 8) {
        uint32_t body = get16(data + 4);
        if (body > size)
            body = size;
        body = body < 8 ? 0 : body - 8;
        if (get16(data + 2) == DHCP_CLIENT)
            dhcp_receive(data + 8, body);
        else if (get16(data + 2) == DNS_PORT)
            dns_receive(data + 8, body);
    }
}

static void frame_receive(const uint8_t *frame, uint32_t length)
{
    if (length < ETH)
        return;
    const uint8_t *p = frame + ETH;
    length -= ETH;
    if (get16(frame + 12) == 0x0800) {
        ip_receive(p, length);
    } else if (get16(frame + 12) == 0x0806 && length >= 28) {
        arp_learn(get32(p + 14), p + 8);
        if (get16(p + 6) == 1 && net.ip && get32(p + 24) == net.ip)
            arp_send(2, p + 8, get32(p + 14));
    }
}

static void net_task(void)
{
    for (;;) {
        uint32_t flags = irq_save(), length = 0;
        for (int i = 0; i < 32; i++) {
            const uint8_t *frame = e1000_receive(&length);
            if (!frame)
                break;
            frame_receive(frame, length);
            e1000_received();
        }
        uint32_t t = timer_milliseconds();
        if (net.dhcp_state != DHCP_BOUND && (net.dhcp_state == DHCP_START || t - net.dhcp_sent > 3000)) {
            net.dhcp_xid = net.dhcp_xid * 1103515245u + (t | 1);
            net.dhcp_state = DHCP_DISCOVERING;
            dhcp_send(1);
        }
        tcp_timers();
        irq_restore(flags);
        task_sleep(10);
    }
}

/* ---- for the rest of the kernel (net.h) ----------------------------------- */

int net_start(uint8_t mac[6])
{
    if (!e1000_start(net.mac))
        return 0;
    net.card = 1;
    memcpy(mac, net.mac, 6);
    task_create("net", net_task);
    return 1;
}

void net_info(struct net_info *info)
{
    uint32_t flags = irq_save();
    info->ip = net.ip;
    info->mask = net.mask;
    info->gateway = net.gateway;
    info->dns = net.dns;
    memcpy(info->mac, net.mac, 6);
    info->card = net.card;
    info->configured = net.dhcp_state == DHCP_BOUND;
    irq_restore(flags);
}

/* "10.0.2.15": 1 and *ip set, or 0 if it isn't four numbers up to 255. */
static int parse_ip(const char *text, uint32_t length, uint32_t *ip)
{
    uint32_t result = 0, value = 0, digits = 0, parts = 0;
    for (uint32_t i = 0; i <= length; i++) {
        if (i == length || text[i] == '.') {
            if (!digits || digits > 3 || value > 255 || ++parts > 4)
                return 0;
            result = result << 8 | value;
            value = digits = 0;
        } else if (text[i] >= '0' && text[i] <= '9') {
            value = value * 10 + (uint32_t)(text[i] - '0');
            digits++;
        } else {
            return 0;
        }
    }
    *ip = result;
    return parts == 4;
}

static int valid_name(const char *name, uint32_t length)
{
    uint32_t label = 0;
    if (!length || length >= 250)
        return 0;
    for (uint32_t i = 0; i < length; i++) {
        char c = name[i];
        if (c == '.') {
            if (!label)
                return 0;
            label = 0;
        } else if (((c | 32) >= 'a' && (c | 32) <= 'z') || (c >= '0' && c <= '9') || c == '-') {
            if (++label > 63)
                return 0;
        } else {
            return 0;
        }
    }
    return label != 0;
}

int net_resolve(const char *name, uint32_t length, uint32_t *ip)
{
    if (parse_ip(name, length, ip))
        return 0;
    if (!valid_name(name, length))
        return -1;
    if (!net.card)
        return -2;

    uint32_t flags, start = timer_milliseconds();
    for (;;) { /* one question at a time */
        flags = irq_save();
        int ready = !net.dns_busy && net.dhcp_state == DHCP_BOUND;
        if (ready)
            net.dns_busy = 1;
        irq_restore(flags);
        if (ready)
            break;
        if (timer_milliseconds() - start >= 5000)
            return -2;
        task_sleep(10);
    }
    int done = 0;
    for (int attempt = 0; attempt < 3 && !done; attempt++) {
        flags = irq_save();
        start = timer_milliseconds();
        net.dns_id = (uint16_t)(net.dns_id + (start | 1));
        net.dns_done = 0;
        int sent = dns_send(name, length);
        irq_restore(flags);
        while (!done && timer_milliseconds() - start < 1500) {
            task_sleep(10);
            flags = irq_save();
            if (!sent) /* the router's address had to be found first */
                sent = dns_send(name, length);
            done = net.dns_done;
            irq_restore(flags);
        }
    }
    flags = irq_save();
    uint32_t answer = net.dns_answer;
    net.dns_busy = 0;
    irq_restore(flags);
    if (!done)
        return -2;
    if (!answer)
        return -1;
    *ip = answer;
    return 0;
}

int net_ping(uint32_t ip, uint32_t sequence, uint32_t timeout_ms)
{
    uint32_t start = timer_milliseconds();
    int sent = 0;
    for (;;) {
        uint32_t flags = irq_save(), t = timer_milliseconds(), round_trip = 0;
        if (net.dhcp_state != DHCP_BOUND) {
            /* wait for an address */
        } else if (!sent) {
            uint8_t *p = net_ip_begin(ip, ICMP, 8 + 32);
            if (p) {
                memset(p, 0, 8);
                p[0] = 8;
                put16(p + 4, PING_ID);
                put16(p + 6, sequence);
                for (int i = 0; i < 32; i++)
                    p[8 + i] = (uint8_t)('a' + i % 26);
                put16(p + 2, net_checksum(p, 40, 0));
                net.ping_sequence = (uint16_t)sequence;
                net.ping_sent = t;
                net.ping_round_trip = 0;
                net_ip_send();
                sent = 1;
            } else if (t - start > 1000) {
                irq_restore(flags);
                return -1; /* nobody answers for that address */
            }
        } else if (net.ping_sequence == (uint16_t)sequence) {
            round_trip = net.ping_round_trip;
        }
        irq_restore(flags);
        if (round_trip)
            return (int)(round_trip - 1);
        if (t - start >= timeout_ms)
            return -1;
        task_sleep(10);
    }
}
