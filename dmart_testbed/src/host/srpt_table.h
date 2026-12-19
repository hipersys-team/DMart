/* bid_dp-style two-column CSV: contiguous integer state, integer bid.
 * State is floor(total remaining bytes / --srpt-quantum). Last row clamps.
 * Loaded once, immutable during the run. Nonincreasing bids are required
 * because SRPT progress publishes bids with an atomic maximum. */
#define SRPT_TABLE_CAP 65536
static uint32_t srpt_table[SRPT_TABLE_CAP];
static size_t srpt_table_count;
static int load_srpt_table(const char *path)
{
    FILE *f=fopen(path,"r");if(!f){perror(path);return -1;}
    char line[256],extra;size_t n=0;double state,bid;int bad=0;
    while(fgets(line,sizeof(line),f)) {
        if(n>=SRPT_TABLE_CAP || sscanf(line," %lf , %lf %c",&state,&bid,&extra)!=2 ||
           !isfinite(state)||!isfinite(bid)||state!=(double)n ||
           bid<1||bid>MAX_BID||floor(bid)!=bid || (n && bid>srpt_table[n-1])) {
            fprintf(stderr,"Invalid SRPT table %s at row %zu: expected consecutive states and nonincreasing integer bids in [1,%d]\n",path,n+1,MAX_BID);
            bad=1;break;
        }
        srpt_table[n++]=(uint32_t)bid;
    }
    if(ferror(f))bad=1;
    fclose(f);
    if(bad||!n){srpt_table_count=0;return -1;}
    srpt_table_count=n;
    printf("Loaded SRPT table: %zu states; last state clamps; %s\n",n,path);
    return 0;
}
