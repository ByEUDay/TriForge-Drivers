#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#define SVC L"TriForgeJ813Fx32"
#define FX L"{D04E05A6-594B-4fb6-A80D-01AF5EED7D1D},7"
#define APO L"{A9E47C12-5B3E-4F81-9C24-7D6E1B3A4850}"
#define MODE L"{C18E2F7E-933D-4965-B7D1-1EEF228D2AF3}\0"
#define MODES L"{D3993A3F-99C2-4402-B5EC-A92A0367664B},7"
#define ANY L"{00000000-0000-0000-0000-000000000000}"
#define ASSOC L"{D04E05A6-594B-4fb6-A80D-01AF5EED7D1D},0"
#define DISABLED L"{1DA5D803-D492-4EDD-8C23-E0C0FFEE7F0E},5"
static DWORD bindfx(HKEY ep){
 HKEY k;
 LONG rc=RegCreateKeyExW(ep,L"FxProperties",0,NULL,0,KEY_SET_VALUE|KEY_QUERY_VALUE,NULL,&k,NULL);
 if(rc)return rc;
 wchar_t old[256]; DWORD n=sizeof old,zero=0;
 rc=RegGetValueW(k,NULL,FX,RRF_RT_REG_SZ,NULL,old,&n);
 if(rc==ERROR_FILE_NOT_FOUND)rc=0;
 else if(!rc && _wcsicmp(old,APO))rc=ERROR_ALREADY_EXISTS;
#define PUT(key,t,v) if(!rc)rc=RegSetValueExW(k,key,0,t,(const BYTE*)v,sizeof(v))
 PUT(ASSOC,REG_SZ,ANY);
 PUT(MODES,REG_MULTI_SZ,MODE);
 PUT(FX,REG_SZ,APO);
 if(!rc)rc=RegSetValueExW(k,DISABLED,0,REG_DWORD,(BYTE*)&zero,sizeof zero);
 n=sizeof old;
 if(!rc)rc=RegQueryValueExW(k,MODES,NULL,NULL,(BYTE*)old,&n);
 if(!rc && (n!=sizeof MODE || memcmp(old,MODE,n)))rc=ERROR_INVALID_DATA;
 RegCloseKey(k);
 return rc;
}
static DWORD apply(void) {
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
                DWORD err=bindfx(ep); if(err){ RegCloseKey(ep); RegCloseKey(root); return err; }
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
static void WINAPI handler(DWORD code){(void)code;}
static void WINAPI entry(DWORD argc,LPWSTR *argv){
 (void)argc;(void)argv;
 SERVICE_STATUS_HANDLE h=RegisterServiceCtrlHandlerW(SVC,handler);
 if(!h)return;
 SERVICE_STATUS st={SERVICE_WIN32_OWN_PROCESS,SERVICE_RUNNING,0,0,0,0,0};
 SetServiceStatus(h,&st);
 DWORD e=apply();
 st.dwCurrentState=SERVICE_STOPPED;
 if(e){st.dwWin32ExitCode=ERROR_SERVICE_SPECIFIC_ERROR;st.dwServiceSpecificExitCode=e;}
 SetServiceStatus(h,&st);
}
int main(int argc,char **argv){
 if(argc==2 && !strcmp(argv[1],"service")){
  SERVICE_TABLE_ENTRYW table[]={{SVC,entry},{NULL,NULL}};
  return StartServiceCtrlDispatcherW(table)?0:1;
 }
 wchar_t file[MAX_PATH],cmd[512],path[MAX_PATH];
 DWORD len=GetModuleFileNameW(NULL,file,MAX_PATH);
 DWORD m=ExpandEnvironmentStringsW(L"%ProgramFiles%\\TriForge-J813-Audio-A3\\bind32.exe",path,MAX_PATH);
 if(!len||len>=MAX_PATH||!m||m>MAX_PATH||_wcsicmp(file,path))return 4;
 swprintf(cmd,512,L"\"%ls\" service",file);
 SC_HANDLE mgr=OpenSCManagerW(NULL,NULL,SC_MANAGER_CREATE_SERVICE);
 if(!mgr)return 5;
 SC_HANDLE svc=CreateServiceW(mgr,SVC,SVC,SERVICE_START|SERVICE_QUERY_STATUS|DELETE,SERVICE_WIN32_OWN_PROCESS,SERVICE_DEMAND_START,SERVICE_ERROR_NORMAL,cmd,NULL,NULL,NULL,NULL,NULL);
 if(!svc){printf("Create error %lu\n",GetLastError());return 6;}
 int result=7;
 if(StartServiceW(svc,0,NULL)){
  SERVICE_STATUS st;
  for(int i=0;i<100;i++){
   Sleep(100);
   if(!QueryServiceStatus(svc,&st))break;
   if(st.dwCurrentState==SERVICE_STOPPED){
    printf("Endpoint service Win32 %lu detail %lu\n",st.dwWin32ExitCode,st.dwServiceSpecificExitCode);
    result=st.dwWin32ExitCode?8:0;break;
   }
  }
 }else printf("Start error %lu\n",GetLastError());
 if(!DeleteService(svc)){printf("Cleanup error %lu\n",GetLastError());result=9;}
 CloseServiceHandle(svc); CloseServiceHandle(mgr);
 return result;
}
