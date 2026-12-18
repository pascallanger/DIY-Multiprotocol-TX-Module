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
// Feilun, sub protocol FT011: FT011 brushless racing boat, stock 2.4 GHz pistol transmitter (board FT012,
// CC2500 with a 26 MHz crystal). The Feilun helicopters on the NRF24L01 are in the KN protocol.
//
// PHY: 2-FSK, 50 kBaud. 60 RF channels 2410.0 MHz + 1.2 MHz * n, five of them moved by 0.3 or 0.6 MHz
// (the stock TX stays 0.5 MHz away from the multiples of 13 MHz). One packet every 6655 us, each on the next channel.
// Frame from the CC2500 packet engine: preamble AA AA, sync 5A 60 5A 60, 10 bytes payload, CRC-16.
// Payload:
//  0..2  48 04 10   fixed
//  3..5  throttle and steering, 12 bits each in us: [3]=thr>>4, [4]=(thr&0x0F)<<4 | (str&0x0F), [5]=str>>4
//  6..8  channel numbers of the next block of three packets, bit 7 marks the number used three packets later
//  9     hop step s (1..58)
// Hopping: a cycle has 60 packets with the channel numbers x = 0, s, 2s, ... where 59 is subtracted as soon as
// x >= 60. Every number 0..59 is used once, 59 is always the last one. RF channel of number x:
// n = 6 * ((z>>1) + 5*(z&1)) + x/10 with z = x%10.
// The boat reads the sequence from every packet. No bind procedure is known.
// Controls (no channel mapping): CH1 throttle (1500 neutral, 1999 full forward, 1095 full reverse like the stock TX),
// CH2 steering (1500 +/-500, larger values steer left).
// Deviation 47.6 kHz: the one of the stock TX has not been measured. The boat follows from 25 to 102 kHz and
// tolerates the largest frequency offset at 47.6 kHz. Option is the RF fine tuning.

#if defined(FEILUN_CC2500_INO)

#include "iface_cc2500.h"

#define FT011_PACKET_PERIOD		6655
#define FT011_PAYLOAD_SIZE		10
#define FT011_NUM_RF_CHANNELS	60
#ifndef FT011_HOP_STEP
	#define FT011_HOP_STEP		23			// 1..58, the stock TX does not always use the same one
#endif
#ifndef FT011_BLOCK_POS
	#define FT011_BLOCK_POS		1			// 0..2, position of the blocks of three in the cycle
#endif

static uint8_t FT011_step, FT011_block;

static_assert(sizeof(calData) >= FT011_NUM_RF_CHANNELS, "calData is too small for FT011");

// Channel number following x
static uint8_t __attribute__((unused)) FT011_next(uint8_t x)
{
	if(x == FT011_NUM_RF_CHANNELS - 1)
		return 0;									// 59 ends the cycle
	x += FT011_step;
	if(x >= FT011_NUM_RF_CHANNELS)
		x -= FT011_NUM_RF_CHANNELS - 1;
	return x;
}

// RF channel n = 0..59 of the channel number x
static uint8_t __attribute__((unused)) FT011_rf_channel(uint8_t x)
{
	uint8_t z = x % 10;
	return 6 * ((z >> 1) + 5 * (z & 1)) + x / 10;
}

// Tune to the RF channel n: 2410.0 MHz + 1.2 MHz * n, the CC2500 channel spacing is 0.3 MHz
static void __attribute__((unused)) FT011_set_channel(uint8_t n)
{
	uint8_t ch = 4 * n;
	switch(n)
	{// channels moved away from 2418, 2444, 2457 and 2470 MHz
		case 7:
			ch++;									// 2418.7 MHz
			break;
		case 28:									// 2443.3 MHz
		case 39:									// 2456.5 MHz
		case 49:									// 2468.5 MHz
			ch--;
			break;
		case 50:
			ch -= 2;								// 2469.4 MHz
			break;
	}
	CC2500_WriteReg(CC2500_0A_CHANNR, ch);
}

static void __attribute__((unused)) FT011_build_packet()
{
	packet[0] = 0x48;
	packet[1] = 0x04;
	packet[2] = 0x10;

	// Throttle: reverse does not go as far as forward
	int16_t val = convert_channel_16b_limit(CH1, -499, 499);
	if(val < 0)
		val = (int32_t)val * 405 / 499;
	uint16_t thr = 1500 + val;
	// Steering: positive is right
	uint16_t str = 1500 - (int16_t)convert_channel_16b_limit(CH2, -500, 500);

	packet[3] = thr >> 4;
	packet[4] = ((thr & 0x0F) << 4) | (str & 0x0F);
	packet[5] = str >> 4;

	// Numbers of the next block of three
	uint8_t pos = (hopping_frequency_no + FT011_block) % 3;	// position of this packet in its block
	uint8_t x = rf_ch_num;
	for(uint8_t i = pos; i < 3; i++)
		x = FT011_next(x);
	for(uint8_t i = 0; i < 3; i++)
	{
		packet[6 + i] = x;
		if(i == pos)
			packet[6 + i] |= 0x80;					// used three packets later
		x = FT011_next(x);
	}
	packet[9] = FT011_step;
}

static void __attribute__((unused)) FT011_RF_init()
{
	CC2500_Strobe(CC2500_SIDLE);
	CC2500_WriteReg(CC2500_04_SYNC1,    0x5A);
	CC2500_WriteReg(CC2500_05_SYNC0,    0x60);
	CC2500_WriteReg(CC2500_06_PKTLEN,   FT011_PAYLOAD_SIZE);
	CC2500_WriteReg(CC2500_07_PKTCTRL1, 0x00);		// no address check
	CC2500_WriteReg(CC2500_08_PKTCTRL0, 0x04);		// fixed length, CRC, no whitening
	CC2500_WriteReg(CC2500_0B_FSCTRL1,  0x06);
	CC2500_WriteReg(CC2500_0C_FSCTRL0,  option);
	CC2500_WriteReg(CC2500_0D_FREQ2,    0x5C);		// 2410.0 MHz
	CC2500_WriteReg(CC2500_0E_FREQ1,    0xB1);
	CC2500_WriteReg(CC2500_0F_FREQ0,    0x3B);
	CC2500_WriteReg(CC2500_10_MDMCFG4,  0x5A);		// data rate exponent 10
	CC2500_WriteReg(CC2500_11_MDMCFG3,  0xF8);		// 49988 Baud
	CC2500_WriteReg(CC2500_12_MDMCFG2,  0x03);		// 2-FSK, 32 bits sync: the sync word is sent twice
	CC2500_WriteReg(CC2500_13_MDMCFG1,  0x03);		// 2 bytes preamble, channel spacing exponent 3
	CC2500_WriteReg(CC2500_14_MDMCFG0,  0x7A);		// channel spacing 299.93 kHz
	CC2500_WriteReg(CC2500_15_DEVIATN,  0x47);		// deviation 47.6 kHz
	CC2500_WriteReg(CC2500_17_MCSM1,    0x00);		// TX -> IDLE
	CC2500_WriteReg(CC2500_18_MCSM0,    0x08);		// no automatic calibration
	CC2500_WriteReg(CC2500_22_FREND0,   0x10);
	CC2500_WriteReg(CC2500_23_FSCAL3,   0xA9);
	CC2500_WriteReg(CC2500_24_FSCAL2,   0x0A);
	CC2500_WriteReg(CC2500_26_FSCAL0,   0x11);
	CC2500_SetTxRxMode(TX_EN);
	CC2500_SetPower();
	for(uint8_t n = 0; n < FT011_NUM_RF_CHANNELS; n++)
	{// Calibrate all channels
		CC2500_Strobe(CC2500_SIDLE);
		FT011_set_channel(n);
		CC2500_Strobe(CC2500_SCAL);
		delayMicroseconds(900);
		calData[n] = CC2500_ReadReg(CC2500_25_FSCAL1);
	}
	CC2500_Strobe(CC2500_SIDLE);
}

uint16_t FEILUN_callback()
{
	#ifdef MULTI_SYNC
		telemetry_set_input_sync(FT011_PACKET_PERIOD);
	#endif
	uint8_t n = FT011_rf_channel(rf_ch_num);
	CC2500_Strobe(CC2500_SIDLE);
	CC2500_SetPower();
	CC2500_SetFreqOffset();
	FT011_set_channel(n);
	CC2500_WriteReg(CC2500_25_FSCAL1, calData[n]);
	FT011_build_packet();
	CC2500_WriteData(packet, FT011_PAYLOAD_SIZE);
	rf_ch_num = FT011_next(rf_ch_num);
	if(++hopping_frequency_no >= FT011_NUM_RF_CHANNELS)
		hopping_frequency_no = 0;
	return FT011_PACKET_PERIOD;
}

void FEILUN_init()
{
	FT011_step = FT011_HOP_STEP;
	FT011_block = FT011_BLOCK_POS;
	FT011_RF_init();
	hopping_frequency_no = 0;
	rf_ch_num = 0;
	BIND_DONE;
}

#endif
