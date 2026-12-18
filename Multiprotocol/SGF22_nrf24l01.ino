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
// Compatible with SGF22, ParkTen F22S, KF700 J20, SAYZON F35

#if defined(SGF22_NRF24L01_INO)

#include "iface_xn297.h"

//#define FORCE_SGF22_ORIGINAL_ID
#define FORCE_SGF22_CX10_ORIGINAL_ID

#define SGF22_PACKET_PERIOD				11950 //10240
#define SGF22_PAYLOAD_SIZE				12
#define SGF22_BIND_COUNT				50
#define SGF22_RF_NUM_CHANNELS			4

#define SGF22_BIND_RF_CHANNEL			78
#define SGF22_F22S_BIND_RF_CHANNEL		10
#define SGF22_J20_BIND_RF_CHANNEL  		28
#define SGF22_CX10_BIND_RF_CHANNEL		48
#define SGF22_T28_BIND_RF_CHANNEL  		28
#define SGF22_F35_BIND_RF_CHANNEL		28

// F35: A0 bind packets every 15.91ms until the plane acknowledges, then an A1 burst, then 3.97ms flight packets
#define SGF22_F35_BIND_PERIOD			15910
#define SGF22_F35_DATA_PERIOD			3970
#define SGF22_F35_A1_COUNT				14		// ~222.7ms confirmation burst
#define SGF22_F35_PAYLOAD_SIZE			9
// The plane answers with an enhanced payload: empty ACK to an A0 packet, 1 byte status to some flight packets.
// On the bench the flight replies came mostly on one pair of hop channel packets. The TX listens after every packet.
#define F35_FIRST_POLL_US				125		// bind: first TX complete check
#define F35_POLL_US						25		// bind: then every 25us
#define F35_FLIGHT_FIRST_POLL_US		520		// flight: TX completes before ~502us on bench, single check at 520us
#define F35_FLIGHT_POLL_US				95		// flight: fallback check, limited to F35_TX_TIMEOUT_US
#define F35_TX_TIMEOUT_US				600
#define F35_RX_WINDOW_US				700		// listen window of this implementation, not a measured stock value

//packet[8]
#define SGF22_FLAG_3D					0x00
#define SGF22_FLAG_LIGHT				0x04
#define SGF22_FLAG_ROLL					0x08
#define SGF22_FLAG_VIDEO				0x10
#define SGF22_FLAG_6G					0x40
#define SGF22_FLAG_VERTICAL				0xC0

#define SGF22_J20_FLAG_HORIZONTAL		0x80
//#define SGF22_J20_FLAG_SPEED			0x01	// Up/Down trim, not implemented

#define SGF22_FX922_FLAG_BALANCEHIGH	0x01
#define SGF22_FX922_FLAG_BALANCE		0x02

#define SGF22_T28_RTH_SET				0x20
#define SGF22_T28_FLAG_OPTIMIZED		0x80

//packet[9]
#define SGF22_FLAG_TRIMRESET			0x04
#define SGF22_FLAG_PHOTO				0x40	// #define SGF22_J20_FLAG_INVERT  0x40
#define SGF22_J20_FLAG_FIXHEIGHT		0x80

#define SGF22_WRITE_TIME				1000

enum {
	SGF22_DATA1,
	SGF22_DATA2,
	SGF22_DATA3,
	SGF22_RX,
};

// F35 sub protocol: own state machine, shares SGF22 RF setup and hop table
enum F35_State {
	F35_ACQUIRE_SEND_A0 = 0,
	F35_ACQUIRE_WAIT_TX,
	F35_ACQUIRE_LISTEN,
	F35_CONFIRM_A1,
	F35_FLIGHT_SEND,
	F35_FLIGHT_WAIT_TX,
	F35_FLIGHT_LISTEN
};

static F35_State F35_state;
static bool F35_seq_high;		// packet[0] bit 7, cleared for the session once CH6 is used
static uint16_t F35_elapsed;	// time since the start of the current packet slot

static void __attribute__((unused)) F35_build_bind_packet(uint8_t type)
{
	if(type == 0xA0)
	{
		packet[0] = 0xA0;
		packet[1] = 0x09;
		packet[2] = 0x0B;
		packet[3] = 0x81;
		packet[4] = 0x00;
	}
	else
	{
		packet[0] = 0xA1;
		packet[1] = 0x00;
		packet[2] = 0x00;
		packet[3] = 0x00;
		packet[4] = 0x00;
	}
	memcpy(packet + 5, rx_tx_addr + 1, 3);
}

static void __attribute__((unused)) F35_send_bind(uint8_t type)
{
	F35_build_bind_packet(type);
	XN297_SetPower();
	XN297_SetTxRxMode(TX_EN);
	XN297_WriteEnhancedPayload(packet, 8, 0);
}

static void __attribute__((unused)) F35_build_control_packet()
{
	if(CH6_SW)
		F35_seq_high = false;

	// packet_count: slot in a 15 cycles x 8 packets sequence, 2 packets per RF channel
	packet[0] = ((packet_count >> 1) & 0x3C) | (packet_count & 1) | (F35_seq_high ? 0x80 : 0);
	packet[1] = convert_channel_8b(THROTTLE);
	packet[2] = convert_channel_8b(RUDDER);
	packet[3] = convert_channel_8b(ELEVATOR);
	packet[4] = convert_channel_8b(AILERON);

	// X-PILOT mode
	if(Channel_data[CH5] > CHANNEL_MAX_COMMAND)
		packet[5] = 0x18;
	else if(Channel_data[CH5] > CHANNEL_MIN_COMMAND)
		packet[5] = 0x14;
	else
		packet[5] = 0x10;

	packet[6] = CH6_SW ? 0x20 : 0x00;
	packet[7] = 0x10; // trims neutral
	packet[8] = 0x42;
}

static void __attribute__((unused)) F35_send_control()
{
	if(!(packet_count & 1))
		XN297_RFChannel(hopping_frequency[(packet_count >> 1) & 3]);
	F35_build_control_packet();
	XN297_SetPower();
	XN297_SetTxRxMode(TX_EN);
	XN297_WriteEnhancedPayload(packet, SGF22_F35_PAYLOAD_SIZE, 0);
	if(++packet_count == 120)
		packet_count = 0;
}

// F35 telemetry: status byte bit 0 = low battery (A1 raw: 255=OK, 0=low), bits 7..4 = relative battery level
// (A2 raw: 0..255), bits 3..1 not decoded. Neither is a voltage, the radio may scale them. Status is dropped
// after 252 packets (~1s) without answer.
#ifdef SGF22_HUB_TELEMETRY
static uint16_t F35_telem_age;
static uint8_t F35_telem_cooldown;
static void F35_telem_reset()
{
	F35_telem_age = 252;
	F35_telem_cooldown = 0;
	telemetry_link &= ~1;
	telemetry_lost = 1;
}
static void F35_telem_tick()
{
	if(F35_telem_cooldown)
		--F35_telem_cooldown;
	if(F35_telem_age < 252 && ++F35_telem_age == 252)
	{
		telemetry_link &= ~1;
		telemetry_lost = 1;
	}
}
static void F35_telem_decode(uint8_t status)
{
	const uint8_t warning = (status & 1) ? 0 : 255;
	const bool urgent = telemetry_lost || v_lipo1 != warning;
	v_lipo1 = warning;
	v_lipo2 = (status >> 4) * 17;
	F35_telem_age = 0;
	telemetry_lost = 0;
	if(urgent || !F35_telem_cooldown)
	{
		telemetry_link |= 1;
		F35_telem_cooldown = 26; // ~9.7Hz, warning changes are sent immediately
	}
}
#endif

static void __attribute__((unused)) F35_start_flight()
{
	BIND_DONE;
	XN297_SetTXAddr(rx_tx_addr, 5);
	XN297_SetRXAddr(rx_tx_addr, 1);
	packet_count = 0;
	F35_seq_high = true;
	F35_state = F35_FLIGHT_SEND;
	F35_elapsed = 0;
	#ifdef SGF22_HUB_TELEMETRY
		RX_RSSI = 100; // fixed placeholder, not a signal strength
		F35_telem_reset();
	#endif
}

static void __attribute__((unused)) F35_process_status()
{
	if(!XN297_IsRX())
		return;
	uint8_t len = XN297_ReadEnhancedPayload(packet_in, 1);
	if(len != 1)
		return;
	#ifdef SGF22_HUB_TELEMETRY
		F35_telem_decode(packet_in[0]);
	#endif
}

static void __attribute__((unused)) SGF22_send_packet()
{
	if(IS_BIND_IN_PROGRESS)
	{
		packet[ 0] = 0x5B;
		packet[ 8] = 0x00;								// ??? do they have to be 0 for bind to succeed ?
		packet[ 9] = 0x00;								// ??? do they have to be 0 for bind to succeed ?
		packet[10] = 0xAA;
		packet[11] = 0x55;
	}
	else
	{
		//hop
		XN297_Hopping(packet_sent & 0x03);				// ??? from the dumps I can't really say how hop and seq are sync, there could be an offset (0,1,2,3)...
		//sequence from 02 to 7A by increments of 4, sometimes with a flag 0x80 from 82 to FA, I can't tell from the dumps when the switch happens
		if( (packet_sent & 0x03) == 0x02)
			packet_count = packet_sent;
		packet_sent++;
		if(packet_sent > 0x7B)
			packet_sent = 0;
		//packet
		packet[0] = 0x1B;
		if (sub_protocol != SGF22_CX10)
		{//SGF22_F22,SGF22_F22S,SGF22_J20
			packet[8] = SGF22_FLAG_3D           			// CH5 -100%, F22 & F22S - 3D mode, J20 - Gyro off  
				| GET_FLAG(CH6_SW, SGF22_FLAG_ROLL)			// roll
				| GET_FLAG(CH7_SW, SGF22_FLAG_LIGHT)		// push up throttle trim for light in the stock TX
				| GET_FLAG(CH9_SW, SGF22_FLAG_VIDEO)		// push down throttle trim for video in the stock TX
				| GET_FLAG(CH11_SW, SGF22_FX922_FLAG_BALANCE)
				| GET_FLAG(CH12_SW, SGF22_FX922_FLAG_BALANCEHIGH)
				| GET_FLAG(CH13_SW, SGF22_T28_RTH_SET);
			if(Channel_data[CH5] > CHANNEL_MAX_COMMAND)
				packet[8] |= ( sub_protocol == SGF22_T28 ? SGF22_T28_FLAG_OPTIMIZED : SGF22_FLAG_VERTICAL);  // CH5 100%,  vertical mode (torque)    
			else if(Channel_data[CH5] > CHANNEL_MIN_COMMAND )
				packet[8] |= ( sub_protocol == SGF22_J20 ? SGF22_J20_FLAG_HORIZONTAL : SGF22_FLAG_6G );     // CH5 0%, F22 & F22S - 6G mode, J20 - Horizontal mode
		}
		else //SGF22_CX10 114548
		{
			if(CH6_SW)
				flags = 0x06;								// high rate
			else
				if(Channel_data[CH6] < CHANNEL_MIN_COMMAND)
					flags = 0x04;							// low rate
				else
					flags = 0x05;							// mid rate
			packet[8] = flags
				| GET_FLAG(CH5_SW, 0x08);					// flip
		}
		packet[9] = GET_FLAG(CH8_SW, SGF22_FLAG_PHOTO)		// F22: photo, press in throttle trim in the stock TX, J20: invert flight
			| GET_FLAG(CH10_SW, ( sub_protocol == SGF22_J20 ? SGF22_J20_FLAG_FIXHEIGHT : SGF22_FLAG_TRIMRESET )) ;   // F22: Both sticks down inwards in the stock TX, J20: Altitude hold
		packet[10] = 0x42;									// no fine tune
		packet[11] = 0x10;									// no fine tune
	}
	if(sub_protocol == SGF22_F22S || sub_protocol == SGF22_T28)
		packet[0] += 6;
	else if (sub_protocol == SGF22_J20)
    		packet[0] += 3; 
	else if (sub_protocol == SGF22_CX10)
    		packet[0] += 0x6A; 
	packet[1] = packet_count;								// sequence
	packet[2] = rx_tx_addr[2];
	packet[3] = rx_tx_addr[3];
	packet[4] = convert_channel_8b(THROTTLE);
	packet[5] = convert_channel_8b(RUDDER);
	packet[6] = convert_channel_8b(ELEVATOR);
	packet[7] = convert_channel_8b(AILERON);

	XN297_SetPower();
	XN297_SetTxRxMode(TX_EN);
	if (sub_protocol != SGF22_CX10)
		XN297_WriteEnhancedPayload(packet, SGF22_PAYLOAD_SIZE,0);
	else
		XN297_WritePayload(packet, SGF22_PAYLOAD_SIZE);
	#if 0
		debug_time("");
		for(uint8_t i=0; i<SGF22_PAYLOAD_SIZE; i++)
			debug(" %02X",packet[i]);
		debugln("");
	#endif
}

static void __attribute__((unused)) SGF22_set_hops(uint8_t high, uint8_t low)
{
	// Row = (uint8_t)(high+low) % 5, the sum wrapping at 8 bits. Same result as the original
	// ((high<<8)|low) % 5 with its carry correction, since 256 = 1 mod 5
	uint8_t val = uint8_t(high + low) % 5;

	static const uint8_t hop[5][4] =
	{ { 0x0C, 0x2A, 0x1B, 0x39 },
	  { 0x0F, 0x2D, 0x1E, 0x3D },
	  { 0x12, 0x31, 0x21, 0x41 },
	  { 0x15, 0x34, 0x24, 0x44 },
	  { 0x18, 0x37, 0x27, 0x47 } };
	memcpy(hopping_frequency, &hop[val], SGF22_RF_NUM_CHANNELS);

	/*//Same code size...
	hopping_frequency[0] = 0x0C + 3 * val;
	hopping_frequency[1] = hopping_frequency[0] + 0x1E;
	if(val > 1) hopping_frequency[1]++;
	hopping_frequency[2] = hopping_frequency[0] + 0x0F;
	hopping_frequency[3] = hopping_frequency[1] + 0x0F;
	if(val    ) hopping_frequency[3]++;*/
	
}

static void __attribute__((unused)) SGF22_initialize_txid()
{
	SGF22_set_hops(rx_tx_addr[2], rx_tx_addr[3]);
	#ifdef FORCE_SGF22_ORIGINAL_ID
		rx_tx_addr[2] = 0x1F;	// TX2:27 TX3:2B
		rx_tx_addr[3] = 0x61;	// TX2:51 TX3:0C
		memcpy(hopping_frequency,"\x15\x34\x24\x44", SGF22_RF_NUM_CHANNELS);    //Original dump=>21=0x15,52=0x34,36=0x24,68=0x44
	#endif
	#ifdef FORCE_SGF22_CX10_ORIGINAL_ID
		if(sub_protocol == SGF22_CX10)
		{
			if(rx_tx_addr[3] & 1)
			{
				rx_tx_addr[2] = 0x4C;
				rx_tx_addr[3] = 0xD7;
				memcpy(hopping_frequency, "\x37\x42\x47\x3c", SGF22_RF_NUM_CHANNELS);
			}
			else
			{
				rx_tx_addr[2] = 0x50;
				rx_tx_addr[3] = 0xE1;
				memcpy(hopping_frequency, "\x3b\x4b\x46\x41", SGF22_RF_NUM_CHANNELS);
			}
		}
	#endif
	#if 0
		debug("ID: %02X %02X, C: ",rx_tx_addr[2],rx_tx_addr[3]);
		for(uint8_t i=0; i<SGF22_RF_NUM_CHANNELS; i++)
			debug(" %02X",hopping_frequency[i]);
		debugln("");
	#endif
}

static void __attribute__((unused)) SGF22_RF_init()
{
	XN297_Configure(XN297_CRCEN, XN297_SCRAMBLED, XN297_1M);
	XN297_SetTXAddr((uint8_t*)"\xC7\x95\x3C\xBB\xA5", 5);
	#ifdef SGF22_HUB_TELEMETRY
		XN297_SetRXAddr((uint8_t*)"\xC7\x95\x3C\xBB\xA5", SGF22_PAYLOAD_SIZE);
	#endif

	const uint8_t bind_chan[] = {SGF22_BIND_RF_CHANNEL, SGF22_F22S_BIND_RF_CHANNEL, SGF22_J20_BIND_RF_CHANNEL, SGF22_CX10_BIND_RF_CHANNEL, SGF22_T28_BIND_RF_CHANNEL, SGF22_F35_BIND_RF_CHANNEL};
	XN297_RFChannel(bind_chan[sub_protocol]);	// Set bind channel
}

static void __attribute__((unused)) F35_set_hops()
{
	// Hop row and channel order from the 8-bit sum of the three identity bytes sent in the
	// bind packet and flight address (rx_tx_addr[1..3]): row = sum % 5, order = sum & 3.
	// Orders are positions in the SGF22 hop table row, e.g. row 4 = 24,55,39,71:
	// 0: table order 24,55,39,71 | 1: descending 24,71,55,39 | 2: ascending 24,39,55,71 | 3: table reversed 24,71,39,55
	static const uint8_t order[4][4] = { { 0, 1, 2, 3 }, { 0, 3, 1, 2 }, { 0, 2, 1, 3 }, { 0, 3, 2, 1 } };
	const uint8_t sum = rx_tx_addr[1] + rx_tx_addr[2] + rx_tx_addr[3];
	SGF22_set_hops(sum, 0);
	uint8_t row[SGF22_RF_NUM_CHANNELS];
	memcpy(row, hopping_frequency, SGF22_RF_NUM_CHANNELS);
	for(uint8_t i = 0; i < SGF22_RF_NUM_CHANNELS; ++i)
		hopping_frequency[i] = row[order[sum & 3][i]];
}

static void __attribute__((unused)) F35_initialize_identity()
{
	rx_tx_addr[0] = 0x55;
	rx_tx_addr[1] = rx_tx_addr[2];
	rx_tx_addr[2] = 0;
	crc8 = 0;
	crc8_polynomial = 0x07;
	for(uint8_t i = 0; i < 4; ++i)
		crc8_update(rx_tx_addr[i]);
	rx_tx_addr[4] = crc8;
	F35_set_hops();
}

static void __attribute__((unused)) F35_init()
{
	F35_initialize_identity();
	SGF22_RF_init();
	if(!IS_BIND_IN_PROGRESS)
	{
		F35_start_flight();
		return;
	}
	F35_state = F35_ACQUIRE_SEND_A0;
	bind_counter = 0xFFFF;
	XN297_SetRXAddr((uint8_t*)"\xC7\x95\x3C\xBB\xA5", 0);
}

static uint16_t __attribute__((unused)) F35_callback()
{
	// Bind stopped by the radio (End_Bind sets bind_counter) before the plane answered: go to flight without A1
	if(F35_state <= F35_ACQUIRE_LISTEN && bind_counter != 0xFFFF)
	{
		XN297_SetTxRxMode(TXRX_OFF);
		if(bind_counter <= 1)
		{
			bind_counter = 0;
			F35_start_flight();
		}
		else
			--bind_counter;
		return SGF22_F35_BIND_PERIOD;
	}

	switch(F35_state)
	{
		case F35_ACQUIRE_SEND_A0:
			F35_send_bind(0xA0);
			F35_elapsed = F35_FIRST_POLL_US;
			F35_state = F35_ACQUIRE_WAIT_TX;
			return F35_FIRST_POLL_US;

		case F35_ACQUIRE_WAIT_TX:
		case F35_FLIGHT_WAIT_TX:
		{
			const bool acquiring = F35_state == F35_ACQUIRE_WAIT_TX;
			if(!XN297_IsPacketSent())
			{
				if(F35_elapsed < F35_TX_TIMEOUT_US)
				{
					uint16_t poll_us = acquiring ? F35_POLL_US : F35_FLIGHT_POLL_US;
					if(!acquiring && poll_us > F35_TX_TIMEOUT_US - F35_elapsed)
						poll_us = F35_TX_TIMEOUT_US - F35_elapsed;
					F35_elapsed += poll_us;
					return poll_us;
				}
				F35_state = acquiring ? F35_ACQUIRE_SEND_A0 : F35_FLIGHT_SEND;
				return (acquiring ? SGF22_F35_BIND_PERIOD : SGF22_F35_DATA_PERIOD) - F35_elapsed;
			}
			XN297_SetTxRxMode(RX_EN);
			F35_elapsed += F35_RX_WINDOW_US;
			F35_state = acquiring ? F35_ACQUIRE_LISTEN : F35_FLIGHT_LISTEN;
			return F35_RX_WINDOW_US;
		}

		case F35_ACQUIRE_LISTEN:
		{
			bool ack = false;
			if(XN297_IsRX())
				ack = (XN297_ReadEnhancedPayload(packet_in, 0) == 0);
			XN297_SetTxRxMode(TXRX_OFF);
			if(ack)
			{
				debugln("F35 bind ACK detected");
				F35_state = F35_CONFIRM_A1;
				bind_counter = SGF22_F35_A1_COUNT;
				return 100;
			}
			F35_state = F35_ACQUIRE_SEND_A0;
			if(F35_elapsed >= SGF22_F35_BIND_PERIOD)
				return F35_POLL_US;
			return SGF22_F35_BIND_PERIOD - F35_elapsed;
		}

		case F35_CONFIRM_A1:
			F35_send_bind(0xA1);
			if(--bind_counter == 0)
				F35_start_flight();

			return SGF22_F35_BIND_PERIOD;

		case F35_FLIGHT_SEND:
			#ifdef SGF22_HUB_TELEMETRY
				F35_telem_tick();
			#endif
			F35_send_control();
			F35_elapsed = F35_FLIGHT_FIRST_POLL_US;
			F35_state = F35_FLIGHT_WAIT_TX;
			return F35_FLIGHT_FIRST_POLL_US;

		case F35_FLIGHT_LISTEN:
			F35_process_status();
			XN297_SetTxRxMode(TXRX_OFF);
			F35_state = F35_FLIGHT_SEND;
			if(F35_elapsed >= SGF22_F35_DATA_PERIOD)
				return F35_POLL_US;
			return SGF22_F35_DATA_PERIOD - F35_elapsed;

	}
	return SGF22_F35_DATA_PERIOD;

}

uint16_t SGF22_callback()
{
	if(sub_protocol == SGF22_F35)
		return F35_callback();

	#ifdef SGF22_HUB_TELEMETRY
		bool rx = false;
		static uint8_t telem_count = 0;
	#endif

	switch(phase)
	{
		case SGF22_DATA1:
			#ifdef MULTI_SYNC
				telemetry_set_input_sync(SGF22_PACKET_PERIOD);
			#endif
	#ifdef SGF22_HUB_TELEMETRY
			rx = XN297_IsRX();
			XN297_SetTxRxMode(TXRX_OFF);
	#endif
			SGF22_send_packet();
			if(IS_BIND_IN_PROGRESS)
			{
				if(--bind_counter==0)
					BIND_DONE;
			}
	#ifdef SGF22_HUB_TELEMETRY
			if(rx)
			{
				uint8_t p_len = XN297_ReadEnhancedPayload(packet_in, SGF22_PAYLOAD_SIZE);
				if(p_len == 3 && packet_in[0] == rx_tx_addr[2] && packet_in[1] == rx_tx_addr[3])
				{//packets: 00 0B 00 -> 00 0B 01
					telemetry_link = 1;
					v_lipo1 = packet_in[2] ? 0 : 255;	//2.9V for 1S, 7.0V for 2S
					telemetry_lost = 0;
					telem_count = 0;
				}
				#if 0
					debug("L %d ",p_len);
					debug("RX");
					for(uint8_t i=0; i<SGF22_PAYLOAD_SIZE; i++)
						debug(" %02X",packet_in[i]);
					debugln("");
				#endif
			}
			if(telem_count > 4*63)				// Around 3.5sec with no telemetry
				telemetry_lost = 1;
			else
			{
				telem_count++;
				if(!telemetry_lost && (telem_count & 0x3F) == 0)
				{// Should have received a telem packet but... Send telem to the radio to keep it alive
					telemetry_link = 1;
					#if 0
						debugln("Miss");
					#endif
				}
			}

	#endif
			phase++;
			break;
		case SGF22_DATA2:
		case SGF22_DATA3:
			//send 3 times in total the same packet
			XN297_ReSendPayload();
			phase++;
			break;
		default: //SGF22_RX
	#ifdef SGF22_HUB_TELEMETRY
			/*{ // Wait for packet to be sent before switching to receive mode
				uint16_t start=(uint16_t)micros(), count=0;
				while ((uint16_t)((uint16_t)micros()-(uint16_t)start) < 500)
				{
					if(XN297_IsPacketSent())
						break;
					count++;
				}
				debugln("%d",count);
			}*/
			//Switch to RX
			XN297_SetTxRxMode(TXRX_OFF);
			XN297_SetTxRxMode(RX_EN);
	#endif
			phase = SGF22_DATA1;
			return SGF22_PACKET_PERIOD - 3*1550;
	}
	return 1550;
}

void SGF22_init()
{
	if(sub_protocol == SGF22_F35)
	{
		F35_init();
		return;
	}

	BIND_IN_PROGRESS;	// autobind protocol
	SGF22_initialize_txid();
	SGF22_RF_init();
	bind_counter=SGF22_BIND_COUNT;
	packet_sent = packet_count = 0x26;	// TX2:26 TX3:26
	phase = SGF22_DATA1;
	#ifdef SGF22_HUB_TELEMETRY
		RX_RSSI = 100;		// Dummy value
		telemetry_lost = 1;
	#endif
}

#endif
