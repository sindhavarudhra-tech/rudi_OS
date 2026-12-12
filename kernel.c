#include <stdint.h>
#include "wallpaper.h"
#include "font.h"

static inline uint8_t inb(uint16_t port) {
    uint8_t ret;
    __asm__ volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline void outw(uint16_t port, uint16_t val) {
    __asm__ volatile ("outw %0, %1" : : "a"(val), "Nd"(port));
}

void vm_shutdown(void) {
    outw(0x604, 0x2000);   // QEMU / UTM ACPI S5 power-off
    outw(0x4004, 0x3400);  // VirtualBox ACPI S5 power-off
    outw(0xB004, 0x2000);  // Bochs / legacy QEMU power-off
    __asm__ volatile ("cli; hlt");
}

static uint32_t *fb = 0;
static uint32_t scr_w = 1280, scr_h = 800, pitch = 1280;

void init_framebuffer(uint64_t mb2_addr) {
    uint8_t *ptr = (uint8_t *)(mb2_addr + 8);
    while (1) {
        uint32_t type = *(uint32_t *)ptr;
        uint32_t size = *(uint32_t *)(ptr + 4);
        if (type == 0) break;
        if (type == 8) {
            uint64_t addr = *(uint64_t *)(ptr + 8);
            uint32_t fb_pitch = *(uint32_t *)(ptr + 16);
            scr_w = *(uint32_t *)(ptr + 20);
            scr_h = *(uint32_t *)(ptr + 24);
            pitch = fb_pitch / 4;
            fb = (uint32_t *)addr;
            break;
        }
        ptr += (size + 7) & ~7;
    }
}

void draw_rect(int x, int y, int w, int h, uint32_t col) {
    if (!fb) return;
    for (int j = y; j < y + h && j < (int)scr_h; j++) {
        if (j < 0) continue;
        for (int i = x; i < x + w && i < (int)scr_w; i++) {
            if (i < 0) continue;
            fb[j * pitch + i] = col;
        }
    }
}

void draw_box(int x, int y, int w, int h, uint32_t col) {
    draw_rect(x, y, w, 2, col);
    draw_rect(x, y + h - 2, w, 2, col);
    draw_rect(x, y, 2, h, col);
    draw_rect(x + w - 2, y, 2, h, col);
}

// --- PS/2 MOUSE DRIVER & CURSOR ---
static int mouse_x = 640, mouse_y = 400;
static int prev_mx = 640, prev_my = 400;
static int mouse_left = 0, prev_left = 0;
static uint8_t mouse_cycle = 0;
static uint8_t mouse_pkt[3];
static uint32_t cursor_under[16 * 16];
static int cursor_saved = 0;

static const uint8_t cursor_bmp[16][16] = {
    {1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {1,2,1,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {1,2,2,1,0,0,0,0,0,0,0,0,0,0,0,0},
    {1,2,2,2,1,0,0,0,0,0,0,0,0,0,0,0},
    {1,2,2,2,2,1,0,0,0,0,0,0,0,0,0,0},
    {1,2,2,2,2,2,1,0,0,0,0,0,0,0,0,0},
    {1,2,2,2,2,2,2,1,0,0,0,0,0,0,0,0},
    {1,2,2,2,2,2,2,2,1,0,0,0,0,0,0,0},
    {1,2,2,2,2,2,3,3,3,1,0,0,0,0,0,0},
    {1,2,2,1,2,2,1,0,0,0,0,0,0,0,0,0},
    {1,2,1,0,1,2,2,1,0,0,0,0,0,0,0,0},
    {1,1,0,0,1,2,2,1,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,1,2,2,1,0,0,0,0,0,0,0},
    {0,0,0,0,0,1,2,2,1,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,1,1,0,0,0,0,0,0,0,0},
};

void mouse_wait(uint8_t type) {
    uint32_t timeout = 100000;
    if (type == 0) {
        while (timeout--) if ((inb(0x64) & 1) == 1) return;
    } else {
        while (timeout--) if ((inb(0x64) & 2) == 0) return;
    }
}

void mouse_write(uint8_t val) {
    mouse_wait(1);
    outb(0x64, 0xD4);
    mouse_wait(1);
    outb(0x60, val);
}

uint8_t mouse_read(void) {
    mouse_wait(0);
    return inb(0x60);
}

void init_mouse(void) {
    for (int i = 0; i < 64 && (inb(0x64) & 1); i++) inb(0x60);

    mouse_wait(1);
    outb(0x64, 0xA8); // Enable auxiliary PS/2 port
    mouse_wait(1);
    outb(0x64, 0x20); // Read controller command byte
    mouse_wait(0);
    uint8_t status = (inb(0x60) | 0x02) & ~0x20;
    mouse_wait(1);
    outb(0x64, 0x60); // Write controller command byte
    mouse_wait(1);
    outb(0x60, status);

    mouse_write(0xF6); // Set defaults
    mouse_read();
    mouse_write(0xF4); // Enable packet streaming
    mouse_read();
    mouse_write(0xF4); // Second enable in case buffer had a stale byte
    mouse_read();

    for (int i = 0; i < 32 && (inb(0x64) & 1); i++) inb(0x60);
}

void erase_cursor(void) {
    if (!fb || !cursor_saved) return;
    for (int r = 0; r < 16; r++) {
        int py = prev_my + r;
        if (py < 0 || py >= (int)scr_h) continue;
        for (int c = 0; c < 16; c++) {
            int px = prev_mx + c;
            if (px < 0 || px >= (int)scr_w) continue;
            fb[py * pitch + px] = cursor_under[r * 16 + c];
        }
    }
    cursor_saved = 0;
}

void draw_cursor(void) {
    if (!fb) return;
    for (int r = 0; r < 16; r++) {
        int py = mouse_y + r;
        if (py < 0 || py >= (int)scr_h) continue;
        for (int c = 0; c < 16; c++) {
            int px = mouse_x + c;
            if (px < 0 || px >= (int)scr_w) continue;
            cursor_under[r * 16 + c] = fb[py * pitch + px];
            uint8_t p = cursor_bmp[r][c];
            if (p == 1) fb[py * pitch + px] = 0x000A0A0C;
            else if (p == 2) fb[py * pitch + px] = 0x00FFFFFF;
            else if (p == 3) fb[py * pitch + px] = 0x00E12D2D;
        }
    }
    prev_mx = mouse_x;
    prev_my = mouse_y;
    cursor_saved = 1;
}

void reset_cursor_cache(void) {
    cursor_saved = 0;
    draw_cursor();
}

uint8_t poll_input(int *clicked) {
    *clicked = 0;
    while (inb(0x64) & 1) {
        uint8_t status = inb(0x64);
        uint8_t data = inb(0x60);
        if (status & 0x20) {
            if (mouse_cycle == 0 && !(data & 0x08)) continue;
            mouse_pkt[mouse_cycle++] = data;
            if (mouse_cycle == 3) {
                mouse_cycle = 0;
                int dx = (int)mouse_pkt[1] - ((mouse_pkt[0] & 0x10) ? 256 : 0);
                int dy = (int)mouse_pkt[2] - ((mouse_pkt[0] & 0x20) ? 256 : 0);
                erase_cursor();
                mouse_x += dx;
                mouse_y -= dy;
                if (mouse_x < 0) mouse_x = 0;
                if (mouse_y < 0) mouse_y = 0;
                if (mouse_x > (int)scr_w - 4) mouse_x = scr_w - 4;
                if (mouse_y > (int)scr_h - 4) mouse_y = scr_h - 4;
                draw_cursor();

                mouse_left = mouse_pkt[0] & 0x01;
                if (mouse_left && !prev_left) *clicked = 1;
                prev_left = mouse_left;
            }
        } else {
            return data;
        }
    }
    return 0;
}

int hit_box(int x, int y, int w, int h) {
    return (mouse_x >= x && mouse_x <= x + w && mouse_y >= y && mouse_y <= y + h);
}

// --- SMOOTH ANTI-ALIASED JETBRAINS MONO RENDERER ---
uint32_t blend_pixel(uint32_t bg, uint32_t fg, uint8_t alpha) {
    if (alpha == 0) return bg;
    if (alpha == 255) return fg;
    uint32_t inv = 255 - alpha;
    uint32_t r = (((fg >> 16) & 0xFF) * alpha + ((bg >> 16) & 0xFF) * inv) >> 8;
    uint32_t g = (((fg >> 8)  & 0xFF) * alpha + ((bg >> 8)  & 0xFF) * inv) >> 8;
    uint32_t b = (( fg        & 0xFF) * alpha + ( bg        & 0xFF) * inv) >> 8;
    return (r << 16) | (g << 8) | b;
}

void draw_text(int x, int y, const char *s, uint32_t col) {
    if (!fb) return;
    while (*s) {
        char ch = *s++;
        if (ch < 32 || ch > 126) ch = ' ';
        int idx = ch - 32;
        for (int r = 0; r < FONT_H; r++) {
            int py = y + r;
            if (py < 0 || py >= (int)scr_h) continue;
            for (int c = 0; c < FONT_W; c++) {
                uint8_t alpha = jb_mono[idx][r][c];
                if (alpha > 12) {
                    int px = x + c;
                    if (px >= 0 && px < (int)scr_w) {
                        fb[py * pitch + px] = blend_pixel(fb[py * pitch + px], col, alpha);
                    }
                }
            }
        }
        x += FONT_W;
    }
}

void draw_int(int x, int y, int64_t val, uint32_t col) {
    char buf[28];
    int i = 0;
    if (val < 0) {
        buf[i++] = '-';
        val = -val;
    }
    if (val == 0) { buf[i++] = '0'; }
    else {
        char rev[24]; int r = 0;
        while (val > 0) { rev[r++] = '0' + (val % 10); val /= 10; }
        while (r > 0) buf[i++] = rev[--r];
    }
    buf[i] = 0;
    draw_text(x, y, buf, col);
}

char scancode_to_ascii(uint8_t sc) {
    static const char map[58] = {
        0, 27, '1','2','3','4','5','6','7','8','9','0','-','=', '\b',
        '\t','Q','W','E','R','T','Y','U','I','O','P','[',']','\n', 0,
        'A','S','D','F','G','H','J','K','L',';','\'','`', 0,'\\',
        'Z','X','C','V','B','N','M',',','.','/', 0, '*', 0, ' '
    };
    if (sc < 58) return map[sc];
    return 0;
}

int str_eq(const char *a, const char *b) {
    while (*a && *b) { if (*a++ != *b++) return 0; }
    return (*a == 0 && *b == 0);
}

int starts_with(const char *s, const char *prefix) {
    while (*prefix) { if (*s++ != *prefix++) return 0; }
    return 1;
}

void str_copy(char *dst, const char *src, int max) {
    int i = 0;
    for (; src[i] && i < max - 1; i++) dst[i] = src[i];
    dst[i] = 0;
}

static uint32_t seed = 987654321;
uint32_t rand_next(void) {
    seed = seed * 1664525 + 1013904223;
    return seed;
}

void delay_loop(uint64_t count) {
    for (volatile uint64_t i = 0; i < count; i++) __asm__ volatile ("nop");
}

void get_cpu_vendor(char out[13]) {
    uint32_t ebx, ecx, edx;
    __asm__ volatile ("cpuid" : "=b"(ebx), "=d"(edx), "=c"(ecx) : "a"(0));
    *(uint32_t *)&out[0] = ebx;
    *(uint32_t *)&out[4] = edx;
    *(uint32_t *)&out[8] = ecx;
    out[12] = 0;
}

uint64_t read_tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

// --- IN-MEMORY VIRTUAL FILESYSTEM ---
typedef struct {
    char name[16];
    int is_dir;
    int parent;
    char content[48];
} VfsNode;

static VfsNode vfs[24];
static int vfs_count = 0;
static int cwd = 0;

void init_vfs(void) {
    vfs_count = 0;
    str_copy(vfs[0].name, "/", 16);
    vfs[0].is_dir = 1; vfs[0].parent = 0; vfs[0].content[0] = 0;

    str_copy(vfs[1].name, "WELCOME.TXT", 16);
    vfs[1].is_dir = 0; vfs[1].parent = 0;
    str_copy(vfs[1].content, "RUDI OS 64-BIT EDITION", 48);

    vfs_count = 2;
    cwd = 0;
}

static int selected_icon = 0;

int get_desktop_item_count(void) {
    int count = 3;
    for (int i = 1; i < vfs_count; i++) {
        if (vfs[i].parent == 0 && count < 9) count++;
    }
    return count;
}

int get_clicked_desktop_icon(void) {
    if (hit_box(36, 56, 156, 126)) return 0;
    if (hit_box(36, 200, 156, 126)) return 1;
    if (hit_box(36, 344, 156, 126)) return 2;

    int slot = 3;
    for (int i = 1; i < vfs_count && slot < 9; i++) {
        if (vfs[i].parent != 0) continue;
        int col = slot / 4;
        int row = slot % 4;
        int ix = 36 + col * 176;
        int iy = 56 + row * 144;
        if (hit_box(ix, iy, 156, 126)) return slot;
        slot++;
    }
    return -1;
}

void draw_desktop_icon_card(int ix, int iy, int is_sel, const char *label, int kind) {
    uint32_t bg = is_sel ? 0x001E222B : 0x0012141A;
    uint32_t bd = is_sel ? 0x00E12D2D : 0x002B303C;
    draw_rect(ix, iy, 156, 126, bg);
    draw_box(ix, iy, 156, 126, bd);

    if (kind == 0) { // Terminal
        draw_rect(ix + 46, iy + 20, 64, 46, 0x000A0B0E);
        draw_box(ix + 46, iy + 20, 64, 46, 0x00E12D2D);
        draw_text(ix + 58, iy + 34, ">_", 0x00FFFFFF);
    } else if (kind == 1) { // Snake
        draw_rect(ix + 46, iy + 20, 64, 46, 0x000A0B0E);
        draw_box(ix + 46, iy + 20, 64, 46, 0x0048C5C1);
        draw_rect(ix + 56, iy + 39, 28, 8, 0x0048C5C1);
        draw_rect(ix + 90, iy + 39, 8, 8, 0x00E12D2D);
    } else if (kind == 2) { // Calculator
        draw_rect(ix + 50, iy + 18, 56, 50, 0x000A0B0E);
        draw_box(ix + 50, iy + 18, 56, 50, 0x00FFFFFF);
        draw_rect(ix + 56, iy + 24, 44, 12, 0x001E293B);
        draw_text(ix + 63, iy + 40, "+ -", 0x00E12D2D);
    } else if (kind == 3) { // Folder
        draw_rect(ix + 46, iy + 22, 26, 8, 0x00E12D2D);
        draw_rect(ix + 46, iy + 28, 64, 38, 0x00E12D2D);
        draw_rect(ix + 50, iy + 32, 56, 30, 0x00161920);
    } else { // File
        draw_rect(ix + 54, iy + 20, 48, 46, 0x000A0B0E);
        draw_box(ix + 54, iy + 20, 48, 46, 0x0094A3B8);
        draw_rect(ix + 62, iy + 32, 32, 3, 0x00E12D2D);
        draw_rect(ix + 62, iy + 42, 24, 3, 0x0094A3B8);
    }

    int text_len = 0;
    while (label[text_len]) text_len++;
    int tx = ix + (156 - text_len * FONT_W) / 2;
    draw_text(tx, iy + 86, label, 0x00FFFFFF);
}

void draw_wallpaper_and_bars(const char *active_app) {
    if (fb) {
        for (uint32_t y = 0; y < scr_h && y < 800; y++) {
            for (uint32_t x = 0; x < scr_w && x < 1280; x++) {
                fb[y * pitch + x] = wallpaper_1280x800[y * 1280 + x];
            }
        }
    }

    draw_rect(0, 0, scr_w, 32, 0x000B0D11);
    draw_rect(0, 31, scr_w, 1, 0x00262A34);
    draw_text(16, 7, "RUDI OS", 0x00E12D2D);
    draw_text(114, 7, active_app, 0x00E2E8F0);

    int col0_x = 36;
    draw_desktop_icon_card(col0_x, 56,  selected_icon == 0, "TERMINAL.APP", 0);
    draw_desktop_icon_card(col0_x, 200, selected_icon == 1, "SNAKE.APP", 1);
    draw_desktop_icon_card(col0_x, 344, selected_icon == 2, "CALC.APP", 2);

    int slot = 3;
    for (int i = 1; i < vfs_count && slot < 9; i++) {
        if (vfs[i].parent != 0) continue;
        int col = slot / 4;
        int row = slot % 4;
        int ix = col0_x + col * 176;
        int iy = 56 + row * 144;
        draw_desktop_icon_card(ix, iy, selected_icon == slot, vfs[i].name, vfs[i].is_dir ? 3 : 4);
        slot++;
    }

    int dock_y = scr_h - 36;
    draw_rect(0, dock_y, scr_w, 36, 0x000B0D11);
    draw_rect(0, dock_y, scr_w, 1, 0x00262A34);
    draw_rect(12, dock_y + 5, 68, 26, 0x00E12D2D);
    draw_text(26, dock_y + 9, "RUDI", 0x00FFFFFF);

    // Bottom-right VM Power Off button
    draw_rect(scr_w - 84, dock_y + 5, 72, 26, 0x001E222B);
    draw_box(scr_w - 84, dock_y + 5, 72, 26, 0x00E12D2D);
    draw_text(scr_w - 63, dock_y + 9, "OFF", 0x00FFFFFF);
}

// --- CALCULATOR APP (CALC.APP) ---
int append_int_str(char *buf, int pos, int64_t val) {
    if (val < 0) { buf[pos++] = '-'; val = -val; }
    if (val == 0) { buf[pos++] = '0'; buf[pos] = 0; return pos; }
    char rev[24]; int r = 0;
    while (val > 0) { rev[r++] = '0' + (val % 10); val /= 10; }
    while (r > 0) buf[pos++] = rev[--r];
    buf[pos] = 0;
    return pos;
}

void run_calc_app(void) {
    int ww = 340, wh = 444;
    int wx = (scr_w - ww) / 2;
    int wy = (scr_h - wh) / 2;

    int64_t current = 0, stored = 0;
    char op = 0;
    int new_entry = 1;
    char expr_line[32];
    expr_line[0] = 0;

    const char *labels[16] = {
        "7","8","9","/",
        "4","5","6","*",
        "1","2","3","-",
        "C","0","=","+"
    };

    while (1) {
        erase_cursor();
        draw_wallpaper_and_bars("CALC.APP");

        draw_rect(wx, wy, ww, wh, 0x0012141A);
        draw_box(wx, wy, ww, wh, 0x00E12D2D);
        draw_rect(wx, wy, ww, 32, 0x001B1E26);
        draw_text(wx + 12, wy + 7, "CALC.APP", 0x00FFFFFF);
        draw_rect(wx + ww - 34, wy + 4, 28, 24, 0x00E12D2D);
        draw_text(wx + ww - 25, wy + 7, "X", 0x00FFFFFF);

        draw_rect(wx + 18, wy + 48, ww - 36, 66, 0x00090A0D);
        draw_box(wx + 18, wy + 48, ww - 36, 66, 0x002B303C);
        if (expr_line[0]) draw_text(wx + 32, wy + 55, expr_line, 0x00E12D2D);
        draw_int(wx + 32, wy + 82, current, 0x00FFFFFF);

        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 4; c++) {
                int bx = wx + 18 + c * 78;
                int by = wy + 128 + r * 74;
                uint32_t bcol = (c == 3 || (r == 3 && c == 2)) ? 0x00E12D2D : ((r == 3 && c == 0) ? 0x00334155 : 0x001E222B);
                draw_rect(bx, by, 70, 64, bcol);
                draw_text(bx + 30, by + 23, labels[r * 4 + c], 0x00FFFFFF);
            }
        }
        reset_cursor_cache();

        while (1) {
            int clicked = 0;
            uint8_t sc = poll_input(&clicked);
            if (sc == 0x01) return;
            if (clicked && hit_box(wx + ww - 34, wy + 4, 28, 24)) return;

            char btn = 0;
            if (clicked) {
                for (int r = 0; r < 4; r++) {
                    for (int c = 0; c < 4; c++) {
                        int bx = wx + 18 + c * 78;
                        int by = wy + 128 + r * 74;
                        if (hit_box(bx, by, 70, 64)) btn = labels[r * 4 + c][0];
                    }
                }
            } else if (sc > 0 && sc < 0x80) {
                char ch = scancode_to_ascii(sc);
                if ((ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '*' || ch == '/' || ch == '=' || ch == 'C') btn = ch;
                else if (ch == '\n') btn = '=';
                else if (ch == '\b') btn = 'C';
            }

            if (btn) {
                if (btn >= '0' && btn <= '9') {
                    if (new_entry) {
                        if (op == 0) expr_line[0] = 0;
                        current = btn - '0';
                        new_entry = 0;
                    } else {
                        current = current * 10 + (btn - '0');
                    }
                } else if (btn == 'C') {
                    current = 0; stored = 0; op = 0; new_entry = 1; expr_line[0] = 0;
                } else if (btn == '+' || btn == '-' || btn == '*' || btn == '/') {
                    stored = current; current = 0; op = btn; new_entry = 1;
                    int p = append_int_str(expr_line, 0, stored);
                    expr_line[p++] = ' ';
                    expr_line[p++] = op;
                    expr_line[p] = 0;
                } else if (btn == '=' && op != 0) {
                    int p = append_int_str(expr_line, 0, stored);
                    expr_line[p++] = ' '; expr_line[p++] = op; expr_line[p++] = ' ';
                    p = append_int_str(expr_line, p, current);
                    expr_line[p++] = ' '; expr_line[p++] = '='; expr_line[p] = 0;

                    if (op == '+') current = stored + current;
                    else if (op == '-') current = stored - current;
                    else if (op == '*') current = stored * current;
                    else if (op == '/' && current != 0) current = stored / current;
                    op = 0; new_entry = 1;
                }
                break;
            }
            delay_loop(80000);
        }
    }
}

// --- PLAYABLE SPEED SNAKE APP ---
void run_snake_app(void) {
    const int gx = 24, gy = 16, cell = 28;
    const int wx = (scr_w - gx * cell) / 2;
    const int wy = (scr_h - gy * cell) / 2 + 12;
    int sx[384], sy[384], len = 4;
    int dx = 1, dy = 0, score = 0, dead = 0;

    erase_cursor();
    draw_wallpaper_and_bars("SNAKE.APP");
    reset_cursor_cache();

    for (int i = 0; i < len; i++) { sx[i] = gx / 2 - i; sy[i] = gy / 2; }
    int fx = rand_next() % gx, fy = rand_next() % gy;

    while (1) {
        for (int p = 0; p < 120; p++) {
            int clicked = 0;
            uint8_t sc = poll_input(&clicked);
            if (sc == 0x01) return;
            if (clicked && hit_box(wx + gx * cell - 26, wy - 36, 32, 24)) return;

            if (!dead) {
                if ((sc == 0x11 || sc == 0x48) && dy == 0) { dx = 0; dy = -1; }
                if ((sc == 0x1F || sc == 0x50) && dy == 0) { dx = 0; dy = 1; }
                if ((sc == 0x1E || sc == 0x4B) && dx == 0) { dx = -1; dy = 0; }
                if ((sc == 0x20 || sc == 0x4D) && dx == 0) { dx = 1; dy = 0; }
            } else if (sc == 0x13 || sc == 0x1C || (clicked && hit_box(wx, wy, gx * cell, gy * cell))) {
                len = 4; dx = 1; dy = 0; score = 0; dead = 0;
                for (int i = 0; i < len; i++) { sx[i] = gx / 2 - i; sy[i] = gy / 2; }
            }
            delay_loop(900000);
        }

        if (!dead) {
            int nx = sx[0] + dx, ny = sy[0] + dy;
            if (nx < 0 || nx >= gx || ny < 0 || ny >= gy) dead = 1;
            for (int i = 0; i < len; i++) if (sx[i] == nx && sy[i] == ny) dead = 1;
            if (!dead) {
                for (int i = len; i > 0; i--) { sx[i] = sx[i - 1]; sy[i] = sy[i - 1]; }
                sx[0] = nx; sy[0] = ny;
                if (nx == fx && ny == fy) {
                    len++; score += 10;
                    fx = rand_next() % gx; fy = rand_next() % gy;
                }
            }
        }

        erase_cursor();
        draw_rect(wx - 8, wy - 40, gx * cell + 16, gy * cell + 48, 0x0012141A);
        draw_box(wx - 8, wy - 40, gx * cell + 16, gy * cell + 48, 0x00E12D2D);
        draw_rect(wx - 8, wy - 40, gx * cell + 16, 32, 0x001B1E26);
        draw_text(wx, wy - 33, "SNAKE.APP", 0x00FFFFFF);
        draw_text(wx + gx * cell - 175, wy - 33, "SCORE:", 0x0094A3B8);
        draw_int(wx + gx * cell - 110, wy - 33, score, 0x0048C5C1);
        draw_rect(wx + gx * cell - 26, wy - 36, 28, 24, 0x00E12D2D);
        draw_text(wx + gx * cell - 17, wy - 33, "X", 0x00FFFFFF);

        draw_rect(wx, wy, gx * cell, gy * cell, 0x000A0B0E);
        draw_rect(wx + fx * cell + 4, wy + fy * cell + 4, cell - 8, cell - 8, 0x00E12D2D);
        for (int i = 0; i < len; i++) {
            uint32_t col = (i == 0) ? 0x0048C5C1 : 0x002DD4BF;
            draw_rect(wx + sx[i] * cell + 2, wy + sy[i] * cell + 2, cell - 4, cell - 4, col);
        }

        if (dead) {
            int cx = wx + (gx * cell - 300) / 2;
            int cy = wy + (gy * cell - 96) / 2;
            draw_rect(cx, cy, 300, 96, 0x0012141A);
            draw_box(cx, cy, 300, 96, 0x00E12D2D);
            draw_text(cx + 105, cy + 20, "GAME OVER", 0x00E12D2D);
            draw_text(cx + 70, cy + 54, "CLICK OR PRESS R", 0x00FFFFFF);
        }
        reset_cursor_cache();
    }
}

static char hist[8][64];

void push_hist(const char *line) {
    for (int r = 0; r < 7; r++) {
        for (int c = 0; c < 64; c++) hist[r][c] = hist[r + 1][c];
    }
    str_copy(hist[7], line, 64);
}

void list_current_dir(void) {
    char list[64];
    int k = 0;
    for (int i = 1; i < vfs_count; i++) {
        if (vfs[i].parent == cwd) {
            if (vfs[i].is_dir && k < 60) list[k++] = '[';
            for (int j = 0; vfs[i].name[j] && k < 60; j++) list[k++] = vfs[i].name[j];
            if (vfs[i].is_dir && k < 60) list[k++] = ']';
            if (k < 60) list[k++] = ' ';
        }
    }
    list[k] = 0;
    push_hist(k > 0 ? list : "[EMPTY DIRECTORY]");
}

void draw_terminal_window(const char *cmd_buf) {
    erase_cursor();
    draw_wallpaper_and_bars("TERMINAL.APP");

    int ww = 740, wh = 480;
    int wx = (scr_w - ww) / 2;
    int wy = (scr_h - wh) / 2;

    draw_rect(wx, wy, ww, wh, 0x000D0F14);
    draw_box(wx, wy, ww, wh, 0x00E12D2D);
    draw_rect(wx, wy, ww, 32, 0x001B1E26);
    draw_text(wx + 14, wy + 7, "TERMINAL.APP", 0x00FFFFFF);
    draw_rect(wx + ww - 34, wy + 4, 28, 24, 0x00E12D2D);
    draw_text(wx + ww - 25, wy + 7, "X", 0x00FFFFFF);

    for (int r = 0; r < 8; r++) {
        draw_text(wx + 20, wy + 48 + r * 40, hist[r], (r == 7) ? 0x0048C5C1 : 0x00CBD5E1);
    }

    draw_rect(wx + 16, wy + wh - 50, ww - 32, 34, 0x00161922);
    const char *dir = (cwd == 0) ? "/" : vfs[cwd].name;
    draw_text(wx + 26, wy + wh - 42, dir, 0x0048C5C1);
    int offset = (cwd == 0) ? 20 : 112;
    draw_text(wx + 26 + offset, wy + wh - 42, ">", 0x00E12D2D);
    draw_text(wx + 44 + offset, wy + wh - 42, cmd_buf, 0x00FFFFFF);
    reset_cursor_cache();
}

void run_terminal_app(void) {
    char cmd_buf[32];
    int cmd_len = 0;
    cmd_buf[0] = 0;

    int ww = 740, wh = 480;
    int wx = (scr_w - ww) / 2;
    int wy = (scr_h - wh) / 2;

    for (int r = 0; r < 8; r++) hist[r][0] = 0;
    push_hist("RUDI OS TERMINAL V1.0");
    push_hist("CMDS: LS  CD  MKDIR  TOUCH  CAT  PWD  CALC  SNAKE");

    draw_terminal_window(cmd_buf);

    while (1) {
        int clicked = 0;
        uint8_t sc = poll_input(&clicked);
        if (sc == 0x01) return;
        if (clicked && hit_box(wx + ww - 34, wy + 4, 28, 24)) return;

        if (sc > 0 && sc < 0x80) {
            char ch = scancode_to_ascii(sc);
            if (ch == '\n') {
                char echo[64] = "> ";
                str_copy(echo + 2, cmd_buf, 60);
                push_hist(echo);

                if (str_eq(cmd_buf, "HELP")) {
                    push_hist("LS  CD  MKDIR  TOUCH  CAT  PWD  CALC  SNAKE");
                } else if (str_eq(cmd_buf, "PWD")) {
                    if (cwd == 0) push_hist("/");
                    else {
                        char p[32] = "/";
                        str_copy(p + 1, vfs[cwd].name, 30);
                        push_hist(p);
                    }
                } else if (str_eq(cmd_buf, "LS")) {
                    list_current_dir();
                } else if (starts_with(cmd_buf, "CD ")) {
                    const char *arg = cmd_buf + 3;
                    if (str_eq(arg, "..") || str_eq(arg, "/")) {
                        cwd = vfs[cwd].parent;
                    } else {
                        int found = -1;
                        for (int i = 1; i < vfs_count; i++) {
                            if (vfs[i].parent == cwd && vfs[i].is_dir && str_eq(vfs[i].name, arg)) {
                                found = i; break;
                            }
                        }
                        if (found != -1) cwd = found;
                        else push_hist("FOLDER NOT FOUND");
                    }
                } else if (starts_with(cmd_buf, "MKDIR ")) {
                    const char *arg = cmd_buf + 6;
                    int exists = 0;
                    for (int i = 1; i < vfs_count; i++) {
                        if (vfs[i].parent == cwd && str_eq(vfs[i].name, arg)) exists = 1;
                    }
                    if (exists) {
                        push_hist("FOLDER ALREADY EXISTS");
                    } else if (vfs_count < 24 && arg[0]) {
                        str_copy(vfs[vfs_count].name, arg, 16);
                        vfs[vfs_count].is_dir = 1;
                        vfs[vfs_count].parent = cwd;
                        vfs[vfs_count].content[0] = 0;
                        vfs_count++;
                        push_hist("CREATED FOLDER:");
                        list_current_dir();
                    }
                } else if (starts_with(cmd_buf, "TOUCH ")) {
                    const char *arg = cmd_buf + 6;
                    if (vfs_count < 24 && arg[0]) {
                        str_copy(vfs[vfs_count].name, arg, 16);
                        vfs[vfs_count].is_dir = 0;
                        vfs[vfs_count].parent = cwd;
                        str_copy(vfs[vfs_count].content, "NEW FILE IN RUDI OS", 48);
                        vfs_count++;
                        push_hist("CREATED FILE:");
                        list_current_dir();
                    }
                } else if (starts_with(cmd_buf, "CAT ")) {
                    const char *arg = cmd_buf + 4;
                    int found = -1;
                    for (int i = 1; i < vfs_count; i++) {
                        if (vfs[i].parent == cwd && !vfs[i].is_dir && str_eq(vfs[i].name, arg)) {
                            found = i; break;
                        }
                    }
                    if (found != -1) push_hist(vfs[found].content);
                    else push_hist("FILE NOT FOUND");
                } else if (str_eq(cmd_buf, "CPU")) {
                    char vendor[13];
                    get_cpu_vendor(vendor);
                    char out[64] = "CPU VENDOR: ";
                    str_copy(out + 12, vendor, 48);
                    push_hist(out);
                } else if (str_eq(cmd_buf, "TICKS")) {
                    uint64_t t = read_tsc();
                    char out[64] = "CPU CYCLES: ";
                    int p = 12;
                    char rev[24]; int r = 0;
                    while (t > 0) { rev[r++] = '0' + (t % 10); t /= 10; }
                    while (r > 0) out[p++] = rev[--r];
                    out[p] = 0;
                    push_hist(out);
                } else if (str_eq(cmd_buf, "CLEAR")) {
                    for (int r = 0; r < 8; r++) hist[r][0] = 0;
                } else if (str_eq(cmd_buf, "SNAKE")) {
                    run_snake_app();
                } else if (str_eq(cmd_buf, "CALC")) {
                    run_calc_app();
                } else if (str_eq(cmd_buf, "REBOOT")) {
                    outb(0x64, 0xFE);
                } else if (str_eq(cmd_buf, "SHUTDOWN")) {
                    vm_shutdown();
                } else if (cmd_len > 0) {
                    push_hist("UNKNOWN COMMAND. TYPE HELP");
                }

                cmd_len = 0;
                cmd_buf[0] = 0;
                draw_terminal_window(cmd_buf);
            } else if (ch == '\b' && cmd_len > 0) {
                cmd_buf[--cmd_len] = 0;
                draw_terminal_window(cmd_buf);
            } else if (ch >= ' ' && cmd_len < 28) {
                cmd_buf[cmd_len++] = ch;
                cmd_buf[cmd_len] = 0;
                draw_terminal_window(cmd_buf);
            }
        }
        delay_loop(100000);
    }
}

void launch_selected_icon(void) {
    if (selected_icon == 0) run_terminal_app();
    else if (selected_icon == 1) run_snake_app();
    else if (selected_icon == 2) run_calc_app();
    else {
        int slot = 3;
        for (int i = 1; i < vfs_count; i++) {
            if (vfs[i].parent != 0) continue;
            if (slot == selected_icon) {
                if (vfs[i].is_dir) cwd = i;
                run_terminal_app();
                break;
            }
            slot++;
        }
    }
    erase_cursor();
    draw_wallpaper_and_bars("DESKTOP");
    reset_cursor_cache();
}

void kernel_main(uint64_t mb2_addr) {
    init_framebuffer(mb2_addr);
    init_vfs();
    init_mouse();
    draw_wallpaper_and_bars("DESKTOP");
    reset_cursor_cache();

    while (1) {
        int clicked = 0;
        uint8_t sc = poll_input(&clicked);
        int total = get_desktop_item_count();

        if (clicked) {
            if (hit_box(scr_w - 84, scr_h - 31, 72, 26)) {
                vm_shutdown();
            }
            int hit = get_clicked_desktop_icon();
            if (hit != -1) {
                selected_icon = hit;
                launch_selected_icon();
            }
        }

        if (sc > 0 && sc < 0x80) {
            if (sc == 0x50 || sc == 0x4D || sc == 0x1F || sc == 0x0F) {
                selected_icon = (selected_icon + 1) % total;
                erase_cursor();
                draw_wallpaper_and_bars("DESKTOP");
                reset_cursor_cache();
            } else if (sc == 0x48 || sc == 0x4B || sc == 0x11) {
                selected_icon = (selected_icon - 1 + total) % total;
                erase_cursor();
                draw_wallpaper_and_bars("DESKTOP");
                reset_cursor_cache();
            } else if (sc == 0x1C) {
                launch_selected_icon();
            }
        }
        delay_loop(100000);
    }
}