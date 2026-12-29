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
// Experimental support for the captured MJX T3F / Hyper Go 43308.
// Captured: bind addr 6D 6A 58 52 43; data addr D6 7E A8 EF 47.
// Bind hop 61/79/43; data hop 75/64/53; 13-byte payload at 10ms.

#if defined(HYPERGO_T3F_NRF24L01_INO)

#include "iface_xn297.h"

// Captured ID for one T3F / 43308 pair; generic ID derivation is not known yet.

#define HYPERGO_T3F_PACKET_PERIOD		10000
#define HYPERGO_T3F_BIND_PACKET_PERIOD	10000
#define HYPERGO_T3F_RF_NUM_CHANNELS		3
#define HYPERGO_T3F_BIND_NUM_CHANNELS	3
#define HYPERGO_T3F_PAYLOAD_SIZE		13
#define HYPERGO_T3F_MAX_CH				8
#define HYPERGO_T3F_MAX_RF				84
#define HYPERGO_T3F_EE_MAGIC			0xA8
#define HYPERGO_T3F_BIND_BEACON_COUNT	300
#define HYPERGO_T3F_BIND_FLAG50_COUNT	4

static const uint8_t HYPERGO_T3F_BIND_ADDR[5] = {0x6D, 0x6A, 0x58, 0x52, 0x43};
static const uint8_t HYPERGO_T3F_BIND_CHANNELS[HYPERGO_T3F_BIND_NUM_CHANNELS] = {61, 79, 43};

enum {
	HYPERGO_T3F_BIND=0,
	HYPERGO_T3F_BIND_RX,
	HYPERGO_T3F_BIND_ID,
	HYPERGO_T3F_BIND_FLAG50,
	HYPERGO_T3F_BIND_SWITCH,
	HYPERGO_T3F_DATA,
	HYPERGO_T3F_L_SEARCH,
	HYPERGO_T3F_L_SCAN,
	HYPERGO_T3F_L_ORDER,
	HYPERGO_T3F_L_DONE
};

static uint8_t HYPERGO_T3F_bind_channel_no;
static uint8_t HYPERGO_T3F_txid[3], HYPERGO_T3F_id[3], HYPERGO_T3F_num_ch, HYPERGO_T3F_period;	// period in ms

static void __attribute__((unused)) HYPERGO_T3F_send_checksum()
{
	uint8_t sum = 0x6D;
	for (uint8_t i = 0; i < HYPERGO_T3F_PAYLOAD_SIZE - 1; i++)
		sum += packet[i];
	packet[12] = sum;
}

static void __attribute__((unused)) HYPERGO_T3F_send_data_packet()
{
	XN297_Hopping(hopping_frequency_no);
	hopping_frequency_no++;
	if (hopping_frequency_no >= HYPERGO_T3F_num_ch)
		hopping_frequency_no = 0;

	memcpy(packet, HYPERGO_T3F_txid, 3);
	// T3F control captures use 0xD0 (100% rate); bit0x02 controls LEDs.
	packet[3] = 0xD0 | GET_FLAG(CH6_SW, 0x02);
	uint8_t throttle = convert_channel_8b(CH2);
	if (throttle < 128)
		packet[4] = 255 - throttle;	// Reverse: 0xFF at full reverse, approaches 0x80 near neutral
	else
		packet[4] = throttle - 128;	// Forward: 0 at neutral, 0x7F at full forward
	packet[5] = convert_channel_s8b(CH1);	// Steering
	packet[6] = (uint8_t)convert_channel_16b_limit(CH7, 0x0C, 0x70);	// ST trim, center=0x3E
	packet[7] = 0x80;	// Captured neutral value
	packet[8] = (uint8_t)convert_channel_16b_limit(CH8, 0, 100);	// Gyro setting from knob/channel, captured range 0..100
	packet[9]  = HYPERGO_T3F_id[0];
	packet[10] = HYPERGO_T3F_id[1];
	packet[11] = HYPERGO_T3F_id[2];
	HYPERGO_T3F_send_checksum();

	XN297_SetPower();
	XN297_SetTxRxMode(TX_EN);
	XN297_WritePayload(packet, HYPERGO_T3F_PAYLOAD_SIZE);
}

// Bind beacon / handshake on the captured three-channel bind sequence.
static void __attribute__((unused)) HYPERGO_T3F_send_bind_packet(uint8_t flag, bool echo_data_id)
{
	XN297_RFChannel(HYPERGO_T3F_BIND_CHANNELS[HYPERGO_T3F_bind_channel_no]);
	HYPERGO_T3F_bind_channel_no++;
	if (HYPERGO_T3F_bind_channel_no >= HYPERGO_T3F_BIND_NUM_CHANNELS)
		HYPERGO_T3F_bind_channel_no = 0;

	memcpy(packet, HYPERGO_T3F_txid, 3);
	packet[3] = flag;
	memset(&packet[4], 0, 5);
	if (echo_data_id)
	{
		packet[9]  = HYPERGO_T3F_id[0];
		packet[10] = HYPERGO_T3F_id[1];
		packet[11] = HYPERGO_T3F_id[2];
	}
	else
	{
		packet[9]  = 0x00;
		packet[10] = 0x00;
		packet[11] = 0x00;
	}
	HYPERGO_T3F_send_checksum();

	XN297_SetPower();
	XN297_SetTxRxMode(TX_EN);
	XN297_WritePayload(packet, HYPERGO_T3F_PAYLOAD_SIZE);
}

static void __attribute__((unused)) HYPERGO_T3F_RF_init()
{
	XN297_Configure(XN297_CRCEN, XN297_SCRAMBLED, XN297_1M);
	XN297_SetTXAddr(HYPERGO_T3F_BIND_ADDR, 5);
	XN297_SetRXAddr(HYPERGO_T3F_BIND_ADDR, HYPERGO_T3F_PAYLOAD_SIZE);
	XN297_RFChannel(HYPERGO_T3F_BIND_CHANNELS[0]);
	XN297_HoppingCalib(HYPERGO_T3F_num_ch);			// data hops
}

static void __attribute__((unused)) HYPERGO_T3F_initialize_txid()
{
	uint16_t ee = HYPERGO_T3F_EEPROM_OFFSET;
	if((uint8_t)eeprom_read_byte((EE_ADDR)ee++) == HYPERGO_T3F_EE_MAGIC)
	{// Learned from the original transmitter
		for(uint8_t i=0;i<5;i++) rx_tx_addr[i] = eeprom_read_byte((EE_ADDR)ee++);
		for(uint8_t i=0;i<3;i++) HYPERGO_T3F_txid[i] = eeprom_read_byte((EE_ADDR)ee++);
		for(uint8_t i=0;i<3;i++) HYPERGO_T3F_id[i] = eeprom_read_byte((EE_ADDR)ee++);
		HYPERGO_T3F_period = eeprom_read_byte((EE_ADDR)ee++);
		HYPERGO_T3F_num_ch = eeprom_read_byte((EE_ADDR)ee++);
		if(HYPERGO_T3F_num_ch && HYPERGO_T3F_num_ch <= HYPERGO_T3F_MAX_CH)
		{
			for(uint8_t i=0;i<HYPERGO_T3F_num_ch;i++) hopping_frequency[i] = eeprom_read_byte((EE_ADDR)ee++);
			return;
		}
	}
	memcpy(rx_tx_addr, "\xD6\x7E\xA8\xEF\x47", 5);
	memcpy(HYPERGO_T3F_txid, "\x7A\xC8\x49", 3);
	memcpy(HYPERGO_T3F_id, "\xD6\xA8\x47", 3);
	hopping_frequency[0] = 75;
	hopping_frequency[1] = 64;
	hopping_frequency[2] = 53;
	HYPERGO_T3F_num_ch = HYPERGO_T3F_RF_NUM_CHANNELS;
	HYPERGO_T3F_period = HYPERGO_T3F_PACKET_PERIOD/1000;
}

// ---- Learn mode: listen to the original transmitter while it drives the car ----
// Step reported as RSSI: 50 searching, 60 TX heard but not linked to the car, 70 unknown format heard,
// 80 found/scanning channels, 90 ordering channels, 100 saved.
static uint16_t HYPERGO_T3F_tick;
static uint8_t  HYPERGO_T3F_ch, HYPERGO_T3F_rate, HYPERGO_T3F_try;
static uint8_t  HYPERGO_T3F_cnt[HYPERGO_T3F_MAX_RF+1];
static uint16_t HYPERGO_T3F_dt[HYPERGO_T3F_MAX_CH];
static uint8_t  HYPERGO_T3F_dump[34], HYPERGO_T3F_dump_len;
static uint16_t HYPERGO_T3F_dump_t;

static void __attribute__((unused)) HYPERGO_T3F_raw_rx()
{
	NRF24L01_WriteReg(NRF24L01_07_STATUS, 0x70);
	NRF24L01_SetTxRxMode(TXRX_OFF);
	NRF24L01_SetTxRxMode(RX_EN);
	NRF24L01_FlushRx();
	NRF24L01_WriteReg(NRF24L01_00_CONFIG, (1 << NRF24L01_00_CRCO) | (1 << NRF24L01_00_PWR_UP) | (1 << NRF24L01_00_PRIM_RX));	// RX, CRC off
}

static void __attribute__((unused)) HYPERGO_T3F_search_init()
{
	NRF24L01_Initialize();
	NRF24L01_SetTxRxMode(RX_EN);
	NRF24L01_WriteReg(NRF24L01_03_SETUP_AW, 0x01);											// 3 bytes address
	NRF24L01_WriteRegisterMulti(NRF24L01_0A_RX_ADDR_P0, (uint8_t*)"\x55\x0F\x71", 3);		// XN297 preamble
	NRF24L01_WriteReg(NRF24L01_11_RX_PW_P0, 32);
	NRF24L01_SetBitrate(HYPERGO_T3F_rate==0 ? NRF24L01_BR_1M : (HYPERGO_T3F_rate==1 ? NRF24L01_BR_250K : NRF24L01_BR_2M));
	HYPERGO_T3F_ch = 0;
	HYPERGO_T3F_tick = 0;
	NRF24L01_WriteReg(NRF24L01_05_RF_CH, 0);
	HYPERGO_T3F_raw_rx();
	phase = HYPERGO_T3F_L_SEARCH;
}

static void __attribute__((unused)) HYPERGO_T3F_restart_search()
{
	HYPERGO_T3F_rate = 0;
	RX_RSSI = 50;
	HYPERGO_T3F_search_init();
}

// Decode a raw frame. Returns the payload length (address is 5 bytes) or 0. Address in packet[0..4], payload from packet[5].
static uint8_t __attribute__((unused)) HYPERGO_T3F_decode()
{
	uint8_t sc[32];
	xn297_lfsr = XN297_SCRAMBLE_SEED;
	for(uint8_t i=0;i<32;i++)
		sc[i] = XN297_scramble_byte();
	crc = 0xb5d2;
	for(uint8_t i=0;i<30;i++)
	{
		crc16_update(packet[i], 8);
		if(i<5) continue;
		uint16_t rx = (packet[i+1]<<8) | packet[i+2];
		bool scr = (crc ^ XN297_crc_xorout(true, 8*(i+1))) == rx;
		if(scr || (crc ^ XN297_crc_xorout(false, 8*(i+1))) == rx)
		{
			uint8_t a[5];
			for(uint8_t j=0;j<=i;j++)
			{
				uint8_t v = scr ? packet[j]^sc[j] : packet[j];
				if(j<5) a[4-j] = v; else packet[j] = bit_reverse(v);
			}
			memcpy(packet, a, 5);
			return i+1-5;
		}
	}
	return 0;
}

static bool __attribute__((unused)) HYPERGO_T3F_valid(uint8_t *p)
{
	uint8_t sum = 0x6D;
	for(uint8_t i=0;i<HYPERGO_T3F_PAYLOAD_SIZE-1;i++)
		sum += p[i];
	return p[12]==sum;
}

static void __attribute__((unused)) HYPERGO_T3F_listen(uint8_t ch)
{
	XN297_RFChannel(ch);
	XN297_SetTxRxMode(TXRX_OFF);
	XN297_SetTxRxMode(RX_EN);
}

static bool __attribute__((unused)) HYPERGO_T3F_got_packet()
{
	if(!XN297_IsRX())
		return false;
	bool ok = XN297_ReadPayload(packet, HYPERGO_T3F_PAYLOAD_SIZE) && HYPERGO_T3F_valid(packet);
	XN297_SetTxRxMode(TXRX_OFF);
	XN297_SetTxRxMode(RX_EN);
	return ok;
}

static void __attribute__((unused)) HYPERGO_T3F_save()
{
	// Order the channels, [0] being the reference
	for(uint8_t i=1;i<HYPERGO_T3F_num_ch;i++)
		for(uint8_t j=i+1;j<HYPERGO_T3F_num_ch;j++)
			if(HYPERGO_T3F_dt[j] < HYPERGO_T3F_dt[i])
			{
				uint16_t t=HYPERGO_T3F_dt[i]; HYPERGO_T3F_dt[i]=HYPERGO_T3F_dt[j]; HYPERGO_T3F_dt[j]=t;
				uint8_t  c=hopping_frequency[i]; hopping_frequency[i]=hopping_frequency[j]; hopping_frequency[j]=c;
			}
	HYPERGO_T3F_period = HYPERGO_T3F_PACKET_PERIOD/1000;
	if(HYPERGO_T3F_num_ch > 1)
	{
		uint8_t ms = (HYPERGO_T3F_dt[1]+1)/2;		// ticks of 500us
		if(ms>=3 && ms<=20 && (ms<9 || ms>11))
			HYPERGO_T3F_period = ms;
	}
	uint16_t ee = HYPERGO_T3F_EEPROM_OFFSET+1;
	for(uint8_t i=0;i<5;i++) eeprom_write_byte((EE_ADDR)ee++, rx_tx_addr[i]);
	for(uint8_t i=0;i<3;i++) eeprom_write_byte((EE_ADDR)ee++, HYPERGO_T3F_txid[i]);
	for(uint8_t i=0;i<3;i++) eeprom_write_byte((EE_ADDR)ee++, HYPERGO_T3F_id[i]);
	eeprom_write_byte((EE_ADDR)ee++, HYPERGO_T3F_period);
	eeprom_write_byte((EE_ADDR)ee++, HYPERGO_T3F_num_ch);
	for(uint8_t i=0;i<HYPERGO_T3F_num_ch;i++) eeprom_write_byte((EE_ADDR)ee++, hopping_frequency[i]);
	eeprom_write_byte((EE_ADDR)HYPERGO_T3F_EEPROM_OFFSET, HYPERGO_T3F_EE_MAGIC);
	XN297_SetTxRxMode(TXRX_OFF);
	RX_RSSI = 100;
	BIND_DONE;
	phase = HYPERGO_T3F_L_DONE;
}

static void __attribute__((unused)) HYPERGO_T3F_learn()
{
	static bool second;
	HYPERGO_T3F_tick++;
	if((HYPERGO_T3F_tick & 0x7F) == 0)
		telemetry_link = 1;
	if(RX_RSSI == 70)
	{// TX_RSSI=index, A1=TX_LQI=value, 2s per byte
		uint8_t i = (HYPERGO_T3F_dump_t++ / 4000) % HYPERGO_T3F_dump_len;
		TX_RSSI = i<<1;	// halved by EdgeTX
		v_lipo1 = TX_LQI = RX_LQI = HYPERGO_T3F_dump[i];
	}
	switch(phase)
	{
		case HYPERGO_T3F_L_SEARCH:
			if(NRF24L01_ReadReg(NRF24L01_07_STATUS) & _BV(NRF24L01_07_RX_DR))
			{
				NRF24L01_ReadPayload(packet, 32);
				uint8_t len = HYPERGO_T3F_decode();
				if(len)
				{
					uint8_t *p = &packet[5];
					if(HYPERGO_T3F_rate==0 && len==HYPERGO_T3F_PAYLOAD_SIZE && HYPERGO_T3F_valid(p))
					{
						if(memcmp(packet, HYPERGO_T3F_BIND_ADDR, 5)==0 || (p[9]|p[10]|p[11])==0)
							RX_RSSI = 60;		// Bind packets only: not linked to the car
						else
						{// Found
							memcpy(rx_tx_addr, packet, 5);
							memcpy(HYPERGO_T3F_txid, p, 3);
							memcpy(HYPERGO_T3F_id, &p[9], 3);
							RX_RSSI = 80;
							XN297_Configure(XN297_CRCEN, XN297_SCRAMBLED, XN297_1M);
							XN297_SetTXAddr(rx_tx_addr, 5);
							XN297_SetRXAddr(rx_tx_addr, HYPERGO_T3F_PAYLOAD_SIZE);
							memset(HYPERGO_T3F_cnt, 0, sizeof(HYPERGO_T3F_cnt));
							HYPERGO_T3F_ch = 0;
							HYPERGO_T3F_tick = 0;
							HYPERGO_T3F_listen(0);
							phase = HYPERGO_T3F_L_SCAN;
							return;
						}
					}
					else if(RX_RSSI < 60)
					{// Unknown format: keep it, shown byte by byte through the telemetry
						RX_RSSI = 70;
						HYPERGO_T3F_dump[0] = len + 100*HYPERGO_T3F_rate;
						memcpy(&HYPERGO_T3F_dump[1], packet, len+5);
						HYPERGO_T3F_dump_len = len+6;
						HYPERGO_T3F_dump_t = 0;
					}
				}
				HYPERGO_T3F_raw_rx();
			}
			if(HYPERGO_T3F_tick >= 100)
			{// 50ms per channel
				HYPERGO_T3F_tick = 0;
				telemetry_link = 1;
				if(++HYPERGO_T3F_ch > HYPERGO_T3F_MAX_RF)
				{
					HYPERGO_T3F_rate = (HYPERGO_T3F_rate+1)%3;
					HYPERGO_T3F_search_init();
					return;
				}
				NRF24L01_WriteReg(NRF24L01_05_RF_CH, HYPERGO_T3F_ch);
				HYPERGO_T3F_raw_rx();
			}
			break;
		case HYPERGO_T3F_L_SCAN:
			if(HYPERGO_T3F_got_packet())
				HYPERGO_T3F_cnt[HYPERGO_T3F_ch]++;
			if(HYPERGO_T3F_tick < 500)
				break;
			// 250ms per channel
			HYPERGO_T3F_tick = 0;
			telemetry_link = 1;
			if(++HYPERGO_T3F_ch <= HYPERGO_T3F_MAX_RF)
			{
				HYPERGO_T3F_listen(HYPERGO_T3F_ch);
				break;
			}
			{// Each group of consecutive channels is one RF channel, use its center
				uint8_t n = 0;
				uint16_t sum = 0, w = 0;
				for(uint8_t i=0;i<=HYPERGO_T3F_MAX_RF+1;i++)
				{
					uint8_t c = i<=HYPERGO_T3F_MAX_RF ? HYPERGO_T3F_cnt[i] : 0;
					if(c >= 2)
					{
						sum += (uint16_t)i*c;
						w += c;
					}
					else if(w)
					{
						if(n < HYPERGO_T3F_MAX_CH)
							hopping_frequency[n] = (sum + w/2)/w;
						n++;
						sum = w = 0;
					}
				}
				TX_RSSI = n;
				if(n==0 || n>HYPERGO_T3F_MAX_CH)
				{
					HYPERGO_T3F_restart_search();
					break;
				}
				HYPERGO_T3F_num_ch = n;
			}
			memset(HYPERGO_T3F_dt, 0xFF, sizeof(HYPERGO_T3F_dt));
			RX_RSSI = 90;
			HYPERGO_T3F_ch = 1;
			HYPERGO_T3F_try = 0;
			second = false;
			if(HYPERGO_T3F_num_ch == 1)
			{
				HYPERGO_T3F_save();
				break;
			}
			HYPERGO_T3F_listen(hopping_frequency[0]);
			phase = HYPERGO_T3F_L_ORDER;
			break;
		case HYPERGO_T3F_L_ORDER:
			if(HYPERGO_T3F_got_packet())
			{
				if(second)
				{
					if(HYPERGO_T3F_tick < HYPERGO_T3F_dt[HYPERGO_T3F_ch])
						HYPERGO_T3F_dt[HYPERGO_T3F_ch] = HYPERGO_T3F_tick;
					HYPERGO_T3F_try++;
				}
				second = !second;
				HYPERGO_T3F_tick = 0;
				if(HYPERGO_T3F_try >= 8)
				{
					HYPERGO_T3F_try = 0;
					if(++HYPERGO_T3F_ch >= HYPERGO_T3F_num_ch)
					{
						HYPERGO_T3F_save();
						break;
					}
				}
				HYPERGO_T3F_listen(hopping_frequency[second ? HYPERGO_T3F_ch : 0]);
			}
			else if(HYPERGO_T3F_tick > 2000)
				HYPERGO_T3F_restart_search();	// Transmitter lost
			break;
	}
}

uint16_t HYPERGO_T3F_callback()
{
	if(phase >= HYPERGO_T3F_L_SEARCH)
	{
		HYPERGO_T3F_learn();
		return 500;
	}
	switch (phase)
	{
		case HYPERGO_T3F_BIND:
			if(XN297_IsRX())
				if(XN297_ReadPayload(packet, HYPERGO_T3F_PAYLOAD_SIZE) && HYPERGO_T3F_valid(packet) && (packet[3]&0x40))
					bind_counter = 1;						// The car has replied
			if (--bind_counter == 0)
			{
				XN297_SetTxRxMode(TXRX_OFF);
				phase = HYPERGO_T3F_BIND_ID;
				return 500;
			}
			XN297_SetTxRxMode(TXRX_OFF);
			HYPERGO_T3F_send_bind_packet(0x10, false);
			phase = HYPERGO_T3F_BIND_RX;
			return 500;

		case HYPERGO_T3F_BIND_RX:
			XN297_SetTxRxMode(TXRX_OFF);
			XN297_SetTxRxMode(RX_EN);
			phase = HYPERGO_T3F_BIND;
			return HYPERGO_T3F_BIND_PACKET_PERIOD-500;

		case HYPERGO_T3F_BIND_ID:
			HYPERGO_T3F_send_bind_packet(0x10, true);
			bind_counter = HYPERGO_T3F_BIND_FLAG50_COUNT;
			phase = HYPERGO_T3F_BIND_FLAG50;
			return HYPERGO_T3F_BIND_PACKET_PERIOD;

		case HYPERGO_T3F_BIND_FLAG50:
			HYPERGO_T3F_send_bind_packet(0x50, true);
			if (--bind_counter == 0)
				phase = HYPERGO_T3F_BIND_SWITCH;
			return HYPERGO_T3F_PACKET_PERIOD;

		case HYPERGO_T3F_BIND_SWITCH:
			XN297_SetTXAddr(rx_tx_addr, 5);
			XN297_SetRXAddr(rx_tx_addr, HYPERGO_T3F_PAYLOAD_SIZE);
			hopping_frequency_no = 0;
			BIND_DONE;
			phase = HYPERGO_T3F_DATA;
			return 500;

		default:	// HYPERGO_T3F_DATA
			#ifdef MULTI_SYNC
				telemetry_set_input_sync(HYPERGO_T3F_period*1000);
			#endif
			HYPERGO_T3F_send_data_packet();
			return HYPERGO_T3F_period*1000;
	}
}

void HYPERGO_T3F_init()
{
	if(sub_protocol == HYPERGO_T3F_LEARN)
	{
		BIND_IN_PROGRESS;
		HYPERGO_T3F_restart_search();
		return;
	}
	HYPERGO_T3F_initialize_txid();
	HYPERGO_T3F_RF_init();
	hopping_frequency_no = 0;
	HYPERGO_T3F_bind_channel_no = 0;
	bind_counter = HYPERGO_T3F_BIND_BEACON_COUNT;
	if(IS_BIND_IN_PROGRESS)
		phase = HYPERGO_T3F_BIND;
	else
		phase = HYPERGO_T3F_BIND_SWITCH;	// Go straight to data
}

#endif
/* Captured from a T3F / 43308 pair while linked:
Bind address: 6D 6A 58 52 43; bind channels 61/79/43 @ 10ms.
Bind beacon: 7A C8 49 10 00 00 00 00 00 00 00 00 08.
Receiver reply flags: 40, then C0; echoed ID bytes D6 A8 47.
Data address: D6 7E A8 EF 47; data channels 75/64/53 @ 10ms.
Data packet: 7A C8 49 D0 TH ST 3E 80 GYRO D6 A8 47 sum.
  sum = (sum(P[0..11])+0x6D)&0xFF
*/
