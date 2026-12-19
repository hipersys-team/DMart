#!/usr/bin/env python3
"""Fit both policies from downloaded feedback, review live plots, then deploy."""
import argparse,hashlib,json,shutil,subprocess,sys,tempfile,re
from datetime import datetime,timezone
from pathlib import Path
HERE=Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parent))
import plot_bid,bid_dp
import srpt_experiment as exp   # SENDERS / ssh user / remote dir (env TESTBED_*)

def source_run(run):
    manifests=[];events=[]
    for host in exp.SENDERS:
        d=run/host;m=json.loads((d/'experiment_manifest.json').read_text())
        if m['host']!=host or m['mode']!='dmart':raise ValueError('Need a DMart run from both senders')
        if json.loads((d/'exit_status.json').read_text())['exit_code']!=0:raise ValueError('Run did not finish successfully')
        events.append(d/'events.csv');manifests.append(m)
    for key in ['start_ns','load','kind','seed','scale','threads','objective_mix']:
        if manifests[0].get(key)!=manifests[1].get(key):raise ValueError(f'Sender manifests disagree: {key}')
    return manifests[0],events

def deploy(out):
    provenance=json.loads((out/'build_manifest.json').read_text())
    for name,digest in provenance['output_sha256'].items():
        if hashlib.sha256((out/name).read_bytes()).hexdigest()!=digest:raise ValueError(f'{name} changed since review/build')
    name=out.name
    if not re.fullmatch('[A-Za-z0-9_-]+',name):raise ValueError('Output folder name must use letters, numbers, underscores or hyphens')
    # Immutable versioned directory; stable alias updated only after verified copying.
    remote_script='''import pathlib,json,hashlib,os,sys
name=sys.argv[1];root=pathlib.Path.home()/sys.argv[2]/'bid_tables';stage=root/(name+'.upload')
m=json.loads((stage/'build_manifest.json').read_text())
for file,digest in m['output_sha256'].items():
 assert hashlib.sha256((stage/file).read_bytes()).hexdigest()==digest,file
dest=root/name
if dest.exists():
 assert (dest/'build_manifest.json').read_bytes()==(stage/'build_manifest.json').read_bytes(),'Different existing version'
 import shutil;shutil.rmtree(stage)
else:stage.rename(dest)
link=root/'reviewed.new'
if link.is_symlink():link.unlink()
link.symlink_to(name);os.replace(link,root/'reviewed')
print('Verified deployment:',dest,'alias:',root/'reviewed')
'''
    for host in exp.SENDERS:
        target=exp._ssh_host(host)
        # mkdir refuses a duplicate staging directory, avoiding accidental merging.
        subprocess.run(['ssh',target,f'mkdir -p {exp.REMOTE_DIR}/bid_tables && mkdir {exp.REMOTE_DIR}/bid_tables/{name}.upload'],check=True)
        files=[str(p) for p in out.iterdir() if p.is_file()]
        subprocess.run(['scp',*files,f'{target}:{exp.REMOTE_DIR}/bid_tables/{name}.upload/'],check=True)
        subprocess.run(['ssh',target,f'python3 - {name} {exp.REMOTE_DIR}'],input=remote_script,text=True,check=True)
    print('Both senders now have bid_tables/reviewed. Existing running experiments are unaffected.')

def main(argv=None):
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--run',type=Path,default=HERE/'results/latest',help='Downloaded run; default results/latest (never collects remotely)')
    p.add_argument('--out',type=Path,help='New versioned output directory; default generated from source/start and build time')
    p.add_argument('--srpt-w',type=float,default=0.25);p.add_argument('--deadline-w',type=float,default=3)
    p.add_argument('--dl-p',type=float,default=bid_dp.DL_P,help='Probability a win preserves extra slack; default from dmart_testbed/src/scripts/bid_dp.py DL_P')
    p.add_argument('--max-slack-us',type=float,default=10080);p.add_argument('--max-flow-bytes',type=int,default=300000000)
    p.add_argument('--no-deploy',action='store_true',help='Generate and review only')
    p.add_argument('--save-only',action='store_true',help='No live windows; implies no deployment')
    p.add_argument('--deploy-reviewed',type=Path,help='Reopen existing plots, then confirm deployment without regeneration')
    a=p.parse_args(argv)
    if not 0<=a.dl_p<=1:p.error('--dl-p must be between 0 and 1')
    if a.deploy_reviewed:
        out=a.deploy_reviewed.resolve();review_images(out)
    else:
        m,events=source_run(a.run.resolve())
        stamp=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
        label=f"load{m['load']*100:g}" if m.get('load') is not None else m['kind']
        out=(a.out or HERE/'bid_tables'/f'learned_{label}_{m["start_ns"]}_{stamp}').resolve()
        out.mkdir(parents=True,exist_ok=False)
        print(f'SOURCE: {a.run.resolve()} | {label} | start_ns={m["start_ns"]} | mode={m["mode"]}',flush=True)
        print('OUTPUT:',out,flush=True)
        subprocess.run([sys.executable,str(HERE/'plot_bid.py'),'--events',*[str(e) for e in events],'--out',str(out)],check=True)
        fitted=json.loads((out/'price_model.json').read_text())
        if fitted['sources'] and sum(s['wins'] for s in fitted['sources'])==0:raise ValueError('No winning feedback: investigate auction health before fitting policies')
        cmd=[sys.executable,str(HERE/'bid_dp.py'),'--cdf',str(out/'price_cdf.csv'),'--out',str(out),'--srpt-w',str(a.srpt_w),'--deadline-w',str(a.deadline_w),'--dl-p',str(a.dl_p),'--slot-us','72','--max-slack-us',str(a.max_slack_us),'--max-flow-bytes',str(a.max_flow_bytes)]
        # Generate both figures first; display together for a single review step.
        subprocess.run(cmd,check=True)
        policy_meta=json.loads((out/'policy_manifest.json').read_text())
        if policy_meta['srpt']['distinct_bids']==1:
            print('REVIEW: SRPT table is flat: bid',policy_meta['srpt']['bid_min'],'at every size. It provides no size-based bid ordering.',flush=True)
        outputs={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in out.iterdir() if p.is_file()}
        manifest=dict(source_run=str(a.run.resolve()),source_start_ns=m['start_ns'],source_load=m.get('load'),source_kind=m['kind'],solver_command=cmd,output_sha256=outputs)
        (out/'build_manifest.json').write_text(json.dumps(manifest,indent=2))
        print('Saved both tables and plots. Deadline reward multiplier:',a.deadline_w,flush=True)
        if not a.save_only:review_images(out)
    if a.no_deploy or a.save_only:return
    if not sys.stdin.isatty():
        print(f'Review complete. To deploy interactively: python3 build_bid_tables.py --deploy-reviewed {out}');return
    if input('Plots reviewed. Copy these exact tables to %s? [y/N] ' % ' and '.join(exp.SENDERS) + '').strip().lower() in ['y','yes']:deploy(out)
    else:print('Saved locally; nothing deployed.')

def review_images(out):
    import matplotlib.pyplot as plt
    for name,title in [('observed_prices.png','Observed switch-price distribution'),('bid_policies.png','SRPT and deadline policies')]:
        fig,ax=plt.subplots(figsize=(10,4));ax.imshow(plt.imread(out/name));ax.axis('off');fig.canvas.manager.set_window_title(title);fig.tight_layout()
    print('Review both plot windows; close them to continue to deployment.',flush=True)
    plt.show()
if __name__=='__main__':main()
