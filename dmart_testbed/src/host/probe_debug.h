/* Optional userspace diagnostics. ACK callback timestamps remain in events.csv.
 * No file I/O in the probe loop; bounded per-flow buffer flushed at probe exit.
 * Observation timestamps are NOT wire timestamps or per-packet RTT samples. */
#include <sys/stat.h>
static const char *g_probe_log_dir;
struct probe_debug_row {
    uint64_t attempt, begin_ns, sent_ns, observed_ns, cpu_begin_ns, cpu_end_ns;
    int send_rc, send_errno, wait_status, info_errno;
    struct tcp_info info;
};
struct probe_debug {
    struct probe_debug_row *rows;
    size_t count, capacity, dropped;
    uint64_t attempts, cookie;
    uint32_t baseline_retrans;
    int baseline_errno;
};
static uint64_t probe_clock(clockid_t clock)
{
    struct timespec t; clock_gettime(clock, &t);
    return (uint64_t)t.tv_sec * 1000000000ULL + t.tv_nsec;
}
static void probe_debug_init(struct probe_debug *d, int fd, uint64_t cookie)
{
    memset(d, 0, sizeof(*d));
    if (!g_probe_log_dir) return;
    d->cookie=cookie; d->capacity=4096;
    d->rows=calloc(d->capacity,sizeof(*d->rows));
    if (!d->rows) { d->capacity=0; perror("probe diagnostics buffer"); }
    struct tcp_info ti={0}; socklen_t len=sizeof(ti);
    if (getsockopt(fd,IPPROTO_TCP,TCP_INFO,&ti,&len)) d->baseline_errno=errno;
    d->baseline_retrans=ti.tcpi_total_retrans;
}
static void probe_debug_record(struct probe_debug *d, int fd, struct probe_debug_row *r)
{
    if (!g_probe_log_dir) return;
    r->attempt=++d->attempts;
    socklen_t len=sizeof(r->info);
    if (getsockopt(fd,IPPROTO_TCP,TCP_INFO,&r->info,&len)) r->info_errno=errno;
    if (d->count==d->capacity && d->capacity && d->capacity<65536) {
        size_t cap=d->capacity*2;
        void *p=realloc(d->rows,cap*sizeof(*d->rows));
        if (p) { d->rows=p; d->capacity=cap; }
    }
    if (d->count<d->capacity) d->rows[d->count++]=*r;
    else d->dropped++;
}
static void probe_debug_flush(struct probe_debug *d, uint16_t fid)
{
    if (!g_probe_log_dir) return;
    char path[4096];
    snprintf(path,sizeof(path),"%s/probe_%u_%llu.csv",g_probe_log_dir,fid,(unsigned long long)d->cookie);
    FILE *f=fopen(path,"w");
    if (!f) { perror(path); free(d->rows); return; }
    fprintf(f,"# baseline_total_retrans=%u,baseline_errno=%d,dropped_records=%zu\n",d->baseline_retrans,d->baseline_errno,d->dropped);
    fprintf(f,"fid,cookie,attempt,submit_begin_ns,submit_end_ns,wait_end_ns,thread_cpu_begin_ns,thread_cpu_end_ns,send_rc,send_errno,wait_status,tcp_info_errno,srtt_us,rttvar_us,rto_us,total_retrans,unacked,lost,retrans,snd_cwnd\n");
    for (size_t i=0;i<d->count;i++) {
        struct probe_debug_row *r=&d->rows[i];
        fprintf(f,"%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%d,%d,%d,%d,%u,%u,%u,%u,%u,%u,%u,%u\n",fid,
            (unsigned long long)d->cookie,(unsigned long long)r->attempt,
            (unsigned long long)r->begin_ns,(unsigned long long)r->sent_ns,(unsigned long long)r->observed_ns,
            (unsigned long long)r->cpu_begin_ns,(unsigned long long)r->cpu_end_ns,
            r->send_rc,r->send_errno,r->wait_status,r->info_errno,
            r->info.tcpi_rtt,r->info.tcpi_rttvar,r->info.tcpi_rto,r->info.tcpi_total_retrans,
            r->info.tcpi_unacked,r->info.tcpi_lost,r->info.tcpi_retrans,r->info.tcpi_snd_cwnd);
    }
    if (fclose(f)) perror("probe diagnostics flush");
    free(d->rows);
}
