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
static int clear(HKEY k,const char *n,DWORD v){
 return missing(k,n)||(eq(k,n,v)&&!RegDeleteValueA(k,n)&&missing(k,n));
}
int main(void){
 HKEY sys,k,p;
 char driver[128]={0},path[240],version[64]={0};
 DWORD cs=0,len=4;
 if(RegOpenKeyExA(HKEY_LOCAL_MACHINE,"J813Offline889",0,KEY_READ,&sys)||
    RegGetValueA(sys,"Select","Current",RRF_RT_REG_DWORD,NULL,&cs,&len)||!cs||cs>999)return 1;
 snprintf(path,sizeof path,"ControlSet%03lu\\Enum\\ACPI\\AURA8171\\0",cs);
 len=sizeof driver;
 if(RegGetValueA(sys,path,"Driver",RRF_RT_REG_SZ,NULL,driver,&len))return 2;
 const char prefix[]="{4d36e968-e325-11ce-bfc1-08002be10318}\\";
 if(_strnicmp(driver,prefix,sizeof(prefix)-1)||strlen(driver)!=sizeof(prefix)+3||
    strspn(driver+sizeof(prefix)-1,"0123456789")!=4)return 3;
 snprintf(path,sizeof path,"ControlSet%03lu\\Control\\Class\\%s",cs,driver);
 len=sizeof version;
 if(RegOpenKeyExA(sys,path,0,KEY_READ|KEY_SET_VALUE,&k)||
    RegGetValueA(k,NULL,"DriverVersion",RRF_RT_REG_SZ,NULL,version,&len)||
    (strcmp(version,"0.1.889.0")&&strcmp(version,"0.1.888.0"))||
    RegOpenKeyExA(k,"Parameters",0,KEY_QUERY_VALUE|KEY_SET_VALUE,&p))return 4;
 printf("Offline GPU %s %s\n",version,path);
 if(!eq(k,"AgxwUnifiedPersist",0)||!eq(p,KEEP,0)||
    (!missing(k,ARM)&&!eq(k,ARM,0x4a313355))||
    (!missing(p,DCP)&&!eq(p,DCP,0x44313349)))return 5;
 if(!clear(k,ARM,0x4a313355)||!clear(p,DCP,0x44313349)||RegFlushKey(k))return 6;
 RegCloseKey(p);RegCloseKey(k);RegCloseKey(sys);return 0;
}
