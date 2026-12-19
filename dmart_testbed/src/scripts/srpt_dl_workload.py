"""Mixed-objective trace assignment and deadline accounting shared by runners."""
import csv,hashlib,json,random
from pathlib import Path
from testbed_hosts import SENDERS

def rows(path):
    with Path(path).open() as f:return list(csv.reader(s for s in f if s.strip() and not s.startswith('#')))

def assign(case,fraction,slack_min,slack_max,seed):
    if not 0<=fraction<=1 or not 0<slack_min<=slack_max:raise ValueError('Invalid deadline fraction/slack range')
    meta=json.loads((case/'manifest.json').read_text())
    meta.update(objective_mix='srpt_dl',deadline_fraction=fraction,slack_min_us=slack_min,slack_max_us=slack_max,mix_seed=seed,deadline_slot_us=72)
    for j,host in enumerate(SENDERS):
        path=case/(host+'.csv');rs=rows(path)
        # Independent of arrival and size sampling; exactly half for even counts.
        rng=random.Random(seed*1009+j+900001);n=int(len(rs)*fraction+.5)
        chosen=set(rng.sample(range(len(rs)),n))
        for i,r in enumerate(rs):r[:]=r[:5]+[str(rng.randint(slack_min,slack_max) if i in chosen else 0)]
        with path.open('w') as f:
            f.write('# offset_us,dst_ip,port,size_bytes,fid,extra_slack_us\n');csv.writer(f).writerows(rs)
        meta['hosts'][host].update(deadline_count=n,srpt_count=len(rs)-n,sha256=hashlib.sha256(path.read_bytes()).hexdigest())
    (case/'manifest.json').write_text(json.dumps(meta,indent=2))

def objectives(trace,meta):
    result=[]
    for r in rows(trace):
        offset,_,_,size,fid=r[:5];slack=int(r[5]) if len(r)>5 else 0
        serialization_ns=int(round(int(size)*8/meta['link_gbps']))
        arrival=int(meta['start_ns'])+int(offset)*1000
        result.append(dict(fid=int(fid),objective='deadline' if slack else 'srpt',size_bytes=int(size),arrival_ns=arrival,extra_slack_us=slack,deadline_ns=arrival+serialization_ns+slack*1000 if slack else None))
    return result

def summarize(directory):
    meta=json.loads((directory/'experiment_manifest.json').read_text());expected=objectives(directory/'trace.csv',meta)
    with (directory/'flow_result.csv').open() as f:actual={int(r['fid']):r for r in csv.DictReader(f)}
    details=[];srpt=[];deadlines=met=failures=0
    for item in expected:
        r=actual.get(item['fid']);ok=r is not None and int(r.get('error',0))==0 and int(r['fct_us'])>0
        if item['objective']=='deadline' and meta.get('deadline_clock_basis')=='connections_ready':
            ready=int(r.get('ready_ns',0)) if r else 0
            item['ready_ns']=ready or None
            item['deadline_ns']=ready+round(item['size_bytes']*8/meta['link_gbps'])+item['extra_slack_us']*1000 if ready else None
            item['setup_us']=(ready-int(r['start_ns']))/1000 if ready else None
            item['ready_fct_us']=max(0,int(r['end_ns'])-ready)/1000 if ready and ok else None
            ok=ok and ready>0
        if not ok:failures+=1
        end=int(r['end_ns']) if ok else None
        item.update(fct_us=int(r['fct_us']) if ok else None,success=ok,completion_ns=end,deadline_met=None)
        if item['objective']=='deadline':
            deadlines+=1;hit=ok and end<=item['deadline_ns'];met+=int(hit);item['deadline_met']=hit
            item['lateness_us']=(end-item['deadline_ns'])/1000 if ok else None
        elif ok:srpt.append(int(r['fct_us']))
        details.append(item)
    summary=dict(expected_flows=len(expected),failed_or_missing=failures,srpt_count=sum(x['objective']=='srpt' for x in expected),srpt_successful=len(srpt),srpt_fct_sum_us=sum(srpt),srpt_mean_fct_us=sum(srpt)/len(srpt) if srpt else None,deadline_count=deadlines,deadlines_met=met,deadline_met_percent=100*met/deadlines if deadlines else None,deadline_definition=('connections ready + serialization time + extra slack; setup excluded' if meta.get('deadline_clock_basis')=='connections_ready' else 'scheduled arrival + serialization time + extra slack; setup included')+'; failed or missing deadline flows count as misses')
    return summary,details

def save_summary(directory):
    summary,details=summarize(directory)
    (directory/'objective_summary.json').write_text(json.dumps(summary,indent=2))
    (directory/'flow_objectives.json').write_text(json.dumps(details,indent=2))
    print('Objective results:',json.dumps(summary),flush=True)
    if len(details)<=20:
        for flow in details:
            if flow['objective']=='deadline':
                status='MET' if flow['deadline_met'] else 'MISSED'
                print(f"Deadline flow {flow['fid']}: {status}; FCT={flow['fct_us']} us; ready-to-completion={flow.get('ready_fct_us')} us; setup={flow.get('setup_us')} us; lateness={flow.get('lateness_us')} us",flush=True)
    return summary

def combined(directories):
    summaries=[summarize(d)[0] for d in directories]
    result={k:sum(s[k] for s in summaries) for k in ['expected_flows','failed_or_missing','srpt_count','srpt_successful','srpt_fct_sum_us','deadline_count','deadlines_met']}
    result['srpt_mean_fct_us']=result['srpt_fct_sum_us']/result['srpt_successful'] if result['srpt_successful'] else None
    result['deadline_met_percent']=100*result['deadlines_met']/result['deadline_count'] if result['deadline_count'] else None
    return result


def initial_policy_check(trace,table):
    import math
    with Path(table).open() as f:policy={(int(r[0]),int(r[1])):int(r[2]) for r in csv.reader(f)}
    maxrow=max(r for r,c in policy);maxcol=max(c for r,c in policy)
    total=minimum=0
    for r in rows(trace):
        slack=int(r[5]) if len(r)>5 else 0
        if not slack:continue
        service=int(r[3])*8/50000
        fs=max(1,math.floor(service/72));dt=max(1,math.floor((service+slack)/72))
        bid=1 if fs>=dt else policy[min(fs,maxrow),min(dt-fs,maxcol)]
        total+=1;minimum+=bid==1
    print(f'Deadline policy preflight: {minimum}/{total} deadline flows initially bid 1 (before setup delays).',flush=True)
    return minimum,total
