/* Optional bounded data-socket diagnostics. No file I/O until the whole flow
 * and its probe have finished. Periodic sampling is at most once per ms.
 * Each socket retains its last 256 samples plus lifetime milestone counters. */
static const char *g_data_log_dir;
#define DATA_DEBUG_CAP 256
struct data_debug_row {
    long ts_us, submitted;
    int outq, unsent, event, info_errno;
    unsigned cwnd, ssthresh, rtt_us, rttvar_us, mss, unacked, lost, retrans, total_retrans;
};
struct data_debug {
    struct data_debug_row *rows;
    unsigned long count, eagain_count;
    long next_us, connected_us, first_send_us, enqueued_us, transmitted_us, complete_us;
    long eagain_sleep_us;
};
static void data_debug_init(struct data_debug *d,long now)
{
    if (!g_data_log_dir) return;
    d->rows=calloc(DATA_DEBUG_CAP,sizeof(*d->rows));
    if (!d->rows) { perror("data diagnostics buffer"); return; }
    d->connected_us=now;
}
static void data_debug_sample(struct data_debug *d,int fd,long now,long submitted,int event)
{
    if (!d->rows || (!event && now<d->next_us)) return;
    d->next_us=now+1000;
    struct data_debug_row *r=&d->rows[d->count++%DATA_DEBUG_CAP];
    memset(r,0,sizeof(*r));r->ts_us=now;r->submitted=submitted;r->event=event;
    r->outq=r->unsent=-1;
    ioctl(fd,SIOCOUTQ,&r->outq);ioctl(fd,SIOCOUTQNSD,&r->unsent);
    struct tcp_info t={0};socklen_t len=sizeof(t);
    if(getsockopt(fd,IPPROTO_TCP,TCP_INFO,&t,&len)) r->info_errno=errno;
    r->cwnd=t.tcpi_snd_cwnd;r->ssthresh=t.tcpi_snd_ssthresh;r->rtt_us=t.tcpi_rtt;
    r->rttvar_us=t.tcpi_rttvar;r->mss=t.tcpi_snd_mss;r->unacked=t.tcpi_unacked;
    r->lost=t.tcpi_lost;r->retrans=t.tcpi_retrans;r->total_retrans=t.tcpi_total_retrans;
}
static void data_debug_flush(struct data_debug *d,unsigned fid,int connection,long quota,int error)
{
    if(!d->rows)return;
    char path[4096];snprintf(path,sizeof(path),"%s/data_%u_%d.csv",g_data_log_dir,fid,connection);
    FILE *f=fopen(path,"w");
    if(f){
        fprintf(f,"# fid=%u,connection=%d,quota=%ld,error=%d,connected_us=%ld,first_send_us=%ld,enqueued_us=%ld,transmitted_us=%ld,complete_us=%ld,eagain_count=%lu,eagain_sleep_us=%ld,overwritten=%lu\n",fid,connection,quota,error,d->connected_us,d->first_send_us,d->enqueued_us,d->transmitted_us,d->complete_us,d->eagain_count,d->eagain_sleep_us,d->count>DATA_DEBUG_CAP?d->count-DATA_DEBUG_CAP:0);
        fprintf(f,"ts_us,submitted,outq,unsent,event,info_errno,cwnd,ssthresh,rtt_us,rttvar_us,mss,unacked,lost,retrans,total_retrans\n");
        unsigned long start=d->count>DATA_DEBUG_CAP?d->count-DATA_DEBUG_CAP:0;
        for(unsigned long i=start;i<d->count;i++){
            struct data_debug_row *r=&d->rows[i%DATA_DEBUG_CAP];
            fprintf(f,"%ld,%ld,%d,%d,%d,%d,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",r->ts_us,r->submitted,r->outq,r->unsent,r->event,r->info_errno,r->cwnd,r->ssthresh,r->rtt_us,r->rttvar_us,r->mss,r->unacked,r->lost,r->retrans,r->total_retrans);
        }
        fclose(f);
    }else perror("data diagnostics output");
    free(d->rows);d->rows=NULL;
}
