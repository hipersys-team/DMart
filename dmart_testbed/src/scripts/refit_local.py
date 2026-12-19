#!/usr/bin/env python3
"""Refit this sender's bidding tables from one finished DMart run (a warm-up round).

    python3 refit_local.py RUN_DIR OUT_DIR

Reads RUN_DIR/events.csv (the switch's price feedback seen by this sender), fits
the price distribution (plot_bid.py) and solves the SRPT and deadline dynamic
programs (bid_dp.py) with the same settings as build_bid_tables.py. OUT_DIR then
holds srpt_bid_strategy_0.csv and dl_bid_strategy_0.csv for the next run. Both
senders see the same switch prices, so their refits agree closely; the sweeps
call this on each sender after every warm-up run.
"""
import json, subprocess, sys
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import plot_bid, bid_dp

def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    run, out = Path(sys.argv[1]), Path(sys.argv[2])
    if json.loads((run / 'exit_status.json').read_text())['exit_code'] != 0:
        sys.exit(f'{run}: run did not finish successfully, not refitting')
    out.mkdir(parents=True, exist_ok=True)
    fitted = plot_bid.fit([run / 'events.csv'], out)
    if fitted['sources'] and sum(s['wins'] for s in fitted['sources']) == 0:
        sys.exit(f'{run}: no winning feedback; check the switch before refitting')
    subprocess.run([sys.executable, str(HERE / 'bid_dp.py'), '--cdf', str(out / 'price_cdf.csv'), '--out', str(out),
                    '--srpt-w', '0.25', '--deadline-w', '3', '--dl-p', str(bid_dp.DL_P), '--slot-us', '72',
                    '--max-slack-us', '10080', '--max-flow-bytes', '300000000'],
                   check=True, stdout=subprocess.DEVNULL)
    (out / 'build_manifest.json').write_text(json.dumps(dict(source_run=str(run.resolve()), method='refit_local.py'), indent=2))
    print(f'refit: {out}', flush=True)

if __name__ == '__main__':
    main()
