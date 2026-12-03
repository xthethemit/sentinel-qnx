/*
 * demo-crasher.c — registers with sentinel, then exits without
 * deregistering (simulated crash-loop for the demo).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/neutrino.h>

int main(void){
    int fd=open("/dev/sentinel",O_WRONLY);
    if(fd<0){ perror("open /dev/sentinel"); return 1; }
    char reg[64];
    snprintf(reg,sizeof reg,"register %d 1000 3",getpid());
    if(write(fd,reg,strlen(reg))<0){ perror("register"); return 1; }
    close(fd);
    printf("demo-crasher pid=%d registered, exiting now (no deregister)\n",getpid());
    fflush(stdout);
    sleep(1);
    _exit(42);
}
