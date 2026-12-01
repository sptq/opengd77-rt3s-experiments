/*
 * Fork: FM RX audio capture through ADC2 on the MD-9600 (see interfaces/adcAudioRx.h), by Marcin SP7TQ.
 *
 * Resources (unused elsewhere on the MD-9600): TIM2 (TRGO only, no interrupt), ADC2 regular group
 * (also used by the USB test capture, which stops this one first), DMA2 stream 3 channel 1 and its
 * interrupt. ADC1 (keypad, battery, mic level, software started) and the other DMA streams
 * (DMA1 0 / 5: I2S, DMA2 2: GPS UART, DMA1 1 / 3: remote head UART) are not touched.
 *
 * Use of this source code or binary releases for commercial purposes is
 * strictly forbidden (see license.txt).
 */
#if defined(PLATFORM_MD9600)

#include "main.h"
#include "interfaces/i2s.h"
#include "interfaces/adcAudioRx.h"

#define AUDIO_ADC              ADC2
#define AUDIO_ADC_CHANNEL      13U                // PC3 = RX_2T_5T, demodulated FM RX audio
#define AUDIO_DMA_STREAM       DMA2_Stream3
#define AUDIO_DMA_IRQ          DMA2_Stream3_IRQn
#define AUDIO_DMA_IRQ_PRIO     7U                 // under the other peripherals (5): they may preempt the decoders
#define AUDIO_DMA_FLAGS        (DMA_LISR_FEIF3 | DMA_LISR_DMEIF3 | DMA_LISR_TEIF3 | DMA_LISR_HTIF3 | DMA_LISR_TCIF3)
#define LOAD_WINDOW_BLOCKS     50U                // CPU load measured over 1 s

static uint16_t dmaBuffer[2U * ADC_AUDIO_RX_DMA_HALF]; // SRAM: the DMA cannot reach the CCM RAM
static int16_t audioBlock[ADC_AUDIO_RX_BLOCK];
static adcAudioRxFilter_t filter;
static volatile bool active = false;
static uint32_t loadCycles;
static uint32_t loadBlocks;
static volatile uint8_t loadPercent;

// TIM2 runs from PCLK1, times 2 when APB1 is divided
static uint32_t timer2Clock(void)
{
	uint32_t pclk1 = HAL_RCC_GetPCLK1Freq();

	return (((RCC->CFGR & RCC_CFGR_PPRE1) == RCC_HCLK_DIV1) ? pclk1 : (2U * pclk1));
}

static void stopHardware(void)
{
	TIM2->CR1 = 0U;
	HAL_NVIC_DisableIRQ(AUDIO_DMA_IRQ);
	AUDIO_ADC->CR2 &= ~(ADC_CR2_EXTEN | ADC_CR2_DMA | ADC_CR2_DDS);
	AUDIO_DMA_STREAM->CR &= ~DMA_SxCR_EN;
	for (uint32_t n = 0U; (n < 10000U) && (AUDIO_DMA_STREAM->CR & DMA_SxCR_EN); n++)
	{
	}
	DMA2->LIFCR = AUDIO_DMA_FLAGS;
	AUDIO_ADC->SR &= ~(ADC_SR_OVR | ADC_SR_EOC | ADC_SR_STRT);
	HAL_NVIC_ClearPendingIRQ(AUDIO_DMA_IRQ);
}

i2sAprsRxStatus_t i2sAprsRxStart(void)
{
	if (active)
	{
		return I2S_APRS_RX_RUNNING;
	}

	__HAL_RCC_TIM2_CLK_ENABLE();
	__HAL_RCC_ADC2_CLK_ENABLE();
	__HAL_RCC_DMA2_CLK_ENABLE();
	stopHardware();

	// TIM2: update event -> TRGO, 32 kHz
	TIM2->CR2 = TIM_CR2_MMS_1; // MMS = 010: update
	TIM2->SMCR = 0U;
	TIM2->DIER = 0U;
	TIM2->PSC = 0U;
	TIM2->ARR = ((timer2Clock() + (ADC_AUDIO_RX_ADC_RATE / 2U)) / ADC_AUDIO_RX_ADC_RATE) - 1U;
	TIM2->CNT = 0U;
	TIM2->EGR = TIM_EGR_UG;
	TIM2->SR = 0U;

	// ADC2: IN13 only, 12 bit, 84 cycles sampling (the ADC clock is PCLK2 / 8, shared with ADC1)
	AUDIO_ADC->CR1 = 0U;
	AUDIO_ADC->SQR1 = 0U;
	AUDIO_ADC->SQR3 = AUDIO_ADC_CHANNEL;
	AUDIO_ADC->SMPR1 = ((AUDIO_ADC->SMPR1 & ~(ADC_SMPR1_SMP10 << (3U * (AUDIO_ADC_CHANNEL - 10U)))) |
			(ADC_SAMPLETIME_84CYCLES << (3U * (AUDIO_ADC_CHANNEL - 10U))));

	// DMA2 stream 3, channel 1 (ADC2): half words, circular, interrupt at half and full transfer
	AUDIO_DMA_STREAM->PAR = (uint32_t)&AUDIO_ADC->DR;
	AUDIO_DMA_STREAM->M0AR = (uint32_t)dmaBuffer;
	AUDIO_DMA_STREAM->NDTR = (2U * ADC_AUDIO_RX_DMA_HALF);
	AUDIO_DMA_STREAM->FCR = 0U; // direct mode
	AUDIO_DMA_STREAM->CR = (DMA_CHANNEL_1 | DMA_PRIORITY_MEDIUM | DMA_MDATAALIGN_HALFWORD | DMA_PDATAALIGN_HALFWORD |
			DMA_SxCR_MINC | DMA_SxCR_CIRC | DMA_SxCR_HTIE | DMA_SxCR_TCIE);
	AUDIO_DMA_STREAM->CR |= DMA_SxCR_EN;

	adcAudioRxFilterReset(&filter);
	loadCycles = loadBlocks = 0U;
	CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
	active = true;

	HAL_NVIC_SetPriority(AUDIO_DMA_IRQ, AUDIO_DMA_IRQ_PRIO, 0U);
	HAL_NVIC_EnableIRQ(AUDIO_DMA_IRQ);

	AUDIO_ADC->CR2 = (ADC_CR2_ADON | ADC_CR2_DMA | ADC_CR2_DDS | ADC_EXTERNALTRIGCONVEDGE_RISING | ADC_EXTERNALTRIGCONV_T2_TRGO);
	TIM2->CR1 = TIM_CR1_CEN;

	return I2S_APRS_RX_STARTED;
}

void i2sAprsRxStop(void)
{
	if (active)
	{
		active = false; // first, so a late DMA interrupt does nothing
		stopHardware();
		loadPercent = 0U;
	}
}

bool i2sAprsRxIsActive(void)
{
	// an ADC overrun stops the conversions for good: report the capture as stopped, aprsRxTick() restarts it
	if (active && (AUDIO_ADC->SR & ADC_SR_OVR))
	{
		i2sAprsRxStop();
	}
	return active;
}

uint8_t adcAudioRxLoadPercent(void)
{
	return loadPercent;
}

static void processHalf(const uint16_t *raw)
{
	uint32_t start = DWT->CYCCNT;

	adcAudioRxConvert(&filter, raw, audioBlock, ADC_AUDIO_RX_BLOCK);
	aprsRxProcessAudio(audioBlock, ADC_AUDIO_RX_BLOCK, 1U);

	// CPU time of the decoders: share of the 20 ms between two halves, latched every second
	loadCycles += (DWT->CYCCNT - start);
	if (++loadBlocks >= LOAD_WINDOW_BLOCKS)
	{
		uint64_t window = ((uint64_t)SystemCoreClock * LOAD_WINDOW_BLOCKS * ADC_AUDIO_RX_BLOCK) / ADC_AUDIO_RX_RATE;

		loadPercent = (uint8_t)(((uint64_t)loadCycles * 100U) / (window ? window : 1U));
		loadCycles = loadBlocks = 0U;
	}
}

void DMA2_Stream3_IRQHandler(void)
{
	uint32_t flags = (DMA2->LISR & AUDIO_DMA_FLAGS);

	DMA2->LIFCR = flags;

	if (active == false)
	{
		return;
	}
	if (flags & DMA_LISR_HTIF3)
	{
		processHalf(&dmaBuffer[0]);
	}
	if (flags & DMA_LISR_TCIF3)
	{
		processHalf(&dmaBuffer[ADC_AUDIO_RX_DMA_HALF]);
	}
}

#endif // PLATFORM_MD9600
