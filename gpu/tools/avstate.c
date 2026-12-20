// SPDX-License-Identifier: MIT
// Read saved driver telemetry only. No handle to a running device is needed.
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define GPU "SYSTEM\\CurrentControlSet\\Enum\\ACPI\\AURA8171\\0"
#define AOP "SYSTEM\\CurrentControlSet\\Enum\\ACPI\\AURA8157\\0"
#define PARAM "\\Device Parameters"
static uint32_t word(const BYTE *b, size_t i) {
    uint32_t x;
    memcpy(&x,b+i,4);
    return x;
}
static uint64_t wide(const BYTE *b, size_t i) {
    uint64_t x;
    memcpy(&x,b+i,8);
    return x;
}
static DWORD get(const char *path,const char *name,BYTE *buf,DWORD size) {
    LONG err=RegGetValueA(HKEY_LOCAL_MACHINE,path,name,RRF_RT_REG_BINARY,NULL,buf,&size);
    if(err) {
        printf("%s unavailable (%ld)\n",name,err);
        return 0;
    }
    return size;
}
static int marker(const char *path,const char *name, DWORD expected) {
    DWORD x=0,n=4;
    LONG rc=RegGetValueA(HKEY_LOCAL_MACHINE,path,name,RRF_RT_REG_DWORD,NULL,&x,&n);
    printf("%s value=0x%08lx read=%ld\n",name,x,rc);
    return !rc && x==expected;
}
static int pair(void) {
    char sub[120]={0},path[256];
    DWORD n=sizeof sub;
    if(RegGetValueA(HKEY_LOCAL_MACHINE,GPU,"Driver",RRF_RT_REG_SZ,NULL,sub,&n))return 0;
    snprintf(path,sizeof path,"SYSTEM\\CurrentControlSet\\Control\\Class\\%s",sub);
    int gpu=marker(path,"AgxwUnifiedArm",0x4a313355);
    snprintf(path,sizeof path,"SYSTEM\\CurrentControlSet\\Control\\Class\\%s\\Parameters",sub);
    int dcp=marker(path,"DcpSessionArm",0x44313349);
    printf("Next startup GPU+DCP pair=%d\n",gpu && dcp);
    return gpu && dcp;
}
int main(int argc, char **argv) {
    if(argc==2 && !strcmp(argv[1],"pair"))return pair()?0:1;
    if(argc!=1)return 2;
    BYTE b[9216];
    puts("Saved reports may predate this boot. Check PnP and D3D separately.");
    DWORD n=get(GPU PARAM,"AppleDisplayDirectSessionV1",b,sizeof b);
    if(n>=1024 && word(b,0)==0x5344384a && word(b,4)==1 && word(b,8)==n) {
        printf("DCP start=%d cause=%d gate_us=%llu abandoned=%u dirty=%u callbacks=%u\n",
            (int32_t)word(b,36),(int32_t)word(b,208),(unsigned long long)wide(b,68),
            word(b,596),word(b,600),word(b,576));
        printf("IOMFB step=%u client=%d bootStep=%u bootStatus=%d bootOK=%u\n",
            word(b,676),(int32_t)word(b,680),word(b,696),(int32_t)word(b,700),word(b,704));
    } else puts("No compatible DCP record.");
    n=get(AOP PARAM,"AppleAopT8152StatusV1",b,sizeof b);
    if(n==504 && word(b,0)==3 && word(b,4)==n && word(b,8)==0x38353154) {
        printf("Audio stage=%u lastError=0x%08x resources=%u board=%u amps=%u MediaCaps=0x%016llx\n",
            word(b,12),word(b,16),word(b,20),word(b,200),word(b,204),(unsigned long long)wide(b,208));
    } else puts("No compatible AOP record.");
    pair();
    return 0;
}
