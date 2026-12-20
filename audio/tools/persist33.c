#include <windows.h>
#include <stdio.h>
static LONG sync_key(const wchar_t *path,const wchar_t *value,DWORD expected){
 HKEY key;
 LONG rc=RegOpenKeyExW(HKEY_LOCAL_MACHINE,path,0,KEY_QUERY_VALUE,&key);
 if(!rc){
  if(value){
   DWORD data=0,n=sizeof(data);
   rc=RegGetValueW(key,NULL,value,RRF_RT_REG_DWORD,NULL,&data,&n);
   if(!rc && data!=expected)rc=ERROR_INVALID_DATA;
  }
  if(!rc)rc=RegFlushKey(key);
  RegCloseKey(key);
 }
 printf("Persist %ls %ls rc=%ld\n",path,value?value:L"",rc);
 return rc;
}
int main(void){
 const wchar_t *params=L"SYSTEM\\CurrentControlSet\\Services\\AppleAopAudio\\Parameters";
 return sync_key(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render",NULL,0)
 || sync_key(L"SYSTEM\\CurrentControlSet\\Services\\AuroraSpeakerGuard",L"Start",SERVICE_AUTO_START)
 || sync_key(params,L"SpeakerguardRequired",1)
 || sync_key(params,L"SpeakerAudible",1);
}
