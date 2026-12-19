/* ns-3 EDF state semantics, quantized in 72 us rather than 10 us. */
#define DL_ROWS 4096
#define DL_COLS 256
static uint16_t dl_table[DL_ROWS][DL_COLS];
static unsigned dl_rows,dl_cols;
static const double dl_slot_us=72.0;
static const double dl_link_gbps=50.0;
static int load_deadline_table(const char *path) {
 FILE*f=fopen(path,"r");if(!f){perror(path);return -1;}
 char line[256],extra;double x,y,b;unsigned row=0,col=0,cols=0;int bad=0;size_t count=0;
 while(fgets(line,sizeof(line),f)) {
  if(sscanf(line," %lf , %lf , %lf %c",&x,&y,&b,&extra)!=3 || !isfinite(x)||!isfinite(y)||!isfinite(b)||x<0||y<0||x>=DL_ROWS||y>=DL_COLS||floor(x)!=x||floor(y)!=y||floor(b)!=b||b<1||b>MAX_BID){bad=1;break;}
  if(x==row+1 && y==0 && col){if(!cols)cols=col;if(col!=cols){bad=1;break;}row++;col=0;}
  if(x!=row||y!=col){bad=1;break;}
  dl_table[row][col++]=(uint16_t)b;count++;
 }
 if(ferror(f)||!count)bad=1;
 fclose(f);
 if(!cols)cols=col;
 if(col!=cols)bad=1;
 if(bad){fprintf(stderr,"Invalid rectangular deadline CSV: %s\n",path);return -1;}
 dl_rows=row+1;dl_cols=cols;
 printf("Loaded deadline table: %u x %u; state=(remaining service, extra slack), quantum=72 us, link=50 Gbps\n",dl_rows,dl_cols);return 0;
}
static uint32_t deadline_lookup(long remaining_bytes,double time_left_us) {
 /* Match ns-3 truncation and minimum-one state handling. */
 double service_us=fmax(0,(double)remaining_bytes)*8.0/(dl_link_gbps*1000.0);
 double fs=fmax(1,floor(service_us/dl_slot_us));
 double dt=fmax(1,floor(time_left_us/dl_slot_us));
 if(fs>=dt)return 1;
 unsigned row=(unsigned)fmin(fs,dl_rows-1),col=(unsigned)fmin(dt-fs,dl_cols-1);
 return dl_table[row][col];
}
static uint32_t deadline_bid_now(struct flow_shared_state*sh,long now) {
 long left=sh->total_bytes-atomic_load(&sh->dl_transmitted);
 long ready=atomic_load(&sh->ready_us);
 /* Before all handshakes finish, freeze elapsed time, not remaining work. */
 double time_left=sh->ready_enabled ? sh->dl_duration_us-(ready ? now-ready : 0) : sh->dl_deadline_us-(double)now;
 return deadline_lookup(left,time_left);
}
static void deadline_transmission_progress(struct flow_shared_state*sh,int fd,long submitted,long*reported) {
 if(!sh||!sh->dl_enabled)return;
 int unsent=0;if(ioctl(fd,SIOCOUTQNSD,&unsent))return;
 long sent=submitted-unsent;if(sent>*reported){atomic_fetch_add(&sh->dl_transmitted,sent-*reported);*reported=sent;}
}
