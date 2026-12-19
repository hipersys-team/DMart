# Market Design Notes

Consolidated notes from a design discussion on generalizing the datacenter
market implementation (`src/internet/model/market-queue-disc*.cc`,
`RL_srpt*.py`, `edf-bid-predictor*`, `tcp-market.cc`) beyond its current
hardcoded per-flow-type bidders, and on how it relates to the DMart paper
(arXiv:2602.10252) and to prior coflow-scheduling work (Varys, Sincronia).

Canonical implementation: `market-queue-disc-without-overcomm.cc` (per
clarification during this discussion — not `market-queue-disc.cc`).

---

## 1. Paper critique (DMart, arXiv:2602.10252) — key points

Cross-checked against the actual `.cc` files, not just the paper text.

- **Overcommitment / deadlock**: the `grey`-bit / `m_oversub` mechanism is
  self-correcting per round (snaps back to `m_oversub_default` exactly when
  no flow is grey — not a cumulative integrator), but there is no
  cross-switch cycle detection. No argument or mechanism rules out deadlock
  in fat-tree/ECMP topologies where a flow is blocked at two switches on
  diverging paths, or where overcommitment at switch A creates a new
  bottleneck at switch B. The `USH` (urgent) flag lets a flow force a win by
  directly overwriting the auction's top slot **without checking it actually
  beats the incumbent bid** — an unbounded escape hatch from the auction,
  and the concrete instantiation of "well-intentioned developers inducing
  strategic behavior."
- **Truthfulness / price-taking / Lipschitz**: the payment rule (winner *k*
  pays the (*k*+1)-th highest bid) is a standard multi-unit Vickrey
  generalization — truthful bidding is dominant *within one round*. The real
  gap: bids are actually on a **continuation value** (Eq. 6-style), which
  requires an expectation over *future* clearing prices — price-taking and
  deferred payment are structurally necessary for that argument to hold, not
  just "anti-gaming" flavor text. No runtime or registration-time check for
  Lipschitz continuity exists anywhere in code — the paper's defense is
  purely environmental (information restriction), which should be stated
  outright rather than left as an unresolved admission.
- **Coflow / §5.3 worked example**: bottleneck flow gets the SRPT-like
  utility; non-bottleneck flows get a deadline derived from the bottleneck's
  projected completion (MADD-style). A concrete numeric trace would resolve
  most ambiguity cheaply.
- **Deployment feasibility**: per-flow feedback is an in-band bit in the
  existing `TcpOptionBid` header (not a separate control message) — feasible
  on programmable switches, not fixed-function ASICs. Bid computation online
  cost is a single table lookup (DP solved once, offline); `use_rl=0` by
  default in `RL_srpt.py`, so the shipped strategy is actually the
  closed-form threshold rule (`ba2`), not the value-iteration output — softer
  framing needed, or turn the DP path on.
- **Evaluation gaps**: PSP (closest prior auction-based work) absent from
  baselines. No experiment directly measures *stability* despite the paper
  disclaiming global optimality in favor of it.

---

## 2. Where budgets/bidding-strategy currently come from (as found)

- `m_budget` is a hardcoded constant, **inconsistent across files**: 600
  (`edf-bid-predictor.h`, `_withRL.h`), 1000 (`edf-bid-predictor2.h`), 500
  (`RL_srpt2.py`'s `B`). `RL_srpt.py` replaces it with a CLI arg `penalty`.
  None are derived from a flow's actual SLA/value.
- Two incompatible cost models: the online EDF Monte-Carlo search
  (`edf-bid-predictor2.cc`) treats a candidate bid's cost as the bid value
  itself; `RL_srpt.py`'s value iteration correctly uses the conditional
  expected payment plus a geometric expected-stall-cost term. The latter is
  the right one to standardize on.
- `TcpSocketState` already carries real per-flow SLO plumbing that is mostly
  disconnected from actual bidding: `m_flowtype` (0=fair,1=srpt,2=edf,
  3=coflow,4=fixed), `m_deadline` (wired into the EDF bidder), and
  `m_flowUtility`/`m_utilityMetric` (a size→$ table, set at flow creation but
  only consulted once at `TcpMarket::Init()` — every other reference is
  commented out).

---

## 3. SLO → (budget, utility curve) translation

### Core idea
The DP's `penalty`/`stall_pen` term is a **shadow price of delay**. It
should decompose as `penalty(state) = V_flow · u(state)` instead of being one
hand-tuned scalar. Every SLO reduces to a loss function over completion time
— **except rate/throughput guarantees**, which are a genuinely different
object (a deficit-integral/control-loop problem, not a completion-time
loss) and should stay a structurally separate bidder, not be forced into
this framework.

### Shape-per-SLO-type mapping
| SLO | Loss shape | Resulting urgency `u` | Weight/budget source |
|---|---|---|---|
| Hard deadline | step at D | spikes as slack→0: `X/(D-X)` | $ per completed job |
| Percentile deadline | softened step, width ∝ (1-p) | soft ramp near D | $ pool ÷ expected volume |
| Latency-critical / no deadline | linear-in-time, weighted | `w/X` (Smith's-rule / weighted-SRPT index) | operator weight per class |
| Bulk / best-effort | flat, low weight | ≈const | residual budget |
| Coflow | bottleneck inherits the cliff at job deadline; others inherit bottleneck's projected ETA as their own deadline | as above, per role | job-level pool |
| Throughput/rate | **not this framework** — deficit-integral vs. promised rate | n/a | $/guaranteed-Gbps |

**SRPT is not a separate scheduling primitive.** With uniform weight `w`,
`u(X)=w/X` reproduces plain SRPT; nonuniform `w` (operator wants to spend
more on latency-critical small flows) reproduces weighted-SRPT. This is the
resolution to "do we need SRPT bidding as its own thing" — no, it's an
emergent special case of one value-density formula.

### Budget vs. SLO-target — they are not independent
Only the *ratio* of the two boundary values (`U_complete`, `U_fail`)
matters for the optimal policy — rescale so `U_complete=1`, leaving **one
free knob, λ**. Sweeping λ from 0 (unlimited spend) to ∞ (never bid) traces
a 1-D frontier `(Spend(λ), Q(λ))` for a fixed shape family. Consequences:

- Given budget `B`: bisect λ so `Spend(λ)=B`; report `Q(λ)` back as the
  achieved (not promised) probability.
- Given target `q`: bisect λ so `Q(λ)=q`; report `Spend(λ)=B_min(q)` as the
  required budget.
- Given both, with `B < B_min(q)`: **not solvable** — not a numerical
  failure, a point outside the achievable region. Do admission control
  (report `Q_max(B)` or `B_min(q)` back), never distort the shape to force
  a fit.

### Shape itself should not be a guild-imposed assumption
Assuming one fixed shape per SLO *class* is an adverse-selection problem
(screening under private client preferences). Fix: a small parametric
family (deadline location `D`, softness `κ`, maybe a near-miss floor) that
the client's own numbers determine — not an abstract knob they can't
introspect. Elicit via **2-3 concrete landmark points** ("at $10 I want 60%,
at $50 I want 90%") and fit:
```
θ* = argmin_θ  Σᵢ [ g(Bᵢ; θ) − qᵢ ]²
```
against a **precomputed, cached** frontier grid `g(B;θ)` (swept once per θ,
offline, reused across all future clients of that shape — not resolved per
client). Inconsistent landmark points (violating monotonicity) surface as a
large residual — a free diagnostic.

### If the client gives the *whole* curve, not just points
If they declare `B(q) = Value(q)` (full willingness-to-pay-for-outcome
function), λ is pinned exactly, no fitting needed. Because the DP is a
linear scalarization of (maximize quality, minimize spend), **λ equals the
local slope of the achievable frontier at whatever point it produces**
(`λ = dS/dQ`, a standard Pareto-scalarization fact — not something to
separately compute). Surplus-maximizing operating point requires marginal
value = marginal cost, giving a direct fixed point:
```
λ* = Value'(Q(λ*))
```
Solve by the same bisection machinery, matching against a derivative
instead of a fixed spend number.

---

## 4. Generic (U, λ) DP — replacing the four bidder classes

`m_fair_bidder` / `m_srpt_bidder` / `m_edf_bidder` / `m_cflow_bidder` each
hardcode a bespoke urgency shape and an independently-tuned budget constant
— reintroducing, one layer up, exactly the "no universal policy" problem
the market exists to avoid.

**State**: `(x, δ)` — remaining rounds of work, remaining rounds to
deadline. **Bellman recursion**:
```
V(x,δ) = max_b { F(b)·[V(x-1,δ-1) − λ·π(b)] + (1-F(b))·V(x,δ-1) }
V(0,δ) = U_complete   (terminal, may depend on δ for earliness bonus)
V(x,0) = U_fail
```
where `F` is the empirical price CDF (EWMA-tracked, as already implemented)
and `π(b) = E[price | price ≤ b]` is the expected second-price payment.

**This is not new math** — algebraically, `RL_srpt.py`'s existing
1-D recursion (`y[ii] = Vs[iy-1] - exp_bid[ii] - (1/cdf_F[ii]-1)*stall_pen`)
is the no-deadline reduction of the equation above with `λ` implicitly
fixed at 1 and `w(x)=stall_pen` fused together. The fix is un-fusing these
into separately-sourced `w(·)` (SLO-derived, §3) and `λ` (budget-derived,
§3), not inventing a new algorithm.

**Solve**: ordinary backward induction over `δ`, sweeping `x` at each level.
`O(δ_max · x_max · |bids|)` — sub-second at existing grid sizes (~500×500),
consistent with the slow-timescale relearning premise.

**Reductions**:
- SRPT/value-density (no deadline): drop `δ`, use the closed form
  `bid(x)=λw/(x+1)` directly (Smith's-rule optimal, not a DP special case —
  a genuinely different, independently-justified policy for this objective
  family, fed into the same 1-D-reduced engine).
- Coflow: a thin per-job coordinator identifies the bottleneck
  (`argmax x_i` across the job's flows), runs the real deadline DP on it,
  and derives a deadline for every other flow from the bottleneck's
  projected completion. Every flow — bottleneck or not — ends up running
  the *same* single-flow engine on a scalar `(x,δ)`; no separate coflow DP.
- Rate/throughput: kept structurally separate (§3), not squeezed in.

---

## 5. The "guild" — operator/client-facing translation layer

Three-layer architecture:
1. **Guild** — policy → per-entity `(B, shape θ, weight w, deadline D)`,
   hierarchical budget pools across tenants, slow-timescale pacing
   recalibration (dual-ascent on λ against realized spend — same mechanism
   as ad-exchange budget pacing).
2. **Generic DP solver** (§4) — one engine, `(state, θ, λ) → bid`.
3. **Market** — unchanged, per-RTT second-price auctions at switches.

### State scope across three scales
- **Flow-level**: native, `(x,δ)` lives in the flow's own `tcb`.
- **Job/coflow-level**: a lightweight per-job coordinator reduces a vector
  of remaining sizes down to a scalar per flow via bottleneck-identification
  — bridges to the same Scale-1 engine, no new math.
- **DC-level (Sincronia-style)**: deliberately *not* handled via bigger
  explicit state fed to the per-flow DP — the market's locally-observed
  price distribution `F` is already a decentralized, competitively-
  discovered substitute for a lot of what global state would buy (see §6).
  Genuine gap: forward-looking, multi-hop coordination that a purely local,
  current-price signal cannot provide.

### Centralization is a spectrum, not a stance to avoid
(Clarified mid-discussion: centralization is fine, even necessary in some
cases — not something to minimize on principle.)
- **No centralization**: flat operator-declared weight, pure local
  execution — right for most bulk/background traffic.
- **Periodic weight injection**: guild runs a Sincronia-style global
  ordering periodically over a demand-matrix snapshot, feeds the result in
  as a flow's weight `w` via the *existing* `m_cflow_bidder` /
  `CoflowBidPredictor` slot (`tcp-market.cc` case 3). Soft priority — a
  sufficiently desperate independent flow can still outbid it.
- **Direct override**: guild pushes a bid or the *existing* `USH` flag
  (`market-queue-disc.cc`) to force an unconditional win for a flow. Hard
  priority — but reopens the truthfulness-bypass concern flagged in §1.
  Pick per traffic class deliberately; don't default to it.
- Existing telemetry already covers most of what a centralized computation
  would need: `AuctionStatus` trace (`market-queue-disc.cc`), `FlowStatsTrace`
  / `PaymentsTrace` (`tcp-socket-base.cc`) — building the centralized side is
  mostly aggregating existing trace outputs, not new instrumentation.

---

## 6. Sincronia / centralized coflow bidder — mechanics and theory

- The switch auction is **bid-source-agnostic** — it compares numbers, not
  provenance. A centrally-computed Sincronia rank and a locally-computed
  SRPT bid can sit in the same `m_reg_max` pool and compete via the same
  second-price rule with zero changes to the auction.
- Sincronia's own algorithm is **not** a per-round MDP — it's a
  combinatorial/LP-based global ordering computed once (or on
  arrival/departure events) over a demand-matrix snapshot, producing a
  static rank, not a reactive policy. So a literal "bigger joint DP" isn't
  the right target: the general joint scheduling problem (all coupled
  flows, one MDP) is **PSPACE-hard** (Papadimitriou & Tsitsiklis 1999), a
  proven complexity barrier, not a "needs a bigger computer" problem.
- **Whittle index / restless bandits** is the right lens, and it's already
  what this system does at single-port scale: relax the joint resource
  constraint (`m_oversub` slots) via a Lagrange multiplier, decompose into
  independent per-arm (per-flow) DPs — exactly the existing `(x,δ)`
  recursion — and coordinate via a simple greedy rule (admit the highest
  indices up to the limit) — exactly what the auction already does.
  **The auction's own second-price clearing mechanism is a decentralized,
  competitively-discovered realization of Whittle's multiplier** — no
  separate centralized computation is needed at single-port scale, and
  Weber & Weiss (1990) show the index-policy approximation gets *better*,
  not worse, as the number of competing flows grows — the right direction
  for datacenter scale.
- **Genuine, unsolved gap**: multi-port coordination (a coflow's bottleneck
  flow crosses several ports over its life) is a restless bandit with
  *multiple linking constraints* (one per port), not the single constraint
  basic Whittle theory handles. `π(b)` today only reflects the current hop's
  price. Closing this needs either multi-hop price propagation (ECN-style
  feedback of downstream port prices) or a guild-computed, path-weighted
  aggregate price standing in for `π(b)`. Not solved off-the-shelf, not
  currently implemented — flagged honestly as open, closer to a research
  contribution than a known algorithm to just apply.
- Indexability (the technical condition needed for Whittle's asymptotic-
  optimality guarantee to actually hold) is not automatic for the coflow
  reward structure (bottleneck-coupled, not separable per-flow) — would
  need to be checked for this specific setup, not assumed.

---

## 7. Worked example — deadline flow, fixed λ

Illustrates that λ does **not** change every auction round even though bid
aggressiveness clearly does — the state-dependence is fully captured by the
value function itself.

Setup: `V(0,δ)=1`, `V(x,0)=0`. Toy price distribution: price is 1 w.p. 0.5,
3 w.p. 0.5 (so `b=1` wins half the time paying 1; `b=3` always wins paying
2 on average). Fix `λ=0.2` (already calibrated against the flow's *starting*
state, per §3 — not re-derived mid-flight).

| State `(x,δ)` | Slack `δ-x` | Optimal bid | V |
|---|---|---|---|
| (1,1) | 0 | 3 (aggressive) | 0.6 |
| (1,2) | 1 | 1 (patient) | 0.7 |
| (2,2) | 0 | tie (3 or 1) | 0.2 |
| (2,3) start | 1 | 1 (patient) | 0.35 |

Bid jumps from patient to aggressive exactly when slack hits zero, purely
from `V(x-1,δ-1) - V(x,δ-1)` growing — λ is the same 0.2 throughout. λ is
calibrated **once**, offline, against the flow's starting state and its
budget curve; it is only ever revisited at the slow timescale if the
*market* (price distribution `F`) drifts enough to invalidate the original
calibration (dual-ascent pacing correction) — never in response to the
flow's own state evolving, since the DP already accounts for that.

---

## Open implementation tasks (tracked)

1. Design SLO-to-(budget, utility-curve) translation spec (§3)
2. Collapse per-flowtype bidders into one generic (U, λ) DP solver (§4)
3. Implement dual-ascent budget pacing loop for λ/penalty
4. Design the guild operator policy translation layer (§5)
5. Reconcile `market-queue-disc-without-overcomm.cc` grey-index/deadlock
   changes (current code still shows bit-valued grey, no deadlock
   notification — needs sync with intended design)
6. Wire centralized coflow bidder (Sincronia-style) into the existing
   auction via `m_cflow_bidder` (soft) or `USH` (hard override) (§6)
