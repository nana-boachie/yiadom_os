/* A driver for the Intel 8254x ("e1000") network card: QEMU's default, and
   common in VirtualBox, VMware and older PCs.

   The card reads and writes packets straight from RAM through two rings of
   descriptors: one per received and one per sent packet. Each descriptor
   points at a 2 KiB buffer. The card owns a receive descriptor until it sets
   its "done" bit; we hand it back by moving the tail register past it. */
#include "e1000.h"
#include "io.h"
#include "kstring.h"
#include "paging.h"
#include "pmm.h"

enum { RX_COUNT = 32, TX_COUNT = 8, BUFFER = 2048, SPINS = 100000 };

/* registers (byte offsets into the card's memory) */
enum {
    CTRL = 0x0000, EERD = 0x0014, IMC = 0x00D8, RCTL = 0x0100, TCTL = 0x0400, TIPG = 0x0410,
    RDBAL = 0x2800, RDLEN = 0x2808, RDH = 0x2810, RDT = 0x2818,
    TDBAL = 0x3800, TDLEN = 0x3808, TDH = 0x3810, TDT = 0x3818,
    MTA = 0x5200, RAL = 0x5400, RAH = 0x5404,
};

struct rx_descriptor {
    uint32_t address, address_high;
    uint16_t length, checksum;
    uint8_t status; /* bit 0: the card has filled it */
    uint8_t errors;
    uint16_t special;
};

struct tx_descriptor {
    uint32_t address, address_high;
    uint16_t length;
    uint8_t cso, command;
    uint8_t status; /* bit 0: the card has sent it */
    uint8_t css;
    uint16_t special;
};

static uint32_t registers;
static volatile struct rx_descriptor *rx;
static volatile struct tx_descriptor *tx;
static unsigned rx_next, tx_next;

static uint32_t get(uint32_t reg)
{
    return *(volatile uint32_t *)(registers + reg);
}

static void set(uint32_t reg, uint32_t value)
{
    *(volatile uint32_t *)(registers + reg) = value;
}

static uint32_t pci_read(uint32_t device, uint32_t reg)
{
    outl(0xCF8, 0x80000000u | device << 11 | reg);
    return inl(0xCFC);
}

static void pci_write(uint32_t device, uint32_t reg, uint32_t value)
{
    outl(0xCF8, 0x80000000u | device << 11 | reg);
    outl(0xCFC, value);
}

/* PCI bus 0's e1000, or -1. These cards all work the same way. */
static int find_card(void)
{
    static const uint16_t devices[] = { 0x100E, 0x100F, 0x1004, 0x1015, 0x1019 };
    for (int d = 0; d < 32; d++) {
        uint32_t id = pci_read((uint32_t)d, 0);
        if ((id & 0xFFFF) != 0x8086)
            continue;
        for (unsigned i = 0; i < sizeof devices / sizeof devices[0]; i++) {
            if (id >> 16 == devices[i])
                return d;
        }
    }
    return -1;
}

static uint32_t zeroed_frame(void)
{
    uint32_t frame = pmm_alloc();
    if (frame)
        memset((void *)frame, 0, PAGE_SIZE);
    return frame;
}

/* The address burnt into the card's EEPROM (QEMU: 52:54:00:12:34:56). */
static void read_mac(uint8_t mac[6])
{
    for (uint32_t word = 0; word < 3; word++) {
        uint32_t value = 0;
        set(EERD, word << 8 | 1);
        for (int i = 0; i < SPINS && !(value & 1 << 4); i++)
            value = get(EERD);
        if (!(value & 1 << 4)) {
            /* no EEPROM interface: the receive address is already set */
            uint32_t low = get(RAL), high = get(RAH);
            memcpy(mac, &low, 4);
            memcpy(mac + 4, &high, 2);
            return;
        }
        mac[word * 2] = (uint8_t)(value >> 16);
        mac[word * 2 + 1] = (uint8_t)(value >> 24);
    }
}

int e1000_start(uint8_t mac[6])
{
    int found = find_card();
    if (found < 0)
        return 0;
    uint32_t device = (uint32_t)found;
    /* let it answer memory accesses and use RAM by itself (bus mastering) */
    pci_write(device, 4, pci_read(device, 4) | 6);
    registers = pci_read(device, 0x10) & ~0xFu;
    for (uint32_t page = 0; page < 32; page++) {
        uint32_t at = registers + page * PAGE_SIZE;
        if (!paging_map(at, at, 3))
            return 0;
    }

    /* one frame for both rings, then the buffers: two per frame */
    uint32_t rings = zeroed_frame(), frame = 0;
    if (!rings)
        return 0;
    rx = (volatile struct rx_descriptor *)rings;
    tx = (volatile struct tx_descriptor *)(rings + 1024);
    for (unsigned i = 0; i < RX_COUNT + TX_COUNT; i++) {
        if (i % 2 == 0 && !(frame = zeroed_frame()))
            return 0;
        uint32_t buffer = frame + i % 2 * BUFFER;
        if (i < RX_COUNT)
            rx[i].address = buffer;
        else
            tx[i - RX_COUNT].address = buffer;
    }

    set(CTRL, get(CTRL) | 1 << 26); /* reset */
    for (int i = 0; i < SPINS && get(CTRL) & 1 << 26; i++)
        ;
    set(IMC, 0xFFFFFFFF); /* no interrupts: the network task polls */
    /* link up, speed found by itself; not resetting the PHY */
    set(CTRL, (get(CTRL) | 1 << 6 | 1 << 5) & ~(1u << 3 | 1u << 31 | 1u << 30));
    read_mac(mac);
    set(RAL, (uint32_t)mac[0] | (uint32_t)mac[1] << 8 | (uint32_t)mac[2] << 16 | (uint32_t)mac[3] << 24);
    set(RAH, (uint32_t)mac[4] | (uint32_t)mac[5] << 8 | 1u << 31);
    for (uint32_t i = 0; i < 128; i++)
        set(MTA + i * 4, 0);

    set(RDBAL, rings);
    set(RDLEN, RX_COUNT * 16);
    set(RDH, 0);
    set(RDT, RX_COUNT - 1);
    /* on, accept broadcasts, strip the checksum, 2 KiB buffers */
    set(RCTL, 1 << 1 | 1 << 15 | 1 << 26);

    set(TDBAL, rings + 1024);
    set(TDLEN, TX_COUNT * 16);
    set(TDH, 0);
    set(TDT, 0);
    set(TCTL, 1 << 1 | 1 << 3 | 15 << 4 | 64 << 12); /* on, pad short packets */
    set(TIPG, 10 | 8 << 10 | 6 << 20);
    return 1;
}

const uint8_t *e1000_receive(uint32_t *length)
{
    if (!(rx[rx_next].status & 1))
        return 0;
    *length = rx[rx_next].length;
    return (const uint8_t *)rx[rx_next].address;
}

void e1000_received(void)
{
    rx[rx_next].status = 0;
    set(RDT, rx_next);
    rx_next = (rx_next + 1) % RX_COUNT;
}

uint8_t *e1000_send_buffer(void)
{
    volatile struct tx_descriptor *d = &tx[tx_next];
    for (int i = 0; i < SPINS; i++) {
        if (!d->command || d->status & 1)
            return (uint8_t *)d->address;
    }
    return 0;
}

void e1000_send(uint32_t length)
{
    volatile struct tx_descriptor *d = &tx[tx_next];
    d->length = (uint16_t)length;
    d->status = 0;
    d->command = 1 | 2 | 8; /* end of packet, add the checksum, report when sent */
    tx_next = (tx_next + 1) % TX_COUNT;
    __asm__ volatile("" : : : "memory"); /* the packet is written before the card is told */
    set(TDT, tx_next);
}
