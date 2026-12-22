#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_bt.h"
#include "freertos/queue.h"
#include "inttypes.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_random.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_uuid.h"
#include "os/os_mbuf.h"

#define MAX_SVC 16
#define MAX_CHR 48
#define MAX_DESC 96
#define CAPACITY 32768
#define NONE 0xffff
static SemaphoreHandle_t lock;
static char history[CAPACITY];
static uint64_t total, oldest;
static char startup[8192];
static size_t startup_used;
static unsigned evseq;
static uint16_t descs[MAX_DESC];
static unsigned nd, probe_index, probe_phase;
static volatile bool test_active, test_stop;
static volatile int test_ack;
static unsigned test_count, test_base, test_endian;
static volatile bool count_mode, count_wait;
static volatile unsigned count_index, count_confirmed, count_prefix, count_misses, count_attempted;
static volatile unsigned count_answer, count_ticket; /* 0 wait, 1 new, 2 none, 3 repeat, 4 global */
static unsigned count_delay; /* 0 guided; otherwise auto dwell ms */
static volatile bool count_gap;
static volatile uint16_t ota_cmd, ota_rsp;
static volatile bool ota_info_pending;
static volatile unsigned hci_dropped;
static QueueHandle_t hci_queue;
static volatile bool synced, scanning, connecting, busy;
static volatile bool auto_connect=true;
static volatile uint16_t conn=NONE, mtu=23;
static uint8_t own_type;
static const uint8_t target[6]={0xcb,0x43,0x18,0x03,0x24,0xff};
static ble_addr_t peer;
static struct ble_gatt_svc svcs[MAX_SVC];
static struct { struct ble_gatt_chr chr; unsigned svc; uint16_t cccd; } chrs[MAX_CHR];
static unsigned ns,nc,si,ci;
static uint16_t control=0, notify=0;
static volatile bool ready, fingerprinted;
extern const char index_html_start[] asm("_binary_index_html_start");
extern int ble_gap_read_rem_ver_info(uint16_t,uint8_t*,uint16_t*,uint16_t*) __attribute__((weak));

/* Local-only lighting bridge; never sends LED firmware commands. */
static SemaphoreHandle_t sync_lock;
static esp_netif_t *sta_netif;
static char sync_token[33], sta_ssid[33];
static volatile bool sta_configured, sta_online, sync_enabled;
static uint8_t ambient_rgb[3];
static int64_t ambient_at, wanted_at;
static unsigned wanted_level;
static volatile unsigned sync_frames, sync_errors;
static volatile bool sync_invalidate;
static int64_t now_ms(void){return esp_timer_get_time()/1000;}
static bool ap_request(httpd_req_t *r){
 struct sockaddr_storage address={0};socklen_t n=sizeof address;
 if(getsockname(httpd_req_to_sockfd(r),(struct sockaddr*)&address,&n)!=0)return false;
 if(address.ss_family==AF_INET)return ((struct sockaddr_in*)&address)->sin_addr.s_addr==inet_addr("192.168.4.1");
 #if LWIP_IPV6
 if(address.ss_family==AF_INET6){const struct in6_addr *a=&((struct sockaddr_in6*)&address)->sin6_addr;const uint8_t expected[16]={0,0,0,0,0,0,0,0,0,0,255,255,192,168,4,1};return !memcmp(a,expected,16);}
 #endif
 return false;
}
static esp_err_t denied(httpd_req_t *r){return httpd_resp_send_err(r,HTTPD_403_FORBIDDEN,"Connect to MRStar-Lab for management");}
static void wifi_event(void *arg,esp_event_base_t base,int32_t id,void *data){
 if(base==IP_EVENT&&id==IP_EVENT_STA_GOT_IP)sta_online=true;
 if(base==WIFI_EVENT&&id==WIFI_EVENT_STA_DISCONNECTED)sta_online=false;
}
static void configure_station(const char *ssid,const char *password){
 wifi_config_t cfg={0};memcpy(cfg.sta.ssid,ssid,strlen(ssid));memcpy(cfg.sta.password,password,strlen(password));
 sta_online=false;esp_wifi_disconnect();esp_wifi_set_config(WIFI_IF_STA,&cfg);
 snprintf(sta_ssid,sizeof sta_ssid,"%s",ssid);sta_configured=ssid[0]!=0;
 if(sta_configured)esp_wifi_connect();
}
static void load_station(void){
 nvs_handle_t n;char password[65]={0};size_t len=sizeof sync_token;
 if(nvs_open("mrstarsync",NVS_READWRITE,&n)!=ESP_OK)return;
 if(nvs_get_str(n,"token",sync_token,&len)!=ESP_OK||strlen(sync_token)!=32){
  uint8_t r[16];esp_fill_random(r,sizeof r);
  for(unsigned i=0;i<16;i++)snprintf(sync_token+i*2,3,"%02x",r[i]);
  nvs_set_str(n,"token",sync_token);nvs_commit(n);
 }
 len=sizeof sta_ssid;
 if(nvs_get_str(n,"ssid",sta_ssid,&len)==ESP_OK){len=sizeof password;if(nvs_get_str(n,"pass",password,&len)==ESP_OK&&sta_ssid[0]){
  char ssid[33];memcpy(ssid,sta_ssid,sizeof ssid);configure_station(ssid,password);
 }}
 memset(password,0,sizeof password);nvs_close(n);
}
static void logf_(const char *fmt, ...){
 char msg[300]; va_list ap; va_start(ap,fmt); vsnprintf(msg,sizeof msg,fmt,ap); va_end(ap);
 xSemaphoreTake(lock,portMAX_DELAY);
 char line[380]; snprintf(line,sizeof line,"[%u @ %lld ms] %s\n",++evseq,(long long)(esp_timer_get_time()/1000),msg);
 size_t len=strlen(line);
 for(size_t i=0;i<len;i++)history[(total+i)%CAPACITY]=line[i];
 total+=len;if(total-oldest>CAPACITY)oldest=total-CAPACITY;
 if(strncmp(msg,"HCI_",4)&&startup_used+len<sizeof startup){memcpy(startup+startup_used,line,len);startup_used+=len;startup[startup_used]=0;}
 xSemaphoreGive(lock); ESP_LOGI("MRLab","%s",msg);
}
static void logbytes(const char *label,uint16_t h,const uint8_t *b,size_t len){
 if(!len){logf_("%s h=%04X len=0",label,h);return;}
 for(size_t off=0;off<len;off+=64){
  char hex[193]={0};size_t k=len-off>64?64:len-off;
  for(size_t i=0;i<k;i++)snprintf(hex+i*3,sizeof hex-i*3,"%02X ",b[off+i]);
  logf_("%s h=%04X len=%u offset=%u %s",label,h,(unsigned)len,(unsigned)off,hex);
 }
}
static void mbuflog(const char *label,uint16_t h,struct os_mbuf *om){
 uint16_t n=OS_MBUF_PKTLEN(om);uint8_t buf[64]={0};if(!n){logbytes(label,h,buf,0);return;}
 for(unsigned off=0;off<n;off+=64){
  uint16_t k=n-off>64?64:n-off;char hex[193]={0};
  if(os_mbuf_copydata(om,off,k,buf)){logf_("MBUF copy error offset=%u",off);break;}
  for(unsigned i=0;i<k;i++)snprintf(hex+i*3,sizeof hex-i*3,"%02X ",buf[i]);
  logf_("%s h=%04X len=%u offset=%u %s",label,h,n,off,hex);
 }
}
/* Own-controller HCI trace. Nonblocking queue prevents logging from delaying VHCI.
   Raw advertising reports for unrelated devices are excluded; target ADV is logged at GAP. */
typedef struct {uint16_t len,offset,chunk;uint8_t dir,bytes[64];int64_t ts;} hci_record;
static esp_vhci_host_callback_t original_cb;
static void hci_capture(unsigned dir,const uint8_t *b,uint16_t n){
 if(!hci_queue||!n)return;
 if(dir && n>=4 && b[0]==4 && b[1]==0x3e && (b[3]==2||b[3]==0x0d||b[3]==0x0b))return;
 for(unsigned off=0;off<n;off+=64){
  hci_record rec={.len=n,.offset=off,.chunk=n-off>64?64:n-off,.dir=dir,.ts=esp_timer_get_time()};
  memcpy(rec.bytes,b+off,rec.chunk);
  BaseType_t ok; if(xPortInIsrContext()){BaseType_t higher=pdFALSE;ok=xQueueSendFromISR(hci_queue,&rec,&higher);if(higher)portYIELD_FROM_ISR();}else{ok=xQueueSend(hci_queue,&rec,0);}
 if(ok!=pdTRUE)__atomic_add_fetch(&hci_dropped,1,__ATOMIC_RELAXED);
 }
}
extern void __real_esp_vhci_host_send_packet(uint8_t *data,uint16_t len);
void __wrap_esp_vhci_host_send_packet(uint8_t *data,uint16_t len){hci_capture(0,data,len);__real_esp_vhci_host_send_packet(data,len);}
static void vhci_available(void){if(original_cb.notify_host_send_available)original_cb.notify_host_send_available();}
static int vhci_recv(uint8_t *b,uint16_t n){hci_capture(1,b,n);return original_cb.notify_host_recv?original_cb.notify_host_recv(b,n):0;}
extern esp_err_t __real_esp_vhci_host_register_callback(const esp_vhci_host_callback_t *cb);
esp_err_t __wrap_esp_vhci_host_register_callback(const esp_vhci_host_callback_t *cb){
 static const esp_vhci_host_callback_t wrapped={.notify_host_send_available=vhci_available,.notify_host_recv=vhci_recv};
 if(!cb)return __real_esp_vhci_host_register_callback(cb);
 original_cb=*cb;logf_("VHCI trace callback registered");return __real_esp_vhci_host_register_callback(&wrapped);
}
static void hci_task(void *p){
 hci_record r;unsigned reported=0;
 while(1){if(xQueueReceive(hci_queue,&r,pdMS_TO_TICKS(1000))==pdTRUE){
  char hex[193]={0};for(unsigned i=0;i<r.chunk;i++)snprintf(hex+i*3,sizeof hex-i*3,"%02X ",r.bytes[i]);
  logf_("HCI_%s capture_us=%lld len=%u offset=%u %s",r.dir?"RX":"TX",(long long)r.ts,r.len,r.offset,hex);
  if(r.dir&&r.offset==0&&r.chunk>=11&&r.bytes[0]==4&&r.bytes[1]==0x0c)logf_("HCI_REMOTE_VERSION status=%u handle=%04X version=%02X manufacturer=%04X subversion=%04X",r.bytes[3],r.bytes[4]|r.bytes[5]<<8,r.bytes[6],r.bytes[7]|r.bytes[8]<<8,r.bytes[9]|r.bytes[10]<<8);
 }unsigned drops=__atomic_load_n(&hci_dropped,__ATOMIC_RELAXED);if(drops!=reported){reported=drops;logf_("HCI queue dropped chunks=%u",drops);}}
}
static void auto_probe_next(void);
static void chars_next(void); static void desc_next(void);
static int svc_cb(uint16_t c,const struct ble_gatt_error *e,const struct ble_gatt_svc *s,void *arg){
 if(c!=conn)return 0;
 if(e->status==0 && s){char u[BLE_UUID_STR_LEN];ble_uuid_to_str(&s->uuid.u,u);logf_("SERVICE %s %04X-%04X",u,s->start_handle,s->end_handle);if(ns<MAX_SVC)svcs[ns++]=*s;return 0;}
 if(e->status!=BLE_HS_EDONE){logf_("Service discovery error %d",e->status);busy=false;return 0;}
 si=0;chars_next();return 0;
}
static int chr_cb(uint16_t c,const struct ble_gatt_error *e,const struct ble_gatt_chr *ch,void *arg){
 if(c!=conn)return 0;
 if(e->status==0 && ch){char u[BLE_UUID_STR_LEN];ble_uuid_to_str(&ch->uuid.u,u);logf_("CHAR %s decl=%04X value=%04X props=%02X",u,ch->def_handle,ch->val_handle,ch->properties);
 if(nc<MAX_CHR){chrs[nc].chr=*ch;chrs[nc].svc=si;chrs[nc++].cccd=0;}
 if(!strcmp(u,"5833ff02-9b8b-5191-6142-22a4536ef123")&&(ch->properties&8))ota_cmd=ch->val_handle;
 if(!strcmp(u,"5833ff03-9b8b-5191-6142-22a4536ef123")&&(ch->properties&16))ota_rsp=ch->val_handle;
 if(ch->uuid.u.type==BLE_UUID_TYPE_16){uint16_t v=ch->uuid.u16.value;if(v==0xfff3)control=ch->val_handle;if(v==0xfff4)notify=ch->val_handle;}
 return 0;}
 if(e->status!=BLE_HS_EDONE)logf_("Char discovery error %d",e->status);
 si++;chars_next();return 0;
}
static void chars_next(void){
 while(si<ns){int rc=ble_gattc_disc_all_chrs(conn,svcs[si].start_handle,svcs[si].end_handle,chr_cb,NULL);if(!rc)return;logf_("disc chars rc=%d",rc);si++;}
 ci=0;desc_next();
}
static int dsc_cb(uint16_t c,const struct ble_gatt_error *e,uint16_t chr_val,const struct ble_gatt_dsc *d,void *arg){
 if(c!=conn)return 0;
 if(e->status==0 && d){char u[BLE_UUID_STR_LEN];ble_uuid_to_str(&d->uuid.u,u);logf_("DESC %s h=%04X parent=%04X",u,d->handle,chr_val);if(nd<MAX_DESC)descs[nd++]=d->handle;else logf_("Descriptor capacity reached");if(d->uuid.u.type==BLE_UUID_TYPE_16 && d->uuid.u16.value==0x2902)chrs[ci].cccd=d->handle;return 0;}
 if(e->status!=BLE_HS_EDONE){logf_("Descriptor error %d",e->status);}
 ci++;desc_next();return 0;
}
static void desc_next(void){
 while(ci<nc){uint16_t start=chrs[ci].chr.val_handle,end=svcs[chrs[ci].svc].end_handle;
 if(ci+1<nc && chrs[ci+1].svc==chrs[ci].svc)end=chrs[ci+1].chr.def_handle-1;
 if(end>start){int rc=ble_gattc_disc_all_dscs(conn,start,end,dsc_cb,NULL);if(!rc)return;logf_("disc desc rc=%d",rc);}ci++;}
 logf_("Discovery complete. FFF3=%04X FFF4=%04X",control,notify);probe_index=probe_phase=0;auto_probe_next();
}
static int read_cb(uint16_t c,const struct ble_gatt_error *e,struct ble_gatt_attr *a,void *arg){
 if(e->status==0 && a && a->om)mbuflog("READ",a->handle,a->om);else logf_("Read result %d",e->status);busy=false;return 0;
}
static int write_cb(uint16_t c,const struct ble_gatt_error *e,struct ble_gatt_attr *a,void *arg){
 logf_("Write acknowledgement status=%d",e->status);busy=false;return 0;
}
static int auto_read_cb(uint16_t c,const struct ble_gatt_error *e,struct ble_gatt_attr *a,void *arg){
 if(c!=conn)return 0;
 if(e->status==0&&a&&a->om)mbuflog("AUTO_READ",a->handle,a->om);
 else logf_("AUTO_READ result h=%04X status=%d",(unsigned)(uintptr_t)arg,e->status);
 auto_probe_next();return 0;
}
static int auto_write_cb(uint16_t c,const struct ble_gatt_error *e,struct ble_gatt_attr *a,void *arg){
 if(c!=conn)return 0;
 logf_("AUTO_CCCD result h=%04X status=%d",(unsigned)(uintptr_t)arg,e->status);
 auto_probe_next();return 0;
}
static void auto_probe_next(void){
 while(conn!=NONE){
  if(probe_phase==0){
   if(probe_index>=nc){probe_phase++;probe_index=0;continue;}
   unsigned i=probe_index++;if(!(chrs[i].chr.properties&0x02))continue;
   uint16_t h=chrs[i].chr.val_handle;logf_("AUTO_READ request h=%04X",h);
   int rc=ble_gattc_read(conn,h,auto_read_cb,(void*)(uintptr_t)h);if(!rc)return;logf_("AUTO_READ start=%d",rc);
  }else if(probe_phase==1){
   if(probe_index>=nd){probe_phase++;probe_index=0;continue;}
   uint16_t h=descs[probe_index++];logf_("AUTO_DESC_READ request h=%04X",h);
   int rc=ble_gattc_read(conn,h,auto_read_cb,(void*)(uintptr_t)h);if(!rc)return;logf_("AUTO_DESC_READ start=%d",rc);
  }else if(probe_phase==2){
   if(probe_index>=nc){probe_phase++;continue;}
   unsigned i=probe_index++;uint16_t h=chrs[i].cccd;uint8_t props=chrs[i].chr.properties;
   if(!h||!(props&0x30))continue;
   uint8_t on[2]={(props&0x10)?1:2,0};logbytes("AUTO_CCCD_TX",h,on,2);
   int rc=ble_gattc_write_flat(conn,h,on,2,auto_write_cb,(void*)(uintptr_t)h);if(!rc)return;logf_("AUTO_CCCD start=%d",rc);
  }else{busy=false;ready=true;logf_("Automatic GATT capture complete services=%u chars=%u descriptors=%u",ns,nc,nd);return;}
 }
}
static int test_write_cb(uint16_t c,const struct ble_gatt_error *e,struct ble_gatt_attr *a,void *arg){
 test_ack=e->status;logf_("PIXEL TX result status=%d",e->status);return 0;
}
static void pixel_task(void *arg){
 uint16_t current=conn;unsigned count=test_count,base=test_base,endian=test_endian;
 logf_("PIXEL_TEST hypothesis=04 trailing index %s base=%u count=%u",endian?"LE":"BE",base,count);
 uint8_t dim[]={0xbc,0x08,0x01,20,0x55};test_ack=-1;logbytes("PIXEL_BRIGHTNESS_TX",control,dim,sizeof dim);
 int rc=ble_gattc_write_flat(current,control,dim,sizeof dim,test_write_cb,NULL);
 for(unsigned wait=0;!rc&&test_ack==-1&&wait<40&&conn==current;wait++)vTaskDelay(pdMS_TO_TICKS(50));
 if(rc||test_ack!=0){logf_("PIXEL_TEST brightness command unacknowledged; aborted");test_active=busy=false;vTaskDelete(NULL);return;}
 for(unsigned i=0;i<count&&!test_stop&&conn==current;i++){
  unsigned hue=i*360/count,ix=i+base;
  uint8_t pkt[]={0xbc,4,6,hue>>8,hue&255,3,0xe8,endian?ix&255:ix>>8,endian?ix>>8:ix&255,0x55};
  test_ack=-1;logf_("PIXEL target=%u index=%u hue=%u",i,ix,hue);logbytes("PIXEL_TX",control,pkt,sizeof pkt);
  rc=ble_gattc_write_flat(current,control,pkt,sizeof pkt,test_write_cb,NULL);
  for(unsigned wait=0;!rc&&test_ack==-1&&wait<40&&conn==current;wait++)vTaskDelay(pdMS_TO_TICKS(50));
  if(rc||test_ack!=0){logf_("PIXEL_TEST halted rc=%d ack=%d",rc,test_ack);test_stop=true;break;}
  vTaskDelay(pdMS_TO_TICKS(220));
 }
 logf_("PIXEL_TEST %s; visual verification required",test_stop||conn!=current?"stopped":"sequence sent (not proof of addressing)");
 test_active=busy=false;vTaskDelete(NULL);
}
static bool count_write(uint16_t current,const uint8_t *pkt,unsigned len){
 test_ack=-1;logbytes("COUNT_TX",control,pkt,len);
 int rc=ble_gattc_write_flat(current,control,pkt,len,test_write_cb,NULL);
 for(unsigned t=0;!rc&&test_ack==-1&&t<60&&conn==current;t++)vTaskDelay(pdMS_TO_TICKS(50));
 if(rc||test_ack!=0){logf_("COUNT write failed rc=%d ack=%d",rc,test_ack);return false;}
 return conn==current;
}
static void count_task(void *arg){
 uint16_t current=conn;unsigned i=0,repeat=0;
 const char *why="stopped";
 uint8_t dim[]={0xbc,8,1,20,0x55};
 logf_("COUNT start base=%u endian=%s max=%u dwell=%u; hypothetical index only",test_base,test_endian?"LE":"BE",test_count,count_delay);
 if(!count_write(current,dim,sizeof dim)){why="brightness write failed";goto done;}
 while(i<test_count&&!test_stop&&conn==current){
  unsigned ix=i+test_base,hue=((i+repeat)%2)?120:0;
  uint8_t pkt[]={0xbc,4,6,hue>>8,hue&255,3,0xe8,test_endian?ix&255:ix>>8,test_endian?ix>>8:ix&255,0x55};
  count_index=ix;count_answer=0;
  logf_("COUNT probe index=%u hue=%u attempt=%u",ix,hue,repeat+1);
  if(!count_write(current,pkt,sizeof pkt)){why="write failed";break;}
  if(test_stop||conn!=current)break;
  if(!repeat)count_attempted=i+1;
  if(count_delay){
   for(unsigned t=0;t<count_delay/50&&!test_stop&&conn==current;t++)vTaskDelay(pdMS_TO_TICKS(50));
   if(!test_stop)i++;
   continue;
  }
  count_ticket++;count_wait=true;
  for(unsigned t=0;t<2400&&!count_answer&&!test_stop&&conn==current;t++)vTaskDelay(pdMS_TO_TICKS(50));
  count_wait=false;
  if(test_stop||conn!=current)break;
  unsigned answer=count_answer;
  if(!answer){why="observation timed out";break;}
  logf_("COUNT observation index=%u result=%s",ix,answer==1?"new physical pixel":answer==2?"no new pixel":answer==3?"repeat": "whole strip or repeated pixel");
  if(answer==4){why="not independent addressing";break;}
  if(answer==3){repeat++;continue;}
  if(answer==1){count_confirmed++;if(!count_gap&&count_misses==0)count_prefix++;else count_gap=true;count_misses=0;}
  else{count_misses++;if(count_misses>=3){why="three consecutive misses";break;}}
  i++;repeat=0;
 }
 if(i>=test_count)why="probe limit reached";
 done:
 count_wait=false;
 logf_("COUNT end reason=%s attempted=%u distinct-confirmed=%u contiguous-prefix=%u consecutive-misses=%u gap=%u mode=%s; physical count requires visual verification",why,count_attempted,count_confirmed,count_prefix,count_misses,count_gap,count_delay?"auto-unverified":"guided");
 count_mode=false;test_active=busy=false;vTaskDelete(NULL);
}
static void rgb_hs(const uint8_t rgb[3],unsigned *h,unsigned *sat,unsigned *level){
 int r=rgb[0],g=rgb[1],b=rgb[2];int max=r>g?r:g;if(b>max)max=b;int min=r<g?r:g;if(b<min)min=b;int d=max-min, hue=0;
 if(d){if(max==r)hue=60*(g-b)/d;else if(max==g)hue=120+60*(b-r)/d;else hue=240+60*(r-g)/d;if(hue<0)hue+=360;}
 *h=(unsigned)hue;*sat=max?(unsigned)(1000*d/max):0;*level=(unsigned)(max*25/255);
}
static int sync_cb_write(uint16_t c,const struct ble_gatt_error *e,struct ble_gatt_attr *a,void *arg){
 if(c==conn){if(e->status){sync_errors++;sync_invalidate=true;}else sync_frames++;busy=false;}return 0;
}
static void lighting_task(void *arg){
 unsigned last_h=999,last_s=9999,last_v=999;bool was_enabled=false,last_was_color=false;uint16_t seen=NONE;
 int64_t last_tx=0,last_wifi=0;
 while(1){
  int64_t t=now_ms();
  if(sta_configured&&!sta_online&&t-last_wifi>6000){last_wifi=t;esp_wifi_connect();}
  if(sync_invalidate||!sync_enabled||conn!=seen||!ready){sync_invalidate=false;last_h=999;last_s=9999;last_v=999;seen=conn;was_enabled=false;}
  if(sync_enabled&&ready&&conn!=NONE&&control&&!busy&&!test_active&&t-last_tx>=180){
   uint8_t rgb[3];unsigned w;int64_t at,wt;
   xSemaphoreTake(sync_lock,portMAX_DELAY);memcpy(rgb,ambient_rgb,3);at=ambient_at;w=wanted_level;wt=wanted_at;xSemaphoreGive(sync_lock);
   bool wanted=w&&t-wt<2500,valid=at&&t-at<3000;
   if(wanted){bool red=(t/650)%2;rgb[0]=red?150:0;rgb[1]=0;rgb[2]=red?0:150;}
   else if(!valid){rgb[0]=rgb[1]=rgb[2]=0;}
   unsigned h,sat,v;rgb_hs(rgb,&h,&sat,&v);
   uint8_t pkt[10]={0xbc,4,6,h>>8,h&255,sat>>8,sat&255,0,0,0x55};unsigned len=10;
   if(!was_enabled||(last_v!=v&&(last_was_color||v==0||(h==last_h&&sat==last_s)))){uint8_t dim[]={0xbc,8,1,v,0x55};memcpy(pkt,dim,sizeof dim);len=5;}
   else if(h==last_h&&sat==last_s){vTaskDelay(pdMS_TO_TICKS(40));continue;}
   busy=true;int rc=ble_gattc_write_flat(conn,control,pkt,len,sync_cb_write,NULL);last_tx=t;
   if(rc){busy=false;sync_errors++;}else {was_enabled=true;if(len==5){last_v=v;last_was_color=false;}else{last_h=h;last_s=sat;last_was_color=true;}}
  }
  vTaskDelay(pdMS_TO_TICKS(40));
 }
}
static void fingerprint(void){
 uint8_t ver=0;uint16_t m=0,s=0;
 if(!ble_gap_read_rem_ver_info){logf_("Remote-version API not exported by SDK");return;}
 int rc=ble_gap_read_rem_ver_info(conn,&ver,&m,&s);
 if(rc)logf_("Remote version not ready rc=%d; retry in a few seconds",rc);
 else logf_("REMOTE version=0x%02X manufacturer=0x%04X subversion=0x%04X%s",ver,m,s,m==0x0504?" (PhyPlus company ID)":"");
}
static void discover_services(void){
 if(ble_gattc_disc_all_svcs(conn,svc_cb,NULL)){busy=false;logf_("Service discovery could not start");}
}
static int initial_mtu_cb(uint16_t c,const struct ble_gatt_error *e,uint16_t value,void *arg){
 if(c!=conn)return 0;
 if(!e->status)mtu=value;
 logf_("Initial MTU status=%d value=%u",e->status,value);discover_services();return 0;
}
static int gap(struct ble_gap_event *e,void *arg){
 switch(e->type){
 case BLE_GAP_EVENT_DISC:{
  if(memcmp(e->disc.addr.val,target,6))break;
  peer=e->disc.addr;logf_("TARGET FF:24:03:18:43:CB type=%u RSSI=%d",peer.type,e->disc.rssi);
  logbytes("ADV",0,e->disc.data,e->disc.length_data);
  if(connecting && auto_connect){ble_gap_disc_cancel();scanning=false;int rc=ble_gap_connect(own_type,&peer,12000,NULL,gap,NULL);if(rc){connecting=false;logf_("Connect start rc=%d",rc);}}
  break;}
 case BLE_GAP_EVENT_DISC_COMPLETE:scanning=false;if(conn==NONE && connecting){connecting=false;logf_("Scan ended; target not connected");}break;
 case BLE_GAP_EVENT_CONNECT:
  connecting=false;scanning=false;
  if(e->connect.status){logf_("Connection failed %d",e->connect.status);break;}
  conn=e->connect.conn_handle;if(!auto_connect){ble_gap_terminate(conn,0x13);break;}ns=nc=nd=0;control=notify=ota_cmd=ota_rsp=0;ota_info_pending=false;mtu=23;ready=false;fingerprinted=false;busy=true;logf_("Connected handle=%u",conn);struct ble_gap_conn_desc d;if(!ble_gap_conn_find(conn,&d))logf_("LINK interval_units=%u latency=%u timeout_units=%u encrypted=%u bonded=%u",d.conn_itvl,d.conn_latency,d.supervision_timeout,d.sec_state.encrypted,d.sec_state.bonded);
  if(ble_gattc_exchange_mtu(conn,initial_mtu_cb,NULL))discover_services();
  break;
 case BLE_GAP_EVENT_DISCONNECT:logf_("Disconnected reason=%d",e->disconnect.reason);conn=NONE;ota_info_pending=false;test_stop=true;ready=busy=connecting=scanning=false;break;
 case BLE_GAP_EVENT_MTU:mtu=e->mtu.value;logf_("MTU=%u",mtu);break;
 case BLE_GAP_EVENT_NOTIFY_RX:
  mbuflog("NOTIFY",e->notify_rx.attr_handle,e->notify_rx.om);
  if(ota_info_pending&&e->notify_rx.attr_handle==ota_rsp){
   ota_info_pending=false;uint8_t b[20]={0};unsigned n=OS_MBUF_PKTLEN(e->notify_rx.om);
   if(n>=1&&n<=sizeof b&&!os_mbuf_copydata(e->notify_rx.om,0,n,b)){
    if(b[0]==0&&n>=8){
     char version[14]={0};unsigned k=n-7;if(k>13)k=13;
     for(unsigned j=0;j<k&&b[7+j];j++){uint8_t v=b[7+j];version[j]=(v>=32&&v<127)?v:'?';}
     logf_("OTA_INFO status=0 addr-bytes=%02X:%02X:%02X:%02X:%02X:%02X boot-version=%s",b[1],b[2],b[3],b[4],b[5],b[6],version);
    }else logf_("OTA_INFO response status=%u len=%u (raw above)",b[0],n);
   }
  }break;
 default:logf_("GAP event=%d",e->type);break;
 }return 0;
}
static void sync_cb(void){if(!ble_hs_id_infer_auto(0,&own_type)){synced=true;logf_("BLE host ready");}}
static void host_task(void *p){nimble_port_run();nimble_port_freertos_deinit();}
static int start_scan(void){
 if(!synced || conn!=NONE || scanning || connecting)return -1;
 struct ble_gap_disc_params p={.passive=0,.filter_duplicates=1,.itvl=0x60,.window=0x30};
 logf_("SCAN start target=FF:24:03:18:43:CB duration_ms=10000");connecting=scanning=true;int rc=ble_gap_disc(own_type,10000,&p,gap,NULL);if(rc)connecting=scanning=false;return rc;
}
static void reconnect_task(void *p){
 while(1){if(!test_active && auto_connect && synced && conn==NONE && !scanning && !connecting)start_scan();
 if(conn!=NONE && ready && !busy && !fingerprinted){fingerprinted=true;fingerprint();int8_t rssi;if(!ble_gap_conn_rssi(conn,&rssi))logf_("LINK RSSI=%d dBm",rssi);}
 vTaskDelay(pdMS_TO_TICKS(4000));}
}
static int mtu_cb(uint16_t c,const struct ble_gatt_error *e,uint16_t value,void *arg){if(!e->status)mtu=value;logf_("MTU result=%d value=%u",e->status,value);busy=false;return 0;}
static esp_err_t fail(httpd_req_t *r,const char *s){return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,s);}
static esp_err_t index_get(httpd_req_t *r){if(!ap_request(r))return denied(r);httpd_resp_set_type(r,"text/html");return httpd_resp_sendstr(r,index_html_start);}
static esp_err_t logs_get(httpd_req_t *r){if(!ap_request(r))return denied(r);
 char query[64],value[32];uint64_t requested=0;
 if(httpd_req_get_url_query_str(r,query,sizeof query)==ESP_OK && httpd_query_key_value(query,"from",value,sizeof value)==ESP_OK)requested=strtoull(value,NULL,10);
 char *copy=malloc(4096);if(!copy)return ESP_FAIL;
 xSemaphoreTake(lock,portMAX_DELAY);uint64_t start=requested;if(start<oldest||start>total)start=oldest;
 size_t n=total-start>4096?4096:total-start;for(size_t i=0;i<n;i++)copy[i]=history[(start+i)%CAPACITY];
 uint64_t end=total;xSemaphoreGive(lock);
 char v[40];snprintf(v,sizeof v,"%" PRIu64,start);httpd_resp_set_hdr(r,"X-Log-Start",v);
 char v2[40];snprintf(v2,sizeof v,"%" PRIu64,start+n);httpd_resp_set_hdr(r,"X-Log-Next",v2);
 char v3[40];snprintf(v3,sizeof v,"%" PRIu64,end);httpd_resp_set_hdr(r,"X-Log-End",v3);
 httpd_resp_set_type(r,"text/plain");esp_err_t res=httpd_resp_send(r,copy,n);free(copy);return res;
}
static esp_err_t boot_get(httpd_req_t *r){if(!ap_request(r))return denied(r);char *copy=malloc(sizeof startup);if(!copy)return ESP_FAIL;xSemaphoreTake(lock,portMAX_DELAY);memcpy(copy,startup,startup_used+1);xSemaphoreGive(lock);httpd_resp_set_type(r,"text/plain");esp_err_t e=httpd_resp_sendstr(r,copy);free(copy);return e;}
static const esp_partition_t *previous(void){
 const esp_partition_t *p=esp_ota_get_next_update_partition(NULL);esp_app_desc_t d;
 if(p && esp_ota_get_partition_description(p,&d)==ESP_OK && !strcmp(d.project_name,"OpenSwitchPad") && !strncmp(d.version,"pishock-ota-",12)){return p;}
 return NULL;
}
static esp_err_t status_get(httpd_req_t *r){if(!ap_request(r))return denied(r);
 char b[768];snprintf(b,sizeof b,"{\"connected\":%s,\"ready\":%s,\"busy\":%s,\"mtu\":%u,\"control\":%u,\"notify\":%u,\"rollback\":%s,\"testing\":%s,\"heap\":%u,\"counting\":%s,\"countWait\":%s,\"countIndex\":%u,\"countTicket\":%u,\"countConfirmed\":%u,\"countPrefix\":%u,\"countMisses\":%u,\"countAttempted\":%u,\"countGap\":%s,\"otaInfo\":%s}",conn!=NONE?"true":"false",ready?"true":"false",busy||scanning||connecting?"true":"false",mtu,control,notify,previous()?"true":"false",test_active?"true":"false",(unsigned)esp_get_free_heap_size(),count_mode?"true":"false",count_wait?"true":"false",count_index,count_ticket,count_confirmed,count_prefix,count_misses,count_attempted,count_gap?"true":"false",ota_cmd&&ota_rsp?"true":"false");
 httpd_resp_set_type(r,"application/json");return httpd_resp_sendstr(r,b);
}
static bool marker(httpd_req_t *r){char v[8];return ap_request(r)&&httpd_req_get_hdr_value_str(r,"X-MRLab",v,sizeof v)==ESP_OK && !strcmp(v,"1");}
static int receive(httpd_req_t *r,char *b,size_t cap){if(r->content_len>=cap)return -1;int n=0;while(n<r->content_len){int k=httpd_req_recv(r,b+n,r->content_len-n);if(k<=0)return -1;n+=k;}b[n]=0;return n;}
static int hexval(char c){if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;if(c>='A'&&c<='F')return c-'A'+10;return -1;}
static int hexparse(const char *p,uint8_t *b,size_t max){int hi=-1;size_t n=0;for(;*p;p++){if(*p==' '||*p=='-'||*p=='\n'||*p=='\r')continue;int x=hexval(*p);if(x<0)return -1;if(hi<0)hi=x;else{if(n>=max)return -1;b[n++]=hi*16+x;hi=-1;}}return hi<0?(int)n:-1;}
static esp_err_t action(httpd_req_t *r){
 if(!marker(r)){return fail(r,"Missing management header");}
 char b[540];if(receive(r,b,sizeof b)<0)return fail(r,"Invalid body");int rc=0;
 if(!strncmp(b,"wifi\n",5)){
  char *ssid=b+5,*pass=strchr(ssid,'\n');if(!pass)return fail(r,"Invalid network");
  *pass++=0;size_t sl=strlen(ssid),pl=strlen(pass);if(!sl||sl>32||pl>63||(pl&&pl<8))return fail(r,"Invalid Wi-Fi credentials");
  nvs_handle_t nv;if(nvs_open("mrstarsync",NVS_READWRITE,&nv)!=ESP_OK)return fail(r,"NVS unavailable");
  esp_err_t e=nvs_set_str(nv,"ssid",ssid);if(e==ESP_OK)e=nvs_set_str(nv,"pass",pass);if(e==ESP_OK)e=nvs_commit(nv);nvs_close(nv);
  if(e!=ESP_OK)return fail(r,"Could not store network");
  configure_station(ssid,pass);memset(pass,0,pl);return httpd_resp_sendstr(r,"Connecting; setup AP remains available");
 }else if(!strcmp(b,"syncstart")){if(test_active)return fail(r,"Stop pixel test first");xSemaphoreTake(sync_lock,portMAX_DELAY);ambient_at=wanted_at=0;wanted_level=0;xSemaphoreGive(sync_lock);sync_enabled=true;}
 else if(!strcmp(b,"syncstop")){sync_enabled=false;}
 else if(!strcmp(b,"connect")){auto_connect=true;if(conn==NONE && !scanning && !connecting)rc=start_scan();}
 else if(!strcmp(b,"disconnect")){auto_connect=false;if(conn!=NONE)rc=ble_gap_terminate(conn,0x13);else if(scanning){connecting=false;rc=ble_gap_disc_cancel();scanning=false;}else if(connecting){rc=ble_gap_conn_cancel();connecting=false;}}
 else if(!strcmp(b,"clear")){xSemaphoreTake(lock,portMAX_DELAY);oldest=total;startup_used=0;startup[0]=0;xSemaphoreGive(lock);}
 else if(!strcmp(b,"stoptest")){test_stop=true;logf_("PIXEL_TEST stop requested");}
 else if(!strncmp(b,"countanswer ",12)){
  unsigned ticket,a;char extra;
  if(sscanf(b+12,"%u %u %c",&ticket,&a,&extra)!=2||a<1||a>4||!count_mode||!count_wait||count_answer||ticket!=count_ticket)return fail(r,"Wait for the current pixel");
  count_answer=a;
 }
 else if(!strncmp(b,"observe ",8)){logf_("USER_OBSERVATION %.240s",b+8);}
 else {
 if(sync_enabled)return fail(r,"Stop lighting sync before manual BLE commands");
 if(conn==NONE||!ready||busy)return fail(r,"Connect and wait for discovery");
 if(!strncmp(b,"count ",6)){
  unsigned n,base,endian,delay;char extra;
  if(sscanf(b+6,"%u %u %u %u %c",&n,&base,&endian,&delay,&extra)!=4||n<2||n>240||base>1||endian>1||(delay&&(delay<500||delay>5000||delay%50))||!control)return fail(r,"Invalid counter configuration");
  test_count=n;test_base=base;test_endian=endian;count_delay=delay;
  count_index=base;count_confirmed=count_prefix=count_misses=count_attempted=count_answer=0;
  count_gap=count_wait=test_stop=false;count_mode=test_active=busy=true;
  if(xTaskCreate(count_task,"count",4096,NULL,4,NULL)!=pdPASS){count_mode=test_active=busy=false;return fail(r,"Not enough heap");}
 }else if(!strcmp(b,"otainfo")){
  if(!ota_cmd||!ota_rsp)return fail(r,"PhyPlus OTA application profile not discovered");
  uint8_t info=2;ota_info_pending=true;busy=true;logbytes("OTA_INFO_TX",ota_cmd,&info,1);
  rc=ble_gattc_write_flat(conn,ota_cmd,&info,1,write_cb,NULL);
  if(rc)ota_info_pending=false;
 }else if(!strncmp(b,"pixel ",6)){
  unsigned n,base,endian;char extra;
  if(sscanf(b+6,"%u %u %u %c",&n,&base,&endian,&extra)!=3||n<2||n>120||base>1||endian>1||!control)return fail(r,"Invalid test configuration");
  test_count=n;test_base=base;test_endian=endian;test_stop=false;busy=test_active=true;
  if(xTaskCreate(pixel_task,"pixel",3072,NULL,4,NULL)!=pdPASS){busy=test_active=false;return fail(r,"Not enough heap");}
 }else if(!strcmp(b,"version"))fingerprint();
 else if(!strcmp(b,"mtu")){busy=true;rc=ble_gattc_exchange_mtu(conn,mtu_cb,NULL);}
 else if(!strncmp(b,"read ",5)){unsigned h; if(sscanf(b+5,"%x",&h)!=1||!h||h>65535)return fail(r,"Invalid handle");busy=true;rc=ble_gattc_read(conn,h,read_cb,NULL);}
 else if(!strncmp(b,"subscribe ",10)){unsigned h;if(sscanf(b+10,"%x",&h)!=1)return fail(r,"Invalid value handle");uint16_t d=0;for(unsigned i=0;i<nc;i++)if(chrs[i].chr.val_handle==h)d=chrs[i].cccd;if(!d)return fail(r,"No discovered CCCD");uint8_t on[2]={1,0};busy=true;rc=ble_gattc_write_flat(conn,d,on,2,write_cb,NULL);logf_("Subscribe value=%04X CCCD=%04X",h,d);}
 else if(!strncmp(b,"send ",5)){uint8_t data[256];int n=hexparse(b+5,data,sizeof data);if(!control||n<4||n>mtu-3||data[0]!=0xbc||data[n-1]!=0x55||data[2]!=n-4)return fail(r,"Require BC opcode length payload 55, within MTU");logbytes("TX",control,data,n);busy=true;rc=ble_gattc_write_flat(conn,control,data,n,write_cb,NULL);}
 else return fail(r,"Unknown action");
 }
 if(rc){busy=false;logf_("Operation start error=%d",rc);return fail(r,"BLE rejected request; see log");}return httpd_resp_sendstr(r,"OK");
}
static esp_err_t sync_status(httpd_req_t *r){
 if(!ap_request(r))return denied(r);
 esp_netif_ip_info_t i={0};if(sta_online&&sta_netif)esp_netif_get_ip_info(sta_netif,&i);
 char b[256];snprintf(b,sizeof b,"{\"enabled\":%s,\"online\":%s,\"ip\":\"" IPSTR "\",\"token\":\"%s\",\"writes\":%u,\"errors\":%u}",sync_enabled?"true":"false",sta_online?"true":"false",IP2STR(&i.ip),sync_token,sync_frames,sync_errors);
 httpd_resp_set_type(r,"application/json");return httpd_resp_sendstr(r,b);
}
static esp_err_t sync_post(httpd_req_t *r){
 char token[40];if(!sync_token[0]||httpd_req_get_hdr_value_str(r,"X-MRSync",token,sizeof token)!=ESP_OK||strcmp(token,sync_token))return httpd_resp_send_err(r,HTTPD_403_FORBIDDEN,"Invalid sync token");
 if(!sync_enabled)return fail(r,"Enable sync in setup dashboard");
 char b[80],extra;unsigned red,green,blue,w;int n=receive(r,b,sizeof b);if(n<0)return fail(r,"Invalid body");
 if(sscanf(b,"rgb %u %u %u %c",&red,&green,&blue,&extra)==3&&red<256&&green<256&&blue<256){
  xSemaphoreTake(sync_lock,portMAX_DELAY);ambient_rgb[0]=red;ambient_rgb[1]=green;ambient_rgb[2]=blue;ambient_at=now_ms();xSemaphoreGive(sync_lock);
 }else if(sscanf(b,"wanted %u %c",&w,&extra)==1&&w<=5){
  xSemaphoreTake(sync_lock,portMAX_DELAY);wanted_level=w;wanted_at=now_ms();xSemaphoreGive(sync_lock);
 }else return fail(r,"Use rgb R G B or wanted 0..5");
 return httpd_resp_sendstr(r,"queued");
}
static void restart_task(void *p){vTaskDelay(pdMS_TO_TICKS(800));esp_restart();}
static esp_err_t rollback(httpd_req_t *r){
 if(!marker(r)){return fail(r,"Missing management header");}
 const esp_partition_t *p=previous();if(!p)return fail(r,"No compatible previous image");
 esp_err_t e=esp_ota_set_boot_partition(p);if(e!=ESP_OK)return fail(r,esp_err_to_name(e));httpd_resp_sendstr(r,"Rebooting to previous firmware");xTaskCreate(restart_task,"restart",2048,NULL,5,NULL);return ESP_OK;
}
void app_main(void){
 lock=xSemaphoreCreateMutex();sync_lock=xSemaphoreCreateMutex();if(!lock||!sync_lock){return;}
 hci_queue=xQueueCreate(32,sizeof(hci_record));if(hci_queue)xTaskCreate(hci_task,"hci",3072,NULL,3,NULL);
 esp_err_t n=nvs_flash_init();if(n!=ESP_OK){logf_("NVS init failed; will not erase PadPatch data: %s",esp_err_to_name(n));return;}
 ESP_ERROR_CHECK(esp_netif_init());ESP_ERROR_CHECK(esp_event_loop_create_default());esp_netif_create_default_wifi_ap();sta_netif=esp_netif_create_default_wifi_sta();
 ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,wifi_event,NULL));ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,IP_EVENT_STA_GOT_IP,wifi_event,NULL));
 wifi_init_config_t w=WIFI_INIT_CONFIG_DEFAULT();ESP_ERROR_CHECK(esp_wifi_init(&w));ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
 wifi_config_t ap={.ap={.ssid="MRStar-Lab",.password="MRStarLab2026",.channel=1,.max_connection=1,.authmode=WIFI_AUTH_WPA2_PSK}};
 ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP,&ap));ESP_ERROR_CHECK(esp_wifi_start());load_station();
 httpd_config_t h=HTTPD_DEFAULT_CONFIG();h.max_uri_handlers=10;h.stack_size=8192;httpd_handle_t server=NULL;
 ESP_ERROR_CHECK(httpd_start(&server,&h));
 httpd_uri_t routes[]={{.uri="/",.method=HTTP_GET,.handler=index_get},{.uri="/logs",.method=HTTP_GET,.handler=logs_get},{.uri="/boot",.method=HTTP_GET,.handler=boot_get},{.uri="/status",.method=HTTP_GET,.handler=status_get},{.uri="/action",.method=HTTP_POST,.handler=action},{.uri="/rollback",.method=HTTP_POST,.handler=rollback},{.uri="/sync-status",.method=HTTP_GET,.handler=sync_status},{.uri="/sync",.method=HTTP_POST,.handler=sync_post}};
 for(unsigned i=0;i<sizeof routes/sizeof routes[0];i++)ESP_ERROR_CHECK(httpd_register_uri_handler(server,&routes[i]));
 const esp_partition_t *run=esp_ota_get_running_partition();esp_ota_img_states_t state;if(esp_ota_get_state_partition(run,&state)==ESP_OK && state==ESP_OTA_IMG_PENDING_VERIFY)esp_ota_mark_app_valid_cancel_rollback();
 logf_("MRStar Sync v0.4 started, previous slot %s; HCI queue=%s; free heap=%u",previous()?"available":"not available",hci_queue?"enabled":"unavailable",(unsigned)esp_get_free_heap_size());
 int rc=nimble_port_init();if(rc){logf_("NimBLE init failed %d; rollback still available",rc);return;}
 ble_hs_cfg.sync_cb=sync_cb;ble_att_set_preferred_mtu(247);nimble_port_freertos_init(host_task);xTaskCreate(reconnect_task,"reconnect",3072,NULL,4,NULL);xTaskCreate(lighting_task,"lighting",3072,NULL,4,NULL);
}

