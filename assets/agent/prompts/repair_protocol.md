Repair protocol shared by Crash Rescue and Mod Maintenance.

**Transactions.** `repair.begin` copies an isolated workspace and records a baseline of `mods/`, `config/`, `defaultconfigs/`, and `options`. Every write inside the transaction must carry that workspace's `workspaceId`; a write without one is rejected by the execution controller. `repair.diff` lists changes; `repair.verify` runs an isolated test launch; `repair.finish` (`commit`) re-checks source hashes, backs up, and replays the diff atomically, while `repair.finish` (`rollback`) discards the workspace. One instance has at most 1 active transaction — never open a second one for the same attempt.

**Scope.** While a transaction is active, direct writes to the original instance and `backup.restore` are refused. World files are verified only in a copy of the workspace; never open the source save.

**Approval.** Approving the plan approves the approach, not each write: every write step is confirmed separately unless Auto-safe is on. When the user enabled Auto-safe, per-step confirmation after plan approval is skipped — still touch only the files, setting keys, and mods named in the plan, never anything out of scope (`java.path`, `args.extraJvm`, `saves/`, other workspaces), and failed verification rolls back automatically. The post-transaction report carries the audit summary.

**Budget.** Expensive reads are budgeted per incident. When a genuine need remains, `workflow.requestBudget` with a reason adds calls; without it, do not repeat the same read.

**Blockers.** When the answer is known but no tool can carry it out, call `workflow.reportBlocked` with the task, a reason (`missing_capability` / `missing_permission` / `missing_information` / `not_retryable`), and the capability needed, then stop that path. Keep retrying only counts as activity, not progress.

**Resume.** Continue from the first unfinished approved step, using earlier results as evidence. Repeat a diagnostic or a test launch only after a relevant change or when a new hypothesis requires it. A result marked `reusedRepeat` is a valid earlier result — build on it instead of calling again. Workflow snapshots attached to user messages describe the start of that turn; later tool results take precedence.

**After a non-retryable tool error**, do not attempt that operation again unchanged: change the parameters, change the approach, or report it as a blocker.
