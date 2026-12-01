/*
 * Fork: FM RX audio capture through the ADC (MD-9600), by Marcin SP7TQ.
 *
 * On the MD-9600 the FM audio does not pass through the HR-C6000, so the APRS / DTMF / CW / STQC /
 * SSTV decoders (functions/aprsRx.c) cannot take it from the I2S as on the RT3S. The demodulated
 * RX audio of the selcall decoder line (RX_2T_5T, PC3 = ADC2_IN13) is sampled instead:
 *
 *   TIM2 update (TRGO) at 32 kHz -> ADC2 regular conversion of IN13 -> DMA2 stream 3 channel 1,
 *   circular, 2 x 640 samples -> half / full transfer IRQ every 20 ms -> adcAudioRxConvert():
 *   sum of 4 (8 kHz, a cheap anti alias boxcar), DC removal, scaled to the int16 range ->
 *   aprsRxProcessAudio(160 samples, as one I2S buffer on the RT3S).
 *
 * The driver itself (interfaces/adcAudioRx.c) exposes the i2sAprsRx* API of interfaces/i2s.h.
 * The conversion below is plain C so that the host tests can run it (tests/aprs_rx).
 *
 * Use of this source code or binary releases for commercial purposes is
 * strictly forbidden (see license.txt).
 */
#ifndef _OPENGD77_ADC_AUDIO_RX_H_
#define _OPENGD77_ADC_AUDIO_RX_H_

#include <stdint.h>
#include <stdbool.h>

#define ADC_AUDIO_RX_RATE         8000U  // what the decoders expect (APRS_RX_SAMPLE_RATE)
#define ADC_AUDIO_RX_OVERSAMPLE   4U     // ADC at 32 kHz, 4 samples summed per output sample
#define ADC_AUDIO_RX_ADC_RATE     (ADC_AUDIO_RX_RATE * ADC_AUDIO_RX_OVERSAMPLE)
#define ADC_AUDIO_RX_BLOCK        160U   // output samples per DMA half (20 ms), as one I2S buffer
#define ADC_AUDIO_RX_DMA_HALF     (ADC_AUDIO_RX_BLOCK * ADC_AUDIO_RX_OVERSAMPLE)
#define ADC_AUDIO_RX_GAIN_SHIFT   2      // 4 x 12 bit = 14 bit, << 2: ADC full scale = int16 full scale
#define ADC_AUDIO_RX_DC_SHIFT     9      // DC tracker time constant 512 samples (64 ms, ~2.5 Hz)

typedef struct
{
	int32_t dcQ8;    // DC level of the summed samples, 8 fractional bits
	bool    primed;  // dcQ8 set from the first sample
} adcAudioRxFilter_t;

static inline void adcAudioRxFilterReset(adcAudioRxFilter_t *f)
{
	f->dcQ8 = 0;
	f->primed = false;
}

// 'count' output samples from 'count' * ADC_AUDIO_RX_OVERSAMPLE right aligned 12 bit ADC samples
static inline void adcAudioRxConvert(adcAudioRxFilter_t *f, const uint16_t *raw, int16_t *out, uint32_t count)
{
	int32_t dc = f->dcQ8;

	if (f->primed == false)
	{
		dc = ((int32_t)(raw[0] + raw[1] + raw[2] + raw[3]) << 8);
		f->primed = true;
	}

	for (uint32_t i = 0U; i < count; i++)
	{
		int32_t s = (int32_t)(raw[0] + raw[1] + raw[2] + raw[3]);
		int32_t y;

		raw += ADC_AUDIO_RX_OVERSAMPLE;
		y = ((s - (dc >> 8)) << ADC_AUDIO_RX_GAIN_SHIFT);
		dc += (((s << 8) - dc) >> ADC_AUDIO_RX_DC_SHIFT);

		if (y > 32767)
		{
			y = 32767;
		}
		else if (y < -32768)
		{
			y = -32768;
		}
		out[i] = (int16_t)y;
	}
	f->dcQ8 = dc;
}

#endif
