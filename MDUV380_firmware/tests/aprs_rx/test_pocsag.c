/*
 * Host test for the POCSAG receive decoder (pocsagRx.c).
 *
 * Builds POCSAG transmissions (preamble, sync, batches, BCH / parity, numeric and alphanumeric
 * pages), turns them into 8 kHz audio with optional noise, DC offset, AC coupling, inverted
 * polarity and clock error, and checks what the decoder delivers.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <stdbool.h>
#include "functions/pocsagRx.h"

#define SYNC 0x7CD215D8UL
#define IDLE 0x7A89C197UL
#define FS   8000.0

static int failures = 0;
static int checks = 0;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("  FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---------------------------------------------------------------- received pages

#define MAX_RX 32
static pocsagRxMessage_t rx[MAX_RX];
static int rxCount;

static void onMessage(const pocsagRxMessage_t *m)
{
	if (rxCount < MAX_RX)
	{
		rx[rxCount++] = *m;
	}
}

// ---------------------------------------------------------------- random

static uint32_t rngState = 12345U;

static double frand(void)
{
	rngState = rngState * 1664525U + 1013904223U;
	return ((double)(rngState >> 8) / 16777216.0);
}

static double gauss(void)
{
	double s = 0.0;

	for (int i = 0; i < 12; i++)
	{
		s += frand();
	}
	return (s - 6.0);
}

// ---------------------------------------------------------------- transmitter

typedef struct
{
	uint32_t ric;
	uint8_t function;
	bool numeric;
	const char *text;
} page_t;

#define MAX_BITS 400000
static uint8_t txBits[MAX_BITS];
static int txBitCount;

static void putBit(int b)
{
	txBits[txBitCount++] = (uint8_t)b;
}

static void putWord(uint32_t w)
{
	for (int i = 31; i >= 0; i--)
	{
		putBit((w >> i) & 1U);
	}
}

static int numericIndex(char c)
{
	static const char tab[] = "0123456789*U -][";

	for (int i = 0; i < 16; i++)
	{
		if (tab[i] == c)
		{
			return i;
		}
	}
	return 12;
}

// text -> sequence of 20 bit data words
static int textToWords(const page_t *p, uint32_t *words)
{
	uint8_t bits[2048];
	int n = 0;

	if (p->numeric)
	{
		for (const char *s = p->text; *s; s++)
		{
			int d = numericIndex(*s);
			for (int b = 0; b < 4; b++)
			{
				bits[n++] = (uint8_t)((d >> b) & 1);
			}
		}
		while (n % 20)
		{
			int d = 12; // space
			for (int b = 0; b < 4; b++)
			{
				bits[n++] = (uint8_t)((d >> b) & 1);
			}
		}
	}
	else
	{
		for (const char *s = p->text; *s; s++)
		{
			for (int b = 0; b < 7; b++)
			{
				bits[n++] = (uint8_t)((*s >> b) & 1);
			}
		}
		for (int b = 0; b < 7; b++) // EOT
		{
			bits[n++] = (uint8_t)((0x04 >> b) & 1);
		}
		while (n % 20)
		{
			bits[n++] = 0;
		}
	}

	int count = n / 20;
	for (int i = 0; i < count; i++)
	{
		uint32_t v = 0;
		for (int b = 0; b < 20; b++)
		{
			v = (v << 1) | bits[i * 20 + b];
		}
		words[i] = v;
	}
	return count;
}

// slot list of codewords (without the sync words), then bits with a sync before every 16
#define MAX_SLOTS 4096
static uint32_t slots[MAX_SLOTS];
static int slotCount;

static void buildTransmission(const page_t *pages, int pageCount, int errorSlotA, int errorSlotB)
{
	int cursor = 0;

	txBitCount = 0;
	slotCount = 0;
	for (int i = 0; i < MAX_SLOTS; i++)
	{
		slots[i] = (uint32_t)IDLE;
	}

	for (int p = 0; p < pageCount; p++)
	{
		uint32_t words[128];
		int n = textToWords(&pages[p], words);
		int frame = (int)(pages[p].ric & 7U);

		while ((cursor % 16) != (2 * frame))
		{
			cursor++;
		}
		uint32_t addr = ((pages[p].ric >> 3) & 0x3FFFFU) << 2 | (pages[p].function & 3U);
		slots[cursor++] = pocsagEncodeCodeword(addr); // flag 0
		for (int i = 0; i < n; i++)
		{
			slots[cursor++] = pocsagEncodeCodeword((1UL << 20) | words[i]);
		}
		// the end of this page: at least one idle slot before the next address
		cursor++;
	}

	slotCount = ((cursor + 15) / 16) * 16;
	if (slotCount == 0)
	{
		slotCount = 16;
	}

	// bit errors: flip 1 bit in slot A, 2 bits in slot B
	if (errorSlotA >= 0)
	{
		slots[errorSlotA] ^= (1UL << 20);
	}
	if (errorSlotB >= 0)
	{
		slots[errorSlotB] ^= (1UL << 5) | (1UL << 27);
	}

	for (int i = 0; i < 576; i++) // preamble
	{
		putBit(i & 1 ? 0 : 1);
	}
	for (int s = 0; s < slotCount; s++)
	{
		if ((s % 16) == 0)
		{
			putWord((uint32_t)SYNC);
		}
		putWord(slots[s]);
	}
}

typedef struct
{
	double baud;
	double amplitude;
	double noise;        // sigma, same unit as amplitude
	double dcOffset;
	double hpfHz;        // 0: DC coupled
	double clockError;   // 0.003: transmitter 0.3 % fast
	bool   invert;
	double leadSec;
	double tailSec;
} channel_t;

static int16_t *audio;
static int audioCount;

static void modulate(const channel_t *ch)
{
	double spb = FS / (ch->baud * (1.0 + ch->clockError));
	int lead = (int)(ch->leadSec * FS);
	int tail = (int)(ch->tailSec * FS);
	int body = (int)(txBitCount * spb);
	double hpAlpha = 0.0;
	double lpState = 0.0;
	double hpIn = 0.0;
	double hpOut = 0.0;

	audioCount = lead + body + tail;
	audio = realloc(audio, sizeof(int16_t) * (size_t)audioCount);

	if (ch->hpfHz > 0.0)
	{
		double rc = 1.0 / (2.0 * M_PI * ch->hpfHz);
		hpAlpha = rc / (rc + 1.0 / FS);
	}

	for (int i = 0; i < audioCount; i++)
	{
		double v = 0.0;

		if ((i >= lead) && (i < (lead + body)))
		{
			int bit = txBits[(int)((i - lead) / spb)];
			v = (bit ? 1.0 : -1.0) * ch->amplitude;
			if (ch->invert)
			{
				v = -v;
			}
		}
		// roughly the radio: band limited
		lpState += 0.55 * (v - lpState);
		double y = lpState + ch->dcOffset;

		if (ch->hpfHz > 0.0)
		{
			hpOut = hpAlpha * (hpOut + y - hpIn);
			hpIn = y;
			y = hpOut;
		}
		y += ch->noise * gauss();
		if (y > 32767.0) y = 32767.0;
		if (y < -32768.0) y = -32768.0;
		audio[i] = (int16_t)lrint(y);
	}
}

static void runDecoder(uint32_t stride)
{
	rxCount = 0;
	pocsagRxInit(onMessage);

	if (stride == 1U)
	{
		for (int i = 0; i < audioCount; i += 256)
		{
			int n = (audioCount - i) < 256 ? (audioCount - i) : 256;
			pocsagRxProcess(&audio[i], (uint32_t)n, 1U);
		}
	}
	else
	{
		int16_t *wide = malloc(sizeof(int16_t) * (size_t)audioCount * stride);
		for (int i = 0; i < audioCount; i++)
		{
			wide[i * (int)stride] = audio[i];
			wide[i * (int)stride + 1] = 0;
		}
		for (int i = 0; i < audioCount; i += 256)
		{
			int n = (audioCount - i) < 256 ? (audioCount - i) : 256;
			pocsagRxProcess(&wide[i * (int)stride], (uint32_t)n, stride);
		}
		free(wide);
	}
}

static channel_t cleanChannel(double baud)
{
	channel_t c;

	memset(&c, 0, sizeof(c));
	c.baud = baud;
	c.amplitude = 6000.0;
	c.leadSec = 0.3;
	c.tailSec = 0.5;
	return c;
}

// ---------------------------------------------------------------- tests

static void testBch(void)
{
	printf("BCH / parity\n");
	int fixed1 = 0, fixed2 = 0, total1 = 0, total2 = 0;
	uint32_t msg = 0x1ABCDE;
	uint32_t cw = pocsagEncodeCodeword(msg);
	uint8_t e = 9;
	uint32_t t = cw;

	CHECK(pocsagCorrectCodeword(&t, 2, &e) && (e == 0) && (t == cw), "clean word");
	CHECK(pocsagEncodeCodeword(0) == 0U, "empty codeword is zero");
	CHECK(pocsagEncodeCodeword(0x1F0000 >> 0) != 0U, "non empty");

	for (int a = 0; a < 32; a++)
	{
		t = cw ^ (1UL << a);
		total1++;
		if (pocsagCorrectCodeword(&t, 2, &e) && (t == cw) && (e == 1))
		{
			fixed1++;
		}
		for (int b = a + 1; b < 32; b++)
		{
			t = cw ^ (1UL << a) ^ (1UL << b);
			total2++;
			if (pocsagCorrectCodeword(&t, 2, &e) && (t == cw) && (e == 2))
			{
				fixed2++;
			}
		}
	}
	CHECK(fixed1 == total1, "single errors fixed %d / %d", fixed1, total1);
	CHECK(fixed2 == total2, "double errors fixed %d / %d", fixed2, total2);

	t = cw ^ (1UL << 7);
	CHECK(!pocsagCorrectCodeword(&t, 0, &e), "no correction allowed");
	t = cw ^ (1UL << 7) ^ (1UL << 9);
	CHECK(!pocsagCorrectCodeword(&t, 1, &e), "two errors with max 1");

	// the idle codeword is a valid codeword
	t = (uint32_t)IDLE;
	CHECK(pocsagCorrectCodeword(&t, 0, &e) && (e == 0), "idle codeword valid");
}

static void testSimple(double baud, bool numeric, bool invert, int stride)
{
	static const page_t numPage = { 1234567U, 0, true, "0815 12-34 U" };
	static const page_t alphaPage = { 1999999U, 3, false, "Test 123: Hallo Welt!" };
	const page_t *p = numeric ? &numPage : &alphaPage;
	channel_t ch = cleanChannel(baud);

	printf("%s %.0f baud%s%s\n", numeric ? "numeric" : "alpha", baud, invert ? ", inverted" : "", stride == 2 ? ", stereo stride" : "");
	ch.invert = invert;
	buildTransmission(p, 1, -1, -1);
	modulate(&ch);
	runDecoder((uint32_t)stride);

	CHECK(rxCount == 1, "got %d pages", rxCount);
	if (rxCount >= 1)
	{
		CHECK(rx[0].ric == p->ric, "ric %u", (unsigned)rx[0].ric);
		CHECK(rx[0].function == p->function, "function %u", rx[0].function);
		CHECK(rx[0].baud == (uint16_t)baud, "baud %u", rx[0].baud);
		CHECK(rx[0].numeric == numeric, "numeric flag");
		CHECK(rx[0].inverted == invert, "inverted flag");
		if (numeric)
		{
			// the page is padded with spaces to a multiple of 20 bits
			CHECK(strncmp(rx[0].text, p->text, strlen(p->text)) == 0, "text '%s'", rx[0].text);
		}
		else
		{
			CHECK(strcmp(rx[0].text, p->text) == 0, "text '%s'", rx[0].text);
		}
		CHECK(rx[0].damaged == 0 && rx[0].corrected == 0, "damaged %u corrected %u", rx[0].damaged, rx[0].corrected);
	}
}

static void testLongMultiBatch(void)
{
	static const page_t p = { 7777U, 3, false,
		"A long alphanumeric page that runs over several batches of the POCSAG transmission, 0123456789" };
	channel_t ch = cleanChannel(1200.0);

	printf("long page over several batches\n");
	buildTransmission(&p, 1, -1, -1);
	modulate(&ch);
	runDecoder(1U);
	CHECK(rxCount == 1, "got %d pages", rxCount);
	if (rxCount >= 1)
	{
		CHECK(strcmp(rx[0].text, p.text) == 0, "text '%s'", rx[0].text);
		CHECK(rx[0].ric == 7777U, "ric %u", (unsigned)rx[0].ric);
	}
}

static void testTruncation(void)
{
	char longText[300];
	page_t p = { 4242U, 3, false, longText };
	channel_t ch = cleanChannel(1200.0);

	printf("page longer than the buffer\n");
	for (int i = 0; i < 200; i++)
	{
		longText[i] = (char)('a' + (i % 26));
	}
	longText[200] = '\0';
	buildTransmission(&p, 1, -1, -1);
	modulate(&ch);
	runDecoder(1U);
	CHECK(rxCount == 1, "got %d pages", rxCount);
	if (rxCount >= 1)
	{
		CHECK(rx[0].truncated, "truncated flag");
		CHECK(strlen(rx[0].text) == (POCSAG_RX_TEXT_LEN - 1U), "length %zu", strlen(rx[0].text));
		CHECK(strncmp(rx[0].text, longText, POCSAG_RX_TEXT_LEN - 1U) == 0, "text start");
	}
}

static void testTwoPages(void)
{
	static const page_t pages[2] =
	{
		{ 1000001U, 3, false, "first page" },
		{ 1000006U, 0, true,  "112233" }
	};
	channel_t ch = cleanChannel(1200.0);

	printf("two pages in one transmission\n");
	buildTransmission(pages, 2, -1, -1);
	modulate(&ch);
	runDecoder(1U);
	CHECK(rxCount == 2, "got %d pages", rxCount);
	if (rxCount >= 2)
	{
		CHECK(rx[0].ric == 1000001U && strcmp(rx[0].text, "first page") == 0, "page 1 '%s' ric %u", rx[0].text, (unsigned)rx[0].ric);
		CHECK(rx[1].ric == 1000006U && strncmp(rx[1].text, "112233", 6) == 0, "page 2 '%s' ric %u", rx[1].text, (unsigned)rx[1].ric);
	}
}

static void testToneOnly(void)
{
	static const page_t p = { 555U, 1, false, "" };
	channel_t ch = cleanChannel(512.0);

	printf("tone only page\n");
	buildTransmission(&p, 1, -1, -1);
	// textToWords produced only an EOT word for the empty text; make it a real tone-only page
	slots[(555 & 7) * 2 + 1] = (uint32_t)IDLE;
	txBitCount = 0;
	for (int i = 0; i < 576; i++) putBit(i & 1 ? 0 : 1);
	for (int s = 0; s < slotCount; s++)
	{
		if ((s % 16) == 0) { for (int b = 31; b >= 0; b--) putBit(((uint32_t)SYNC >> b) & 1U); }
		for (int b = 31; b >= 0; b--) putBit((slots[s] >> b) & 1U);
	}
	modulate(&ch);
	runDecoder(1U);
	CHECK(rxCount == 1, "got %d pages", rxCount);
	if (rxCount >= 1)
	{
		CHECK(rx[0].ric == 555U && rx[0].text[0] == '\0', "ric %u text '%s'", (unsigned)rx[0].ric, rx[0].text);
	}
}

static void testBitErrors(void)
{
	static const page_t p = { 3141592U, 3, false, "Bit errors get corrected by BCH" };
	channel_t ch = cleanChannel(1200.0);
	int addrSlot = (int)(p.ric & 7U) * 2;

	printf("bit errors in codewords\n");
	buildTransmission(&p, 1, addrSlot + 2, addrSlot + 3);
	modulate(&ch);
	runDecoder(1U);
	CHECK(rxCount == 1, "got %d pages", rxCount);
	if (rxCount >= 1)
	{
		CHECK(strcmp(rx[0].text, p.text) == 0, "text '%s'", rx[0].text);
		CHECK(rx[0].corrected >= 2, "corrected %u", rx[0].corrected);
		CHECK(rx[0].damaged == 0, "damaged %u", rx[0].damaged);
	}
}

static void testUnreadableWord(void)
{
	static const page_t p = { 31415U, 3, false, "ABCDEFGHIJKLMNOPQRSTUVWXYZ" };
	channel_t ch = cleanChannel(1200.0);
	int addrSlot = (int)(p.ric & 7U) * 2;

	printf("unreadable codeword gives '?'\n");
	buildTransmission(&p, 1, -1, -1);
	slots[addrSlot + 2] ^= (1UL << 3) | (1UL << 9) | (1UL << 15) | (1UL << 21) | (1UL << 28); // 5 errors
	txBitCount = 0;
	for (int i = 0; i < 576; i++) putBit(i & 1 ? 0 : 1);
	for (int s = 0; s < slotCount; s++)
	{
		if ((s % 16) == 0) { for (int b = 31; b >= 0; b--) putBit(((uint32_t)SYNC >> b) & 1U); }
		for (int b = 31; b >= 0; b--) putBit((slots[s] >> b) & 1U);
	}
	modulate(&ch);
	runDecoder(1U);
	CHECK(rxCount == 1, "got %d pages", rxCount);
	if (rxCount >= 1)
	{
		CHECK(rx[0].damaged >= 1, "damaged %u", rx[0].damaged);
		CHECK(strchr(rx[0].text, '?') != NULL, "text '%s'", rx[0].text);
		// the text after the lost word is still aligned
		CHECK(strstr(rx[0].text, "UVWXYZ") != NULL, "tail '%s'", rx[0].text);
	}
}

static void testHostileChannel(double baud, double hpf, double noise, double dc, double clockErr, bool invert)
{
	static const page_t p = { 1048575U, 3, false, "Noise, DC offset and clock error" };
	channel_t ch = cleanChannel(baud);
	int ok = 0;
	const int runs = 6;

	printf("%.0f baud: noise %.0f, DC %.0f, HPF %.0f Hz, clock %+.2f %%%s\n", baud, noise, dc, hpf, clockErr * 100.0, invert ? ", inverted" : "");
	ch.noise = noise;
	ch.dcOffset = dc;
	ch.hpfHz = hpf;
	ch.clockError = clockErr;
	ch.invert = invert;
	buildTransmission(&p, 1, -1, -1);
	for (int r = 0; r < runs; r++)
	{
		rngState = 1000U + (uint32_t)r * 7919U;
		modulate(&ch);
		runDecoder(1U);
		if ((rxCount == 1) && (strcmp(rx[0].text, p.text) == 0))
		{
			ok++;
		}
	}
	CHECK(ok >= runs - 1, "decoded %d of %d runs", ok, runs);
}

static void testNoiseOnly(void)
{
	printf("noise only: no pages\n");
	audioCount = (int)(120.0 * FS);
	audio = realloc(audio, sizeof(int16_t) * (size_t)audioCount);
	rngState = 99U;
	for (int i = 0; i < audioCount; i++)
	{
		audio[i] = (int16_t)lrint(2500.0 * gauss());
	}
	runDecoder(1U);
	CHECK(rxCount == 0, "got %d pages from noise", rxCount);
	pocsagRxStats_t st;
	pocsagRxGetStats(&st);
	printf("  (batches locked on noise: %u, bad codewords: %u)\n", (unsigned)st.batches, (unsigned)st.codewordsBad);
}

static void testSilence(void)
{
	printf("silence: no pages\n");
	audioCount = (int)(10.0 * FS);
	audio = realloc(audio, sizeof(int16_t) * (size_t)audioCount);
	memset(audio, 0, sizeof(int16_t) * (size_t)audioCount);
	runDecoder(1U);
	CHECK(rxCount == 0, "got %d pages", rxCount);
}

int main(void)
{
	testBch();
	testSimple(512.0, true, false, 1);
	testSimple(512.0, false, false, 1);
	testSimple(1200.0, true, false, 1);
	testSimple(1200.0, false, false, 1);
	testSimple(1200.0, false, true, 1);
	testSimple(1200.0, false, false, 2);
	testSimple(2400.0, true, false, 1);
	testSimple(2400.0, false, true, 1);
	testLongMultiBatch();
	testTruncation();
	testTwoPages();
	testToneOnly();
	testBitErrors();
	testUnreadableWord();
	testHostileChannel(1200.0, 0.0, 800.0, 0.0, 0.0, false);
	testHostileChannel(1200.0, 0.0, 400.0, 1500.0, 0.003, true);
	testHostileChannel(1200.0, 80.0, 500.0, 800.0, -0.003, false);
	testHostileChannel(512.0, 80.0, 500.0, 0.0, 0.002, false);
	testHostileChannel(512.0, 0.0, 1000.0, 0.0, -0.002, true);
	testNoiseOnly();
	testSilence();

	free(audio);
	printf("\n%d checks, %d failures\n", checks, failures);
	return (failures == 0) ? 0 : 1;
}
