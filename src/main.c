#include "ch32fun.h"
#include <stdint.h>

#define REG_RCC_APB2PCENR   (*(volatile uint32_t *)0x40021018UL)
#define REG_GPIOC_CFGLR     (*(volatile uint32_t *)0x40011000UL)
#define REG_SPI1_CTLR1      (*(volatile uint32_t *)0x40013000UL)
#define REG_SPI1_STATR      (*(volatile uint32_t *)0x40013008UL)
#define REG_SPI1_DATAR      (*(volatile uint32_t *)0x4001300CUL)

#define WIDTH               8
#define HEIGHT              16
#define NUM_LEDS            (WIDTH * HEIGHT)
#define MAX_BRIGHTNESS      30
#define MATRIX_SERPENTINE   0   /* Поменяйте на 0, если снег пойдет зигзагом */
#define MAX_FLAKES          8

#define FLAKE_LENGTH 4  /* Длина линии снежинки в пикселях */


static uint8_t led_buffer[NUM_LEDS][3];

typedef struct {
    int8_t  x;
    int8_t  y;
    uint8_t shade;
    uint8_t speed;
    uint8_t timer;
    uint8_t length;  /* Индивидуальная длина снежинки (1..4) */
    uint8_t active;
} Snowflake;

static Snowflake flakes[MAX_FLAKES];


/* Независимая точная задержка на 48 МГц */
static void wait_us(uint32_t us) {
    for (volatile uint32_t i = 0; i < us * 8; i++) {
        __asm__("nop");
    }
}

static void wait_ms(uint32_t ms) {
    while (ms--) {
        wait_us(1000);
    }
}



/* Полноценный 8-битный генератор (делаем 8 тактов сдвига на каждый байт) */
static uint16_t lfsr = 0xACE1u;
static uint8_t rand8(void) {
    for (uint8_t i = 0; i < 8; i++) {
        uint16_t bit = ((lfsr >> 0) ^ (lfsr >> 2) ^ (lfsr >> 3) ^ (lfsr >> 5)) & 1u;
        lfsr = (lfsr >> 1) | (bit << 15);
    }
    return (uint8_t)(lfsr & 0xFF);
}


static void ws2812_init(void) {
    REG_RCC_APB2PCENR |= (1UL << 4) | (1UL << 12);
    REG_GPIOC_CFGLR &= ~(0xFUL << (6 * 4));
    REG_GPIOC_CFGLR |=  (0xBUL << (6 * 4));
    REG_SPI1_CTLR1 = (1UL << 9) | (1UL << 8) | (1UL << 6) | (3UL << 3) | (1UL << 2);
}

static inline void spi_send_byte(uint8_t data) {
    while (!(REG_SPI1_STATR & (1UL << 1)));
    REG_SPI1_DATAR = data;
}

static void ws2812_send_color_byte(uint8_t val) {
    static const uint8_t bit_patterns[4] = { 0x88, 0x8E, 0xE8, 0xEE };
    spi_send_byte(bit_patterns[(val >> 6) & 0x03]);
    spi_send_byte(bit_patterns[(val >> 4) & 0x03]);
    spi_send_byte(bit_patterns[(val >> 2) & 0x03]);
    spi_send_byte(bit_patterns[ val       & 0x03]);
}

static uint8_t xy_to_index(uint8_t x, uint8_t y) {
#if MATRIX_SERPENTINE
    if (y & 0x01) {
        return (y * WIDTH) + (WIDTH - 1 - x);
    }
#endif
    return (y * WIDTH) + x;
}

static void set_pixel_xy(int8_t x, int8_t y, uint8_t r, uint8_t g, uint8_t b) {
    if (x < 0 || x >= WIDTH || y < 0 || y >= HEIGHT) return;
    uint8_t idx = xy_to_index((uint8_t)x, (uint8_t)y);
    led_buffer[idx][0] = (uint8_t)((g * MAX_BRIGHTNESS) / 255);
    led_buffer[idx][1] = (uint8_t)((r * MAX_BRIGHTNESS) / 255);
    led_buffer[idx][2] = (uint8_t)((b * MAX_BRIGHTNESS) / 255);
}

static void fade_all(uint8_t decay) {
    for (uint8_t i = 0; i < NUM_LEDS; i++) {
        for (uint8_t c = 0; c < 3; c++) {
            if (led_buffer[i][c] > decay) {
                led_buffer[i][c] -= decay;
            } else {
                led_buffer[i][c] = 0;
            }
        }
    }
}

static void ws2812_show(void) {
    for (uint8_t i = 0; i < NUM_LEDS; i++) {
        ws2812_send_color_byte(led_buffer[i][0]);
        ws2812_send_color_byte(led_buffer[i][1]);
        ws2812_send_color_byte(led_buffer[i][2]);
    }
    spi_send_byte(0x00);
    while (REG_SPI1_STATR & (1UL << 7));
    wait_us(250); /* Гарантированная пауза сброса > 50 мкс */
}

static void shade_to_rgb(uint8_t shade, uint8_t *r, uint8_t *g, uint8_t *b) {
    *b = 90 + ((uint16_t)shade * 165) / 255;
    *g = ((uint16_t)shade * 245) / 255;
    *r = ((uint16_t)shade * 235) / 255;
}


static void spawn_flake(Snowflake *f) {
    uint8_t new_x = rand8() & 0x07;

    /* Случайная длина снежинки от 1 до 4 пикселей */
    uint8_t new_len = 1 + (rand8() & 0x03);

    for (uint8_t attempt = 0; attempt < WIDTH; attempt++) {
        uint8_t busy = 0;
        for (uint8_t i = 0; i < MAX_FLAKES; i++) {
            /* Проверяем, освободила ли предыдущая снежинка верхнюю часть колонки */
            if (flakes[i].active && flakes[i].x == new_x && flakes[i].y < (flakes[i].length + 1)) {
                busy = 1;
                break;
            }
        }
        if (!busy) break;
        new_x = (new_x + 1) & 0x07;
    }

    f->x      = new_x;
    f->y      = 0;
    f->shade  = rand8();
    f->speed  = 1 + (rand8() & 0x03); /* Случайная скорость (1..4) */
    f->length = new_len;
    f->timer  = 0;
    f->active = 1;
}

static void update_snow(void) {
    fade_all(30);

    for (uint8_t i = 0; i < MAX_FLAKES; i++) {
        if (!flakes[i].active) {
            if ((rand8() & 0x03) == 0) {
                spawn_flake(&flakes[i]);
            }
            continue;
        }

        uint8_t r, g, b;
        shade_to_rgb(flakes[i].shade, &r, &g, &b);

        /* Отрисовка от 1 до 4 светодиодов в зависимости от length */
        uint8_t len = flakes[i].length;
        for (uint8_t seg = 0; seg < len; seg++) {
            int8_t py = flakes[i].y - seg;
            if (py >= 0 && py < HEIGHT) {
                uint8_t factor = len - seg;
                set_pixel_xy(
                    flakes[i].x,
                    py,
                    (r * factor) / len,
                    (g * factor) / len,
                    (b * factor) / len
                );
            }
        }

        flakes[i].timer++;
        if (flakes[i].timer >= flakes[i].speed) {
            flakes[i].timer = 0;
            flakes[i].y++;

            /* Деактивируем только после полного ухода хвоста длиной len за нижний край */
            if (flakes[i].y >= HEIGHT + len - 1) {
                flakes[i].active = 0;
            }
        }
    }
}


int main(void) {
    SystemInit();
    ws2812_init();

    for (uint8_t i = 0; i < NUM_LEDS; i++) {
        led_buffer[i][0] = 0;
        led_buffer[i][1] = 0;
        led_buffer[i][2] = 0;
    }
    ws2812_show();

    while (1) {
        update_snow();
        ws2812_show();
        wait_ms(30); /* Четкий ритм обновления кадров */
    }
}
