#include <windows.h>
#include <cfgmgr32.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    ULONG n=0, flags=CM_GETIDLIST_FILTER_PRESENT|CM_GETIDLIST_FILTER_ENUMERATOR;
    if (CM_Get_Device_ID_List_SizeA(&n,"ACPI",flags)!=CR_SUCCESS || !n) return 2;
    char *ids=calloc(n,1);
    if (!ids || CM_Get_Device_ID_ListA("ACPI",ids,n,flags)!=CR_SUCCESS) {
        free(ids); return 2;
    }
    int count=0, started=0;
    for (char *p=ids; *p; p+=strlen(p)+1) {
        if (_strnicmp(p,"ACPI\\AURA8157\\",sizeof("ACPI\\AURA8157\\")-1)) continue;
        DEVINST dev;
        ULONG status=0, problem=0, type=0;
        char service[256]={0};
        ULONG size=sizeof(service)-1;
        printf("Audio node %s\n",p);
        ++count;
        if (CM_Locate_DevNodeA(&dev,p,CM_LOCATE_DEVNODE_NORMAL)!=CR_SUCCESS ||
            CM_Get_DevNode_Status(&status,&problem,dev,0)!=CR_SUCCESS) {
            free(ids); return 2;
        }
        if (CM_Get_DevNode_Registry_PropertyA(dev,CM_DRP_SERVICE,&type,service,&size,0)!=CR_SUCCESS)
            service[0]=0;
        printf("service=%s status=%lx problem=%lu\n",service,status,problem);
        started=(status&DN_STARTED) && !problem && !_stricmp(service,"AppleAopAudio");
    }
    free(ids);
    if (count!=1) {printf("Expected one AURA8157 node, found %d. Check J813 firmware and audio handoff.\n",count);return 3;}
    return started || (argc==2 && !strcmp(argv[1],"preflight")) ? 0 : 4;
}
