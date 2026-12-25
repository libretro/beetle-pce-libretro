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

#include "pce.h"
#include "mcgenjin.h"

MCGenjin_CS_Device::MCGenjin_CS_Device()
{

}

MCGenjin_CS_Device::~MCGenjin_CS_Device()
{

}

void MCGenjin_CS_Device::Power(void)
{

}

void MCGenjin_CS_Device::Update(int32 timestamp)
{

}

void MCGenjin_CS_Device::ResetTS(int32 ts_base)
{

}

int MCGenjin_CS_Device::StateAction(StateMem *sm, int load, int data_only, const char *sname)
{
	return 1;
}


uint8 MCGenjin_CS_Device::Read(int32 timestamp, uint32 A)
{
	return 0xFF;
}

void MCGenjin_CS_Device::Write(int32 timestamp, uint32 A, uint8 V)
{

}

class MCGenjin_CS_Device_RAM : public MCGenjin_CS_Device
{
public:

	// "size" must be a power of 2
	MCGenjin_CS_Device_RAM(uint8 *ram_, uint32 size_, bool nv) : ram(ram_), size(size_), nonvolatile(nv), bank_select(0)
	{

	}

	virtual ~MCGenjin_CS_Device_RAM()
	{

	}

	virtual void Power(void)
	{
		if(!nonvolatile)
			memset(ram, 0xFF, size);

		bank_select = 0;
	}

	virtual int StateAction(StateMem *sm, int load, int data_only, const char *sname)
	{
		SFORMAT StateRegs[] = 
		{
			SFARRAY(ram, size),
			SFVAR(bank_select),
			SFEND
		};
		int ret = 1;

		ret &= MDFNSS_StateAction(sm, load, data_only, StateRegs, sname, false);

		return ret;
	}


	virtual uint8 Read(int32 timestamp, uint32 A)
	{
		return ram[(A | (bank_select << 18)) & (size - 1)];
	}

	virtual void Write(int32 timestamp, uint32 A, uint8 V)
	{
		if(!A)
			bank_select = V;

		ram[(A | (bank_select << 18)) & (size - 1)] = V;
	}

private:
	uint8 *ram;
	uint32 size;
	bool nonvolatile;
	uint8 bank_select;
};

void MCGenjin::Power(void)
{
	bank_select = 0;
	dlr = 0;

	stmode_control = 0x00;

	for(unsigned i = 0; i < 2; i++)
		cs[i]->Power();
}

void MCGenjin::Update(int32 timestamp)
{
	for(unsigned i = 0; i < 2; i++)
		cs[i]->Update(timestamp);
}

void MCGenjin::ResetTS(int32 ts_base)
{
	for(unsigned i = 0; i < 2; i++)
		cs[i]->ResetTS(ts_base);
}

uint8 *MCGenjin::GetNV(size_t *size)
{
	*size = nv_size;
	return nv_size ? &ram[0] : NULL;
}

MCGenjin::MCGenjin(const uint8_t *data, size_t size, bool lend) : rom(data), rom_mask(round_up_pow2(size) - 1), nv_size(0),
	bank_select(0), dlr(0), addr_write_mask(0), stmode_control(0)
{
	uint32 cs_size[2];
	uint32 volatile_size = 0;
	bool cs_nv[2];

	if(!lend)
	{
		rom_copy.resize((size_t)rom_mask + 1);
		memcpy(&rom_copy[0], data, size);
		rom = &rom_copy[0];
	}

	// Don't set addr_write_mask to larger than 0xF unless code in mcgenjin.h is adjusted as well.
	if(rom[0x1FD8] >= 0x80)
		addr_write_mask = 0xF;
	else
		addr_write_mask = 0x3;

	memset(avl, 0, sizeof(avl));
	memset(avl_mask, 0, sizeof(avl_mask));
	memset(shadow_avl, 0, sizeof(shadow_avl));

	for(unsigned i = 0; i < 2; i++)
	{
		const uint8 di = rom[0x1FDB + i];

		cs_size[i] = 0;
		cs_nv[i] = (di & 0x20) != 0;

		if((di >= 0x10 && di <= 0x18) || (di >= 0x20 && di <= 0x28))
			cs_size[i] = 8192 << (di & 0xF);

		if(cs_nv[i])
			nv_size += cs_size[i];
		else
			volatile_size += cs_size[i];
	}

	ram.resize(nv_size + volatile_size);

	for(unsigned i = 0, nv_pos = 0, pos = nv_size; i < 2; i++)
	{
		unsigned &from = cs_nv[i] ? nv_pos : pos;

		if(cs_size[i])
			cs[i] = new MCGenjin_CS_Device_RAM(&ram[from], cs_size[i], cs_nv[i]);
		else
			cs[i] = new MCGenjin_CS_Device();

		from += cs_size[i];
	}
}

MCGenjin::~MCGenjin()
{
	delete cs[0];
	delete cs[1];
}

int MCGenjin::StateAction(StateMem *sm, int load, int data_only)
{
	SFORMAT StateRegs[] =
	{
		SFVAR(bank_select),
		SFVAR(dlr),
		SFVAR(stmode_control),
		SFEND
	};

	int ret = MDFNSS_StateAction(sm, load, data_only, StateRegs, "MCGENJIN", false);

	for(unsigned i = 0; i < 2; i++)
		ret &= cs[i]->StateAction(sm, load, data_only, i ? "MCGENJIN_CS1" : "MCGENJIN_CS0");

	return ret;
}

