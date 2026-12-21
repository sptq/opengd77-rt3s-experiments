/*
 * Fork: POCSAG (paging) receive decoder core. See pocsagRx.h.
 *
 * Per baud rate (512 / 1200 / 2400):
 *   one pole low pass -> adaptive Schmitt trigger (hi / lo trackers, so audio with a DC offset
 *   and AC coupled audio, where long runs of equal bits decay towards the middle, both work)
 *   -> DPLL on the Schmitt edges, bit sampled in the middle of the bit period
 *   -> sync word search (both polarities) -> batches of 16 codewords -> BCH / parity
 *   -> address / message assembly.
 *
 * Use of this source code or binary releases for commercial purposes is
 * strictly forbidden (see license.txt).
 */
#include <string.h>
#include "functions/pocsagRx.h"

#define POCSAG_SYNC          0x7CD215D8UL
#define POCSAG_IDLE          0x7A89C197UL
#define POCSAG_BCH_POLY      0x769UL   // x^10 + x^9 + x^8 + x^6 + x^5 + x^3 + 1
#define POCSAG_BATCH_WORDS   16U

#define POCSAG_SYNC_ACQUIRE_ERRORS   1U   // bit errors allowed in the sync word that starts a lock
#define POCSAG_SYNC_KEEP_ERRORS      4U   // ... in the sync words of the following batches
#define POCSAG_MAX_BAD_PER_BATCH     8U   // more unreadable codewords than this: noise, drop the lock

#define POCSAG_CHANNELS      3U
#define POCSAG_MIN_AMPLITUDE 120.0f       // peak to peak / 2 below this: no signal, no edges
#define POCSAG_SCHMITT       0.30f        // fraction of the amplitude around the middle where the Schmitt trigger flips
#define POCSAG_SCHMITT_2400  0.10f        // 2400 baud: a single bit is 3.3 samples wide and only reaches a fraction of the swing
#define POCSAG_TRACK_TC_S    0.25f        // hi / lo tracker decay
#define POCSAG_PLL_GAIN      0.12f

typedef enum
{
	CH_SEARCH = 0,
	CH_BATCH,
	CH_SYNC
} chState_t;

typedef struct
{
	uint16_t baud;
	float    lpAlpha;
	float    phaseInc;
	float    lp;
	float    hi;
	float    lo;
	float    phase;
	bool     sampled;
	bool     level;       // Schmitt trigger output
	float    schmitt;

	uint32_t shift;       // last 32 bits (raw polarity)
	chState_t state;
	bool     inverted;
	uint8_t  bitCount;
	uint8_t  wordIndex;   // 0..15 inside the batch
	uint8_t  badInBatch;

	// message assembly
	bool     msgActive;
	bool     msgEnded;    // EOT seen, ignore the rest until the next address
	uint8_t  textLen;
	uint32_t accBits;
	uint32_t accBad;
	uint8_t  accLen;
	pocsagRxMessage_t msg;
} pocsagChannel_t;

static pocsagChannel_t channels[POCSAG_CHANNELS];
static pocsagRxCallback_t callback;
static pocsagRxStats_t stats;
static uint16_t syndromeOfBit[32]; // index 1..31: syndrome of an error in codeword bit 'k'
static bool tablesReady = false;

static const char numericChars[16] = { '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '*', 'U', ' ', '-', ']', '[' };

static uint32_t popcount32(uint32_t v)
{
	v = v - ((v >> 1) & 0x55555555UL);
	v = (v & 0x33333333UL) + ((v >> 2) & 0x33333333UL);
	v = (v + (v >> 4)) & 0x0F0F0F0FUL;
	return (v * 0x01010101UL) >> 24;
}

// 10 bit remainder of a 31 bit value (21 message bits + 10 check bits) modulo the generator
static uint32_t bchRemainder(uint32_t v31)
{
	for (int i = 30; i >= 10; i--)
	{
		if (v31 & (1UL << i))
		{
			v31 ^= (POCSAG_BCH_POLY << (i - 10));
		}
	}
	return (v31 & 0x3FFUL);
}

static void initTables(void)
{
	for (uint32_t k = 1U; k <= 31U; k++)
	{
		syndromeOfBit[k] = (uint16_t)bchRemainder(1UL << (k - 1U));
	}
	tablesReady = true;
}

uint32_t pocsagEncodeCodeword(uint32_t message21)
{
	uint32_t check = bchRemainder((message21 & 0x1FFFFFUL) << 10);
	uint32_t word = ((message21 & 0x1FFFFFUL) << 11) | (check << 1);

	if (popcount32(word) & 1U)
	{
		word |= 1UL;
	}
	return word;
}

bool pocsagCorrectCodeword(uint32_t *codeword, uint8_t maxErrors, uint8_t *errors)
{
	uint32_t w = *codeword;
	uint32_t s;

	if (!tablesReady)
	{
		initTables();
	}

	s = bchRemainder(w >> 1);

	if (s == 0U)
	{
		if ((popcount32(w) & 1U) == 0U)
		{
			*errors = 0U;
			return true;
		}
		if (maxErrors >= 1U) // only the parity bit is wrong
		{
			*codeword = w ^ 1UL;
			*errors = 1U;
			return true;
		}
		return false;
	}

	if (maxErrors == 0U)
	{
		return false;
	}

	// one error in bits 1..31
	for (uint32_t k = 1U; k <= 31U; k++)
	{
		if (syndromeOfBit[k] == s)
		{
			uint32_t c = w ^ (1UL << k);
			uint8_t n = 1U;

			if (popcount32(c) & 1U) // the parity bit was wrong as well
			{
				c ^= 1UL;
				n = 2U;
			}
			if (n <= maxErrors)
			{
				*codeword = c;
				*errors = n;
				return true;
			}
			return false;
		}
	}

	if (maxErrors < 2U)
	{
		return false;
	}

	// two errors in bits 1..31, the parity over the whole word must be even again afterwards
	for (uint32_t a = 1U; a <= 30U; a++)
	{
		for (uint32_t b = a + 1U; b <= 31U; b++)
		{
			if ((syndromeOfBit[a] ^ syndromeOfBit[b]) == s)
			{
				uint32_t c = w ^ (1UL << a) ^ (1UL << b);

				if ((popcount32(c) & 1U) == 0U)
				{
					*codeword = c;
					*errors = 2U;
					return true;
				}
				return false;
			}
		}
	}
	return false;
}

static uint8_t reverseBits(uint8_t v, uint8_t width)
{
	uint8_t r = 0U;

	for (uint8_t i = 0U; i < width; i++)
	{
		r = (uint8_t)((r << 1) | ((v >> i) & 1U));
	}
	return r;
}

static void msgFinish(pocsagChannel_t *c)
{
	if (!c->msgActive)
	{
		return;
	}
	c->msgActive = false;
	c->msg.text[c->textLen] = '\0';
	c->msg.baud = c->baud;
	c->msg.inverted = c->inverted;
	stats.pages++;
	if (callback != NULL)
	{
		callback(&c->msg);
	}
}

static void msgStart(pocsagChannel_t *c, uint32_t word, uint8_t errors)
{
	msgFinish(c);

	memset(&c->msg, 0, sizeof(c->msg));
	c->msg.ric = (((word >> 13) & 0x3FFFFUL) << 3) | (uint32_t)(c->wordIndex >> 1);
	c->msg.function = (uint8_t)((word >> 11) & 3U);
	c->msg.numeric = (c->msg.function == 0U);
	c->msg.corrected = errors ? 1U : 0U;
	c->msgActive = true;
	c->msgEnded = false;
	c->textLen = 0U;
	c->accBits = 0U;
	c->accBad = 0U;
	c->accLen = 0U;
}

static void msgAppendChar(pocsagChannel_t *c, char ch)
{
	if (c->textLen >= (POCSAG_RX_TEXT_LEN - 1U))
	{
		c->msg.truncated = true;
		return;
	}
	c->msg.text[c->textLen++] = ch;
}

static void msgAddData(pocsagChannel_t *c, uint32_t data20, bool bad, uint8_t errors)
{
	uint8_t unit = c->msg.numeric ? 4U : 7U;

	if (!c->msgActive || c->msgEnded)
	{
		return;
	}

	if (bad)
	{
		if (c->msg.damaged < 255U)
		{
			c->msg.damaged++;
		}
	}
	else if (errors && (c->msg.corrected < 255U))
	{
		c->msg.corrected++;
	}

	c->accBits = (c->accBits << 20) | (bad ? 0UL : (data20 & 0xFFFFFUL));
	c->accBad  = (c->accBad << 20) | (bad ? 0xFFFFFUL : 0UL);
	c->accLen += 20U;

	while (c->accLen >= unit)
	{
		uint32_t mask = (1UL << unit) - 1U;
		uint8_t shiftBy = (uint8_t)(c->accLen - unit);
		uint8_t val = (uint8_t)((c->accBits >> shiftBy) & mask);
		bool unknown = (((c->accBad >> shiftBy) & mask) != 0U);

		c->accLen = shiftBy;
		c->accBits &= ((1UL << c->accLen) - 1U);
		c->accBad  &= ((1UL << c->accLen) - 1U);

		if (c->msg.numeric)
		{
			msgAppendChar(c, unknown ? '?' : numericChars[reverseBits(val, 4U)]);
		}
		else
		{
			uint8_t ch = reverseBits(val, 7U);

			if (unknown)
			{
				msgAppendChar(c, '?');
			}
			else if (ch == 0x04U) // EOT
			{
				c->msgEnded = true;
				return;
			}
			else if (ch == 0U)
			{
				// padding
			}
			else if ((ch >= 0x20U) && (ch < 0x7FU))
			{
				msgAppendChar(c, (char)ch);
			}
			else if ((ch == '\r') || (ch == '\n') || (ch == '\t'))
			{
				msgAppendChar(c, ' ');
			}
			else
			{
				msgAppendChar(c, '.');
			}
		}
	}
}

static void channelLoseLock(pocsagChannel_t *c)
{
	msgFinish(c);
	c->state = CH_SEARCH;
	c->bitCount = 0U;
	stats.lockedBaud = 0U;
	for (uint32_t i = 0U; i < POCSAG_CHANNELS; i++)
	{
		if (channels[i].state != CH_SEARCH)
		{
			stats.lockedBaud = channels[i].baud;
		}
	}
}

static void channelCodeword(pocsagChannel_t *c, uint32_t raw)
{
	uint32_t w = c->inverted ? ~raw : raw;
	uint8_t errors = 0U;
	bool ok;

	// Address codewords are only trusted with 1 error, message codewords with 2:
	// a random word is "correctable" with 2 errors about every second time.
	ok = pocsagCorrectCodeword(&w, 2U, &errors);

	if (ok && (w == POCSAG_IDLE))
	{
		msgFinish(c);
	}
	else if (ok && ((w & 0x80000000UL) == 0U)) // address
	{
		if (errors <= 1U)
		{
			msgStart(c, w, errors);
		}
		else
		{
			ok = false;
		}
	}
	else if (ok) // message
	{
		msgAddData(c, (w >> 11) & 0xFFFFFUL, false, errors);
	}

	if (!ok)
	{
		c->badInBatch++;
		stats.codewordsBad++;
		msgAddData(c, 0U, true, 0U); // keeps the character alignment, '?' in the text
	}
}

static void channelBit(pocsagChannel_t *c, bool bit)
{
	c->shift = (c->shift << 1) | (bit ? 1UL : 0UL);

	switch (c->state)
	{
		case CH_SEARCH:
		{
			if (popcount32(c->shift ^ POCSAG_SYNC) <= POCSAG_SYNC_ACQUIRE_ERRORS)
			{
				c->inverted = false;
			}
			else if (popcount32(c->shift ^ ~POCSAG_SYNC) <= POCSAG_SYNC_ACQUIRE_ERRORS)
			{
				c->inverted = true;
			}
			else
			{
				break;
			}
			c->state = CH_BATCH;
			c->bitCount = 0U;
			c->wordIndex = 0U;
			c->badInBatch = 0U;
			stats.lockedBaud = c->baud;
			break;
		}

		case CH_BATCH:
		{
			if (++c->bitCount >= 32U)
			{
				c->bitCount = 0U;
				channelCodeword(c, c->shift);
				if (++c->wordIndex >= POCSAG_BATCH_WORDS)
				{
					stats.batches++;
					if (c->badInBatch > POCSAG_MAX_BAD_PER_BATCH)
					{
						channelLoseLock(c);
					}
					else
					{
						c->state = CH_SYNC;
					}
				}
			}
			break;
		}

		case CH_SYNC:
		{
			if (++c->bitCount >= 32U)
			{
				uint32_t ref = c->inverted ? ~POCSAG_SYNC : POCSAG_SYNC;

				c->bitCount = 0U;
				if (popcount32(c->shift ^ ref) <= POCSAG_SYNC_KEEP_ERRORS)
				{
					c->state = CH_BATCH;
					c->wordIndex = 0U;
					c->badInBatch = 0U;
				}
				else
				{
					channelLoseLock(c);
				}
			}
			break;
		}
	}
}

static void channelInit(pocsagChannel_t *c, uint16_t baud)
{
	float fc = 0.7f * (float)baud;

	memset(c, 0, sizeof(*c));
	c->baud = baud;
	c->phaseInc = (float)baud / (float)POCSAG_RX_SAMPLE_RATE;
	// one pole low pass, a = 1 - exp(-2 pi fc / fs), exp() avoided: 1 - e^-x ~ x / (1 + x) is close enough here
	{
		float x = 6.2831853f * fc / (float)POCSAG_RX_SAMPLE_RATE;
		c->lpAlpha = x / (1.0f + x);
	}
	c->schmitt = (baud >= 2400U) ? POCSAG_SCHMITT_2400 : POCSAG_SCHMITT;
	c->state = CH_SEARCH;
}

static void channelSample(pocsagChannel_t *c, float x)
{
	const float trackK = 1.0f / (POCSAG_TRACK_TC_S * (float)POCSAG_RX_SAMPLE_RATE);
	float mid, amp;
	bool flipped = false;

	c->lp += c->lpAlpha * (x - c->lp);

	if (c->lp > c->hi)
	{
		c->hi = c->lp;
	}
	else
	{
		c->hi += (c->lp - c->hi) * trackK;
	}
	if (c->lp < c->lo)
	{
		c->lo = c->lp;
	}
	else
	{
		c->lo += (c->lp - c->lo) * trackK;
	}

	mid = 0.5f * (c->hi + c->lo);
	amp = 0.5f * (c->hi - c->lo);

	if (amp >= POCSAG_MIN_AMPLITUDE)
	{
		if (!c->level && (c->lp > (mid + c->schmitt * amp)))
		{
			c->level = true;
			flipped = true;
		}
		else if (c->level && (c->lp < (mid - c->schmitt * amp)))
		{
			c->level = false;
			flipped = true;
		}
	}

	c->phase += c->phaseInc;

	if (flipped)
	{
		// a bit edge should come at phase 0: if it comes late the clock is early, hold it back
		float e = (c->phase > 0.5f) ? (c->phase - 1.0f) : c->phase;

		c->phase -= POCSAG_PLL_GAIN * e;
		if (c->phase < 0.0f)
		{
			c->phase = 0.0f;
		}
	}

	if (c->phase >= 1.0f)
	{
		c->phase -= 1.0f;
		c->sampled = false;
	}

	if (!c->sampled && (c->phase >= 0.5f))
	{
		c->sampled = true;
		channelBit(c, c->level);
	}
}

void pocsagRxInit(pocsagRxCallback_t cb)
{
	static const uint16_t bauds[POCSAG_CHANNELS] = { 512U, 1200U, 2400U };

	if (!tablesReady)
	{
		initTables();
	}
	callback = cb;
	memset(&stats, 0, sizeof(stats));
	for (uint32_t i = 0U; i < POCSAG_CHANNELS; i++)
	{
		channelInit(&channels[i], bauds[i]);
	}
}

void pocsagRxProcess(const int16_t *samples, uint32_t count, uint32_t stride)
{
	for (uint32_t i = 0U; i < count; i++)
	{
		float x = (float)samples[i * stride];

		for (uint32_t ch = 0U; ch < POCSAG_CHANNELS; ch++)
		{
			channelSample(&channels[ch], x);
		}
	}
}

void pocsagRxGetStats(pocsagRxStats_t *out)
{
	*out = stats;
}
