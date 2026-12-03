/*
 * sentinel-client.c — CLI for /dev/sentinel.
 *   sentinel-client status          — read the live snapshot
 *   sentinel-client watch <pid> <deadline_ms> [priority]
 *   sentinel-client alerts          — open alerts as JSON (devctl 1)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <devctl.h>

int main(int argc,char **argv){
    if(argc<2){
        fprintf(stderr,"usage: %s status | watch <pid> <deadline_ms> [prio] | alerts\n",argv[0]);
        return 2;
    }
    if(strcmp(argv[1],"status")==0){
        int fd=open("/dev/sentinel",O_RDONLY);
        if(fd<0){ perror("open /dev/sentinel"); return 1; }
        char buf[2048]; ssize_t n=read(fd,buf,sizeof buf-1);
        if(n<0){ perror("read"); return 1; }
        buf[n]=0; fputs(buf,stdout);
        return 0;
    }
    if(strcmp(argv[1],"watch")==0 && argc>=4){
        int fd=open("/dev/sentinel",O_WRONLY);
        if(fd<0){ perror("open /dev/sentinel"); return 1; }
        char reg[64];
        snprintf(reg,sizeof reg,"register %s %s %s",argv[2],argv[3],argc>=5?argv[4]:"5");
        if(write(fd,reg,strlen(reg))<0){ perror("register"); return 1; }
        printf("registered pid=%s deadline_ms=%s\n",argv[2],argv[3]);
        return 0;
    }
    if(strcmp(argv[1],"alerts")==0){
        int fd=open("/dev/sentinel",O_RDONLY);
        if(fd<0){ perror("open /dev/sentinel"); return 1; }
        char out[2048]; memset(out,0,sizeof out);
        if(devctl(fd,1|_POSIX_DEVDIR_FROM,out,sizeof out,NULL)<0){ perror("devctl"); return 1; }
        puts(out);
        return 0;
    }
    fprintf(stderr,"unknown command: %s\n",argv[1]);
    return 2;
}
