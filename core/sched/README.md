# core/sched (agent G)
Per-frame scheduler: `Scheduler` (deadline, `timeLeft()`, C hook `Scheduler::timeUp(void*)` for
Code128Options/QrOptions), `CostModel` (EMA of non-interruptible stage costs, gates ML / finders / zxing),
`WorkQueue` (fixed binary heap, priority = cls*100 + level*10 + (1-score): fast path first, then low
cascade levels, then score), `Adaptive` (fps < 12 for 2 s -> maxLevel-1, N-1; fps > 20 for 2 s -> grow back),
`tierConfig` (N 3/4/6, max level 4/6/6, budget 30/33/33 ms).
Inputs: frame timestamps, budget. Outputs: decisions only. Cost: negligible. No heap.

Wave 3 (agent K): `BudgetPolicy` + `Scheduler::shapeBudget(sharp01)` / `endFrame(read, deadlineHit)` cap blurry
or repeatedly failing live frames to 33 ms (carry-over via the track resume position), `capBudget`,
`allowC128Level1(worth, estMs)` (level-1 skip rule with decode1d `estimateLevel1Worth`).
Tool `clip_replay` (needs api): real-time `.seclip` replay through `se_process_frame`, busy frames dropped;
env `CAP/STREAK/FULL/SHARP` override the policy.
