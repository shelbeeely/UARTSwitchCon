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
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_uuid.h"
#include "os/os_mbuf.h"

#define MAX_SVC 16
#define MAX_CHR 48
#define NONE 0xffff
static SemaphoreHandle_t lock;
static char history[16384];
static size_t used;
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

static void logf_(const char *fmt, ...){
 char msg[300]; va_list ap; va_start(ap,fmt); vsnprintf(msg,sizeof msg,fmt,ap); va_end(ap);
 xSemaphoreTake(lock,portMAX_DELAY);
 char line[360]; int n=snprintf(line,sizeof line,"[%lld ms] %s\n",(long long)(esp_timer_get_time()/1000),msg);
 if(n>0){size_t len=strlen(line);if(used+len>=sizeof history){size_t drop=used/2;while(drop<used && history[drop]!='\n')drop++;if(drop<used)drop++;memmove(history,history+drop,used-drop);used-=drop;}memcpy(history+used,line,len);used+=len;history[used]=0;}
 xSemaphoreGive(lock); ESP_LOGI("MRLab","%s",msg);
}
static void logbytes(const char *label,uint16_t h,const uint8_t *b,size_t len){
 char hex[210]={0}; size_t lim=len>64?64:len;for(size_t i=0;i<lim;i++)snprintf(hex+i*3,sizeof hex-i*3,"%02X ",b[i]);logf_("%s h=%04X len=%u %s%s",label,h,(unsigned)len,hex,len>64?"...":"");
}
static void mbuflog(const char *label,uint16_t h,struct os_mbuf *om){
 uint8_t b[64]; uint16_t n=OS_MBUF_PKTLEN(om), k=n>64?64:n; if(os_mbuf_copydata(om,0,k,b)==0)logbytes(label,h,b,k);
}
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
 if(e->status==0 && d){char u[BLE_UUID_STR_LEN];ble_uuid_to_str(&d->uuid.u,u);logf_("DESC %s h=%04X parent=%04X",u,d->handle,chr_val);if(d->uuid.u.type==BLE_UUID_TYPE_16 && d->uuid.u16.value==0x2902)chrs[ci].cccd=d->handle;return 0;}
 if(e->status!=BLE_HS_EDONE){logf_("Descriptor error %d",e->status);}
 ci++;desc_next();return 0;
}
static void desc_next(void){
 while(ci<nc){uint16_t start=chrs[ci].chr.val_handle,end=svcs[chrs[ci].svc].end_handle;
 if(ci+1<nc && chrs[ci+1].svc==chrs[ci].svc)end=chrs[ci+1].chr.def_handle-1;
 if(end>start){int rc=ble_gattc_disc_all_dscs(conn,start,end,dsc_cb,NULL);if(!rc)return;logf_("disc desc rc=%d",rc);}ci++;}
 busy=false;ready=true;logf_("Discovery complete. FFF3=%04X FFF4=%04X",control,notify);
}
static int read_cb(uint16_t c,const struct ble_gatt_error *e,struct ble_gatt_attr *a,void *arg){
 if(e->status==0 && a && a->om)mbuflog("READ",a->handle,a->om);else logf_("Read result %d",e->status);busy=false;return 0;
}
static int write_cb(uint16_t c,const struct ble_gatt_error *e,struct ble_gatt_attr *a,void *arg){
 logf_("Write acknowledgement status=%d",e->status);busy=false;return 0;
}
static void fingerprint(void){
 uint8_t ver=0;uint16_t m=0,s=0;
 if(!ble_gap_read_rem_ver_info){logf_("Remote-version API not exported by SDK");return;}
 int rc=ble_gap_read_rem_ver_info(conn,&ver,&m,&s);
 if(rc)logf_("Remote version not ready rc=%d; retry in a few seconds",rc);
 else logf_("REMOTE version=0x%02X manufacturer=0x%04X subversion=0x%04X%s",ver,m,s,m==0x0504?" (PhyPlus company ID)":"");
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
  conn=e->connect.conn_handle;if(!auto_connect){ble_gap_terminate(conn,0x13);break;}ns=nc=0;control=notify=0;mtu=23;ready=false;fingerprinted=false;busy=true;logf_("Connected handle=%u",conn);
  if(ble_gattc_disc_all_svcs(conn,svc_cb,NULL)){busy=false;logf_("Service discovery could not start");}
  break;
 case BLE_GAP_EVENT_DISCONNECT:logf_("Disconnected reason=%d",e->disconnect.reason);conn=NONE;ready=busy=connecting=scanning=false;break;
 case BLE_GAP_EVENT_MTU:mtu=e->mtu.value;logf_("MTU=%u",mtu);break;
 case BLE_GAP_EVENT_NOTIFY_RX:mbuflog("NOTIFY",e->notify_rx.attr_handle,e->notify_rx.om);break;
 default:break;
 }return 0;
}
static void sync_cb(void){if(!ble_hs_id_infer_auto(0,&own_type)){synced=true;logf_("BLE host ready");}}
static void host_task(void *p){nimble_port_run();nimble_port_freertos_deinit();}
static int start_scan(void){
 if(!synced || conn!=NONE || scanning || connecting)return -1;
 struct ble_gap_disc_params p={.passive=0,.filter_duplicates=1,.itvl=0x60,.window=0x30};
 connecting=scanning=true;int rc=ble_gap_disc(own_type,10000,&p,gap,NULL);if(rc)connecting=scanning=false;return rc;
}
static void reconnect_task(void *p){
 while(1){if(auto_connect && synced && conn==NONE && !scanning && !connecting)start_scan();
 if(conn!=NONE && ready && !busy && !fingerprinted){fingerprinted=true;fingerprint();}
 vTaskDelay(pdMS_TO_TICKS(4000));}
}
static int mtu_cb(uint16_t c,const struct ble_gatt_error *e,uint16_t value,void *arg){if(!e->status)mtu=value;logf_("MTU result=%d value=%u",e->status,value);busy=false;return 0;}
static esp_err_t fail(httpd_req_t *r,const char *s){return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,s);}
static esp_err_t index_get(httpd_req_t *r){httpd_resp_set_type(r,"text/html");return httpd_resp_sendstr(r,index_html_start);}
static esp_err_t logs_get(httpd_req_t *r){httpd_resp_set_type(r,"text/plain");char *copy=malloc(sizeof history);if(!copy)return ESP_FAIL;xSemaphoreTake(lock,portMAX_DELAY);memcpy(copy,history,used+1);xSemaphoreGive(lock);esp_err_t res=httpd_resp_sendstr(r,copy);free(copy);return res;}
static const esp_partition_t *previous(void){
 const esp_partition_t *p=esp_ota_get_next_update_partition(NULL);esp_app_desc_t d;
 if(p && esp_ota_get_partition_description(p,&d)==ESP_OK && !strcmp(d.project_name,"OpenSwitchPad") && !strncmp(d.version,"pishock-ota-",12)){return p;}
 return NULL;
}
static esp_err_t status_get(httpd_req_t *r){
 char b[240];snprintf(b,sizeof b,"{\"connected\":%s,\"ready\":%s,\"busy\":%s,\"mtu\":%u,\"control\":%u,\"notify\":%u,\"rollback\":%s}",conn!=NONE?"true":"false",ready?"true":"false",busy||scanning||connecting?"true":"false",mtu,control,notify,previous()?"true":"false");
 httpd_resp_set_type(r,"application/json");return httpd_resp_sendstr(r,b);
}
static bool marker(httpd_req_t *r){char v[8];return httpd_req_get_hdr_value_str(r,"X-MRLab",v,sizeof v)==ESP_OK && !strcmp(v,"1");}
static int receive(httpd_req_t *r,char *b,size_t cap){if(r->content_len>=cap)return -1;int n=0;while(n<r->content_len){int k=httpd_req_recv(r,b+n,r->content_len-n);if(k<=0)return -1;n+=k;}b[n]=0;return n;}
static int hexval(char c){if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;if(c>='A'&&c<='F')return c-'A'+10;return -1;}
static int hexparse(const char *p,uint8_t *b,size_t max){int hi=-1;size_t n=0;for(;*p;p++){if(*p==' '||*p=='-'||*p=='\n'||*p=='\r')continue;int x=hexval(*p);if(x<0)return -1;if(hi<0)hi=x;else{if(n>=max)return -1;b[n++]=hi*16+x;hi=-1;}}return hi<0?(int)n:-1;}
static esp_err_t action(httpd_req_t *r){
 if(!marker(r)){return fail(r,"Missing management header");}
 char b[540];if(receive(r,b,sizeof b)<0)return fail(r,"Invalid body");int rc=0;
 if(!strcmp(b,"connect")){auto_connect=true;if(conn==NONE && !scanning && !connecting)rc=start_scan();}
 else if(!strcmp(b,"disconnect")){auto_connect=false;if(conn!=NONE)rc=ble_gap_terminate(conn,0x13);else if(scanning){connecting=false;rc=ble_gap_disc_cancel();scanning=false;}else if(connecting){rc=ble_gap_conn_cancel();connecting=false;}}
 else if(!strcmp(b,"clear")){xSemaphoreTake(lock,portMAX_DELAY);used=0;history[0]=0;xSemaphoreGive(lock);}
 else {
 if(conn==NONE||!ready||busy)return fail(r,"Connect and wait for discovery");
 if(!strcmp(b,"version"))fingerprint();
 else if(!strcmp(b,"mtu")){busy=true;rc=ble_gattc_exchange_mtu(conn,mtu_cb,NULL);}
 else if(!strncmp(b,"read ",5)){unsigned h; if(sscanf(b+5,"%x",&h)!=1||!h||h>65535)return fail(r,"Invalid handle");busy=true;rc=ble_gattc_read(conn,h,read_cb,NULL);}
 else if(!strncmp(b,"subscribe ",10)){unsigned h;if(sscanf(b+10,"%x",&h)!=1)return fail(r,"Invalid value handle");uint16_t d=0;for(unsigned i=0;i<nc;i++)if(chrs[i].chr.val_handle==h)d=chrs[i].cccd;if(!d)return fail(r,"No discovered CCCD");uint8_t on[2]={1,0};busy=true;rc=ble_gattc_write_flat(conn,d,on,2,write_cb,NULL);logf_("Subscribe value=%04X CCCD=%04X",h,d);}
 else if(!strncmp(b,"send ",5)){uint8_t data[256];int n=hexparse(b+5,data,sizeof data);if(!control||n<4||n>mtu-3||data[0]!=0xbc||data[n-1]!=0x55||data[2]!=n-4)return fail(r,"Require BC opcode length payload 55, within MTU");logbytes("TX",control,data,n);busy=true;rc=ble_gattc_write_flat(conn,control,data,n,write_cb,NULL);}
 else return fail(r,"Unknown action");
 }
 if(rc){busy=false;logf_("Operation start error=%d",rc);return fail(r,"BLE rejected request; see log");}return httpd_resp_sendstr(r,"OK");
}
static void restart_task(void *p){vTaskDelay(pdMS_TO_TICKS(800));esp_restart();}
static esp_err_t rollback(httpd_req_t *r){
 if(!marker(r)){return fail(r,"Missing management header");}
 const esp_partition_t *p=previous();if(!p)return fail(r,"No compatible previous image");
 esp_err_t e=esp_ota_set_boot_partition(p);if(e!=ESP_OK)return fail(r,esp_err_to_name(e));httpd_resp_sendstr(r,"Rebooting to previous firmware");xTaskCreate(restart_task,"restart",2048,NULL,5,NULL);return ESP_OK;
}
void app_main(void){
 lock=xSemaphoreCreateMutex();if(!lock)return;
 esp_err_t n=nvs_flash_init();if(n!=ESP_OK){logf_("NVS init failed; will not erase PadPatch data: %s",esp_err_to_name(n));return;}
 ESP_ERROR_CHECK(esp_netif_init());ESP_ERROR_CHECK(esp_event_loop_create_default());esp_netif_create_default_wifi_ap();
 wifi_init_config_t w=WIFI_INIT_CONFIG_DEFAULT();ESP_ERROR_CHECK(esp_wifi_init(&w));ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
 wifi_config_t ap={.ap={.ssid="MRStar-Lab",.password="MRStarLab2026",.channel=1,.max_connection=1,.authmode=WIFI_AUTH_WPA2_PSK}};
 ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP,&ap));ESP_ERROR_CHECK(esp_wifi_start());
 httpd_config_t h=HTTPD_DEFAULT_CONFIG();h.max_uri_handlers=8;h.stack_size=8192;httpd_handle_t server=NULL;
 ESP_ERROR_CHECK(httpd_start(&server,&h));
 httpd_uri_t routes[]={{.uri="/",.method=HTTP_GET,.handler=index_get},{.uri="/logs",.method=HTTP_GET,.handler=logs_get},{.uri="/status",.method=HTTP_GET,.handler=status_get},{.uri="/action",.method=HTTP_POST,.handler=action},{.uri="/rollback",.method=HTTP_POST,.handler=rollback}};
 for(unsigned i=0;i<sizeof routes/sizeof routes[0];i++)ESP_ERROR_CHECK(httpd_register_uri_handler(server,&routes[i]));
 const esp_partition_t *run=esp_ota_get_running_partition();esp_ota_img_states_t state;if(esp_ota_get_state_partition(run,&state)==ESP_OK && state==ESP_OTA_IMG_PENDING_VERIFY)esp_ota_mark_app_valid_cancel_rollback();
 logf_("MRStar Lab started, previous slot %s",previous()?"available":"not available");
 int rc=nimble_port_init();if(rc){logf_("NimBLE init failed %d; rollback still available",rc);return;}
 ble_hs_cfg.sync_cb=sync_cb;ble_att_set_preferred_mtu(247);nimble_port_freertos_init(host_task);xTaskCreate(reconnect_task,"reconnect",3072,NULL,4,NULL);
}
