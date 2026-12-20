#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include "J813Speaker.h"
int main(void){
 for(unsigned k=0;k<64;k++){
  struct j813_inputs x={k&1,k&2,k&4,k&8,k&16,k&32};
  enum j813_action a=j813_decide(x);
  assert((a==J813_CUT)==!!x.fault);
  assert((a==J813_ARM)==(k==30));
  assert((a==J813_UPDATE)==(k==62));
  if(!x.fault&&x.active&&k!=62) assert(a==J813_MUTE);
 }
 for(unsigned n=2;n<=4;n++){
  uint8_t bytes[480*4*4];
  int32_t out[480*4+1]={0};
  for(unsigned i=0;i<480*4;i++){
   uint32_t v=(i%4==0)?0x80000000u:(i%4==1)?0x7fffffffu:i*32598123u;
   for(unsigned b=0;b<n;b++) bytes[n*i+b]=(uint8_t)(v>>(8*(4-n+b)));
  }
  out[1920]=99;
  j813_pcm(bytes,out,480,n*8);
  for(unsigned i=0;i<1920;i++){
   int32_t v=(int32_t)((i%4==0)?0x80000000u:(i%4==1)?0x7fffffffu:i*32598123u);
   assert(out[i]==(n==2?(v>>16)*256:v>>8));
  }
  assert(out[1920]==99);
 }
}
