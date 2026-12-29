/* TCP, the client side: programs connect to servers, send and receive a
   reliable stream of bytes, and close.

   Every byte has a sequence number. We keep what we sent until the other
   side acknowledges it, and send it again (go-back-N) if no acknowledgement
   comes in time, waiting twice as long each time. What arrives in order goes
   into a receive buffer whose free space we advertise as our window, so a
   fast sender never overruns a slow reader. Out-of-order data is dropped;
   the sender will send it again. */
#include "heap.h"
#include "io.h"
#include "kstring.h"
#include "net.h"
#include "netlow.h"
#include "task.h"
#include "timer.h"

enum { CONNECTIONS = 8, SEND_SIZE = 4096, RECEIVE_SIZE = 16384, HEADER = 20 };
enum { FIN = 1, SYN = 2, RST = 4, PSH = 8, ACK = 16 };

enum state {
    SYN_SENT,
    ESTABLISHED,
    FIN_WAIT_1, /* we closed; our FIN isn't acknowledged yet */
    FIN_WAIT_2, /* ... it is; waiting for theirs */
    CLOSING,    /* both closed at once */
    CLOSE_WAIT, /* they closed; we may still send */
    LAST_ACK,
    TIME_WAIT,
    CLOSED,
};

struct connection {
    enum state state;
    uint32_t owner; /* the program's pid; 0 once it has let go */
    int error;      /* -1 refused or reset, -2 timed out */
    uint16_t local_port, remote_port;
    uint32_t remote_ip;
    uint32_t first;        /* our first sequence number */
    uint32_t unacked;      /* oldest byte not yet acknowledged */
    uint32_t next;         /* next byte to send */
    uint32_t window;       /* how much they can take */
    uint32_t segment_size; /* the biggest segment they take */
    uint32_t expected;     /* next byte we expect */
    uint8_t fin_wanted;    /* the program closed: send FIN after the data */
    uint8_t fin_sent, fin_received;
    uint32_t last_sent; /* when the oldest unacknowledged segment went */
    uint32_t timeout;   /* how long to wait for an acknowledgement */
    uint32_t retries;
    uint32_t send_length; /* bytes in `send`, from `unacked` on */
    uint32_t receive_start, receive_length;
    uint8_t send[SEND_SIZE];
    uint8_t receive[RECEIVE_SIZE];
};

static struct connection *connections[CONNECTIONS];
static uint32_t next_port;

static uint32_t min(uint32_t a, uint32_t b)
{
    return a < b ? a : b;
}

static int send_segment(struct connection *c, uint8_t flags, uint32_t sequence, uint32_t from, uint32_t length)
{
    uint32_t options = flags & SYN ? 4 : 0, size = HEADER + options + length;
    uint8_t *p = net_ip_begin(c->remote_ip, PROTOCOL_TCP, size);
    if (!p)
        return 0;
    put16(p, c->local_port);
    put16(p + 2, c->remote_port);
    put32(p + 4, sequence);
    put32(p + 8, flags & ACK ? c->expected : 0);
    p[12] = (uint8_t)((HEADER + options) / 4 << 4);
    p[13] = flags;
    put16(p + 14, RECEIVE_SIZE - c->receive_length);
    put32(p + 16, 0); /* checksum, urgent pointer */
    if (options)
        put32(p + 20, 0x02040000 | 1460); /* our biggest segment */
    memcpy(p + HEADER + options, c->send + from, length);
    put16(p + 16, net_checksum(p, size, net_pseudo_sum(net_our_ip(), c->remote_ip, PROTOCOL_TCP, size)));
    net_ip_send();
    return 1;
}

static void send_ack(struct connection *c)
{
    send_segment(c, ACK, c->next, 0, 0);
}

/* Sends whatever the window allows: new data, then a FIN once closed. */
static void output(struct connection *c)
{
    if (c->state == SYN_SENT) {
        if (c->next == c->first && send_segment(c, SYN, c->first, 0, 0)) {
            c->next = c->first + 1;
            c->last_sent = timer_milliseconds();
        }
        return;
    }
    if (c->state == FIN_WAIT_2 || c->state == TIME_WAIT || c->state == CLOSED)
        return;
    while (!c->fin_sent) {
        uint32_t in_flight = c->next - c->unacked;
        uint32_t unsent = c->send_length > in_flight ? c->send_length - in_flight : 0;
        uint32_t room = c->window > in_flight ? c->window - in_flight : 0;
        uint32_t length = min(min(unsent, room), min(c->segment_size, NET_MTU - 20 - HEADER));
        if (!length)
            break;
        if (!send_segment(c, ACK | PSH, c->next, in_flight, length))
            return; /* no route yet: the timer tries again */
        if (!in_flight)
            c->last_sent = timer_milliseconds();
        c->next += length;
    }
    if (c->fin_wanted && !c->fin_sent && c->next - c->unacked >= c->send_length &&
        send_segment(c, FIN | ACK, c->next, 0, 0)) {
        if (c->unacked == c->next)
            c->last_sent = timer_milliseconds();
        c->next++;
        c->fin_sent = 1;
        if (c->state == ESTABLISHED)
            c->state = FIN_WAIT_1;
        else if (c->state == CLOSE_WAIT)
            c->state = LAST_ACK;
    }
}

/* The biggest segment they take, from the options of their SYN. */
static uint32_t segment_size_option(const uint8_t *s, uint32_t end)
{
    for (uint32_t o = HEADER; o < end && s[o] != 0;) {
        if (s[o] == 1) {
            o++;
            continue;
        }
        uint32_t length = o + 1 < end && s[o + 1] > 2 ? s[o + 1] : 2;
        if (s[o] == 2 && length == 4 && o + 4 <= end && get16(s + o + 2))
            return get16(s + o + 2);
        o += length;
    }
    return 536;
}

static void acknowledged(struct connection *c, uint32_t ack)
{
    int fin_acked = c->fin_sent && ack == c->next;
    uint32_t bytes = min(ack - c->unacked - (uint32_t)fin_acked, c->send_length);
    memmove(c->send, c->send + bytes, c->send_length - bytes);
    c->send_length -= bytes;
    c->unacked = ack;
    c->last_sent = timer_milliseconds();
    c->retries = 0;
    c->timeout = 1000;
    if (fin_acked) {
        if (c->state == FIN_WAIT_1)
            c->state = FIN_WAIT_2;
        else if (c->state == CLOSING)
            c->state = TIME_WAIT;
        else if (c->state == LAST_ACK)
            c->state = CLOSED;
    }
}

void tcp_segment(uint32_t src, const uint8_t *s, uint32_t length)
{
    if (length < HEADER)
        return;
    uint32_t sequence = get32(s + 4), ack = get32(s + 8), offset = (s[12] >> 4) * 4u, window = get16(s + 14);
    uint8_t flags = s[13];
    if (offset < HEADER || offset > length)
        return;
    struct connection *c = 0;
    for (int i = 0; i < CONNECTIONS && !c; i++) {
        struct connection *k = connections[i];
        if (k && k->local_port == get16(s + 2) && k->remote_port == get16(s) && k->remote_ip == src)
            c = k;
    }
    if (!c)
        return;

    if (flags & RST) {
        if (c->state != SYN_SENT || (flags & ACK && ack == c->next)) {
            c->error = -1;
            c->state = CLOSED;
        }
        return;
    }
    if (c->state == SYN_SENT) {
        if ((flags & (SYN | ACK)) == (SYN | ACK) && ack == c->next) {
            c->expected = sequence + 1;
            c->unacked = ack;
            c->window = window;
            c->segment_size = segment_size_option(s, offset);
            c->state = ESTABLISHED;
            c->retries = 0;
            c->timeout = 1000;
            send_ack(c);
        }
        return;
    }

    /* sequence numbers wrap around, so compare their differences */
    if (flags & ACK) {
        if ((int32_t)(ack - c->unacked) > 0 && (int32_t)(ack - c->next) <= 0)
            acknowledged(c, ack);
        if ((int32_t)(ack - c->unacked) >= 0)
            c->window = window;
    }
    const uint8_t *data = s + offset;
    uint32_t size = length - offset, taken = 0;
    int answer = size != 0 || flags & FIN; /* even one we've seen: acknowledge it again */
    if (size && sequence == c->expected && !c->fin_received) {
        taken = min(size, RECEIVE_SIZE - c->receive_length);
        for (uint32_t i = 0; i < taken; i++)
            c->receive[(c->receive_start + c->receive_length + i) % RECEIVE_SIZE] = data[i];
        c->receive_length += taken;
        c->expected += taken;
    }
    if (flags & FIN && !c->fin_received && sequence + size == c->expected && taken == size) {
        c->expected++;
        c->fin_received = 1;
        if (c->state == ESTABLISHED) {
            c->state = CLOSE_WAIT;
        } else if (c->state == FIN_WAIT_1) {
            c->state = CLOSING;
        } else if (c->state == FIN_WAIT_2) {
            c->last_sent = timer_milliseconds();
            c->state = TIME_WAIT;
        }
    }
    if (answer)
        send_ack(c);
    output(c);
}

/* Every 10 ms: send again what wasn't acknowledged in time, and free
   connections that are finished and no longer held by a program. */
void tcp_timers(void)
{
    for (int i = 0; i < CONNECTIONS; i++) {
        struct connection *c = connections[i];
        if (!c)
            continue;
        uint32_t t = timer_milliseconds(), age = t - c->last_sent;
        if ((c->state == TIME_WAIT && age > 1000) || (c->state == FIN_WAIT_2 && !c->owner && age > 10000))
            c->state = CLOSED; /* done, or they never said goodbye */
        int waiting = c->unacked != c->next || (c->state == SYN_SENT && c->next == c->first);
        if (c->state != CLOSED && c->state != TIME_WAIT && waiting && age >= c->timeout) {
            /* about 15 s to connect (1+2+4+8), about 40 s once connected */
            if (++c->retries > (c->state == SYN_SENT ? 4u : 7u)) {
                c->error = -2;
                c->state = CLOSED;
            } else {
                c->timeout = min(c->timeout * 2, 8000);
                c->last_sent = t;
                /* go back to the oldest unacknowledged byte and send it all again */
                c->next = c->state == SYN_SENT ? c->first : c->unacked;
                c->fin_sent = 0;
                if (c->state == FIN_WAIT_1)
                    c->state = ESTABLISHED;
                else if (c->state == LAST_ACK || c->state == CLOSING)
                    c->state = CLOSE_WAIT;
                output(c);
            }
        }
        if (c->state == CLOSED && !c->owner) {
            connections[i] = 0;
            kfree(c);
        }
    }
}

/* ---- system calls ---------------------------------------------------------- */

/* The connection with this id (1-8) belonging to `owner`, or 0. */
static struct connection *find(uint32_t owner, uint32_t id)
{
    struct connection *c = id - 1 < CONNECTIONS ? connections[id - 1] : 0;
    return c && c->owner == owner ? c : 0;
}

int tcp_connect(uint32_t owner, uint32_t ip, uint32_t port)
{
    for (uint32_t start = timer_milliseconds(); !net_our_ip();) {
        if (timer_milliseconds() - start >= 5000)
            return -3;
        task_sleep(10);
    }
    uint32_t flags = irq_save(), slot = 0;
    while (slot < CONNECTIONS && connections[slot])
        slot++;
    struct connection *c = slot < CONNECTIONS ? kzalloc(sizeof *c) : 0;
    if (c) {
        c->state = SYN_SENT;
        c->owner = owner;
        c->local_port = (uint16_t)(49152 + ++next_port % 16000);
        c->remote_ip = ip;
        c->remote_port = (uint16_t)port;
        c->first = c->unacked = c->next = (timer_milliseconds() * 2654435761u) ^ ip;
        c->segment_size = 536;
        c->timeout = 1000;
        c->last_sent = timer_milliseconds();
        connections[slot] = c;
        output(c);
    }
    irq_restore(flags);
    if (!c)
        return -4;

    int id = (int)slot + 1, result = 0;
    while (!result) {
        flags = irq_save();
        c = find(owner, (uint32_t)id);
        if (!c)
            result = -2;
        else if (c->state == CLOSED)
            result = c->error ? c->error : -2;
        else if (c->state != SYN_SENT)
            result = id;
        irq_restore(flags);
        if (!result)
            task_sleep(10);
    }
    if (result < 0)
        tcp_close(owner, (uint32_t)id);
    return result;
}

int tcp_send(uint32_t owner, uint32_t id, const void *data, uint32_t length)
{
    uint32_t done = 0;
    while (done < length) {
        uint32_t flags = irq_save(), take = 0;
        struct connection *c = find(owner, id);
        int usable = c && !c->fin_wanted && (c->state == ESTABLISHED || c->state == CLOSE_WAIT);
        if (usable) {
            take = min(SEND_SIZE - c->send_length, length - done);
            memcpy(c->send + c->send_length, (const uint8_t *)data + done, take);
            c->send_length += take;
            if (take)
                output(c);
        }
        irq_restore(flags);
        if (!usable)
            return -1;
        done += take;
        if (!take)
            task_sleep(10); /* full: wait for acknowledgements */
    }
    return (int)done;
}

int tcp_receive(uint32_t owner, uint32_t id, void *buffer, uint32_t capacity)
{
    for (;;) {
        uint32_t flags = irq_save();
        struct connection *c = find(owner, id);
        int result = -2; /* nothing yet */
        if (!c) {
            result = -1;
        } else if (c->receive_length) {
            int was_full = c->receive_length == RECEIVE_SIZE;
            uint32_t take = min(c->receive_length, capacity);
            for (uint32_t i = 0; i < take; i++)
                ((uint8_t *)buffer)[i] = c->receive[(c->receive_start + i) % RECEIVE_SIZE];
            c->receive_start = (c->receive_start + take) % RECEIVE_SIZE;
            c->receive_length -= take;
            if (was_full || (c->receive_length < RECEIVE_SIZE / 2 && take >= RECEIVE_SIZE / 4))
                send_ack(c); /* tell them there is room again */
            result = (int)take;
        } else if (c->fin_received) {
            result = 0;
        } else if (c->state == CLOSED) {
            result = c->error ? -1 : 0;
        }
        irq_restore(flags);
        if (result != -2)
            return result;
        task_sleep(10);
    }
}

/* Lets go of a connection: it finishes sending, says goodbye and is freed. */
void tcp_close(uint32_t owner, uint32_t id)
{
    uint32_t flags = irq_save();
    struct connection *c = find(owner, id);
    if (c) {
        c->owner = 0;
        if (c->state == SYN_SENT) {
            c->state = CLOSED;
        } else {
            c->fin_wanted = 1;
            output(c);
        }
    }
    irq_restore(flags);
}

void tcp_program_ended(uint32_t owner)
{
    for (uint32_t id = 1; id <= CONNECTIONS; id++)
        tcp_close(owner, id);
}
