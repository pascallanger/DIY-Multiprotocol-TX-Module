/*
 This project is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 Multiprotocol is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with Multiprotocol.  If not, see <http://www.gnu.org/licenses/>.
 */
// JOYSWAY (84) sub protocol RaceBird: Joysway E1 RaceBird Lite 8608 (1:14 RC hydrofoil boat),
// stock 2.4 GHz "2CH" transmitter. Called from JOYSWAY_init/JOYSWAY_callback in Joysway_a7105.ino.
//
// PHY: 250 kbit/s Manchester (500 kBaud) GFSK, 4 channels 2419/2437/2451/2479 MHz.
// Frame: 24 bit preamble + 50 bytes. The data bits are convolutionally coded: one data bit t
// flips the frame bits 2t-1 .. 2t+6 with the pattern 11101111. Data bits 174..197 hold a CRC-24
// (poly 0x00065B) over data bits 0..173. The frame is therefore an affine function of
// channel, slot and controls: frame = reference ^ channel_xor ^ slot_xor ^ changes(controls).
// Timing: per channel a block of 4 frames 2187.5 us apart, blocks at 0/8750/17500/26875 us,
// cycle 36250 us. The boat accepts the frames right after power-up, no bind needed.
// Controls (no channel mapping): CH1 throttle (forward 0..25, reverse 0..5 like the stock TX,
// the boat does not reverse), CH2 steering (0..50 each side).

#if defined(JOYSWAY_CC2500_INO)

#include "iface_cc2500.h"

#define RACEBIRD_PKT_LEN		50
#define RACEBIRD_PRE_LEN		3
#define RACEBIRD_FIFO_LEN		(RACEBIRD_PRE_LEN + RACEBIRD_PKT_LEN)
#define RACEBIRD_CRC_POS		174			// first CRC data bit
#define RACEBIRD_CRC_DATA_END	173			// last data bit covered by the CRC
#define RACEBIRD_CRC_POLY		0x00065BUL
// CC2500 data rate is the symbol rate: 500 kBaud with Manchester = 250 kbit/s
#ifndef RACEBIRD_MDMCFG4
	#define RACEBIRD_MDMCFG4	0x0E		// DRATE_E 14
#endif
#ifndef RACEBIRD_MDMCFG3
	#define RACEBIRD_MDMCFG3	0x3B		// DRATE_M 59 -> 499.9 kBaud
#endif
#ifndef RACEBIRD_DEVIATN
	#define RACEBIRD_DEVIATN	0x72		// 254 kHz
#endif
#ifndef RACEBIRD_INVERT
	#define RACEBIRD_INVERT		0x00		// 0xFF if the CC2500 Manchester polarity is the other way round
#endif

static const uint8_t RACEBIRD_rf_ch[4] = { 19, 37, 51, 79 };	// MHz above 2400

// Reference frame: 2419 MHz, slot 0, throttle neutral, steering center, trim 0
const PROGMEM uint8_t RACEBIRD_base[RACEBIRD_PKT_LEN] = {
	0xEB, 0xA2, 0x48, 0x59, 0x78, 0x1D, 0xFD, 0xE6, 0xA6, 0x06, 0xD0, 0x33, 0x1E, 0xA7, 0xB5, 0xA2,
	0x48, 0x42, 0x3E, 0x00, 0x76, 0x2F, 0x51, 0xEA, 0x0A, 0x66, 0xCA, 0xB7, 0x4B, 0x72, 0x7C, 0x22,
	0x4F, 0x21, 0x08, 0xFF, 0x12, 0x0C, 0xC0, 0xD6, 0x94, 0xB0, 0x29, 0x9C, 0x3F, 0xC2, 0x53, 0x1E,
	0xA7, 0xA9,
};
// Channel: XOR against the 2419 MHz frame (2437, 2451, 2479)
const PROGMEM uint8_t RACEBIRD_chan_xor[3][RACEBIRD_PKT_LEN] = {
 {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x7F, 0x78, 0x1D, 0x96, 0x2E, 0xE3,
	0x37, 0x51, 0x9B, 0x2A, 0xC7, 0xB5, 0xC9, 0xF0, 0xE4, 0x52, 0xDA, 0x23, 0xE7, 0x13, 0xD3, 0x03,
	0x41, 0x09, 0x20, 0xA6, 0x1A, 0xF3, 0xA5, 0x5B, 0xFA, 0x85, 0xFD, 0xE0, 0x76, 0x58, 0xBB, 0x8C,
	0xDD, 0x46,
 },
 {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x65, 0x8B, 0xB8, 0xCD, 0xD4,
	0x66, 0xCA, 0xB1, 0xED, 0x72, 0x7C, 0x39, 0x14, 0xB6, 0x88, 0xF9, 0xC4, 0xF4, 0xC0, 0xD0, 0x42,
	0x48, 0x29, 0x86, 0xBC, 0xE9, 0x56, 0xFE, 0xA1, 0x7F, 0x78, 0x1D, 0x96, 0x2E, 0xE3, 0x37, 0x51,
	0x9B, 0x31,
 },
 {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xB2, 0xAC, 0x7B, 0x5C, 0x9F, 0x0E,
	0x45, 0x2D, 0xA2, 0x3E, 0x71, 0x3D, 0x30, 0x34, 0x10, 0x92, 0x0A, 0x61, 0xAF, 0x3A, 0x55, 0xBF,
	0xA8, 0x5F, 0xDE, 0x07, 0x65, 0x8B, 0xB8, 0xCD, 0xD4, 0x66, 0xCA, 0xB1, 0xED, 0x72, 0x7C, 0x39,
	0x14, 0xB1,
 },
};
// Slot 1..3: XOR against slot 0
const PROGMEM uint8_t RACEBIRD_slot_xor[3][RACEBIRD_PKT_LEN] = {
 {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07,
	0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1A, 0x98, 0x6A, 0x67, 0x09,
	0x21, 0x78,
 },
 {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
	0xDE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0xA6, 0x1A, 0x99, 0xC2,
	0x48, 0x5E,
 },
 {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06,
	0xA6, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1C, 0x3E, 0x70, 0xFE, 0xCB,
	0x69, 0x26,
 },
};
// Data bit positions of the controls (LSB first): throttle direction (2), steering direction (2),
// steering trim (6), throttle (6), steering (6)
static const uint8_t RACEBIRD_field_pos[22] = {
	118, 119,  120, 121,  126, 127, 128, 129, 130, 131,  134, 135, 136, 137, 138, 139,
	150, 151, 152, 153, 154, 155,
};
static uint32_t RACEBIRD_crc_col[22];		// CRC change for each control bit
static uint8_t RACEBIRD_frame[RACEBIRD_PKT_LEN];	// 2419 MHz slot 0 frame with the current controls
static uint8_t RACEBIRD_half;
static uint8_t RACEBIRD_fifo[RACEBIRD_FIFO_LEN];

// Flip data bit t: frame bits 2t-1 .. 2t+6 with the pattern 11101111
static void __attribute__((unused)) RACEBIRD_flip(uint8_t *frame, uint8_t t)
{
	int16_t start = 2 * (int16_t)t - 1;
	for(uint8_t k = 0; k < 8; k++)
	{
		if(k == 3)
			continue;							// pattern bit 3 is 0
		int16_t r = start + k;
		if(r >= 0 && r < RACEBIRD_PKT_LEN * 8)
			frame[r >> 3] ^= 0x80 >> (r & 7);
	}
}

static void __attribute__((unused)) RACEBIRD_init_crc()
{
	for(uint8_t i = 0; i < 22; i++)
	{// CRC of a single data bit at position t: x^(24 + 173 - t) mod P
		uint32_t r = 1;
		for(uint16_t n = 24 + RACEBIRD_CRC_DATA_END - RACEBIRD_field_pos[i]; n; n--)
		{
			r <<= 1;
			if(r & 0x1000000UL)
				r ^= 0x1000000UL | RACEBIRD_CRC_POLY;
		}
		RACEBIRD_crc_col[i] = r;
	}
}

// Build the 2419 MHz slot 0 frame from the control values
// thr_dir/str_dir: 0 neutral/center, 1 forward/right (stock TX wheel right), 2 reverse/left
static void __attribute__((unused)) RACEBIRD_build(uint8_t thr_dir, uint8_t thr, uint8_t str_dir, uint8_t str, uint8_t trim)
{
	for(uint8_t i = 0; i < RACEBIRD_PKT_LEN; i++)
		RACEBIRD_frame[i] = pgm_read_byte_near(&RACEBIRD_base[i]);
	uint32_t bits = thr_dir | ((uint32_t)str_dir << 2) | ((uint32_t)(trim & 0x3F) << 4)
				  | ((uint32_t)(thr & 0x3F) << 10) | ((uint32_t)(str & 0x3F) << 16);
	uint32_t crc = 0;
	for(uint8_t i = 0; i < 22; i++)
		if(bits & (1UL << i))
		{
			RACEBIRD_flip(RACEBIRD_frame, RACEBIRD_field_pos[i]);
			crc ^= RACEBIRD_crc_col[i];
		}
	for(uint8_t k = 0; k < 24; k++)
		if(crc & (0x800000UL >> k))
			RACEBIRD_flip(RACEBIRD_frame, RACEBIRD_CRC_POS + k);
}

// Frame for RF channel index ch (0..3) and slot (0..3) with preamble
static void __attribute__((unused)) RACEBIRD_frame_for(uint8_t ch, uint8_t slot, uint8_t *out)
{
	for(uint8_t i = 0; i < RACEBIRD_PRE_LEN; i++)
		out[i] = 0xAA ^ RACEBIRD_INVERT;
	for(uint8_t i = 0; i < RACEBIRD_PKT_LEN; i++)
	{
		uint8_t b = RACEBIRD_frame[i];
		if(ch)
			b ^= pgm_read_byte_near(&RACEBIRD_chan_xor[ch - 1][i]);
		if(slot)
			b ^= pgm_read_byte_near(&RACEBIRD_slot_xor[slot - 1][i]);
		out[RACEBIRD_PRE_LEN + i] = b ^ RACEBIRD_INVERT;
	}
}

// -1000..+1000 from a channel, small dead band around the center
static int16_t __attribute__((unused)) RACEBIRD_channel(uint8_t num)
{
	int32_t val = ((int32_t)Channel_data[num] - (CHANNEL_MAX_100 + CHANNEL_MIN_100) / 2) * 1000 / ((CHANNEL_MAX_100 - CHANNEL_MIN_100) / 2);
	if(val > 1000)
		val = 1000;
	else if(val < -1000)
		val = -1000;
	if(val > -20 && val < 20)
		val = 0;
	return val;
}

static void __attribute__((unused)) RACEBIRD_update_controls()
{
	uint8_t thr_dir = 0, thr = 0, str_dir = 0, str = 0;
	int16_t val = RACEBIRD_channel(CH1);
	if(val > 0)
	{
		thr = (val * 25 + 500) / 1000;
		thr_dir = 1;
	}
	else if(val < 0)
	{
		thr = (-val * 5 + 500) / 1000;
		thr_dir = 2;
	}
	if(thr == 0)
		thr_dir = 0;
	val = RACEBIRD_channel(CH2);
	if(val > 0)
	{
		str = (val * 50 + 500) / 1000;
		str_dir = 1;
	}
	else if(val < 0)
	{
		str = (-val * 50 + 500) / 1000;
		str_dir = 2;
	}
	if(str == 0)
		str_dir = 0;
	RACEBIRD_build(thr_dir, thr, str_dir, str, 0);
}

static void __attribute__((unused)) RACEBIRD_RF_init()
{
	CC2500_Strobe(CC2500_SIDLE);
	CC2500_WriteReg(CC2500_06_PKTLEN,   RACEBIRD_FIFO_LEN);
	CC2500_WriteReg(CC2500_07_PKTCTRL1, 0x00);	// no address check, no status bytes
	CC2500_WriteReg(CC2500_08_PKTCTRL0, 0x00);	// fixed length, no whitening, no CRC
	CC2500_WriteReg(CC2500_0B_FSCTRL1,  0x0A);
	CC2500_WriteReg(CC2500_0C_FSCTRL0,  option);
	CC2500_WriteReg(CC2500_0D_FREQ2,    0x5C);	// 2400 MHz
	CC2500_WriteReg(CC2500_0E_FREQ1,    0x4E);
	CC2500_WriteReg(CC2500_0F_FREQ0,    0xC5);
	CC2500_WriteReg(CC2500_10_MDMCFG4,  RACEBIRD_MDMCFG4);
	CC2500_WriteReg(CC2500_11_MDMCFG3,  RACEBIRD_MDMCFG3);
	CC2500_WriteReg(CC2500_12_MDMCFG2,  0x18);	// GFSK, Manchester, no preamble/sync (preamble is in the FIFO)
	CC2500_WriteReg(CC2500_13_MDMCFG1,  0x03);	// channel spacing exponent 3
	CC2500_WriteReg(CC2500_14_MDMCFG0,  0xA4);	// 333.25 kHz spacing -> channel = 3 * MHz
	CC2500_WriteReg(CC2500_15_DEVIATN,  RACEBIRD_DEVIATN);
	CC2500_WriteReg(CC2500_17_MCSM1,    0x00);	// TX -> IDLE
	CC2500_WriteReg(CC2500_18_MCSM0,    0x08);	// no auto calibration
	CC2500_WriteReg(CC2500_22_FREND0,   0x10);
	CC2500_WriteReg(CC2500_23_FSCAL3,   0xEA);
	CC2500_WriteReg(CC2500_24_FSCAL2,   0x0A);
	CC2500_WriteReg(CC2500_26_FSCAL0,   0x11);
	CC2500_SetTxRxMode(TX_EN);
	CC2500_SetPower();
	for(uint8_t i = 0; i < 4; i++)
	{// calibrate the 4 channels once
		CC2500_Strobe(CC2500_SIDLE);
		CC2500_WriteReg(CC2500_0A_CHANNR, RACEBIRD_rf_ch[i] * 3);
		CC2500_Strobe(CC2500_SCAL);
		delayMicroseconds(900);
		calData[i] = CC2500_ReadReg(CC2500_25_FSCAL1);
	}
	CC2500_Strobe(CC2500_SIDLE);
}

uint16_t RACEBIRD_callback()
{
	uint8_t ch = phase >> 2, slot = phase & 3;
	if(phase == 0)
	{
		CC2500_SetPower();
		CC2500_SetFreqOffset();
		RACEBIRD_update_controls();
		#ifdef MULTI_SYNC
			telemetry_set_input_sync(36250);
		#endif
	}
	CC2500_Strobe(CC2500_SIDLE);
	if(slot == 0)
	{
		CC2500_WriteReg(CC2500_0A_CHANNR, RACEBIRD_rf_ch[ch] * 3);
		CC2500_WriteReg(CC2500_25_FSCAL1, calData[ch]);
	}
	RACEBIRD_frame_for(ch, slot, RACEBIRD_fifo);
	CC2500_WriteData(RACEBIRD_fifo, RACEBIRD_FIFO_LEN);
	phase = (phase + 1) & 15;
	// 2187.5 us inside and between blocks, 2812.5 us after the 2451 and 2479 blocks
	uint16_t next = (slot == 3 && ch >= 2) ? 2812 : 2187;
	RACEBIRD_half ^= 1;
	return next + RACEBIRD_half;
}

void RACEBIRD_init()
{
	rf_switch(SW_CC2500);		// the JOYSWAY entry selects the A7105 antenna
	RACEBIRD_init_crc();
	RACEBIRD_RF_init();
	RACEBIRD_update_controls();
	RACEBIRD_half = 0;
	phase = 0;
	BIND_DONE;
}

#endif
