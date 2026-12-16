/* Host-side test of ld_proto.c: gcc -Wall -Icomponents/loupedeck/include components/loupedeck/test/test_proto.c components/loupedeck/ld_proto.c -o /tmp/t && /tmp/t */
#include <stdio.h>
#include <assert.h>
#include <string.h>
#include "ld_proto.h"
static int n; static uint8_t last[300]; static size_t lastlen;
static void cb(const uint8_t*p,size_t l,void*a){(void)a;n++;memcpy(last,p,l);lastlen=l;}
int main(){
 ld_rx_t rx; ld_rx_reset(&rx);
 /* button frame split in two chunks, with junk before */
 uint8_t a[]={0x11,0x22,0x82,0x05,0x05,0x00,0x00,0x09}; uint8_t b[]={0x00, 0x82,0x05,0x05,0x01,0x00,0x05,0xff};
 ld_rx_feed(&rx,a,sizeof a,cb,0); assert(n==0); ld_rx_feed(&rx,b,sizeof b,cb,0); assert(n==2);
 ld_pkt_t p; assert(ld_pkt_parse(last,lastlen,&p)); assert(p.cmd==1); uint8_t id; int8_t d; assert(ld_decode_knob(&p,&id,&d)&&id==5&&d==-1);
 uint8_t t[]={0x82,0x09,0x09,0x4d,0x00,0x00,0x00,0x73,0x00,0xe2,0x13}; n=0; ld_rx_feed(&rx,t,sizeof t,cb,0); assert(n==1);
 assert(ld_pkt_parse(last,lastlen,&p)); uint16_t x,y; uint8_t tid; assert(ld_decode_touch(&p,&x,&y,&tid)&&x==115&&y==226&&tid==0x13);
 uint8_t h[14]; assert(ld_ws_prefix(h,1)==6&&h[1]==0x81);
 assert(ld_ws_prefix(h,4000)==14&&h[1]==0xff&&h[8]==0x0f&&h[9]==0xa0);
 uint8_t ph[3]; ld_pkt_header(ph,0x09,1,1); assert(ph[0]==4&&ph[1]==9&&ph[2]==1);
 puts("proto ok"); return 0;}
