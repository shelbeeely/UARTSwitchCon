#include "pixel_core.h"
#include <string.h>
static uint16_t le16(const uint8_t *b){return (uint16_t)(b[0]|((uint16_t)b[1]<<8));}
bool mr_init(mr_pixels *p,uint16_t count){
    if(!p||!count||count>MR_MAX_PIXELS)return false;
    memset(p,0,sizeof *p);p->count=count;p->brightness=32;return true;
}
static bool render(mr_pixels *p,const mr_rgb *source,mr_show show,void *ctx){
    if(!show)return false;
    for(uint16_t i=0;i<p->count;i++){
        p->output[i].r=(uint8_t)((unsigned)source[i].r*p->brightness/255);
        p->output[i].g=(uint8_t)((unsigned)source[i].g*p->brightness/255);
        p->output[i].b=(uint8_t)((unsigned)source[i].b*p->brightness/255);
    }
    return show(ctx,p->output,p->count);
}
size_t mr_command(mr_pixels *p,const uint8_t *msg,size_t n,uint8_t reply[8],mr_show show,void *ctx){
    if(!reply)return 0;
    reply[0]=0xa7;reply[1]=n>=2&&msg?msg[1]:0;reply[2]=n>=3&&msg?msg[2]:0;reply[3]=MR_BAD_PACKET;
    if(!p||!msg||n<3||n>20||msg[0]!=0xa7||!p->count||p->count>MR_MAX_PIXELS)return 4;
    const uint8_t *v=msg+3;size_t len=n-3;
    switch(msg[1]){
    case 0x01: /* info */
        if(len)break;
        reply[3]=MR_OK;reply[4]=1;reply[5]=(uint8_t)p->count;reply[6]=(uint8_t)(p->count>>8);reply[7]=p->brightness;return 8;
    case 0x02: /* brightness, hard capped for first hardware bring-up */
        if(len!=1)break;
        if(v[0]>64){reply[3]=MR_RANGE;break;}
        {uint8_t old=p->brightness;p->brightness=v[0];
        if(!render(p,p->active,show,ctx)){p->brightness=old;reply[3]=MR_OUTPUT;break;}}
        reply[3]=MR_OK;break;
    case 0x03: /* set one: index LE, R G B */
        if(len!=5)break;
        {uint16_t i=le16(v);if(i>=p->count){reply[3]=MR_RANGE;break;}
        mr_rgb old=p->active[i];p->active[i]=(mr_rgb){v[2],v[3],v[4]};
        if(!render(p,p->active,show,ctx)){p->active[i]=old;reply[3]=MR_OUTPUT;break;}}
        reply[3]=MR_OK;break;
    case 0x04: /* begin atomic frame, id */
        if(len!=1)break;
        p->frame=v[0];p->staging=true;memset(p->received,0,sizeof p->received);reply[3]=MR_OK;break;
    case 0x05: /* chunk: id, offset LE, up to four RGB triples */
        if(len<6||(len-3)%3)break;
        if(!p->staging||v[0]!=p->frame){reply[3]=MR_FRAME;break;}
        {uint16_t i=le16(v+1);size_t k=(len-3)/3;
        if(i>=p->count||k>(size_t)(p->count-i)){reply[3]=MR_RANGE;break;}
        for(size_t j=0;j<k;j++){
            unsigned x=i+j;p->staged[x]=(mr_rgb){v[3+j*3],v[4+j*3],v[5+j*3]};
            p->received[x/8]|=(uint8_t)(1u<<(x%8));
        }}
        reply[3]=MR_OK;break;
    case 0x06: /* commit only a complete frame */
        if(len!=1)break;
        if(!p->staging||v[0]!=p->frame){reply[3]=MR_FRAME;break;}
        for(uint16_t i=0;i<p->count;i++)if(!(p->received[i/8]&(1u<<(i%8)))){reply[3]=MR_INCOMPLETE;return 4;}
        if(!render(p,p->staged,show,ctx)){reply[3]=MR_OUTPUT;break;}
        memcpy(p->active,p->staged,p->count*sizeof(mr_rgb));p->staging=false;reply[3]=MR_OK;break;
    case 0x07: /* clear to black */
        if(len)break;
        memset(p->staged,0,p->count*sizeof(mr_rgb));p->staging=false;
        if(!render(p,p->staged,show,ctx)){reply[3]=MR_OUTPUT;break;}
        memcpy(p->active,p->staged,p->count*sizeof(mr_rgb));reply[3]=MR_OK;break;
    default:break;
    }
    return 4;
}
