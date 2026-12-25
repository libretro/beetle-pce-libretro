/* Mednafen - Multi-system Emulator
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef __MDFN_PCE_MCGENJIN_H
#define __MDFN_PCE_MCGENJIN_H

#include <stddef.h>

#include <vector>

class MCGenjin_CS_Device
{
	public:

	MCGenjin_CS_Device();
	virtual ~MCGenjin_CS_Device();

	virtual void Power(void);
	virtual void Update(int32 timestamp);
	virtual void ResetTS(int32 ts_base);

	virtual int StateAction(StateMem *sm, int load, int data_only, const char *sname);

	virtual uint8 Read(int32 timestamp, uint32 A);
	virtual void Write(int32 timestamp, uint32 A, uint8 V) ;
};

class MCGenjin
{
	public:

	// "lend" says that the data outlives this, and is a power of 2 in size
	MCGenjin(const uint8_t *data, size_t size, bool lend);
	~MCGenjin();

	void Power(void);
	void Update(int32 timestamp);
	void ResetTS(int32 ts_base);
	int StateAction(StateMem *sm, int load, int data_only);

	// The nonvolatile RAM of both chips
	uint8 *GetNV(size_t *size);

	uint8 INLINE combobble(uint8 v)
	{
		if(dlr)
			return ((((v * 0x80200802ULL) & 0x0884422110ULL) * 0x0101010101ULL) >> 32);
		else
			return v;
	}

	template<unsigned ar>
	uint8 INLINE ReadTP(int32 timestamp, uint32 A)
	{
		uint8 ret = 0xFF;

		switch(ar)
		{
			case 0:	ret = combobble(rom[A & 0x3FFFF & rom_mask]); break;

			case 1:
			{
				const uint32 rom_addr_or = bank_select << 18;
				const uint32 rom_addr_xor = ((stmode_control & 0x7E) << 6) | (stmode_control & STMODEC_MASK_ENABLE);
				uint32 rom_addr_and = rom_mask;

				if((stmode_control & 0x80) && !(A & 0x1))
					rom_addr_and &= ~0x1FFC;

				ret = combobble(rom[(((A & 0x3FFFF) | rom_addr_or) ^ rom_addr_xor) & rom_addr_and]);
			}
			break;

			case 2: ret = cs[0]->Read(timestamp, A & 0x3FFFF); break;
			case 3: ret = cs[1]->Read(timestamp, A & 0x3FFFF); break;
		}

		return ret;
	}

	template<unsigned ar>
	void INLINE WriteTP(int32 timestamp, uint32 A, uint8 V)
	{
		switch(ar)
		{
			case 0:
			case 1:
				switch((A & addr_write_mask) | (~addr_write_mask & 0xF))
				{
					case 0x0: avl_mask[0] = V; break;
					case 0x1: avl_mask[1] = V; break;
					case 0x2: avl_mask[2] = V; break;
					case 0x3: avl_mask[3] = V; break;

					case 0x4: avl[0] &= 0xFF00; avl[0] |= V; break;
					case 0x5: avl[1] &= 0xFF00; avl[1] |= V; break;
					case 0x6: avl[2] &= 0xFF00; avl[2] |= V; break;
					case 0x7: avl[3] &= 0xFF00; avl[3] |= V; break;

					case 0x8: avl[0] &= 0x00FF; avl[0] |= V << 8; break;
					case 0x9: avl[1] &= 0x00FF; avl[1] |= V << 8; break;
					case 0xA: avl[2] &= 0x00FF; avl[2] |= V << 8; break;
					case 0xB: avl[3] &= 0x00FF; avl[3] |= V << 8; break;

					case 0xC:
						for(unsigned i = 0; i < 4; i++)
						{
							if(V & (1U << i))
								shadow_avl[i] += avl[i];
							else
								shadow_avl[i] = avl[i];
						}
						break;

					case 0xD: stmode_control = V; break;
					case 0xE: dlr = V & 0x1; break;
					case 0xF: bank_select = V; break;
				}
				break;

			case 2: return cs[0]->Write(timestamp, A & 0x3FFFF, V);
			case 3: return cs[1]->Write(timestamp, A & 0x3FFFF, V);
		}
	}


	uint8 INLINE Read(int32 timestamp, uint32 A)
	{
		switch((A >> 18) & 0x3)
		{
			default: return 0xFF;
			case 0: return ReadTP<0>(timestamp, A);
			case 1: return ReadTP<1>(timestamp, A);
			case 2: return ReadTP<2>(timestamp, A);
			case 3: return ReadTP<3>(timestamp, A);
		}
	}

	void INLINE Write(int32 timestamp, uint32 A, uint8 V)
	{
		switch((A >> 18) & 0x3)
		{
			case 0: WriteTP<0>(timestamp, A, V); break;
			case 1: WriteTP<1>(timestamp, A, V); break;
			case 2: WriteTP<2>(timestamp, A, V); break;
			case 3: WriteTP<3>(timestamp, A, V); break;
		}
	}

private:

	const uint8 *rom;
	uint32 rom_mask;
	std::vector<uint8> rom_copy;

	std::vector<uint8> ram;		// Of both chips, the nonvolatile first
	uint32 nv_size;

	MCGenjin_CS_Device* cs[2];

	uint8 bank_select;
	uint8 dlr;

	enum { STMODEC_MASK_ENABLE = 0x80 };

	//
	//
	//
	uint8 addr_write_mask;

	uint8 stmode_control;

	uint16 avl[4];
	uint8 avl_mask[4];
	uint16 shadow_avl[4];
};

#endif
