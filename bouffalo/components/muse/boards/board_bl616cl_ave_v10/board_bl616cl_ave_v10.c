/* BL616CL AVE V10 media backend: ES8388 audio and ST7796 DBI display. */
#include "muse_board.h"
#include "muse_display.h"
#include "muse_wave_player.h"
#include "board_gpio_overlay.h"
#include "bflb_mtimer.h"
#include "bflb_gpio.h"
#include "bflb_clock.h"
#include "bl616cl_glb.h"
#include "st7796_dbi.h"
#include "audio_codec.h"
#include "audio_codec_internal.h"
#include <stdbool.h>
#include "FreeRTOS.h"
#include "semphr.h"

static StaticSemaphore_t bus_lock_storage;
static SemaphoreHandle_t bus_lock;
static struct bflb_device_s *display_gpio;
static uint16_t *active_pixels;

/* SW1 drives the DBI DC net through R14 (1 kOhm). Keep DC as a pulled-down
 * input between synchronous transfers, and serialize input sampling with DBI.
 * U19 must be removed so the USB bridge cannot drive the shared net. */
static void dc_input(void)
{
    bflb_gpio_init(display_gpio, 36, GPIO_INPUT | GPIO_PULLDOWN | GPIO_SMT_EN);
    bflb_mtimer_delay_us(5);
}

static void dc_output(void)
{
    bflb_gpio_init(display_gpio, 36, GPIO_FUNC_DBI_B | GPIO_ALTERNATE |
                   GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_2);
}

bool muse_board_button_read(unsigned pin, bool *high)
{
    if (pin != 36 || !bus_lock)
        return false;
    xSemaphoreTake(bus_lock, portMAX_DELAY);
    *high = bflb_gpio_read(display_gpio, pin) != 0;
    xSemaphoreGive(bus_lock);
    return true;
}
static void (*display_cycle)(void);

void board_lcd_dbi_type_b_gpio_init(void)
{
    struct bflb_device_s *gpio = bflb_device_get_by_name("gpio");
    const uint8_t pins[] = {12, 13, 14, 15, 16, 17, 18, 19, 0, 2, 36};
    for (unsigned i = 0; i < sizeof(pins); ++i)
        bflb_gpio_init(gpio, pins[i], GPIO_FUNC_DBI_B | GPIO_ALTERNATE |
                       GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_2);
}

int muse_board_audio_init(void)
{
    board_i2s_codec_gpio_init();
    const wave_player_hw_cfg_t hw = {
        .i2s_dev_name = "i2s0", .i2c_dev_name = "i2c0",
        .playback_backend = WAVE_PLAYER_BACKEND_I2S_CODEC,
        .capture_backend = WAVE_PLAYER_BACKEND_I2S_CODEC,
        .required_ext_codec_type = AUDIO_CODEC_TYPE_ES8388,
        /* LIN2/RIN2 is the microphone; LIN1/RIN1 is the attenuated
         * NS4150B speaker output. Merged RX FIFO halfwords place the
         * microphone in memory slot 1 and speaker reference in slot 0. */
        .capture_layout = {.mic_mask = 0x02, .ref_mask = 0x01},
    };
    return wave_player_init(&hw);
}

unsigned muse_board_pcm_playback_rate(unsigned source_rate)
{
    /* Keep narrowband content on the validated 24 kHz DAC path. */
    return source_rate == 8000U ? 24000U : source_rate;
}

bool muse_board_audio_start(bool speaker, unsigned rate, unsigned channels,
                            const muse_audio_hw_config_t *config)
{
    wave_player_stop();
    wave_record_enable(true);
    /* The SoC divider is only six bits. Choose an ES8388 MCLK/LRCK ratio
     * that fits, instead of truncating the divider at low sample rates.
     * Ratio encodings are ES8388 ADCCONTROL5/DACCONTROL2 single-speed codes. */
    static const struct { unsigned ratio; uint8_t code; } ratios[] = {
        {256, 2}, {384, 3}, {512, 4}, {768, 6}, {1024, 7}, {1536, 10},
    };
    if (!rate)
        return false;
    unsigned best_divisor = 0, best_ppm = UINT32_MAX;
    uint8_t code = 0;
    for (unsigned i = 0; i < sizeof(ratios) / sizeof(ratios[0]); ++i) {
        unsigned target = rate * ratios[i].ratio;
        unsigned divisor = (320000000U + target / 2U) / target;
        if (!divisor || divisor > 64U)
            continue;
        unsigned actual = 320000000U / divisor;
        unsigned delta = actual > target ? actual - target : target - actual;
        unsigned ppm = (uint64_t)delta * 1000000U / target;
        if (ppm < best_ppm) {
            best_ppm = ppm;
            best_divisor = divisor;
            code = ratios[i].code;
        }
    }
    if (!best_divisor)
        return false;
    muse_board_audio_clock(best_divisor - 1U);
    struct bflb_device_s *i2c = bflb_device_get_by_name("i2c0");
    if (!i2c || audio_codec_i2c_write_reg8(i2c, 0x10, 0x0d, code) ||
        audio_codec_i2c_write_reg8(i2c, 0x10, 0x18, code))
        return false;
    unsigned frames = rate == 8000U ? 160U : rate * 80U / 1000U;
    unsigned block = frames * 2U * sizeof(int16_t);
    /* muse_audio supplies one logical channel; the codec uses two I2S slots. */
    (void)channels;
    wave_player_config(rate, block, block, 1U);
    wave_player_set_mute(false);
    wave_player_set_volume(config ? config->volume : 70U);
    /* Capture DMA is started by config(); only playback needs its worker. */
    return !speaker || wave_player_start() == 0;
}

void muse_board_audio_clock(unsigned divider)
{
    GLB_Set_I2S_CLK(ENABLE, divider, GLB_I2S_DI_SEL_I2S_DI_INPUT,
                   GLB_I2S_DO_SEL_I2S_DO_OUTPT);
}
unsigned muse_board_audio_reference_hz(void)
{
    return bflb_clk_get_peripheral_clock(BFLB_DEVICE_TYPE_I2S, 0);
}
const char *muse_board_codec_name(void) { return "ES8388"; }
int muse_board_speaker_gpio(void) { return -1; }
const char *muse_board_audio_clock_source(bool bclk) { (void)bclk; return "mclk"; }
void muse_board_speaker_enable(bool enabled) { (void)enabled; }
bool muse_board_speaker_enabled(void) { return true; }

int muse_board_display_init(uint16_t *pixels, void (*frame_cycle)(void))
{
    display_gpio = bflb_device_get_by_name("gpio");
    bus_lock = xSemaphoreCreateMutexStatic(&bus_lock_storage);
    if (!display_gpio || !bus_lock)
        return -1;
    xSemaphoreTake(bus_lock, portMAX_DELAY);
    active_pixels = pixels;
    display_cycle = frame_cycle;
    board_lcd_dbi_type_b_gpio_init();
    bflb_mtimer_delay_ms(20);
    int rc = st7796_dbi_init();
    if (!rc) {
        st7796_dbi_draw_area(0, 0, MUSE_SCREEN_WIDTH - 1,
                             MUSE_SCREEN_HEIGHT - 1, 0x0000);
        if (display_cycle)
            display_cycle();
        st7796_dbi_draw_picture_blocking(0, 0, MUSE_SCREEN_WIDTH - 1,
                                         MUSE_SCREEN_HEIGHT - 1, pixels);
        if (display_cycle)
            display_cycle();
    }
    dc_input();
    xSemaphoreGive(bus_lock);
    return rc;
}

int muse_board_display_submit(uint16_t *pixels)
{
    xSemaphoreTake(bus_lock, portMAX_DELAY);
    dc_output();
    st7796_dbi_draw_picture_blocking(0, 0, MUSE_SCREEN_WIDTH - 1,
                                     MUSE_SCREEN_HEIGHT - 1, pixels);
    dc_input();
    active_pixels = pixels;
    xSemaphoreGive(bus_lock);
    if (display_cycle)
        display_cycle();
    return 0;
}

void *muse_board_display_active(void) { return active_pixels; }
void muse_board_display_timing(uint32_t *clock, uint32_t *pixels)
{
    /* DBI has no periodic scan-out event; bus throughput is not panel Hz. */
    *clock = 0;
    *pixels = (uint32_t)MUSE_SCREEN_WIDTH * MUSE_SCREEN_HEIGHT;
}


const char *muse_board_display_name(void) { return "ST7796_DBI"; }
