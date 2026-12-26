/* SPDX-License-Identifier: Apache-2.0 */
#include "muse_home_link.h"
#include "muse_platform.h"
#include "task.h"
#include "queue.h"
#include <string.h>
#include <stdlib.h>
extern cJSON *net_discovery_run(cJSON *params);
typedef struct {
    cJSON *params;
    char id[128];
    uint32_t generation;
} request_t;
static StackType_t stack[3072] __attribute__((section(".psram_noinit"), aligned(16)));
static StaticTask_t tcb;
static QueueHandle_t jobs;
static cJSON *failure(const char *code)
{
    cJSON *r = cJSON_CreateObject(), *e = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", false);
    cJSON_AddStringToObject(e, "code", code);
    cJSON_AddItemToObject(r, "error", e);
    return r;
}
/* link.result carries command data in payload; wrap the scan result as the
 * official app.c discover_task does, and still answer when memory runs out. */
static cJSON *discovery_result(cJSON *scan)
{
    cJSON *r = scan ? cJSON_CreateObject() : NULL;
    if (r && cJSON_AddBoolToObject(r, "ok", true) && cJSON_AddItemToObject(r, "payload", scan))
        return r;
    cJSON_Delete(r);
    cJSON_Delete(scan);
    return failure("out_of_memory");
}
static void worker(void *unused)
{
    (void)unused;
    request_t job;
    for (;;)
        if (xQueueReceive(jobs, &job, portMAX_DELAY) == pdTRUE) {
            if (!job.generation || muse_noise_session_current(job.generation)) {
                cJSON *r = net_discovery_run(job.params);
                if (job.generation)
                    muse_noise_queue_result(job.generation, job.id, discovery_result(r));
                else {
                    printf("MUSE DISCOVERY_LOCAL ok=%d complete=%d observations=%d\r\n",
                           cJSON_IsTrue(cJSON_GetObjectItem(r, "ok")),
                           cJSON_IsTrue(cJSON_GetObjectItem(r, "complete")),
                           cJSON_GetArraySize(cJSON_GetObjectItem(r, "observations")));
                    cJSON_Delete(r);
                }
            }
            cJSON_Delete(job.params);
        }
}
cJSON *muse_discovery_command(cJSON *params, const char *id, uint32_t generation)
{
    if (!id || strlen(id) >= sizeof(((request_t *)0)->id))
        return failure("invalid_id");
    if (!jobs) {
        jobs = xQueueCreate(1, sizeof(request_t));
        if (!jobs)
            return failure("out_of_memory");
        if (!xTaskCreateStatic(worker, "link_discover", 3072, NULL, 3, stack, &tcb)) {
            vQueueDelete(jobs);
            jobs = NULL;
            return failure("out_of_memory");
        }
    }
    request_t job = {.params = params ? cJSON_Duplicate(params, true) : NULL,
                     .generation = generation};
    if (params && !job.params)
        return failure("out_of_memory");
    strcpy(job.id, id);
    if (xQueueSend(jobs, &job, 0) != pdTRUE) {
        cJSON_Delete(job.params);
        return failure("busy");
    }
    return NULL;
}
void muse_discovery_register(cJSON *commands)
{
    cJSON *c = cJSON_CreateObject();
    cJSON_AddStringToObject(
        c, "description",
        "Discover LAN devices using ARP, mDNS, SSDP, WS-Discovery, SNMP, NetBIOS and vendor "
        "probes. Results are bounded; inspect complete and sources.truncated.");
    cJSON_AddItemToObject(c, "required", cJSON_CreateObject());
    cJSON_AddItemToObject(c, "optional", cJSON_CreateObject());
    cJSON_AddNumberToObject(c, "timeout_ms", 90000);
    cJSON_AddItemToObject(commands, "device.discover", c);
}
