// SPDX-License-Identifier: MIT
#include <windows.h>
#include <cfgmgr32.h>
#include <winevt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int find_gpu(char *instance)
{
    const char prefix[] = "ACPI\\AURA8171\\";
    ULONG flags = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
    for (int attempt = 0; attempt < 4; ++attempt) {
        ULONG length = 0;
        if (CM_Get_Device_ID_List_SizeA(&length, "ACPI", flags) != CR_SUCCESS || !length)
            break;
        char *ids = calloc((size_t)length + 1, 1);
        if (!ids) break;
        CONFIGRET result = CM_Get_Device_ID_ListA("ACPI", ids, length, flags);
        int matches = 0;
        if (result == CR_SUCCESS) {
            for (char *id = ids; *id; id += strlen(id) + 1) {
                if (_strnicmp(id, prefix, sizeof(prefix)-1) == 0) {
                    ++matches;
                    strcpy_s(instance, MAX_DEVICE_ID_LEN, id);
                }
            }
        }
        free(ids);
        if (result == CR_BUFFER_SMALL) continue;
        if (result != CR_SUCCESS) break;
        if (matches != 1) {
            printf("Expected one J813 AURA8171 adapter, found %d. Check desktop firmware.\n",matches);
            return 0;
        }
        printf("GPU: %s\n",instance);
        return 1;
    }
    puts("Cannot enumerate ACPI devices.");
    return 0;
}

static void start_event(const char *instance)
{
    wchar_t query[512];
    swprintf(query,512,L"*[System[EventID=410 and TimeCreated[timediff(@SystemTime)<=%llu]] "
             L"and EventData[Data[@Name='DeviceInstanceId']='%hs']]",GetTickCount64(),instance);
    EVT_HANDLE events = EvtQuery(NULL,L"Microsoft-Windows-Kernel-PnP/Configuration",query,
                                 EvtQueryChannelPath | EvtQueryReverseDirection);
    if (!events) return;
    EVT_HANDLE event;
    DWORD count;
    if (EvtNext(events,1,&event,1000,0,&count)) {
        wchar_t xml[4096];
        DWORD used, properties;
        if (EvtRender(NULL,event,EvtRenderEventXml,sizeof(xml),xml,&used,&properties)) {
            wchar_t *stamp = wcsstr(xml,L"SystemTime=");
            EVT_VARIANT ts;
            DWORD needed;
            EVT_HANDLE ctx=EvtCreateRenderContext(0,NULL,EvtRenderContextSystem);
            if(ctx){
                EVT_VARIANT vals[32];
                if(EvtRender(ctx,event,EvtRenderEventValues,sizeof(vals),vals,&needed,&properties)
                   && properties>EvtSystemTimeCreated){
                    ts=vals[EvtSystemTimeCreated];
                    FILETIME ft; GetSystemTimeAsFileTime(&ft);
                    ULARGE_INTEGER now; now.LowPart=ft.dwLowDateTime; now.HighPart=ft.dwHighDateTime;
                    ULONGLONG up=GetTickCount64();
                    if(ts.Type==EvtVarTypeFileTime && now.QuadPart>=ts.FileTimeVal &&
                       (now.QuadPart-ts.FileTimeVal)/10000<=up)
                        printf("Latest GPU PnP 410 about %llu ms after boot (estimate)\n",up-(now.QuadPart-ts.FileTimeVal)/10000);
                }
                EvtClose(ctx);
            }
            if (stamp) printf("PnP 410 start time (UTC): %.19ls\n",stamp+12);
        }
        EvtClose(event);
    }
    EvtClose(events);
}

static int check_gpu(char *instance, int require_started)
{
    DEVINST dev;
    HKEY key;
    if (CM_Locate_DevNodeA(&dev,instance,CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS ||
        CM_Open_DevNode_Key(dev,KEY_QUERY_VALUE,0,RegDisposition_OpenExisting,&key,
                            CM_REGISTRY_SOFTWARE) != CR_SUCCESS) {
        puts("Unable to read GPU driver key.");
        return 1;
    }
    char version[64] = {0};
    DWORD bytes = sizeof(version);
    LONG result = RegGetValueA(key,NULL,"DriverVersion",RRF_RT_REG_SZ,NULL,version,&bytes);
    DWORD arm = 0;
    bytes = sizeof(arm);
    LONG arm_status = RegGetValueA(key,NULL,"AgxwUnifiedArm",RRF_RT_REG_DWORD,NULL,&arm,&bytes);
    RegCloseKey(key);
    if (result != ERROR_SUCCESS || strcmp(version,"0.1.889.0")) {
        printf("Expected 0.1.889.0, bound version: %s\n",result == ERROR_SUCCESS ? version : "unavailable");
        return 1;
    }
    ULONG status, problem;
    if (CM_Get_DevNode_Status(&status,&problem,dev,0) != CR_SUCCESS) {
        puts("PnP status unavailable.");
        return 1;
    }
    printf("Driver %s, device problem code %lu, started=%d\n",version,problem,!!(status & DN_STARTED));
    if (!require_started) return 0;
    printf("Next GPU start armed: %s\n",arm_status == ERROR_SUCCESS && arm == 0x4a313355 ?
           "True" : arm_status == ERROR_FILE_NOT_FOUND || arm_status == ERROR_SUCCESS ? "False" : "Unknown");
    start_event(instance);
    return problem || !(status & DN_STARTED);
}

static int test_pixels(void)
{
    char temp[MAX_PATH], report[MAX_PATH], command[512];
    DWORD length = GetTempPathA(MAX_PATH,temp);
    if (!length || length >= MAX_PATH || !GetTempFileNameA(temp,"gpu",0,report)) return 1;
    snprintf(command,sizeof(command),"aurora-offscreen-test.exe --out \"%s\"",report);
    STARTUPINFOA startup = {0};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child;
    int passed = 0;
    if (CreateProcessA(".\\aurora-offscreen-test.exe",command,NULL,NULL,FALSE,0,NULL,NULL,&startup,&child)) {
        DWORD code = 1;
        CloseHandle(child.hThread);
        if (WaitForSingleObject(child.hProcess,60000) == WAIT_OBJECT_0) {
            GetExitCodeProcess(child.hProcess,&code);
            FILE *file = fopen(report,"r");
            if (file) {
                char line[1024];
                if (fgets(line,sizeof(line),file)) {
                    passed = code == 0 && !strncmp(line,"pass code=0",11) &&
                             (!line[11] || strchr(" \t\r\n",line[11]));
                    fputs(line,stdout);
                }
                while (fgets(line,sizeof(line),file)) fputs(line,stdout);
                fclose(file);
            }
        } else {
            puts("D3D11 test did not finish within 60 seconds.");
            TerminateProcess(child.hProcess,1);
            WaitForSingleObject(child.hProcess,2000);
        }
        CloseHandle(child.hProcess);
    } else printf("Test launch failed: %lu\n",GetLastError());
    DeleteFileA(report);
    puts(passed ? "D3D11 pixel readback passed." : "D3D11 pixel readback failed.");
    return !passed;
}

int main(int argc, char **argv)
{
    char instance[MAX_DEVICE_ID_LEN];
    setvbuf(stdout,NULL,_IONBF,0);
    if (argc != 2 || !find_gpu(instance)) return 1;
    if (!strcmp(argv[1],"preflight")) return 0;
    if (!strcmp(argv[1],"bound")) return check_gpu(instance,0);
    if (strcmp(argv[1],"check") || check_gpu(instance,1)) return 1;
    puts("Testing D3D11 pixel readback...");
    return test_pixels();
}
