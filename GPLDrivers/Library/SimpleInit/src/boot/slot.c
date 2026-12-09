/*
 * A/B slot switch for UMS9230: edits the AOSP bootloader_control struct (BCAB)
 * that lives at offset 0x800 of the "misc" partition, exactly like
 * "bootctl set-active-boot-slot" does, so the Unisoc bootloader picks the slot.
 */
#include<Uefi.h>
#include<Library/BaseLib.h>
#include<Library/BaseMemoryLib.h>
#include<Library/MemoryAllocationLib.h>
#include<Library/UefiBootServicesTableLib.h>
#include<Protocol/BlockIo.h>
#include<Protocol/PartitionInfo.h>
#include"logger.h"
#define TAG "slot"

#define BCAB_OFFSET  0x800
#define BCAB_MAGIC   0x42414342
#define BCAB_CRC_AT  28

static UINT32 slot_crc32(const UINT8*d,UINTN n){
	UINT32 c=0xFFFFFFFF;
	while(n--){
		c^=*d++;
		for(int k=0;k<8;k++)c=(c>>1)^(0xEDB88320&(0-(c&1)));
	}
	return ~c;
}

static EFI_BLOCK_IO_PROTOCOL*find_misc(void){
	UINTN n=0,i;
	EFI_HANDLE*h=NULL;
	EFI_BLOCK_IO_PROTOCOL*ret=NULL;
	if(EFI_ERROR(gBS->LocateHandleBuffer(ByProtocol,&gEfiBlockIoProtocolGuid,NULL,&n,&h)))return NULL;
	for(i=0;i<n&&!ret;i++){
		EFI_BLOCK_IO_PROTOCOL*bio=NULL;
		EFI_PARTITION_INFO_PROTOCOL*pi=NULL;
		if(EFI_ERROR(gBS->HandleProtocol(h[i],&gEfiBlockIoProtocolGuid,(VOID**)&bio)))continue;
		if(!bio->Media->LogicalPartition)continue;
		if(EFI_ERROR(gBS->HandleProtocol(h[i],&gEfiPartitionInfoProtocolGuid,(VOID**)&pi)))continue;
		if(pi->Type!=PARTITION_TYPE_GPT)continue;
		if(StrCmp(pi->Info.Gpt.PartitionName,L"misc")==0)ret=bio;
	}
	FreePool(h);
	return ret;
}

/* slot: 0 = a, 1 = b. Returns 0 on success. */
int slot_set_active(int slot){
	EFI_BLOCK_IO_PROTOCOL*bio;
	UINT8*buf,*b;
	UINT32 bs,crc,stored,want=0;
	UINTN off,i;
	int variant=-1,ret=-1;
	EFI_STATUS st;
	if(slot<0||slot>1)return -1;
	if(!(bio=find_misc())){tlog_error("misc partition not found");return -1;}
	bs=bio->Media->BlockSize;
	if(bs==0||bs>65536){tlog_error("bad misc block size");return -1;}
	off=BCAB_OFFSET%bs;
	if(!(buf=AllocateZeroPool(bs)))return -1;
	st=bio->ReadBlocks(bio,bio->Media->MediaId,BCAB_OFFSET/bs,bs,buf);
	if(EFI_ERROR(st)){tlog_error("read misc failed: 0x%lx",(unsigned long)st);goto done;}
	b=buf+off;
	if(ReadUnaligned32((CONST UINT32*)(b+4))!=BCAB_MAGIC){
		tlog_error("misc has no BCAB bootloader_control");
		goto done;
	}
	/* find which CRC flavour the existing data uses, refuse to write if none matches */
	stored=ReadUnaligned32((CONST UINT32*)(b+BCAB_CRC_AT));
	crc=slot_crc32(b,BCAB_CRC_AT);
	if(stored==crc)variant=0;
	else if(stored==~crc)variant=1;
	else if(stored==SwapBytes32(crc))variant=2;
	else if(stored==SwapBytes32(~crc))variant=3;
	if(variant<0){tlog_error("BCAB crc mismatch (stored %08x computed %08x), not touching misc",stored,crc);goto done;}
	/* bootctl set-active-boot-slot semantics */
	for(i=0;i<2;i++){
		UINT8*si=b+12+i*2;
		if((int)i==slot){
			si[0]=(UINT8)((7<<4)|15);   /* tries 7, priority 15, successful 0 */
			si[1]=0;
		}else if((si[0]&0x0F)>14){
			si[0]=(UINT8)((si[0]&0xF0)|14);
		}
	}
	b[0]='_';b[1]=slot?'b':'a';b[2]=0;b[3]=0;
	crc=slot_crc32(b,BCAB_CRC_AT);
	switch(variant){case 0:want=crc;break;case 1:want=~crc;break;case 2:want=SwapBytes32(crc);break;default:want=SwapBytes32(~crc);break;}
	WriteUnaligned32((UINT32*)(b+BCAB_CRC_AT),want);
	st=bio->WriteBlocks(bio,bio->Media->MediaId,BCAB_OFFSET/bs,bs,buf);
	if(EFI_ERROR(st)){tlog_error("write misc failed: 0x%lx",(unsigned long)st);goto done;}
	if(bio->FlushBlocks)bio->FlushBlocks(bio);
	tlog_notice("active slot set to _%c",slot?'b':'a');
	ret=0;
	done:
	FreePool(buf);
	return ret;
}
