#include <windows.h>
#include <stdio.h>
#include <wchar.h>
int main(void) {
    HKEY root;
    LONG rc=RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render",0,KEY_READ,&root);
    if(rc){printf("Render open error %ld\n",rc);return 1;}
    int matched=0,ok=0;
    for(DWORD i=0;;i++){
        wchar_t name[128],id[1024],fx[128];
        DWORD n=128,state=0;
        rc=RegEnumKeyExW(root,i,name,&n,NULL,NULL,NULL,NULL);
        if(rc==ERROR_NO_MORE_ITEMS)break;
        if(rc){printf("Enumeration error %ld\n",rc);return 2;}
        HKEY ep;
        if(RegOpenKeyExW(root,name,0,KEY_READ,&ep))continue;
        n=sizeof(id);
        rc=RegGetValueW(ep,L"Properties",L"{233164C8-1B2C-4C7D-BC68-B671687A2567},1",RRF_RT_REG_SZ,NULL,id,&n);
        if(!rc && CharLowerBuffW(id,(DWORD)wcslen(id)) && wcsstr(id,L"acpi#aura8157#0#") && wcsrchr(id,L'\\') && !wcscmp(wcsrchr(id,L'\\'),L"\\apple internal speakers")){
            n=sizeof(state);
            rc=RegGetValueW(ep,NULL,L"DeviceState",RRF_RT_REG_DWORD,NULL,&state,&n);
            printf("Internal speakers %ls state %lu rc %ld\n",name,state,rc);
            if(!rc && state==1){
                matched++;
                n=sizeof(fx);
                rc=RegGetValueW(ep,L"FxProperties",L"{D04E05A6-594B-4fb6-A80D-01AF5EED7D1D},7",RRF_RT_REG_SZ,NULL,fx,&n);
                printf("Active endpoint effect rc %ld CLSID %ls\n",rc,rc?L"-":fx);
                if(!rc && !_wcsicmp(fx,L"{A9E47C12-5B3E-4F81-9C24-7D6E1B3A4850}"))ok++;
            }
        }
        RegCloseKey(ep);
    }
    RegCloseKey(root);
    printf("Active J813 speakers %d, effect verified %d\n",matched,ok);
    return matched && matched==ok?0:3;
}
