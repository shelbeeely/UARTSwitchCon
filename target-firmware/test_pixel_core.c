#include "pixel_core.h"
#include <assert.h>
#include <stdio.h>
static mr_pixels p;
static unsigned calls;
static mr_rgb rendered[MR_MAX_PIXELS];
static bool show(void *ctx,const mr_rgb *v,uint16_t n){
    (void)ctx;calls++;for(unsigned i=0;i<n;i++)rendered[i]=v[i];return true;
}
static unsigned send(const uint8_t *b,size_t n){uint8_t r[8];assert(mr_command(&p,b,n,r,show,0)>=4);return r[3];}
#define SEND(...) send((const uint8_t[]){__VA_ARGS__},sizeof((const uint8_t[]){__VA_ARGS__}))
int main(void){
    assert(!mr_init(&p,0));assert(mr_init(&p,3));
    assert(SEND(0xa7,3,1,1,0,255,0,0)==MR_OK);
    assert(rendered[1].r==32&&rendered[0].r==0&&rendered[2].r==0);
    assert(SEND(0xa7,3,2,3,0,255,0,0)==MR_RANGE);
    assert(SEND(0xa7,2,3,255)==MR_RANGE);
    assert(SEND(0xa7,4,4,9)==MR_OK);
    assert(SEND(0xa7,5,5,9,0,0,255,0,0,0,255,0)==MR_OK);
    assert(SEND(0xa7,6,6,9)==MR_INCOMPLETE);
    assert(SEND(0xa7,5,7,9,2,0,0,0,255)==MR_OK);
    assert(SEND(0xa7,6,8,9)==MR_OK);
    assert(rendered[0].r==32&&rendered[1].g==32&&rendered[2].b==32);
    assert(SEND(0xa7,7,9)==MR_OK&&rendered[0].r==0&&rendered[1].g==0&&rendered[2].b==0);
    assert(calls==3);puts("pixel core tests passed");
}
