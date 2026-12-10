/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the firmware node builder with a synthetic, padded PEF. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint32_t u32, pci_addr;
typedef unsigned phandle_t;
typedef struct { u32 dev, assigned[7], sizes[7]; } pci_config_t;
enum { PCI_COMMAND=4, PCI_COMMAND_IO=1, PCI_BASE_ADDR_0=0x10, PCI_ROM_ADDRESS=0x30, PCI_ROM_ADDRESS_ENABLE=1,
       CONFIGURATION_SPACE=0, MEMORY_SPACE_32=2 };
#define PCI_DEV(a) (((a)>>11)&31)
#define PCI_FN(a) (((a)>>8)&7)
#define IS_NOT_RELOCATABLE UINT32_C(0x80000000)
static unsigned char rom[1024];
static struct prop { char key[40]; uint8_t bytes[128]; unsigned size; } props[20];
static unsigned nprops, fcode, rom_accesses, rom_bar;
static void set_property(phandle_t ph, const char *key, const char *data, unsigned n)
{
    assert(ph==1 && n<=sizeof props[0].bytes && nprops<20);
    struct prop *p=&props[nprops++];
    snprintf(p->key,sizeof p->key,"%s",key);
    memcpy(p->bytes,data,n);
    p->size=n;
}
static void set_int_property(phandle_t ph,const char *key,u32 v)
{ set_property(ph,key,(const char *)&v,4); }
static struct prop *prop(const char *key)
{
    for(unsigned i=0;i<nprops;i++) if(!strcmp(props[i].key,key)) return &props[i];
    return NULL;
}
static u32 word(const char *key,unsigned index)
{
    u32 x;
    struct prop *p=prop(key);
    assert(p && index*4+4<=p->size);
    memcpy(&x,p->bytes+index*4,4);
    return x;
}
static void pci_encode_phys_addr(u32 *p,u32 flags,int space,pci_addr a,unsigned r,u32 value)
{ p[0]=flags|((u32)space<<24)|a|r; p[1]=0; p[2]=value; }
static void pci_encode_size(u32 *p,u32 n) { p[0]=0; p[1]=n; }
static void pci_decode_pci_addr(u32 a,int *flags,int *space,u32 *mask)
{ *flags=(a&8)?0x40000000:0; *space=(a&1)?1:2; *mask=(a&1)?1:15; }
static unsigned long pci_bus_addr_to_host_addr(int s,u32 a)
{ return a==0x40000 ? (unsigned long)(uintptr_t)rom : (s==1?0x80000000UL:0)+a; }
static u32 pci_config_read32(pci_addr a,unsigned reg)
{ assert(a==0x80005000 && reg==0x30); return rom_bar; }
static void pci_config_write32(pci_addr a,unsigned reg,u32 v)
{ assert(a==0x80005000 && reg==0x30); rom_accesses++; rom_bar=v; }
static uint16_t slave_command;
static uint16_t pci_config_read16(pci_addr a, unsigned reg)
{ assert(a==0x80005100 && reg==PCI_COMMAND); return slave_command; }
static void pci_config_write16(pci_addr a, unsigned reg, uint16_t data)
{ assert(a==0x80005100 && reg==PCI_COMMAND); slave_command=data; }
static void feval(const char *s) { if(strstr(s,"byte-load")) fcode++; }

#include "../firmware/openbios/drivers/ptolemy-vsa100.h"

int main(void)
{
    pci_config_t c={.dev=0x5000,.assigned={0x10000,0x20008,0x301,0,0,0,0x40001},
                    .sizes={65536,65536,256,0,0,0,sizeof rom}};
    memcpy(rom,"Joy!peffpwpc",12);
    rom[33]=1; rom[59]=4; rom[63]=72;
    assert(vsa_bar_reservation(0,128u<<20)==(256u<<20) &&
           vsa_bar_reservation(1,128u<<20)==(256u<<20) &&
           vsa_bar_reservation(2,256)==4096 && vsa_bar_reservation(6,65536)==65536);
    assert(vsa_ndrv_size(rom,sizeof rom)==76 && vsa_ndrv_size(rom,70)==0);
    rom[56]=0xff;
    assert(vsa_ndrv_size(rom,sizeof rom)==0);
    rom[56]=0;
    rom_bar=0x40000;
    vsa_properties(1,0x80005000,&c);
    assert(fcode==0 && rom_accesses==2 && rom_bar==0x40000); /* no FCode on the V5 (c239: it stops Open Firmware) */
    assert(!strcmp((char *)prop("name")->bytes,"3dfx,Voodoo5"));
    assert(!strcmp((char *)prop("AAPL,slot-name")->bytes,"SLOT-10"));
    assert(prop("driver,AAPL,MacOS,PowerPC")->size==76 && !prop("slave-id"));
    assert(prop("reg")->size==100 && prop("assigned-addresses")->size==80 &&
           prop("AAPL,address")->size==16);
    const u32 offsets[]={0x10,0x14,0x18,0x30};
    for(unsigned i=0;i<4;i++) {
        assert((word("assigned-addresses",5*i)&255)==offsets[i]);
        assert((word("reg",5*i+5)&255)==offsets[i]);
    }
    assert(word("reg",0)==0x5000 && word("address",0)==0x20000);
    assert(word("AAPL,address",2)==0x80000300 && word("assigned-addresses",17)==0x40000);
    assert(word("width",0)==640 && word("height",0)==480 && word("depth",0)==8 &&
           word("linebytes",0)==640);
    slave_command=0x147; /* I/O, memory, bus master, parity and SERR. */
    nprops=0; c.dev|=0x100;
    vsa_properties(1,0x80005100,&c);
    assert(!strcmp((char *)prop("name")->bytes,"3dfx,Voodoo5,Slave1") &&
           word("slave-id",0)==1 && !prop("driver,AAPL,MacOS,PowerPC") && !prop("address"));
    assert(fcode==0 && rom_accesses==2 && slave_command==0x146);
    assert(word("AAPL,address",2)==0x80000300 && (word("assigned-addresses",10)&255)==0x18);
    nprops=0; c.dev=0x5200;
    vsa_properties(1,0x80005200,&c);
    assert(word("slave-id",0)==2); /* The fixture rejects any config access to function 2. */
    puts("Open Firmware: master, actual secondary PCI function, PEF bounds passed");
}
