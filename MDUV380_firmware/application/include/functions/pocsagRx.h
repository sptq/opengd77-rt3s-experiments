/*
 * Fork: POCSAG (paging) receive decoder core.
 *
 * Hardware independent: feed it 8 kHz signed 16-bit FM discriminator audio, it calls
 * the message callback for every page (address + optional numeric / alphanumeric text).
 * The same source is compiled on the host for the offline test harness.
 *
 * Three decoders run in parallel (512, 1200, 2400 baud), so the baud rate is detected
 * by whichever one finds the sync word. Polarity (inverted audio) is detected as well.
 * 2400 baud has only 3.3 samples per bit at 8 kHz and is best effort.
 *
 * Codewords are BCH(31,21) + parity checked. Up to 2 bit errors are corrected in message
 * codewords, address codewords and sync words accept 1 error, so noise does not create
 * pages out of nothing.
 *
 * Use of this source code or binary releases for commercial purposes is
 * strictly forbidden (see license.txt).
 */
#ifndef _OPENGD77_POCSAG_RX_H_
#define _OPENGD77_POCSAG_RX_H_

#include <stdint.h>
#include <stdbool.h>

#define POCSAG_RX_SAMPLE_RATE  8000U
#define POCSAG_RX_TEXT_LEN     96U   // characters kept per page + NUL, longer pages are truncated

typedef struct
{
	uint32_t ric;        // 21 bit address: 18 bit address codeword part << 3 | frame (0..7)
	uint8_t  function;   // 0..3, the 2 function bits of the address codeword
	uint16_t baud;       // 512, 1200 or 2400
	bool     numeric;    // text read as 4 bit numeric characters (function 0), else 7 bit ASCII
	bool     inverted;   // the audio polarity was inverted
	bool     truncated;  // more text than POCSAG_RX_TEXT_LEN - 1
	uint8_t  corrected;  // message / address codewords with bit errors that were corrected
	uint8_t  damaged;    // message codewords that could not be corrected ('?' in the text)
	char     text[POCSAG_RX_TEXT_LEN]; // empty: tone only page
} pocsagRxMessage_t;

typedef struct
{
	uint32_t batches;      // batches (16 codewords) received after a sync word
	uint32_t pages;        // delivered pages
	uint32_t codewordsBad; // codewords that could not be corrected
	uint16_t lockedBaud;   // 0: no sync at the moment
} pocsagRxStats_t;

// Called from the audio interrupt on the radio. The message is only valid during the call.
typedef void (*pocsagRxCallback_t)(const pocsagRxMessage_t *message);

void pocsagRxInit(pocsagRxCallback_t callback);
void pocsagRxProcess(const int16_t *samples, uint32_t count, uint32_t stride);
void pocsagRxGetStats(pocsagRxStats_t *stats);

// Exposed for the host tests
uint32_t pocsagEncodeCodeword(uint32_t message21);   // 21 bit message part -> 32 bit codeword with BCH and parity
bool pocsagCorrectCodeword(uint32_t *codeword, uint8_t maxErrors, uint8_t *errors);

#endif
