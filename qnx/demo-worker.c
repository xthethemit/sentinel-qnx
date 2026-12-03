/*
 * demo-worker.c — registers with sentinel (500 ms deadline), pulses on
 * schedule, stops pulsing on SIGUSR1 (simulated hang for the demo).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>

static volatile sig_atomic_t g_hang = 0;
static void on_usr1(int sig){ (void)sig; g_hang=1; }

int main(void){
    signal(SIGUSR1,on_usr1);
    int fd=open("/dev/sentinel",O_WRONLY);
    if(fd<0){ perror("open /dev/sentinel"); return 1; }
    char reg[64];
    snprintf(reg,sizeof reg,"register %d 500 5",getpid());
    if(write(fd,reg,strlen(reg))<0){ perror("register"); return 1; }
    close(fd);

    int coid=name_open("sentinel",0);
    if(coid<0){ perror("name_open sentinel"); return 1; }
    printf("demo-worker pid=%d registered, pulsing every 250ms\n",getpid());
    fflush(stdout);
    for(;;){
        if(!g_hang){
            MsgSendPulse(coid,_PULSE_CODE_MINAVAIL,_PULSE_CODE_MINAVAIL,getpid());
        }
        usleep(250*1000);
    }
    return 0;
}
