// SPDX-License-Identifier: MIT
#include <windows.h>
#include <stdio.h>
#include <string.h>
#define HOME ":\\Program Files\\TriForge-J813-Boot\\"
#define ARM "AgxwUnifiedArm"
#define DCP "DcpSessionArm"
#define AUTO "AgxwJ813BootDesktop"
#define KEEP "DcpSessionPersist"
static int eq(HKEY k,const char *n,DWORD v){
 DWORD x=0,s=4,t=0;
 return !RegQueryValueExA(k,n,NULL,&t,(BYTE*)&x,&s)&&t==REG_DWORD&&s==4&&x==v;
}
static int missing(HKEY k,const char *n){
 return RegQueryValueExA(k,n,NULL,NULL,NULL,NULL)==ERROR_FILE_NOT_FOUND;
}
static int put(HKEY k,const char *n,DWORD v){
 return !RegSetValueExA(k,n,0,REG_DWORD,(BYTE*)&v,4)&&eq(k,n,v);
}
static int clear(HKEY k,const char *n,DWORD v){
 return missing(k,n)||(eq(k,n,v)&&!RegDeleteValueA(k,n)&&missing(k,n));
}
#include <cfgmgr32.h>
int main(int argc,char **argv){
 if(argc!=2||(strcmp(argv[1],"889")&&strcmp(argv[1],"888")))return 2;
 HANDLE lock=CreateMutexA(NULL,TRUE,"Global\\TriForgeJ813DisplayResume");
 if(!lock||GetLastError()==ERROR_ALREADY_EXISTS)return 3;
 DEVINST dev;
 char id[]="ACPI\\AURA8171\\0",v[64]={0},svc[128]={0};
 ULONG flags,problem,type,size=sizeof svc;
 HKEY k,p;
 if(CM_Locate_DevNodeA(&dev,id,CM_LOCATE_DEVNODE_NORMAL)!=CR_SUCCESS||
    CM_Get_DevNode_Registry_PropertyA(dev,CM_DRP_SERVICE,&type,svc,&size,0)!=CR_SUCCESS||
    type!=REG_SZ||_stricmp(svc,"AppleAgxWddm")||
    CM_Get_DevNode_Status(&flags,&problem,dev,0)!=CR_SUCCESS||
    CM_Open_DevNode_Key(dev,KEY_READ|KEY_SET_VALUE,0,RegDisposition_OpenExisting,&k,CM_REGISTRY_SOFTWARE)!=CR_SUCCESS)return 4;
 DWORD len=sizeof v;
 if(RegGetValueA(k,NULL,"DriverVersion",RRF_RT_REG_SZ,NULL,v,&len)||
    strcmp(v,!strcmp(argv[1],"889")?"0.1.889.0":"0.1.888.0")||
    RegOpenKeyExA(k,"Parameters",0,KEY_QUERY_VALUE|KEY_SET_VALUE,&p))return 5;
 printf("Version %s problem=%lu started=%d\n",v,problem,!!(flags&DN_STARTED));
 if(!eq(k,AUTO,1)||!eq(k,"AgxwStartMode",2)||!eq(k,"AgxwUnifiedPersist",0)||!eq(p,KEEP,0))return 6;
 int ga=eq(k,ARM,0x4a313355),da=eq(p,DCP,0x44313349);
 printf("Before GPU=%d DCP=%d\n",ga,da);
 if((!ga&&!missing(k,ARM))||(!da&&!missing(p,DCP)))return 7;
 if(problem!=43 && !(problem==0&&(flags&DN_STARTED)))return 8;
 if(!da && !put(p,DCP,0x44313349))return 9;
 if(RegFlushKey(p)||(!ga&&!put(k,ARM,0x4a313355))||RegFlushKey(k)||
    !eq(k,ARM,0x4a313355)||!eq(p,DCP,0x44313349)){
    if(!ga)clear(k,ARM,0x4a313355);
    if(!da)clear(p,DCP,0x44313349);
    RegFlushKey(k);return 11;
 }
 RegCloseKey(p);RegCloseKey(k);
 puts("GPU and DCP both verified for next startup. Restart Windows.");
 return 0;
}
