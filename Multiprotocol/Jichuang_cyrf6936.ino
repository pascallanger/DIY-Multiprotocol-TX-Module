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
// X2201 1:22 drift car (Jichuang Toys, also sold as "Geeks X2201").
// Bluetooth LE Coded PHY (S=8) on non-BLE frequencies, sent as pre-coded 1 Msym/s GFSK symbols.

#if defined(JICHUANG_CYRF6936_INO)

#include "iface_cyrf6936.h"
#include "iface_nrf24l01.h"

#define X2201_PACKET_LEN	202		// preamble 80 + block 1 296 + block 2 1240 symbols
#define X2201_PREAMBLE_LEN	1
#define X2201_AA			0x5C96D88DUL
#define X2201_CRC_INIT		0x555555UL
#define X2201_CH_BIND		7		// 2407 MHz
#define X2201_BIND_COUNT	2100	// ~10 s of bind packets after pressing bind
#define X2201_BIND_GAP		4770
#define X2201_PACKET_GAP	3040	// 3 packets per channel
#define X2201_HOP_GAP		5220	// channel change every 11.3 ms
#define X2201_GAS_MAX		200
#define X2201_STEER_MAX		250
#define X2201_GYRO_MAX		60
#define X2201_TRIM			7		// center
#define X2201_PRESS_MS		200		// button press like the original transmitter
#define X2201_RELEASE_MS	200		// pause between two queued presses
#define X2201_HOLD_MS		1000	// on for longer = toggle switch
#define X2201_BTN_ARM_MS	500		// ignore switch changes right after init
#define X2201_RX_LEN		32		// car answer symbols 760..1015 = PDU bits 48..79
#define X2201_ID_DEFAULT	0xDA12	// used while no car ID has been learned
#define X2201_RX_BIND		2		// X2201_rx_addr[]: 0/1 = link channels, 2 = bind channel
#define X2201_TELEM_DWELLS	30		// link quality: update every 30 channel changes (~1/3 s) over the last 90

// The two link channels (MHz - 2400) depend only on t = (car ID high + car ID low) & 63.
// Measured with the original transmitter for all 64 values (fake car answering with chosen IDs).
static const uint8_t X2201_hop[64][2] = {
	{ 11, 46 }, { 11, 47 }, { 12, 47 }, { 12, 48 },
	{ 13, 48 }, { 13, 49 }, { 14, 49 }, { 14, 51 },
	{ 15, 51 }, { 15, 52 }, { 16, 52 }, { 16, 53 },
	{ 17, 53 }, { 17, 54 }, { 19, 54 }, { 19, 55 },
	{ 20, 55 }, { 20, 56 }, { 21, 56 }, { 21, 57 },
	{ 22, 57 }, { 22, 58 }, { 23, 58 }, { 23, 59 },
	{ 24, 59 }, { 24, 60 }, { 25, 60 }, { 25, 61 },
	{ 26, 61 }, { 26, 62 }, { 27, 62 }, { 27, 63 },
	{ 28, 63 }, { 28, 64 }, { 29, 64 }, { 29, 65 },
	{ 30, 65 }, { 30, 67 }, { 31, 67 }, { 31, 68 },
	{ 32, 68 }, { 32, 69 }, { 33, 69 }, { 33, 70 },
	{ 35, 70 }, { 35, 71 }, { 36, 71 }, { 36, 72 },
	{ 37, 72 }, { 37, 73 }, { 38, 73 }, { 38, 74 },
	{ 39, 74 }, { 39, 75 }, { 40, 75 }, { 40, 76 },
	{ 41, 76 }, { 41, 77 }, { 42, 77 }, { 13, 42 },
	{ 13, 43 }, { 9, 45 }, { 10, 45 }, { 10, 46 },
};

static uint8_t X2201_ch[2] = { 35, 70 };		// 2435 and 2470 MHz
static uint8_t X2201_chv[2] = { 0x2B, 0x09 };	// last value, depends on the channel

static uint8_t X2201_buf[X2201_PACKET_LEN];
static uint8_t X2201_car[2];
static uint8_t X2201_rf_no;
static uint32_t X2201_rnd;
static uint8_t X2201_learn_id[2];
static uint8_t X2201_learn_cnt;
static bool X2201_rx_on;				// antenna on the nRF24 since the last packet
static uint8_t X2201_rx_sel;			// address the nRF24 listens to (X2201_rx_addr index), 0xFF = none set
static uint8_t X2201_rx_addr[3][5];		// nRF24 addresses: answers of the car on the link channels and to bind packets
static uint8_t X2201_rx_want[2][X2201_RX_LEN];	// expected answer of our car on the link channels
static uint8_t X2201_rx_state;			// encoder state before the car ID in the answer
static uint8_t X2201_rx_white[4];		// whitening of PDU bytes 6..9 on 2407 MHz
#ifdef JICHUANG_HUB_TELEMETRY
	static uint8_t X2201_telem_dwells[3];	// channel dwells and dwells with an answer in the last 3 blocks
	static uint8_t X2201_telem_answers[3];
	static uint8_t X2201_telem_block;
	static bool X2201_answered;				// answer of our car since the last channel change
#endif

// LGT (CH5), HDLP (CH7): button presses
static uint8_t X2201_btn_prev;
static uint8_t X2201_btn_pending[2];
static bool X2201_btn_down[2];
static uint32_t X2201_btn_time[2];
static uint32_t X2201_btn_arm;
static uint32_t X2201_btn_on_since[2];

// -1000..+1000 from a channel, small dead band around the center
static int16_t __attribute__((unused)) X2201_channel(uint8_t num)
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

static uint8_t __attribute__((unused)) X2201_buttons()
{
	uint8_t sw = (CH5_SW ? 0x01 : 0) | (CH7_SW ? 0x02 : 0);
	uint32_t ms = millis();
	uint8_t out = 0;
	if((int32_t)(ms - X2201_btn_arm) < 0)
	{	// channels may not be valid yet; a switch already on counts as toggle switch
		X2201_btn_prev = sw;
		X2201_btn_on_since[0] = X2201_btn_on_since[1] = ms - X2201_HOLD_MS;
		return 0;
	}
	for(uint8_t i = 0; i < 2; i++)
	{
		uint8_t on = (sw >> i) & 1, was = (X2201_btn_prev >> i) & 1;
		if(on && !was)
		{	// pressed or switched on
			X2201_btn_on_since[i] = ms;
			if(X2201_btn_pending[i] < 4)
				X2201_btn_pending[i]++;
		}
		else if(!on && was && (int32_t)(ms - X2201_btn_on_since[i]) >= X2201_HOLD_MS && X2201_btn_pending[i] < 4)
			X2201_btn_pending[i]++;	// toggle switch flipped back
		if(X2201_btn_down[i])
		{
			if((int32_t)(ms - X2201_btn_time[i]) >= 0)
			{
				X2201_btn_down[i] = false;
				X2201_btn_time[i] = ms + X2201_RELEASE_MS;
			}
		}
		else if(X2201_btn_pending[i] && (int32_t)(ms - X2201_btn_time[i]) >= 0)
		{
			X2201_btn_pending[i]--;
			X2201_btn_down[i] = true;
			X2201_btn_time[i] = ms + X2201_PRESS_MS;
		}
		if(X2201_btn_down[i])
			out |= i ? 0x10 : 0x20;	// bit 5 = LGT, bit 4 = HDLP
	}
	X2201_btn_prev = sw;
	return out;
}

// Last value of the packet, depends only on the channel: whitening index idx = MHz - 2402,
// 07 + ((idx & 7) >> 1), plus 24 for odd idx (2407: 2D, 2433: 2E, 2435: 2B, 2470: 09)
static uint8_t __attribute__((unused)) X2201_chval(uint8_t ch)
{
	uint8_t idx = (ch - 2) & 7;
	return 0x07 + (idx >> 1) + ((idx & 1) ? 0x24 : 0);
}

// Link channels and their last values from the car ID
static void __attribute__((unused)) X2201_car_channel()
{
	uint8_t t = (X2201_car[0] + X2201_car[1]) & 63;
	for(uint8_t i = 0; i < 2; i++)
	{
		X2201_ch[i] = X2201_hop[t][i];
		X2201_chv[i] = X2201_chval(X2201_ch[i]);
	}
}

// BLE CRC-24, data LSB first, result in air order
static void __attribute__((unused)) X2201_crc(const uint8_t *d, uint8_t n, uint8_t *out)
{
	uint32_t crc = X2201_CRC_INIT;
	for(uint8_t i = 0; i < n; i++)
		for(uint8_t j = 0; j < 8; j++)
		{
			uint8_t b = ((d[i] >> j) & 1) ^ ((crc >> 23) & 1);
			crc = (crc << 1) & 0xFFFFFF;
			if(b)
				crc ^= 0x00065B;
		}
	memset(out, 0, 3);
	for(uint8_t k = 0; k < 24; k++)
		if((crc >> (23 - k)) & 1)
			out[k >> 3] |= 1 << (k & 7);
}

// BLE whitening, channel index = MHz - 2402
static void __attribute__((unused)) X2201_whiten(uint8_t *d, uint8_t n, uint8_t ch)
{
	uint8_t reg = 0x40 | ((ch - 2) & 0x3F);
	for(uint8_t i = 0; i < n; i++)
		for(uint8_t j = 0; j < 8; j++)
		{
			uint8_t w = reg & 1;
			d[i] ^= w << j;
			reg >>= 1;
			if(w)
				reg ^= 0x44;
		}
}

// Convolutional code K=4 (1111, 1011) and pattern mapper S=8: one data bit = 8 symbols = 1 byte, MSB first
static uint8_t __attribute__((unused)) X2201_fec(uint8_t *state, uint8_t bit)
{
	uint8_t s = *state;
	uint8_t g0 = bit ^ s ^ (s >> 1) ^ (s >> 2), g1 = bit ^ (s >> 1) ^ (s >> 2);
	*state = ((s << 1) | bit) & 7;
	return ((g0 & 1) ? 0xC0 : 0x30) | ((g1 & 1) ? 0x0C : 0x03);
}

// PDU + CRC -> symbol bytes in X2201_buf (MSB first, n_pdu bytes)
static void __attribute__((unused)) X2201_symbols(uint8_t *pdu, uint8_t n_pdu, uint8_t ch)
{
	X2201_crc(pdu, n_pdu, pdu + n_pdu);
	X2201_whiten(pdu, n_pdu + 3, ch);
	uint8_t n = 0, st = 0;
	for(; n < 10; n++)
		X2201_buf[n] = 0x3C;
	for(uint8_t i = 0; i < 32; i++)
		X2201_buf[n++] = X2201_fec(&st, (X2201_AA >> i) & 1);
	for(uint8_t i = 0; i < 5; i++)
		X2201_buf[n++] = X2201_fec(&st, 0);			// CI 00 (S=8), TERM1
	for(uint8_t i = 0; i < n_pdu + 3 && n < X2201_PACKET_LEN; i++)
		for(uint8_t j = 0; j < 8 && n < X2201_PACKET_LEN; j++)
			X2201_buf[n++] = X2201_fec(&st, (pdu[i] >> j) & 1);
	for(uint8_t i = 0; i < 3 && n < X2201_PACKET_LEN; i++)
		X2201_buf[n++] = X2201_fec(&st, 0);			// TERM2
}

// Transmitter packet: 59 0E 00 01 k, then 11 values ^ 0x2D ^ k
static void __attribute__((unused)) X2201_build_packet(bool bind, uint8_t rf)
{
	uint8_t v[11];
	memset(v, 0, sizeof v);
	v[0] = 0x2B;
	if(bind)
		v[10] = X2201_chval(X2201_CH_BIND);			// 2D
	else
	{
		int16_t val = X2201_channel(CH1);			// throttle
		uint8_t flags = val > 0 ? 0x01 : val < 0 ? 0x02 : 0;
		v[4] = (uint32_t)(val < 0 ? -val : val) * X2201_GAS_MAX / 1000;
		val = X2201_channel(CH2);					// steering, left = flag
		if(val < 0)
			flags |= 0x04;
		v[5] = (uint32_t)(val < 0 ? -val : val) * X2201_STEER_MAX / 1000;
		if(CH6_SW)									// speed
			flags |= 0x80;
		flags |= X2201_buttons();
		v[1] = X2201_car[0];
		v[2] = X2201_car[1];
		v[3] = flags;
		v[6] = 0x3C;
		v[7] = X2201_TRIM;
		v[8] = ((int32_t)X2201_channel(CH3) + 1000) * X2201_GYRO_MAX / 2000;	// gyro
		v[10] = X2201_chv[rf];
	}
	v[9] = 0x2D + 0x24;								// checksum: v0..v8 + mask + 0x24, includes the car ID
	for(uint8_t i = 0; i < 9; i++)
		v[9] += v[i];
	X2201_rnd ^= X2201_rnd << 13;
	X2201_rnd ^= X2201_rnd >> 17;
	X2201_rnd ^= X2201_rnd << 5;
	uint8_t k = X2201_rnd;
	if(!bind && k == (v[10] ^ 0x2D))
		k ^= 0x01;									// the car answers with this k: our packet would look like its answer
	uint8_t pdu[16 + 3] = { 0x59, 14, 0x00, 0x01, k };
	for(uint8_t i = 0; i < 11; i++)
		pdu[5 + i] = v[i] ^ 0x2D ^ k;
	X2201_symbols(pdu, 16, bind ? X2201_CH_BIND : X2201_ch[rf]);
	for(uint8_t i = 0; i < X2201_PACKET_LEN; i++)	// CYRF sends LSB first
		X2201_buf[i] = bit_reverse(X2201_buf[i]);
}

// Answer of our car on a link channel as the nRF24 sees it: 59 0F 00 01 k, then values ^ 0x2D ^ k with k = v10 ^ 0x2D,
// so PDU bytes 5..9 are v0 ^ v10, car ID ^ v10, 00 ^ v10, 00 ^ v10. Symbols 720..759 = address, 760..1015 = payload.
static void __attribute__((unused)) X2201_rx_link()
{
	for(uint8_t rf = 0; rf < 2; rf++)
	{
		uint8_t v = X2201_chv[rf];
		uint8_t pdu[15 + 3] = { 0x59, 15, 0x00, 0x01, (uint8_t)(v ^ 0x2D), (uint8_t)(0x2B ^ v),
			(uint8_t)(X2201_car[0] ^ v), (uint8_t)(X2201_car[1] ^ v), v, v };
		X2201_symbols(pdu, 15, X2201_ch[rf]);
		for(uint8_t i = 0; i < 5; i++)
			X2201_rx_addr[rf][i] = X2201_buf[94 - i];		// nRF24: first byte on air written last
		memcpy(X2201_rx_want[rf], &X2201_buf[95], X2201_RX_LEN);
	}
	X2201_rx_sel = 0xFF;									// set the address again at the next listen
}

// nRF24: raw 1 Mbps receive of the car's answers, no CRC. Bind answer (k = 0): address = the 5 symbol bytes before the car ID
static void __attribute__((unused)) X2201_rx_init()
{
	uint8_t pdu[15 + 3] = { 0x59, 15, 0x00, 0x01, 0x00, 0x2B ^ 0x2D };	// car ID unknown, symbols up to 760 fixed
	X2201_symbols(pdu, 15, X2201_CH_BIND);
	for(uint8_t i = 0; i < 5; i++)
		X2201_rx_addr[X2201_RX_BIND][i] = X2201_buf[94 - i];
	X2201_rx_state = 0;
	for(uint8_t i = 0; i < 6; i++)
		for(uint8_t j = 0; j < 8; j++)
			X2201_rx_state = ((X2201_rx_state << 1) | (((pdu[i] >> j) & 1))) & 7;	// pdu[] is whitened now
	memset(X2201_rx_white, 0, 4);
	uint8_t w[10] = { 0 };
	X2201_whiten(w, 10, X2201_CH_BIND);
	memcpy(X2201_rx_white, &w[6], 4);
	NRF24L01_Initialize();
	NRF24L01_WriteReg(NRF24L01_03_SETUP_AW, 0x03);			// 5 bytes address
	NRF24L01_WriteReg(NRF24L01_11_RX_PW_P0, X2201_RX_LEN);
	NRF24L01_SetTxRxMode(RX_EN);
	NRF24L01_WriteReg(NRF24L01_00_CONFIG, _BV(NRF24L01_00_PWR_UP) | _BV(NRF24L01_00_PRIM_RX));	// RX without CRC
	NRF24L01_FlushRx();
	X2201_rx_sel = 0xFF;									// address and channel are set at the first listen
	prev_power = 0xFD;										// shared with the CYRF power setting
}

// Antenna to the nRF24 for the car's answer to the packet just sent (address X2201_rx_addr[sel] on channel ch)
static void __attribute__((unused)) X2201_rx_listen(uint8_t sel, uint8_t ch)
{
	for(uint16_t t = 0; t < 1000 && !(CYRF_ReadRegister(CYRF_04_TX_IRQ_STATUS) & 0x02); t++);	// TXC
	if(sel != X2201_rx_sel)
	{
		NRF24L01_WriteRegisterMulti(NRF24L01_0A_RX_ADDR_P0, X2201_rx_addr[sel], 5);
		NRF24L01_WriteReg(NRF24L01_05_RF_CH, ch);
		X2201_rx_sel = sel;
	}
	NRF24L01_FlushRx();
	NRF24L01_WriteReg(NRF24L01_07_STATUS, _BV(NRF24L01_07_RX_DR));
	rf_switch(SW_NRF);
	X2201_rx_on = true;
}

// Car ID from the answer (PDU bytes 6..9 = ID ^ 2D, 2D, 2D), stored after 2 identical answers
static void __attribute__((unused)) X2201_learn(uint8_t *p)
{
	uint8_t d[4] = { 0 }, st = X2201_rx_state;
	for(uint8_t i = 0; i < X2201_RX_LEN; i++)
	{
		if(p[i] != 0x33 && p[i] != 0x3C && p[i] != 0xC3 && p[i] != 0xCC)
			return;										// not a symbol pattern
		uint8_t g0 = p[i] >> 7, g1 = (p[i] >> 3) & 1;
		uint8_t b = (g1 ^ (st >> 1) ^ (st >> 2)) & 1;
		if(g0 != ((b ^ st ^ (st >> 1) ^ (st >> 2)) & 1))
			return;										// bit error
		st = ((st << 1) | b) & 7;
		d[i >> 3] |= b << (i & 7);
	}
	for(uint8_t i = 0; i < 4; i++)
		d[i] ^= X2201_rx_white[i];
	if(d[2] != 0x2D || d[3] != 0x2D)
		return;
	d[0] ^= 0x2D;
	d[1] ^= 0x2D;
	if((d[0] | d[1]) == 0)
		return;											// bind packet of a transmitter with k = 0
	if(X2201_learn_cnt && X2201_learn_id[0] == d[0] && X2201_learn_id[1] == d[1])
	{	// same car ID twice: store it and end the bind
		X2201_car[0] = d[0];
		X2201_car[1] = d[1];
		for(uint8_t i = 0; i < 2; i++)
			eeprom_write_byte((EE_ADDR)(JICHUANG_EEPROM_OFFSET + RX_num * 2 + i), d[i]);
		X2201_car_channel();
		X2201_rx_link();
		bind_counter = 1;
	}
	else
	{
		X2201_learn_id[0] = d[0];
		X2201_learn_id[1] = d[1];
		X2201_learn_cnt = 1;
	}
}

// Packets in the nRF24 RX FIFO: learn the car ID during bind, else note an answer of our car for the telemetry
static void __attribute__((unused)) X2201_rx_read()
{
	if(!(NRF24L01_ReadReg(NRF24L01_07_STATUS) & _BV(NRF24L01_07_RX_DR)))
		return;
	for(uint8_t n = 0; n < 3; n++)
	{	// the answer, maybe also our own packet sent meanwhile
		uint8_t p[X2201_RX_LEN];
		NRF24L01_ReadPayload(p, X2201_RX_LEN);
		if(X2201_rx_sel == X2201_RX_BIND)
		{
			if(bind_counter)
				X2201_learn(p);
		}
		#ifdef JICHUANG_HUB_TELEMETRY
			else if(X2201_rx_sel < 2 && memcmp(p, X2201_rx_want[X2201_rx_sel], X2201_RX_LEN) == 0)
				X2201_answered = true;
		#endif
		if(NRF24L01_ReadReg(NRF24L01_17_FIFO_STATUS) & 0x01)
			break;										// RX FIFO empty
	}
	NRF24L01_WriteReg(NRF24L01_07_STATUS, _BV(NRF24L01_07_RX_DR));
}

#ifdef JICHUANG_HUB_TELEMETRY
// Called at each channel change: link quality = share of channel dwells with an answer of our car over ~1 s,
// car ID as Tmp1 (first byte) and Tmp2 (second byte)
static void __attribute__((unused)) X2201_telemetry()
{
	if(X2201_answered)
		X2201_telem_answers[X2201_telem_block]++;
	X2201_answered = false;
	if(++X2201_telem_dwells[X2201_telem_block] < X2201_TELEM_DWELLS)
		return;
	uint16_t dwells = 0, answers = 0;
	for(uint8_t i = 0; i < 3; i++)
	{
		dwells += X2201_telem_dwells[i];
		answers += X2201_telem_answers[i];
	}
	if(++X2201_telem_block > 2)
		X2201_telem_block = 0;
	X2201_telem_dwells[X2201_telem_block] = 0;
	X2201_telem_answers[X2201_telem_block] = 0;
	if(answers == 0)
		return;								// car off or out of range: no telemetry, the radio reports it as lost
	RX_RSSI = RX_LQI = TX_LQI = answers * 100 / dwells;
	telemetry_link |= 1;
	#ifdef HUB_TELEMETRY
		if(X2201_telem_block == 0)
		{	// about once per second
			frsky_send_user_frame(0x02, X2201_car[0], 0);	// Tmp1
			frsky_send_user_frame(0x05, X2201_car[1], 0);	// Tmp2
		}
	#endif
}
#endif

uint16_t JICHUANG_callback()
{
	bool bind = bind_counter != 0;
	uint8_t ch, rf = X2201_rf_no;
	uint16_t gap;
	if(bind)
	{
		#ifdef MULTI_SYNC
			telemetry_set_input_sync(X2201_BIND_GAP);
		#endif
		if(--bind_counter == 0)
		{
			BIND_DONE;
			#ifndef JICHUANG_HUB_TELEMETRY
				NRF24L01_SetTxRxMode(TXRX_OFF);
			#endif
		}
		ch = X2201_CH_BIND;
		X2201_build_packet(true, 0);
		gap = X2201_BIND_GAP;
	}
	else
	{
		#ifdef MULTI_SYNC
			telemetry_set_input_sync((2 * X2201_PACKET_GAP + X2201_HOP_GAP) / 3);
		#endif
		ch = X2201_ch[rf];
		X2201_build_packet(false, rf);
		if(++hopping_frequency_no < 3)
			gap = X2201_PACKET_GAP;
		else
		{	// 3 packets per channel, then the other channel
			hopping_frequency_no = 0;
			X2201_rf_no ^= 1;
			gap = X2201_HOP_GAP;
			#ifdef JICHUANG_HUB_TELEMETRY
				X2201_telemetry();
			#endif
		}
	}
	CYRF_ConfigRFChannel(ch);
	CYRF_GFSK1M_SetPower();
	delayMicroseconds(270);					// wait for the RF channel to settle
	// The car answers ~1.96 ms after a packet. On the same channel its ID ends only ~70 us before
	// our next packet: the nRF24 keeps the antenna until now and is read after sending.
	if(X2201_rx_on)
		rf_switch(SW_CYRF);
	CYRF_WriteRegister(CYRF_01_TX_LENGTH, X2201_PACKET_LEN);
	CYRF_GFSK1M_SendPayload(X2201_buf, X2201_PACKET_LEN);
	if(X2201_rx_on)
	{	// answer of the car to the last packet?
		X2201_rx_read();
		X2201_rx_on = false;
	}
	// Listen to the car after each bind packet, with telemetry also after each driving packet
	#ifdef JICHUANG_HUB_TELEMETRY
		if(bind_counter || !bind)
	#else
		if(bind_counter)
	#endif
			X2201_rx_listen(bind ? X2201_RX_BIND : rf, ch);
	return gap;
}

void JICHUANG_init()
{
	bind_counter = IS_BIND_IN_PROGRESS ? X2201_BIND_COUNT : 0;
	CYRF_GFSK1M_Init(X2201_PACKET_LEN, X2201_PREAMBLE_LEN);
	for(uint8_t i = 0; i < 2; i++)						// car ID learned at bind
		X2201_car[i] = eeprom_read_byte((EE_ADDR)(JICHUANG_EEPROM_OFFSET + RX_num * 2 + i));
	if(X2201_car[0] == 0xFF && X2201_car[1] == 0xFF)
	{
		X2201_car[0] = X2201_ID_DEFAULT >> 8;
		X2201_car[1] = X2201_ID_DEFAULT & 0xFF;
	}
	X2201_car_channel();
	X2201_rx_link();
	X2201_rnd = ((uint32_t)rx_tx_addr[0] << 24) | ((uint32_t)rx_tx_addr[1] << 16) | ((uint16_t)rx_tx_addr[2] << 8) | rx_tx_addr[3] | 1;
	X2201_learn_cnt = 0;
	X2201_rx_on = false;
	#ifdef JICHUANG_HUB_TELEMETRY
		X2201_rx_init();					// the car's answers give the link quality
		for(uint8_t i = 0; i < 3; i++)
			X2201_telem_dwells[i] = X2201_telem_answers[i] = 0;
		X2201_telem_block = 0;
		X2201_answered = false;
	#else
		if(bind_counter)
			X2201_rx_init();
	#endif
	hopping_frequency_no = 0;
	X2201_rf_no = 0;
	X2201_btn_arm = millis() + X2201_BTN_ARM_MS;
	for(uint8_t i = 0; i < 2; i++)
	{
		X2201_btn_pending[i] = 0;
		X2201_btn_down[i] = false;
		X2201_btn_time[i] = X2201_btn_arm;
	}
}

#endif
