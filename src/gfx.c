#include "gfx.h"
#include "io.h"
#include "kstring.h"
#include "paging.h"

enum {
    BGA_INDEX = 0x1CE, BGA_DATA = 0x1CF,
    BGA_ID = 0, BGA_XRES = 1, BGA_YRES = 2, BGA_BPP = 3, BGA_ENABLE = 4,
    BGA_ENABLED = 0x01, BGA_LINEAR = 0x40,
    PCI_ADDRESS = 0xCF8, PCI_DATA = 0xCFC,
};

static uint32_t *frame;
static uint32_t width, height;
static uint8_t font[256 * 16];

static void bga_write(uint16_t index, uint16_t value)
{
    outw(BGA_INDEX, index);
    outw(BGA_DATA, value);
}

static uint16_t bga_read(uint16_t index)
{
    outw(BGA_INDEX, index);
    return inw(BGA_DATA);
}

static uint32_t pci_read(uint32_t device, uint32_t reg)
{
    outl(PCI_ADDRESS, 0x80000000u | device << 11 | reg);
    return inl(PCI_DATA);
}

/* Where the adapter's memory is: BAR 0 of PCI device 1234:1111 on bus 0. */
static uint32_t find_framebuffer(void)
{
    for (uint32_t device = 0; device < 32; ++device)
        if (pci_read(device, 0) == 0x11111234)
            return pci_read(device, 0x10) & 0xFFFFFFF0;
    return 0;
}

static uint8_t read_register(uint16_t port, uint8_t index)
{
    outb(port, index);
    return inb(port + 1);
}

static void write_register(uint16_t port, uint8_t index, uint8_t value)
{
    outb(port, index);
    outb(port + 1, value);
}

/* In text mode the VGA card keeps the font in memory plane 2, 32 bytes a
   character. Point the read window at that plane, copy, put things back. */
static void copy_vga_font(void)
{
    uint8_t memory_mode = read_register(0x3C4, 4);
    uint8_t read_map = read_register(0x3CE, 4);
    uint8_t mode = read_register(0x3CE, 5);
    uint8_t misc = read_register(0x3CE, 6);
    write_register(0x3C4, 4, 0x06); /* planes in sequence, not odd/even */
    write_register(0x3CE, 4, 0x02); /* read plane 2 */
    write_register(0x3CE, 5, 0x00);
    write_register(0x3CE, 6, 0x04); /* the window at 0xA0000 */
    const volatile uint8_t *plane = (const volatile uint8_t *)0xA0000;
    for (uint32_t c = 0; c < 256; ++c)
        for (uint32_t row = 0; row < 16; ++row)
            font[c * 16 + row] = plane[c * 32 + row];
    write_register(0x3C4, 4, memory_mode);
    write_register(0x3CE, 4, read_map);
    write_register(0x3CE, 5, mode);
    write_register(0x3CE, 6, misc);
}

int gfx_init(uint32_t w, uint32_t h)
{
    uint16_t id = bga_read(BGA_ID);
    if (id < 0xB0C2 || id > 0xB0CF) /* 0xB0C2 and later do 32 bits a pixel */
        return 0;
    uint32_t base = find_framebuffer();
    if (!base)
        return 0;
    for (uint32_t offset = 0; offset < w * h * 4; offset += 4096)
        if (!paging_map(base + offset, base + offset, PAGE_WRITE))
            return 0;
    copy_vga_font();

    bga_write(BGA_ENABLE, 0);
    bga_write(BGA_XRES, (uint16_t)w);
    bga_write(BGA_YRES, (uint16_t)h);
    bga_write(BGA_BPP, 32);
    bga_write(BGA_ENABLE, BGA_ENABLED | BGA_LINEAR);
    if (bga_read(BGA_XRES) != w || bga_read(BGA_YRES) != h)
        return 0;
    frame = (uint32_t *)base;
    width = w;
    height = h;
    return 1;
}

uint32_t gfx_width(void)
{
    return width;
}

uint32_t gfx_height(void)
{
    return height;
}

/* Clips a rectangle to the screen; 0 if nothing is left. */
static int clip(int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    if (*x < 0) { *w += *x; *x = 0; }
    if (*y < 0) { *h += *y; *y = 0; }
    if (*x + *w > (int32_t)width) *w = (int32_t)width - *x;
    if (*y + *h > (int32_t)height) *h = (int32_t)height - *y;
    return *w > 0 && *h > 0;
}

void gfx_fill(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color)
{
    if (!clip(&x, &y, &w, &h))
        return;
    for (int32_t row = 0; row < h; ++row) {
        uint32_t *p = frame + (uint32_t)(y + row) * width + (uint32_t)x;
        for (int32_t i = 0; i < w; ++i)
            p[i] = color;
    }
}

void gfx_frame(int32_t x, int32_t y, int32_t w, int32_t h, int32_t t, uint32_t color)
{
    gfx_fill(x, y, w, t, color);
    gfx_fill(x, y + h - t, w, t, color);
    gfx_fill(x, y + t, t, h - 2 * t, color);
    gfx_fill(x + w - t, y + t, t, h - 2 * t, color);
}

void gfx_glyph(int32_t x, int32_t y, uint8_t c, uint32_t fg, uint32_t bg)
{
    if (x < 0 || y < 0 || x + 8 > (int32_t)width || y + 16 > (int32_t)height)
        return;
    const uint8_t *bits = &font[c * 16];
    uint32_t *p = frame + (uint32_t)y * width + (uint32_t)x;
    for (int row = 0; row < 16; ++row, p += width) {
        uint8_t b = bits[row];
        for (int i = 0; i < 8; ++i)
            p[i] = (b & (0x80 >> i)) ? fg : bg;
    }
}

void gfx_text(int32_t x, int32_t y, const char *text, uint32_t fg, uint32_t bg)
{
    for (; *text; ++text, x += 8)
        gfx_glyph(x, y, (uint8_t)*text, fg, bg);
}

void gfx_scroll_up(int32_t x, int32_t y, int32_t w, int32_t h, int32_t dy)
{
    if (!clip(&x, &y, &w, &h) || dy <= 0 || dy >= h)
        return;
    for (int32_t row = 0; row < h - dy; ++row)
        memcpy(frame + (uint32_t)(y + row) * width + (uint32_t)x,
               frame + (uint32_t)(y + row + dy) * width + (uint32_t)x, (uint32_t)w * 4);
}

uint32_t gfx_get(int32_t x, int32_t y)
{
    return x >= 0 && y >= 0 && x < (int32_t)width && y < (int32_t)height
               ? frame[(uint32_t)y * width + (uint32_t)x] : 0;
}

void gfx_put(int32_t x, int32_t y, uint32_t color)
{
    if (x >= 0 && y >= 0 && x < (int32_t)width && y < (int32_t)height)
        frame[(uint32_t)y * width + (uint32_t)x] = color;
}
