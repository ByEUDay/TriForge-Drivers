#define COBJMACROS
#include <windows.h>
#include <stdio.h>
#include <objbase.h>
#include <wchar.h>
#define ID L"{A9E47C12-5B3E-4F81-9C24-7D6E1B3A4850}"
#define FX L"{D04E05A6-594B-4fb6-A80D-01AF5EED7D1D},7"
#define SERVICE L"AuroraSpeakerGuard"
static int matches(const wchar_t *path,const wchar_t *name,const wchar_t *expected) {
    wchar_t value[1024];
    DWORD n=sizeof value;
    LONG e=RegGetValueW(HKEY_LOCAL_MACHINE,path,name,RRF_RT_REG_SZ,NULL,value,&n);
    return e==ERROR_SUCCESS && !_wcsicmp(value,expected);
}
static int verify(void) {
    wchar_t dll[MAX_PATH];
    if(!GetFullPathNameW(L"sgv2_apo.dll",MAX_PATH,dll,NULL))return 1;
    if(!matches(L"SOFTWARE\\Classes\\CLSID\\" ID L"\\InprocServer32",NULL,dll)
       ||!matches(L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\" ID,L"FriendlyName",L"Aurora Silicon SpeakerGuard v2 APO")){
        puts("COM or audio engine registration missing");return 2;
    }
    int count=0;
    const wchar_t *classes[]={L"{6994ad04-93ef-11d0-a3cc-00a0c9223196}",L"{65e8773e-8f56-11d0-a3b9-00a0c9223196}",L"{dda54a40-1e4c-11d1-a050-405705c10000}"};
    for(int i=0;i<3;i++) {
        wchar_t path[512];
        swprintf(path,512,L"SYSTEM\\CurrentControlSet\\Control\\DeviceClasses\\%ls\\##?#ACPI#AURA8157#0#%ls\\#Apple Internal Speakers\\Device Parameters\\FX\\0",classes[i],classes[i]);
        count+=matches(path,FX,ID);
    }
    printf("Verified J813 speaker interfaces: %d\n",count);
    if(!count)return 3;
    CLSID cls;
    HRESULT hr=CoInitializeEx(NULL,COINIT_MULTITHREADED);
    if(FAILED(hr))return 4;
    IUnknown *obj=NULL;
    hr=CLSIDFromString(ID,&cls);
    if(SUCCEEDED(hr))hr=CoCreateInstance(&cls,NULL,CLSCTX_INPROC_SERVER,&IID_IUnknown,(void**)&obj);
    printf("APO COM activation: 0x%08lx\n",(unsigned long)hr);
    if(obj)IUnknown_Release(obj);
    CoUninitialize();
    return FAILED(hr)?5:0;
}
static int service(void) {
    wchar_t dir[MAX_PATH],cmd[1024];
    DWORD len=GetCurrentDirectoryW(MAX_PATH,dir);
    if(!len||len>=MAX_PATH)return 6;
    swprintf(cmd,1024,L"\"%ls\\speakerguardd.exe\" service --require-apo --voicing-pre --tuning \"%ls\\tuning\"",dir,dir);
    SC_HANDLE m=OpenSCManagerW(NULL,NULL,SC_MANAGER_CONNECT|SC_MANAGER_CREATE_SERVICE);
    if(!m)return 7;
    DWORD access=SERVICE_START|SERVICE_QUERY_STATUS|SERVICE_QUERY_CONFIG;
    SC_HANDLE s=CreateServiceW(m,SERVICE,L"J813 SpeakerGuard",access,SERVICE_WIN32_OWN_PROCESS,SERVICE_AUTO_START,SERVICE_ERROR_NORMAL,cmd,NULL,NULL,L"AppleAopAudio\0",NULL,NULL);
    if(!s && GetLastError()==ERROR_SERVICE_EXISTS){
        s=OpenServiceW(m,SERVICE,access);
        DWORD n;
        QUERY_SERVICE_CONFIGW *cfg=calloc(1,8192);
        if(!s||!cfg||!QueryServiceConfigW(s,cfg,8192,&n)||_wcsicmp(cmd,cfg->lpBinaryPathName)||cfg->dwStartType!=SERVICE_AUTO_START){
            puts("Existing service differs. Left unchanged.");return 8;
        }
        free(cfg);
    }
    if(!s||(!StartServiceW(s,0,NULL)&&GetLastError()!=ERROR_SERVICE_ALREADY_RUNNING)){
        printf("Service setup error %lu\n",GetLastError());return 9;
    }
    SERVICE_STATUS st;
    int running=0;
    for(int i=0;i<40;i++){
        Sleep(500);
        if(!QueryServiceStatus(s,&st))return 10;
        if(st.dwCurrentState==SERVICE_STOPPED)break;
        running=st.dwCurrentState==SERVICE_RUNNING?running+1:0;
        if(running>=8)break;
    }
    printf("Service state %lu Win32 %lu detail %lu\n",st.dwCurrentState,st.dwWin32ExitCode,st.dwServiceSpecificExitCode);
    CloseServiceHandle(s);CloseServiceHandle(m);
    return running>=8?0:11;
}
static int bound(void){
    wchar_t subkey[256],key[512];
    DWORD len=sizeof(subkey);
    LONG rc=RegGetValueW(HKEY_LOCAL_MACHINE,L"SYSTEM\\CurrentControlSet\\Enum\\ACPI\\AURA8157\\0",L"Driver",RRF_RT_REG_SZ,NULL,subkey,&len);
    if(rc) return 12;
    swprintf(key,512,L"SYSTEM\\CurrentControlSet\\Control\\Class\\%ls",subkey);
    if(!matches(key,L"DriverVersion",A3_VERSION))return 13;
    puts("A3 driver bound");
    return 0;
}
int main(int argc,char **argv){
    if(argc==2 && !strcmp(argv[1],"bound"))return bound();
    if(argc==2 && !strcmp(argv[1],"service"))return service();
    return verify();
}
