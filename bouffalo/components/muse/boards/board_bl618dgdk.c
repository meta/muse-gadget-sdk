/* BL618DGDK + EK79007 + JY6316 backend.
 * Wiring: board schematics and SDK BSP, validated on the user's hardware.
 * J2 shorted, J4 open; audio J4 -> board J13; speaker -> audio J1.
 * Preserve the validated four-slot BCLK and I2S reset startup sequence.
 */
#include "muse_board.h"
#include "muse_platform.h"
#include "muse_wave_player.h"
#include "bflb_clock.h"
#include "bflb_gpio.h"
#include "bflb_mtimer.h"
#include "bl618dg_glb.h"
#include "bl618dg_clock.h"
#include "audio_codec_jy6311.h"
#include "audio_codec_jy6166.h"
#include "audio_codec_internal.h"
#include "ek79007_wks70wsv114_dsi.h"
#include <stdlib.h>
unsigned muse_board_pcm_playback_rate(unsigned source_rate) { return source_rate; }
bool muse_board_audio_start(bool speaker, unsigned rate, unsigned channels,
                            const muse_audio_hw_config_t *config)
{
    bool i2s_reset = config->reset_i2s, sdk_prepare = config->prepare;
    bool dac_bclk = config->bclk, dsp_bypass = config->raw_dac;
    bool post_dac_feedback = config->feedback, output_speaker = config->speaker;
    unsigned volume = config->volume;

    wave_player_stop();
    /* FIFO clearing alone leaves the BL618DG DSP/LR merge phase unchanged.
     * A stopped/restarted stream could move the four-slot frame by two slots.
     * Reset only I2S after DMA/transport stop, before configuring new DMA. */
    if (i2s_reset && GLB_AHB_MCU_Software_Reset(GLB_AHB_MCU_SW_I2S) != SUCCESS)
        return false;
    GLB_Set_I2S_CLK(ENABLE, 0, GLB_I2S_DI_SEL_I2S_DI_INPUT, GLB_I2S_DO_SEL_I2S_DO_OUTPT);
    wave_record_enable(true);
    /* Keep the verified 20 ms recording/replay blocks at 8 kHz; use 80 ms
     * blocks for higher-rate playback to tolerate radio/RTOS scheduling. */
    unsigned frames = rate == 8000U ? 160 : rate * 80 / 1000;
    if (frames > WAVE_PLAYER_OUT_SAMPLES)
        frames = WAVE_PLAYER_OUT_SAMPLES;
    const unsigned block = frames * WAVE_PLAYER_OUT_CHANNELS * 2;
    if (speaker && sdk_prepare)
        wave_player_prepare(rate, block, block, 1);
    else
        wave_player_config(rate, block, block, 1);
    if (speaker) {
        /* CLKOUT3 uses the board's 24.576/22.5792 MHz I2S reference.
         * Codec divider/PLL tables require nominal Hz; the SoC clock query
         * truncates the PLL calculation by a few ppm. */
        unsigned mclk = rate % 11025 == 0 ? 22579200 : 24576000;
        JY6311_SysclkCfgTypeDef cfg = {
            .extclk_freq = dac_bclk ? rate * 16 * 4 : mclk,
            .extclk_src = dac_bclk ? JY6311_EXT_CLK_SRC_BCLK : JY6311_EXT_CLK_SRC_MCLK,
            .play_smp_rate = (JY6311_UserSmpRateETypeDef)rate,
            .rec_smp_rate =
                post_dac_feedback ? (JY6311_UserSmpRateETypeDef)rate : JY6311_USER_SR_NONE,
            .work_mode = JY6311_ADDA_WORK_MODE_NORMAL,
            .i2s_lrck_period = 64};
        if (jy6311_sysclk_cfg(0x44, &cfg) != JY6311_OK)
            return false;
    }
    if (speaker) {
        /* The board PA is wired to the validated single-ended DAC outputs.
         * Speaker selection controls the external PA, not DAC differential mode. */
        jy6311_play_path_cfg(0x44, JY6311_DAC_OUT_PATH_HEADPHONE);
        struct bflb_device_s *gpio = bflb_device_get_by_name("gpio");
        if (output_speaker)
            bflb_gpio_set(gpio, GPIO_PIN_48);
        else
            bflb_gpio_reset(gpio, GPIO_PIN_48);
    }
    if (speaker && dsp_bypass) {
        __JY6311_DAC_EQ_AllBand_Dis(0x44);
        __JY6311_DAC_DRC_Dis(0x44);
        __JY6311_DAC_Dig_MixerSrcADCDO_Dis(0x44);
        __JY6311_DAC_Dig_MixerSrcDACDI_En(0x44);
        __JY6311_DAC_AutoMute_Dis(0x44);
    }
    if (speaker && post_dac_feedback) {
        __JY6311_ADC_ModClkAll_En(0x44);
        __JY6311_ADC_Dig_En(0x44);
        __JY6311_ADC_DigVol_Set(0x44, 0xbf);
        __JY6311_ADC_EQ1_Dis(0x44);
        __JY6311_ADC_DRC_Dis(0x44);
        __JY6311_DAAD_Loop_En(0x44);
        __JY6311_I2S_TxL_MixerSrcDACDI_Dis(0x44);
        __JY6311_I2S_TxL_MixerGainADCDO_0dB(0x44);
        __JY6311_I2S_TxL_MixerSrcADCDO_En(0x44);
    }
    wave_player_set_mute(false);
    wave_player_set_volume(volume);
    printf("MUSE AUDIO_CLOCK i2s_ref_hz=%u mclk_gpio=6 clkout=3 pa_gpio=48 rate=%u channels=1 "
           "source_channels=%u\r\n",
           (unsigned)bflb_clk_get_peripheral_clock(BFLB_DEVICE_TYPE_I2S, 0), rate, channels);
    if (speaker && wave_player_start())
        return false;
    return true;
}
int muse_board_audio_init(void)
{
    wave_player_hw_cfg_t hw = {.i2s_dev_name = "i2s0",
                               .i2c_dev_name = "i2c0",
                               .playback_backend = WAVE_PLAYER_BACKEND_I2S_CODEC,
                               .capture_backend = WAVE_PLAYER_BACKEND_I2S_CODEC,
                               .required_ext_codec_type = AUDIO_CODEC_TYPE_JY6316,
                               .capture_layout = {.mic_mask = 0x08, .ref_mask = 0x01}};
    return wave_player_init(&hw);
}
void muse_board_audio_clock(unsigned divider)
{
    GLB_Set_I2S_CLK(ENABLE, divider, GLB_I2S_DI_SEL_I2S_DI_INPUT, GLB_I2S_DO_SEL_I2S_DO_OUTPT);
}
unsigned muse_board_audio_reference_hz(void)
{
    return bflb_clk_get_peripheral_clock(BFLB_DEVICE_TYPE_I2S, 0);
}
void muse_board_speaker_enable(bool enabled)
{
    struct bflb_device_s *gpio = bflb_device_get_by_name("gpio");
    if (enabled)
        bflb_gpio_set(gpio, GPIO_PIN_48);
    else
        bflb_gpio_reset(gpio, GPIO_PIN_48);
}
bool muse_board_speaker_enabled(void)
{
    return bflb_gpio_read(bflb_device_get_by_name("gpio"), GPIO_PIN_48);
}
int muse_board_display_init(uint16_t *pixels, void (*frame_cycle)(void))
{
    struct bflb_device_s *gpio = bflb_device_get_by_name("gpio");
    bflb_gpio_init(gpio, LCD_RESET_PIN, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_2);
    bflb_gpio_reset(gpio, LCD_RESET_PIN);
    bflb_mtimer_delay_ms(10);
    bflb_gpio_set(gpio, LCD_RESET_PIN);
    bflb_mtimer_delay_ms(120);
    int rc = ek79007_wks70wsv114_dsi_init(pixels);
    if (!rc)
        ek79007_wks70wsv114_dsi_frame_callback_register(MIPI_DSI_V2_FRAME_INT_TYPE_CYCLE,
                                                        frame_cycle);
    return rc;
}
int muse_board_display_submit(uint16_t *pixels)
{
    return ek79007_wks70wsv114_dsi_screen_switch(pixels);
}
void *muse_board_display_active(void)
{
    return ek79007_wks70wsv114_dsi_get_screen_using();
}
void muse_board_display_timing(uint32_t *clock, uint32_t *pixels)
{
    const mipi_dsi_v2_timing_t *timing = ek79007_wks70wsv114_dsi_get_timing();
    *clock = Clock_Peripheral_Clock_Get(BL_PERIPHERAL_CLOCK_DISPLAY);
    *pixels = (timing->width + timing->hsw + timing->hbp + timing->hfp) *
              (timing->height + timing->vsw + timing->vbp + timing->vfp);
}

/* BL618DG has a dedicated pairing input, configured by the core. */
bool muse_board_button_read(unsigned pin, bool *high)
{
    (void)pin;
    (void)high;
    return false;
}

const char *muse_board_codec_name(void) { return "JY6316"; }
int muse_board_speaker_gpio(void) { return 48; }
const char *muse_board_audio_clock_source(bool bclk) { return bclk ? "bclk" : "mclk"; }

const char *muse_board_display_name(void) { return "EK79007"; }
