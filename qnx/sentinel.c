/*
 * sentinel.c — Sentinel for QNX: watchdog + integrity agent.
 *
 * Resource manager at /dev/sentinel. Watched processes register with a
 * write "register <pid> <deadline_ms> <priority>" then heartbeat with
 * MsgSendPulse to the named channel "sentinel". A missed deadline raises
 * an alert event. An integrity thread hashes the watched file list on a
 * period and reports mismatches.
 * Events are newline-delimited JSON (see ../host/event_schema.json),
 * sent over TCP to the host companion (default port 8765); if the host
 * is unreachable they are buffered to a ring file and retried.
 *
 * Build: qcc -V gcc_ntox86_64 -o sentinel sentinel.c -lsocket
 * (or gcc_ntoaarch64le for the aarch64 virt target)
 */
#define _QNX_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <sys/neutrino.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/resmgr.h>
#include <sys/netmgr.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define SENTINEL_PATH   "/dev/sentinel"
#define SENTINEL_NAME   "sentinel"
#define HOST_PORT       8765
#define RING_PATH       "/dev/shmem/sentinel-ring.log"  /* /tmp does not exist in the IFS; /dev/shmem is the writable RAM fs */
#define MAX_REGISTRANTS 32
#define MAX_WATCH_FILES 16
#define HASH_HEX_LEN    65   /* 64 hex chars + NUL */

typedef struct {
    int     pid;
    int     deadline_ms;
    int     priority;
    struct timespec last_pulse;
    int     active;
    int     alerted;
} registrant_t;

static registrant_t g_regs[MAX_REGISTRANTS];
static pthread_mutex_t g_regs_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_watch_files[MAX_WATCH_FILES][256];
static char g_baseline[MAX_WATCH_FILES][HASH_HEX_LEN];
static char g_last_seen[MAX_WATCH_FILES][HASH_HEX_LEN]; /* emit once per change */
static int  g_nwatch = 0;
static char g_host[64] = "10.0.2.2";   /* QEMU user-net host gateway */
static volatile int g_stop = 0;

static void *pulse_thread(void *arg);

/* ---- tiny SHA-256 (self-contained) ---- */
typedef struct {
    uint32_t h[8];
    uint64_t len;
    unsigned char buf[64];
    size_t buflen;
} sha256_ctx;

static const uint32_t K256[64] = {
  0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
  0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
  0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
  0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
  0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
  0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
  0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
  0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};
#define ROR(x,n) (((x)>>(n))|((x)<<(32-(n))))
static void sha256_init(sha256_ctx *c){
    static const uint32_t H0[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
        0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    memcpy(c->h,H0,sizeof H0); c->len=0; c->buflen=0;
}
static void sha256_block(sha256_ctx *c,const unsigned char *p){
    uint32_t w[64]; int i;
    for(i=0;i<16;i++) w[i]=((uint32_t)p[i*4]<<24)|((uint32_t)p[i*4+1]<<16)|((uint32_t)p[i*4+2]<<8)|p[i*4+3];
    for(i=16;i<64;i++){uint32_t s0=ROR(w[i-15],7)^ROR(w[i-15],18)^(w[i-15]>>3);
        uint32_t s1=ROR(w[i-2],17)^ROR(w[i-2],19)^(w[i-2]>>10);
        w[i]=w[i-16]+s0+w[i-7]+s1;}
    uint32_t a=c->h[0],b=c->h[1],cc=c->h[2],d=c->h[3],e=c->h[4],f=c->h[5],g=c->h[6],h=c->h[7];
    for(i=0;i<64;i++){uint32_t S1=ROR(e,6)^ROR(e,11)^ROR(e,25);
        uint32_t ch=(e&f)^((~e)&g); uint32_t t1=h+S1+ch+K256[i]+w[i];
        uint32_t S0=ROR(a,2)^ROR(a,13)^ROR(a,22); uint32_t mj=(a&b)^(a&cc)^(b&cc);
        uint32_t t2=S0+mj; h=g;g=f;f=e;e=d+t1;d=cc;cc=b;b=a;a=t1+t2;}
    c->h[0]+=a;c->h[1]+=b;c->h[2]+=cc;c->h[3]+=d;c->h[4]+=e;c->h[5]+=f;c->h[6]+=g;c->h[7]+=h;
}
static void sha256_update(sha256_ctx *c,const void *data,size_t n){
    const unsigned char *p=data; c->len+=n;
    while(n){ size_t take=64-c->buflen; if(take>n) take=n;
        memcpy(c->buf+c->buflen,p,take); c->buflen+=take; p+=take; n-=take;
        if(c->buflen==64){ sha256_block(c,c->buf); c->buflen=0; } }
}
static void sha256_final(sha256_ctx *c,unsigned char out[32]){
    uint64_t bits=c->len*8;
    unsigned char pad=0x80;
    sha256_update(c,&pad,1);
    unsigned char zero=0; while(c->buflen!=56) sha256_update(c,&zero,1);
    unsigned char lb[8]; int i; for(i=0;i<8;i++) lb[i]=(unsigned char)((bits>>(56-8*i))&0xff);
    memcpy(c->buf+56,lb,8); sha256_block(c,c->buf);
    for(i=0;i<8;i++){out[i*4]=(c->h[i]>>24)&0xff;out[i*4+1]=(c->h[i]>>16)&0xff;
        out[i*4+2]=(c->h[i]>>8)&0xff;out[i*4+3]=c->h[i]&0xff;}
}
static int sha256_file_hex(const char *path,char hex[HASH_HEX_LEN]){
    FILE *f=fopen(path,"rb"); if(!f) return -1;
    sha256_ctx c; sha256_init(&c);
    unsigned char buf[4096]; size_t n;
    while((n=fread(buf,1,sizeof buf,f))>0) sha256_update(&c,buf,n);
    fclose(f);
    unsigned char d[32]; sha256_final(&c,d);
    static const char *hx="0123456789abcdef"; int i;
    for(i=0;i<32;i++){hex[i*2]=hx[d[i]>>4];hex[i*2+1]=hx[d[i]&15];}
    hex[64]=0; return 0;
}

/* ---- event stream ---- */
static int g_sock = -1;
static pthread_mutex_t g_sock_lock = PTHREAD_MUTEX_INITIALIZER;

static int host_connect(void){
    int s=socket(AF_INET,SOCK_STREAM,0); if(s<0) return -1;
    struct sockaddr_in a; memset(&a,0,sizeof a);
    a.sin_family=AF_INET; a.sin_port=htons(HOST_PORT);
    a.sin_addr.s_addr=inet_addr(g_host);
    struct timeval tv={2,0}; setsockopt(s,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof tv);
    if(connect(s,(struct sockaddr*)&a,sizeof a)<0){ close(s); return -1; }
    return s;
}

/* peer closed (FIN) or socket errored? The companion never sends data,
   so anything readable means the connection is dead. Without this check
   the first send() after a companion restart "succeeds" into the void
   (data queued before the RST arrives) and the event is silently lost. */
static int sock_dead(void){
    if(g_sock<0) return 1;
    char b; ssize_t r=recv(g_sock,&b,1,MSG_PEEK|MSG_DONTWAIT);
    if(r==0) return 1;
    if(r<0 && errno!=EAGAIN && errno!=EWOULDBLOCK) return 1;
    return 0;
}

/* Flush ring-buffered events after a (re)connect. Returns 1 when the ring
   is fully drained (file removed); on failure the file is kept, so the
   lines are retried at the next reconnect (at-least-once delivery). */
static int ring_replay(void){
    FILE *f=fopen(RING_PATH,"r");
    if(!f) return 1;
    char line[2048]; int ok=1;
    while(fgets(line,sizeof line,f)){
        size_t n=strlen(line);
        if(n>0 && send(g_sock,line,n,0)<0){ ok=0; break; }
    }
    fclose(f);
    if(ok) remove(RING_PATH);
    return ok;
}

static void emit_event(const char *json){
    pthread_mutex_lock(&g_sock_lock);
    if(sock_dead()){
        if(g_sock>=0) close(g_sock);
        g_sock=-1;
    }
    if(g_sock<0){
        g_sock=host_connect();
        if(g_sock>=0 && !ring_replay()){ close(g_sock); g_sock=-1; }
    }
    if(g_sock>=0){
        char line[2048]; int n=snprintf(line,sizeof line,"%s\n",json);
        if(send(g_sock,line,(size_t)n,0)<0){
            close(g_sock); g_sock=-1;
            /* one reconnect + resend attempt: the send above is often the
               one that discovers the dead socket */
            g_sock=host_connect();
            if(g_sock>=0){
                ring_replay();
                if(send(g_sock,line,(size_t)n,0)<0){ close(g_sock); g_sock=-1; }
            }
        }
    }
    if(g_sock<0){ /* ring buffer fallback */
        FILE *f=fopen(RING_PATH,"a");
        if(f){ fprintf(f,"%s\n",json); fclose(f); }
    }
    pthread_mutex_unlock(&g_sock_lock);
}

static void emit_alert(int pid,int deadline_ms,long miss_ms,int priority){
    char json[1024];
    snprintf(json,sizeof json,
        "{\"type\":\"alert\",\"pid\":%d,\"deadline_ms\":%d,\"miss_ms\":%ld,"
        "\"priority\":%d,\"reason\":\"missed_deadline\"}",
        pid,deadline_ms,miss_ms,priority);
    emit_event(json);
}
static void emit_integrity(const char *path,const char *expected,const char *actual){
    char json[1024];
    snprintf(json,sizeof json,
        "{\"type\":\"integrity\",\"path\":\"%s\",\"expected\":\"%s\",\"actual\":\"%s\"}",
        path,expected,actual);
    emit_event(json);
}

/* ---- watchdog thread ---- */
static long ms_since(const struct timespec *t){
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    return (now.tv_sec-t->tv_sec)*1000L+(now.tv_nsec-t->tv_nsec)/1000000L;
}
static void *watchdog_thread(void *arg){
    (void)arg;
    while(!g_stop){
        pthread_mutex_lock(&g_regs_lock);
        for(int i=0;i<MAX_REGISTRANTS;i++){
            registrant_t *r=&g_regs[i];
            if(!r->active||r->alerted) continue;
            long miss=ms_since(&r->last_pulse)-r->deadline_ms;
            if(miss>0){ r->alerted=1; emit_alert(r->pid,r->deadline_ms,miss,r->priority); }
        }
        pthread_mutex_unlock(&g_regs_lock);
        usleep(100*1000);
    }
    return NULL;
}

/* ---- integrity thread ---- */
static void *integrity_thread(void *arg){
    (void)arg;
    while(!g_stop){
        for(int i=0;i<g_nwatch;i++){
            char hex[HASH_HEX_LEN];
            if(sha256_file_hex(g_watch_files[i],hex)==0 &&
               strcmp(hex,g_last_seen[i])!=0){
                emit_integrity(g_watch_files[i],g_last_seen[i],hex);
                strcpy(g_last_seen[i],hex);
            }
        }
        for(int s=0;s<30 && !g_stop;s++) sleep(1);
    }
    return NULL;
}

/* ---- resource manager: /dev/sentinel ---- */
typedef struct {
    iofunc_ocb_t ocb;   /* MUST be first */
    char buf[2048];
    size_t len;
    size_t off;
} ocb_t;

/* globals so io_open can attach the custom OCB (QNX 8 signature) */
static iofunc_attr_t g_attr;
static resmgr_io_funcs_t g_iofuncs;

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb){
    ocb_t *o=(ocb_t*)ocb;
    if(o->len==0){
        char *p=o->buf; size_t left=sizeof o->buf;
        int n=snprintf(p,left,"sentinel status\nregistrants:\n");
        p+=n; left-=n;
        pthread_mutex_lock(&g_regs_lock);
        for(int i=0;i<MAX_REGISTRANTS && left>64;i++){
            registrant_t *r=&g_regs[i];
            if(!r->active) continue;
            n=snprintf(p,left,"  pid=%d deadline_ms=%d priority=%d last_pulse_ms_ago=%ld %s\n",
                r->pid,r->deadline_ms,r->priority,ms_since(&r->last_pulse),
                r->alerted?"ALERT":"ok");
            p+=n; left-=n;
        }
        pthread_mutex_unlock(&g_regs_lock);
        n=snprintf(p,left,"watch files: %d\n",g_nwatch); p+=n; left-=n;
        o->len=(size_t)(p-o->buf); o->off=0;
    }
    size_t avail=o->len-o->off;
    size_t want=(size_t)msg->i.nbytes;
    if(want>avail) want=avail;
    if(want==0) return EOK;
    MsgReply(ctp->rcvid, (long)want, o->buf+o->off, want);
    o->off+=want;
    return _RESMGR_NOREPLY;
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb){
    (void)ocb;
    /* registration: "register <pid> <deadline_ms> <priority>" */
    char line[256]; size_t n=(size_t)msg->i.nbytes;
    if(n>=sizeof line) n=sizeof line-1;
    if(MsgRead(ctp->rcvid,line,n,sizeof(msg->i))==-1) return errno;
    line[n]=0;
    int pid,deadline,prio;
    if(sscanf(line,"register %d %d %d",&pid,&deadline,&prio)==3){
        pthread_mutex_lock(&g_regs_lock);
        int slot=-1;
        for(int i=0;i<MAX_REGISTRANTS;i++)
            if(g_regs[i].active&&g_regs[i].pid==pid){slot=i;break;}
        if(slot<0) for(int i=0;i<MAX_REGISTRANTS;i++)
            if(!g_regs[i].active){slot=i;break;}
        if(slot>=0){
            g_regs[slot].pid=pid; g_regs[slot].deadline_ms=deadline;
            g_regs[slot].priority=prio;
            clock_gettime(CLOCK_MONOTONIC,&g_regs[slot].last_pulse);
            g_regs[slot].active=1; g_regs[slot].alerted=0;
        }
        pthread_mutex_unlock(&g_regs_lock);
        MsgReply(ctp->rcvid, EOK, NULL, 0);
        return _RESMGR_NOREPLY;
    }
    return EINVAL;
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb){
    (void)ocb;
    if(msg->i.dcmd==1 || (msg->i.dcmd & 0xFFFF)==1){ /* alerts as JSON */
        char out[2048]; char *p=out; size_t left=sizeof out;
        int n=snprintf(p,left,"{\"alerts\":["); p+=n; left-=n;
        int first=1;
        pthread_mutex_lock(&g_regs_lock);
        for(int i=0;i<MAX_REGISTRANTS;i++){
            registrant_t *r=&g_regs[i];
            if(!r->active||!r->alerted) continue;
            n=snprintf(p,left,"%s{\"pid\":%d,\"deadline_ms\":%d,\"miss_ms\":%ld,\"priority\":%d}",
                first?"":",",r->pid,r->deadline_ms,ms_since(&r->last_pulse)-r->deadline_ms,r->priority);
            p+=n; left-=n; first=0;
        }
        pthread_mutex_unlock(&g_regs_lock);
        n=snprintf(p,left,"]}"); p+=n; left-=n;
        MsgReply(ctp->rcvid, EOK, out, (size_t)(p-out));
        return _RESMGR_NOREPLY;
    }
    return ENOSYS;
}

static int io_open(resmgr_context_t *ctp, io_open_t *msg, RESMGR_HANDLE_T *handle, void *extra){
    (void)handle; (void)extra;
    ocb_t *o=calloc(1,sizeof(ocb_t));
    if(!o) return ENOMEM;
    return iofunc_ocb_attach(ctp,msg,&o->ocb,&g_attr,&g_iofuncs);
}

int main(int argc,char **argv){
    (void)argc; (void)argv;
    const char *host_env=getenv("SENTINEL_HOST");
    if(host_env) snprintf(g_host,sizeof g_host,"%s",host_env);
    /* watch list: self + demo config + runtime tamper target, baseline at start.
       The third file lives in /dev/shmem (writable RAM fs) and normally does
       not exist at boot, so its baseline is "unreadable" until it is created. */
    snprintf(g_watch_files[0],sizeof g_watch_files[0],"/proc/boot/sentinel");
    snprintf(g_watch_files[1],sizeof g_watch_files[1],"/etc/sentinel.conf");
    snprintf(g_watch_files[2],sizeof g_watch_files[2],"/dev/shmem/sentinel-test.conf");
    g_nwatch=3;
    for(int i=0;i<g_nwatch;i++){
        if(sha256_file_hex(g_watch_files[i],g_baseline[i])!=0)
            strcpy(g_baseline[i],"unreadable");
        strcpy(g_last_seen[i],g_baseline[i]);
    }

    /* named pulse channel: watched processes name_open("sentinel") */
    name_attach_t *na=name_attach(NULL,SENTINEL_NAME,0);
    if(!na){ perror("name_attach sentinel"); return 1; }
    pthread_t wd, it, pt;
    pthread_create(&wd,NULL,watchdog_thread,NULL);
    pthread_create(&it,NULL,integrity_thread,NULL);
    pthread_create(&pt,NULL,pulse_thread,(void*)(long)na->chid);

    dispatch_t *dpp=dispatch_create();
    if(!dpp){ perror("dispatch_create"); return 1; }
    resmgr_attr_t rattr; memset(&rattr,0,sizeof rattr);
    rattr.nparts_max=1; rattr.msg_max_size=2048;
    resmgr_connect_funcs_t cfuncs;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS,&cfuncs,_RESMGR_IO_NFUNCS,&g_iofuncs);
    cfuncs.open=io_open;
    g_iofuncs.read=io_read;
    g_iofuncs.write=io_write;
    g_iofuncs.devctl=io_devctl;
    iofunc_attr_init(&g_attr,S_IFCHR|0666,0,0);
    int hid=resmgr_attach(dpp,&rattr,SENTINEL_PATH,_FTYPE_ANY,0,&cfuncs,&g_iofuncs,&g_attr);
    if(hid==-1){ perror("resmgr_attach /dev/sentinel"); return 1; }
    printf("sentinel: resource manager at %s, pulse channel '%s'\n",SENTINEL_PATH,SENTINEL_NAME);
    fflush(stdout);

    dispatch_context_t *ctp=dispatch_context_alloc(dpp);
    if(!ctp){ perror("dispatch_context_alloc"); return 1; }
    while(!g_stop){
        ctp=dispatch_block(ctp);
        if(ctp) dispatch_handler(ctp);
    }
    return 0;
}

/* pulse receiver: MsgReceive on the named channel; pulse value = pid */
void *pulse_thread(void *arg){
    int chid=(int)(long)arg;
    for(;;){
        struct _pulse p;
        int rcvid=MsgReceive(chid,&p,sizeof p,NULL);
        if(rcvid==0 && p.code>=_PULSE_CODE_MINAVAIL){
            int pid=(int)p.value.sival_int;
            pthread_mutex_lock(&g_regs_lock);
            for(int i=0;i<MAX_REGISTRANTS;i++)
                if(g_regs[i].active&&g_regs[i].pid==pid){
                    clock_gettime(CLOCK_MONOTONIC,&g_regs[i].last_pulse);
                    g_regs[i].alerted=0;
                    break;
                }
            pthread_mutex_unlock(&g_regs_lock);
        }
    }
    return NULL;
}
