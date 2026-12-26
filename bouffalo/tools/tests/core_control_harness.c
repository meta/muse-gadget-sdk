#include "muse_control.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc,char **argv)
{
    if(argc==6 && !strcmp(argv[1],"--due")){
        printf("%d\n",muse_control_heartbeat_due(atoi(argv[2]),atoi(argv[3]),strtoull(argv[4],NULL,10),strtoull(argv[5],NULL,10)));return 0;
    }
    bool heartbeat=argc==3 && !strcmp(argv[1],"--heartbeat");
    if(argc!=2 && !heartbeat)return 2;
    cJSON *json=cJSON_Parse(argv[heartbeat?2:1]);
    printf("%d\n",heartbeat?muse_control_heartbeat_registered(json,"register-test"):muse_control_classify(json,"register-test"));
    cJSON_Delete(json);return 0;
}
