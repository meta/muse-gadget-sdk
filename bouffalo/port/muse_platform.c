#include "muse_platform.h"
#include "bflb_mtimer.h"
#include "bflb_sec_trng.h"
void esp_fill_random(void *out, size_t len) { bflb_trng_readlen(out, len); }
int64_t esp_timer_get_time(void) { return bflb_mtimer_get_time_us(); }

#include "mbedtls/platform_time.h"
#include "mbedtls/platform.h"
#include "bflb_irq.h"
static uint64_t clock_epoch;
static uint64_t clock_origin;
static mbedtls_time_t clock_time(mbedtls_time_t *out)
{
    uintptr_t flags=bflb_irq_save();
    uint64_t epoch=clock_epoch,origin=clock_origin;
    bflb_irq_restore(flags);
    mbedtls_time_t value=epoch ? (mbedtls_time_t)(epoch+(bflb_mtimer_get_time_us()-origin)/1000000) : 0;
    if(out)*out=value;
    return value;
}
void muse_clock_init(void) { mbedtls_platform_set_time(clock_time); }
int muse_clock_set(uint64_t epoch_seconds)
{
    if(epoch_seconds<1704067200ULL || epoch_seconds>2100000000ULL)return -1;
    uintptr_t flags=bflb_irq_save();
    clock_epoch=epoch_seconds;clock_origin=bflb_mtimer_get_time_us();
    bflb_irq_restore(flags);
    printf("MUSE CLOCK_READY\r\n");
    return 0;
}
bool muse_clock_ready(void) { return clock_epoch!=0; }

/* The bare-metal libc gmtime() buffer relies on unavailable libc TLS storage.
 * Supply the reentrant UTC conversion directly for X.509 date checks. */
struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *input,struct tm *output)
{
    if(!input || !output || *input<0 || (uint64_t)*input>4102444799ULL)return NULL;
    uint64_t value=(uint64_t)*input;
    unsigned days=value/86400,remaining=days,year=1970;
    while(true){unsigned length=(year%4==0 && (year%100!=0 || year%400==0))?366:365;if(remaining<length)break;remaining-=length;year++;}
    static const unsigned months[]={31,28,31,30,31,30,31,31,30,31,30,31};
    unsigned month=0,yday=remaining;
    while(month<11){unsigned length=months[month]+(month==1 && year%4==0 && (year%100!=0 || year%400==0));if(remaining<length)break;remaining-=length;month++;}
    *output=(struct tm){0};
    output->tm_year=year-1900;output->tm_mon=month;output->tm_mday=remaining+1;
    output->tm_yday=yday;output->tm_wday=(days+4)%7;
    output->tm_hour=(value%86400)/3600;output->tm_min=(value%3600)/60;output->tm_sec=value%60;
    return output;
}

#include "task.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "lwip/dns.h"
#include "lwip/tcpip.h"
#include "private_config.h"
#ifndef MUSE_DNS_SERVER
#define MUSE_DNS_SERVER ""
#endif
#include <string.h>
static void clock_sync_once(void)
{
    ip_addr_t dns;
    if(*MUSE_DNS_SERVER && ipaddr_aton(MUSE_DNS_SERVER,&dns)){
        LOCK_TCPIP_CORE();dns_setserver(0,&dns);UNLOCK_TCPIP_CORE();
        printf("MUSE DNS_OVERRIDE_APPLIED\r\n");
    }
    const char *hosts[]={"ntp.aliyun.com","time.cloudflare.com","time.google.com"};
    for(unsigned attempt=0;attempt<6 && muse_wifi_ready;attempt++) {
        struct addrinfo hints={0},*address=NULL;
        hints.ai_family=AF_INET;hints.ai_socktype=SOCK_DGRAM;
        if(lwip_getaddrinfo(hosts[attempt%3],"123",&hints,&address)){vTaskDelay(pdMS_TO_TICKS(1000));continue;}
        int fd=lwip_socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
        if(fd>=0) {
            struct timeval timeout={.tv_sec=3,.tv_usec=0};lwip_setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
            uint8_t request[48]={0},response[48];request[0]=0x23;esp_fill_random(request+40,8);
            /* Connected UDP filters the sender; the echoed nonce binds replies. */
            if(!lwip_connect(fd,address->ai_addr,address->ai_addrlen) && lwip_send(fd,request,sizeof(request),0)==sizeof(request) && lwip_recv(fd,response,sizeof(response),0)==sizeof(response) && (response[0]&7)==4 && (response[0]>>6)!=3 && response[1]>0 && response[1]<16 && !memcmp(response+24,request+40,8)) {
                uint32_t seconds=((uint32_t)response[40]<<24)|((uint32_t)response[41]<<16)|((uint32_t)response[42]<<8)|response[43];
                if(seconds>2208988800U && !muse_clock_set((uint64_t)seconds-2208988800U)){printf("MUSE SNTP_SYNCED\r\n");lwip_close(fd);lwip_freeaddrinfo(address);break;}
            }
            lwip_close(fd);
        }
        lwip_freeaddrinfo(address);vTaskDelay(pdMS_TO_TICKS(500));
    }
    if(!muse_clock_ready())printf("MUSE SNTP_FAILED\r\n");
}
#if defined(BL616CL)
/* DHCP events can arrive while the internal heap is nearly exhausted; reuse
 * one SNTP worker with a PSRAM stack instead of creating a task each time. */
static TaskHandle_t sync_worker;
static bool sync_worker_starting;
static StaticTask_t sync_tcb;
static StackType_t sync_stack[2048] __attribute__((section(".psram_noinit"),aligned(16)));
static void clock_sync_task(void *unused)
{
    (void)unused;
    for(;;){ulTaskNotifyTake(pdTRUE,portMAX_DELAY);clock_sync_once();}
}
void muse_clock_sync_start(void)
{
    TaskHandle_t worker = __atomic_load_n(&sync_worker, __ATOMIC_ACQUIRE);
    if (!worker) {
        if (__atomic_exchange_n(&sync_worker_starting, true, __ATOMIC_ACQ_REL))
            return;
        worker = xTaskCreateStatic(clock_sync_task, "muse_sntp", 2048, NULL, 4,
                                   sync_stack, &sync_tcb);
        configASSERT(worker);
        __atomic_store_n(&sync_worker, worker, __ATOMIC_RELEASE);
    }
    xTaskNotifyGive(worker);
}
#else
static bool sync_running;
static void clock_sync_task(void *unused)
{
    (void)unused;
    clock_sync_once();
    __atomic_store_n(&sync_running, false, __ATOMIC_RELEASE);
    vTaskDelete(NULL);
}
void muse_clock_sync_start(void)
{
    if (__atomic_exchange_n(&sync_running, true, __ATOMIC_ACQ_REL))
        return;
    if (xTaskCreate(clock_sync_task, "muse_sntp", 2048, NULL, 4, NULL) != pdPASS)
        __atomic_store_n(&sync_running, false, __ATOMIC_RELEASE);
}
#endif
