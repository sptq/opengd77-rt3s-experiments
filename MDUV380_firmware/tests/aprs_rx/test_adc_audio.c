// Host test for the MD-9600 ADC audio path (interfaces/adcAudioRx.h): AFSK1200 frames sampled
// at 32 kHz by a 12 bit ADC around its mid level, with noise and a DC offset, go through
// adcAudioRxConvert() (sum of 4 -> 8 kHz, DC removal, scaling) in 640 sample DMA halves and must
// decode with aprsRxDecoder; also checks the DC removal, the level and the 1200 / 2200 Hz flatness.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "functions/aprsRxDecoder.h"
#include "interfaces/adcAudioRx.h"

#define ADC_RATE   ((double)ADC_AUDIO_RX_ADC_RATE)

static int decoded;
static uint8_t lastFrame[400];
static uint16_t lastLen;

static void cb(const uint8_t *f, uint16_t len)
{
	decoded++;
	memcpy(lastFrame, f, len);
	lastLen = len;
}

// --- AX.25 / AFSK encoder (as test_decoder.c) -------------------------------------------------
static uint8_t bits[20000];
static int nbits;
static void putBit(int b) { bits[nbits++] = (uint8_t)b; }

static void putByte(uint8_t v, int stuff, int *ones)
{
	for (int i = 0; i < 8; i++)
	{
		int b = (v >> i) & 1;
		putBit(b);
		if (stuff)
		{
			if (b) { if (++*ones == 5) { putBit(0); *ones = 0; } }
			else *ones = 0;
		}
	}
}

static uint16_t fcs(const uint8_t *d, int len)
{
	uint16_t crc = 0xFFFF;
	for (int i = 0; i < len; i++) { crc ^= d[i]; for (int b = 0; b < 8; b++) crc = (crc & 1) ? ((crc >> 1) ^ 0x8408) : (crc >> 1); }
	return crc ^ 0xFFFF;
}

static void addr(uint8_t *p, const char *call, int ssid, int last)
{
	int i = 0;
	for (; i < 6 && call[i]; i++) p[i] = (uint8_t)(call[i] << 1);
	for (; i < 6; i++) p[i] = ' ' << 1;
	p[6] = (uint8_t)(0x60 | (ssid << 1) | (last ? 1 : 0));
}

static int buildFrame(uint8_t *f, const char *info)
{
	int n = 0;
	addr(f + n, "APRS", 0, 0); n += 7;
	addr(f + n, "SP7TQ", 9, 0); n += 7;
	addr(f + n, "WIDE2", 1, 1); n += 7;
	f[n++] = 0x03; f[n++] = 0xF0;
	int il = (int)strlen(info); memcpy(f + n, info, il); n += il;
	uint16_t c = fcs(f, n);
	f[n++] = c & 0xFF; f[n++] = c >> 8;
	return n;
}

static void encodeFrame(const uint8_t *f, int len, int preFlags, int postFlags)
{
	int ones = 0;
	nbits = 0;
	for (int i = 0; i < preFlags; i++) putByte(0x7E, 0, &ones);
	ones = 0;
	for (int i = 0; i < len; i++) putByte(f[i], 1, &ones);
	for (int i = 0; i < postFlags; i++) putByte(0x7E, 0, &ones);
}

static double gauss(void)
{
	double u = (rand() + 1.0) / (RAND_MAX + 2.0), v = (rand() + 1.0) / (RAND_MAX + 2.0);
	return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}

static uint16_t quantise(double v)
{
	long q = lround(v);
	return (uint16_t)((q < 0) ? 0 : ((q > 4095) ? 4095 : q));
}

// 12 bit ADC samples at 32 kHz: 'mid' + amp * AFSK + noise (all in ADC counts)
static uint16_t raw[2000000];

static int modulate(double mid, double amp, double spaceAmp, double noise, double baud, int lead)
{
	int n = 0;
	double phase = 0, t = 0;
	int tone = 1;

	for (int i = 0; i < lead; i++) raw[n++] = quantise(mid + noise * gauss());
	for (int b = 0; b < nbits; b++)
	{
		if (bits[b] == 0) tone = !tone;
		t += ADC_RATE / baud;
		while (t >= 1.0)
		{
			double f = tone ? 1200.0 : 2200.0;
			double a = tone ? amp : (amp * spaceAmp);
			phase += 2 * M_PI * f / ADC_RATE;
			raw[n++] = quantise(mid + a * sin(phase) + noise * gauss());
			t -= 1.0;
		}
	}
	for (int i = 0; i < lead; i++) raw[n++] = quantise(mid + noise * gauss());
	return n - (n % ADC_AUDIO_RX_DMA_HALF);
}

// feeds 'n' ADC samples as DMA halves, as the interrupt does
static void feed(adcAudioRxFilter_t *flt, int n)
{
	int16_t block[ADC_AUDIO_RX_BLOCK];

	for (int i = 0; i < n; i += ADC_AUDIO_RX_DMA_HALF)
	{
		adcAudioRxConvert(flt, &raw[i], block, ADC_AUDIO_RX_BLOCK);
		aprsRxDecoderProcess(block, ADC_AUDIO_RX_BLOCK, 1U);
	}
}

static int run(const char *name, double mid, double amp, double spaceAmp, double noise, double baud, int frames)
{
	uint8_t f[400];
	adcAudioRxFilter_t flt;
	int len = buildFrame(f, "!5145.55N/01927.35E-MD-9600 ADC audio path test");

	decoded = 0;
	lastLen = 0;
	aprsRxDecoderInit(cb);
	adcAudioRxFilterReset(&flt);
	for (int k = 0; k < frames; k++)
	{
		encodeFrame(f, len, 25, 3);
		feed(&flt, modulate(mid, amp, spaceAmp, noise, baud, 3200 + (k * 151) % 1600));
	}
	int ok = (lastLen == len - 2) && (memcmp(lastFrame, f, len - 2) == 0);
	printf("%-40s %3d/%d decoded  content=%s\n", name, decoded, frames, ok ? "OK" : "BAD");
	return ok ? decoded : 0;
}

// rms of the converted output of a sine at 'freq' (after the DC tracker has settled)
static double toneRms(double freq, double mid, double amp, double *mean)
{
	adcAudioRxFilter_t flt;
	int16_t block[ADC_AUDIO_RX_BLOCK];
	int n = 64 * ADC_AUDIO_RX_DMA_HALF;
	double sum = 0, sum2 = 0;
	int cnt = 0;

	for (int i = 0; i < n; i++) raw[i] = quantise(mid + amp * sin(2 * M_PI * freq * i / ADC_RATE));
	adcAudioRxFilterReset(&flt);
	for (int i = 0; i < n; i += ADC_AUDIO_RX_DMA_HALF)
	{
		adcAudioRxConvert(&flt, &raw[i], block, ADC_AUDIO_RX_BLOCK);
		if (i >= (16 * ADC_AUDIO_RX_DMA_HALF))
		{
			for (int j = 0; j < (int)ADC_AUDIO_RX_BLOCK; j++) { sum += block[j]; sum2 += (double)block[j] * block[j]; cnt++; }
		}
	}
	*mean = sum / cnt;
	return sqrt(sum2 / cnt);
}

int main(void)
{
	int fails = 0;
	double mean;

	srand(7);

	// level: an ADC full scale sine (+-2047 counts) comes out near int16 full scale, DC removed
	double fs = toneRms(1000.0, 2048.0, 2047.0, &mean);
	printf("full scale 1 kHz: rms %.0f (ideal %.0f), mean %.1f\n", fs, 32767.0 / sqrt(2.0), mean);
	fails += (fs < 20000.0) || (fs > 23800.0) || (fabs(mean) > 50.0);

	// DC removal with the ADC mid level far off centre
	toneRms(1000.0, 1500.0, 300.0, &mean);
	printf("mid level 1500: mean %.1f\n", mean);
	fails += (fabs(mean) > 50.0);

	// 1200 / 2200 Hz flatness of the sum of 4 (boxcar), within 1.5 dB
	double m = toneRms(1200.0, 2048.0, 500.0, &mean);
	double s = toneRms(2200.0, 2048.0, 500.0, &mean);
	printf("1200 Hz rms %.0f, 2200 Hz rms %.0f (%.2f dB)\n", m, s, 20 * log10(s / m));
	fails += (fabs(20 * log10(s / m)) > 1.5);

	fails += run("clean, 300 counts", 2048, 300, 1.0, 0.0, 1200, 10) != 10;
	fails += run("weak, 40 counts", 2048, 40, 1.0, 0.0, 1200, 10) != 10;
	fails += run("mid 1700, 300 counts, noise 40", 1700, 300, 1.0, 40.0, 1200, 10) < 9;
	fails += run("de-emph twist (space -6 dB), noise 30", 2048, 300, 0.5, 30.0, 1200, 10) < 9;
	fails += run("baud +1%, noise 30", 2048, 300, 1.0, 30.0, 1212, 10) < 9;
	fails += run("loud, clipping at the ADC rails", 2048, 2600, 1.0, 0.0, 1200, 10) < 9;
	run("noise 120 (SNR ~ 7 dB)", 2048, 300, 1.0, 120.0, 1200, 10);

	printf(fails ? "FAILED (%d)\n" : "ALL REQUIRED PASSED\n", fails);
	return fails;
}
