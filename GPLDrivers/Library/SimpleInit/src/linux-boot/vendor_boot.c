/*
 * Android vendor_boot (header v3/v4) loader for Simple Init
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<Uefi.h>
#include<Library/BaseLib.h>
#include<Library/BaseMemoryLib.h>
#include<Library/MemoryAllocationLib.h>
#include"str.h"
#include"list.h"
#include"aboot.h"
#include"logger.h"
#include"internal.h"
#include<Library/UefiLib.h>
#include<Library/PrintLib.h>
#include<Library/UefiBootServicesTableLib.h>
#define TAG "vendorboot"

int linux_trace_on=0;

void linux_trace(const char*fmt,...){
	CHAR8 b[160];
	VA_LIST a;
	if(!linux_trace_on)return;
	VA_START(a,fmt);
	AsciiVSPrint(b,sizeof(b),fmt,a);
	VA_END(a);
	AsciiPrint("[AND] %a\n",b);
	gBS->Stall(3000000);
}
#define VB_MAGIC "VNDRBOOT"
#define VB_TYPE_RECOVERY 2
#define VB_ALIGN(v,a) (((v)+((size_t)(a)-1))&~((size_t)(a)-1))

static uint32_t vb_rd32(const uint8_t*p){
	uint32_t v=0;
	CopyMem(&v,p,sizeof(v));
	return v;
}

static uint32_t vb_be32(const uint8_t*p){
	return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|(uint32_t)p[3];
}

static size_t vb_dtb_flatten(const uint8_t*in,size_t len,uint8_t*out){
	size_t total=0;
	uint32_t i,cnt,esz,eoff;
	if(len<32||vb_be32(in)!=0xd7b7ab1e){
		if(out)CopyMem(out,in,len);
		return len;
	}
	esz=vb_be32(in+12);
	cnt=vb_be32(in+16);
	eoff=vb_be32(in+20);
	if(esz<8||(size_t)eoff+(size_t)cnt*esz>len)return 0;
	for(i=0;i<cnt;i++){
		const uint8_t*e=in+eoff+(size_t)i*esz;
		uint32_t dsz=vb_be32(e),doff=vb_be32(e+4),fsz;
		if((size_t)doff+dsz>len||dsz<8||vb_be32(in+doff)!=0xd00dfeed)continue;
		fsz=vb_be32(in+doff+4);
		if(fsz>dsz)fsz=dsz;
		if(out)CopyMem(out+total,in+doff,fsz);
		total+=fsz;
	}
	return total;
}

static int vb_load(linux_boot*lb,uint8_t*buf,size_t len){
	size_t rd_off,dtb_off,tbl_off,total=0,off=0;
	uint32_t ver,page,rsize,hsize,dsize,tsize=0,tnum=0,tesz=0,bsize=0,i;
	bool use_tbl;
	linux_file_info*f;
	char name[33];
	if(len<2128||CompareMem(buf,VB_MAGIC,8)!=0)
		return trlog_warn(-1,"not a vendor boot image");
	ver=vb_rd32(buf+8);
	page=vb_rd32(buf+12);
	rsize=vb_rd32(buf+24);
	hsize=vb_rd32(buf+2096);
	dsize=vb_rd32(buf+2100);
	if(ver<3||ver>4||page<4096||(page&(page-1)))
		return trlog_warn(-1,"unsupported vendor boot header v%u page %u",ver,page);
	if(ver>=4){
		tsize=vb_rd32(buf+2112);
		tnum=vb_rd32(buf+2116);
		tesz=vb_rd32(buf+2120);
		bsize=vb_rd32(buf+2124);
	}
	rd_off=VB_ALIGN(hsize,page);
	dtb_off=rd_off+VB_ALIGN(rsize,page);
	tbl_off=dtb_off+VB_ALIGN(dsize,page);
	if(rd_off+rsize>len||dtb_off+dsize>len)
		return trlog_warn(-1,"vendor boot image truncated");
	tlog_info("vendor boot v%u ramdisk %u dtb %u table %u entries",ver,rsize,dsize,tnum);
	linux_trace("vendor_boot v%u rd=%u dtb=%u tbl=%u",ver,rsize,dsize,tnum);
	use_tbl=(ver>=4&&tnum>0&&tesz>=12&&tbl_off+(size_t)tnum*tesz<=len&&tsize>=tnum*tesz);
	if(use_tbl){
		for(i=0;i<tnum;i++){
			uint8_t*e=buf+tbl_off+(size_t)i*tesz;
			uint32_t esz=vb_rd32(e),eoff=vb_rd32(e+4),etype=vb_rd32(e+8);
			ZeroMem(name,sizeof(name));
			if(tesz>=44)CopyMem(name,e+12,32);
			bool sel=lb->config->vendor_boot_all||etype!=VB_TYPE_RECOVERY;
			tlog_info("vendor ramdisk #%u '%s' type %u size %u %s",i,name,etype,esz,sel?"use":"skip");
			if(sel&&(size_t)eoff+esz<=rsize)total+=esz;
		}
	}else total=rsize;
	if(total>0){
		if(!(f=malloc(sizeof(linux_file_info))))
			return trlog_warn(-1,"alloc initrd info failed");
		ZeroMem(f,sizeof(linux_file_info));
		f->size=total;
		if(!linux_file_allocate(f,f->size)){
			free(f);
			return trlog_warn(-1,"allocate pages for vendor ramdisk failed");
		}
		if(use_tbl){
			for(i=0;i<tnum;i++){
				uint8_t*e=buf+tbl_off+(size_t)i*tesz;
				uint32_t esz=vb_rd32(e),eoff=vb_rd32(e+4),etype=vb_rd32(e+8);
				if(!(lb->config->vendor_boot_all||etype!=VB_TYPE_RECOVERY))continue;
				if((size_t)eoff+esz>rsize)continue;
				CopyMem((UINT8*)f->address+off,buf+rd_off+eoff,esz);
				off+=esz;
			}
		}else CopyMem(f->address,buf+rd_off,rsize);
		linux_trace("vendor ramdisk %u bytes ok",(UINT32)total);
		linux_file_dump("vendor ramdisk",f);
		list_obj_add_new(&lb->initrd_buf,f);
	}
	if(dsize>0&&!lb->config->skip_dtb){
		size_t fsz=vb_dtb_flatten(buf+dtb_off,dsize,NULL);
		if(fsz==0){
			tlog_warn("vendor dtb has no usable dtb");
		}else{
			linux_file_clean(&lb->dtb);
			lb->dtb.size=fsz;
			if(linux_file_allocate(&lb->dtb,fsz)){
				vb_dtb_flatten(buf+dtb_off,dsize,lb->dtb.address);
				linux_trace("vendor dtb %u bytes ok",(UINT32)fsz);
				linux_file_dump("vendor dtb",&lb->dtb);
			}else{
				ZeroMem(&lb->dtb,sizeof(linux_file_info));
				tlog_warn("allocate pages for vendor dtb failed");
			}
		}
	}
	if(buf[28]&&!lb->config->skip_abootimg_cmdline){
		char cmd[2049];
		ZeroMem(cmd,sizeof(cmd));
		CopyMem(cmd,buf+28,2048);
		linux_boot_append_cmdline(lb,cmd);
	}
	if(bsize>0)tlog_warn("vendor bootconfig (%u bytes) is not supported",bsize);
	return 0;
}

int linux_boot_load_vendor_bootimg(linux_boot*lb){
	list*l;
	int ret=0;
	if(!lb||!lb->config||!lb->config->vendor_bootimg)return 0;
	linux_trace_on=1;
	linux_trace("loading vendor_boot");
	if((l=list_first(lb->config->vendor_bootimg)))do{
		LIST_DATA_DECLARE(d,l,linux_load_from*);
		fsh*f=NULL;
		void*buf=NULL;
		size_t len=0;
		if(!d->enabled||d->type!=FROM_LOCATE)continue;
		if(fs_open(NULL,&f,d->locate,FILE_FLAG_READ)!=0){
			ret=trlog_warn(-1,"open vendor boot image %s failed",d->locate);
			continue;
		}
		fs_seek(f,0,SEEK_SET);
		linux_trace("vendor_boot opened");
		if(fs_read_all(f,&buf,&len)==0&&buf){
			linux_trace("vendor_boot read %u bytes",(UINT32)len);
			ret=vb_load(lb,buf,len);
		}
		else ret=trlog_warn(-1,"read vendor boot image failed");
		if(buf)free(buf);
		fs_close(&f);
	}while((l=l->next));
	return ret;
}
