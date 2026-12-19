/* Optional scheduled-start gate. Timestamps denote userspace send(), not NIC TX.
 * CLOCK_REALTIME must be synchronized externally for cross-host comparison. */
static const char *timing_start_file, *timing_ready_file, *timing_log_file;
static atomic_int timing_ready_count;
static pthread_mutex_t timing_mutex = PTHREAD_MUTEX_INITIALIZER;

static long long timing_ns(clockid_t clock_id)
{
    struct timespec t;
    clock_gettime(clock_id, &t);
    return (long long)t.tv_sec * 1000000000LL + t.tv_nsec;
}

static int timing_gate(int n_data, long long *target)
{
    if (!timing_start_file) return 0;
    /* Probes use n_data=0: wait for the target without counting as ready data. */
    if (n_data > 0 && atomic_fetch_add(&timing_ready_count, 1) + 1 == n_data) {
        FILE *f = fopen(timing_ready_file, "w");
        if (!f) return -1;
        fprintf(f, "ready\n"); fclose(f);
    }
    long long timeout = timing_ns(CLOCK_MONOTONIC) + 60000000000LL;
    for (;;) {
        FILE *f = fopen(timing_start_file, "r");
        if (f) {
            int ok = fscanf(f, "%lld", target);
            fclose(f);
            if (ok != 1 || *target <= timing_ns(CLOCK_REALTIME)) return -1;
            break;
        }
        if (timing_ns(CLOCK_MONOTONIC) >= timeout) return -1;
        usleep(1000);
    }
    /* Sleep to near the target, then spin briefly. Scheduling can still delay us. */
    long long wake = *target - 200000LL;
    struct timespec ts = { .tv_sec = wake / 1000000000LL,
                           .tv_nsec = wake % 1000000000LL };
    int rc;
    do { rc = clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME, &ts, NULL); } while (rc == EINTR);
    if (rc) return -1;
    while (timing_ns(CLOCK_REALTIME) < *target) { }
    return 0;
}

static void timing_record(int fid, long origin_us, long long target,
                          long long before, long long after, int bytes)
{
    if (!timing_log_file) return;
    /* A bracketed clock mapping converts existing flow-relative BW samples.
     * Map error is bounded by bracket width, excluding external clock error. */
    long long m1 = timing_ns(CLOCK_MONOTONIC);
    long long wall = timing_ns(CLOCK_REALTIME);
    long long m2 = timing_ns(CLOCK_MONOTONIC);
    long long origin_wall = wall - ((m1 + m2) / 2 - (long long)origin_us * 1000);
    pthread_mutex_lock(&timing_mutex);
    FILE *f = fopen(timing_log_file, "a");
    if (f) {
        fprintf(f, "%d,%lld,%lld,%lld,%lld,%lld,%d\n", fid, target, before,
                after, origin_wall, m2 - m1, bytes);
        fclose(f);
    }
    pthread_mutex_unlock(&timing_mutex);
}
