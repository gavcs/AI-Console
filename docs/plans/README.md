# QwO roadmap

The releases ahead, in order. Each has its own living plan in this folder once work on it starts
(steps 1 → 1.1 → 1.1.1, edited as the work goes on). `[x]` done · `[ ]` to do · `[~]` changed or dropped.

| Release | What it's about | Plan |
|---|---|---|
| 0.2.0 | First release from CI: plugins, the plugin index, the QwO name | released |
| 0.2.1 | App updates; Settings → Plugins fixes | [0.2.1.md](0.2.1.md) (released as a draft; you publish) |
| **0.2.2** | **Next.** The first real self-update; sandbox GUI apps; per-host network scope; in-app popups | [0.2.2.md](0.2.2.md) |
| 0.2.3 | "This Mac" host access for every model; plugin signing; MCP tool pinning | [0.2.3.md](0.2.3.md) |
| 0.3.0 | The UI release: Settings in the main window, scaling, resizable sidebars, smooth transitions | [0.3.0.md](0.3.0.md) |
| 0.3.x / 0.4.0 | Plugin API 1.0; the Windows and macOS VM plugins | not started |
| then | The backlog, and the ideas from the research below | see below |
| 1.0.0 | A Linux version (Windows later) | [1.0.0.md](1.0.0.md) |

## What makes QwO unique: the research (2026-12-24)

[docs/research/ai-app-complaints-and-gaps.md](../research/ai-app-complaints-and-gaps.md) gathers what
people complain about most in AI chat apps, coding agents, MCP, sandboxes and security work, and what
no product has solved. Its main finding: the loudest complaints are about failures people can't see
(quotas that shrink, agents claiming they're done, side effects nothing can undo, tools that change
after you approved them). QwO owns the sandbox, sees every vendor's quota and routes every message, so
it can promise **receipts**: what happened, what it cost, where the data went, and the evidence.

Its ideas, ranked, and where each could go (proposed; decided when the release is planned):

| # | Idea | Plugin or core | Proposed release |
|---|---|---|---|
| 1 | **Shadow-run approvals with snapshot undo**: run a command in a copy-on-write clone first, show its effects on the approval card, keep the snapshot for one-click undo; an audit log comes with it | Core | A "receipts" release after 0.3.0, before the overnight queue (which is only safe with it) |
| 2 | **Quota router + overnight queue + drift detector** (backlog 7 and 8, with notifications, 5); the queue never answers an approval itself; several accounts per vendor | Core; drift detector as a plugin | Backlog, after 1 |
| 3 | **Receipts plugin**: re-run tests independently, flag edited tests; RE findings saved only with their command, output and sandbox, hash-chained; a coverage checklist ticked by evidence | Plugin | With cross-model checking (backlog 10) |
| 4 | **Engagement scope enforced in code** (the host checks every tool call against hosts, ranges and binaries) **+ a "trifecta" meter** (untrusted input, secrets and a way out, all at once) | Plugin declares, host enforces | Builds on 0.2.2's per-host network scope |
| 5 | **MCP tool pinning**: pin each server's tool definitions, show a diff and block on change; quarantine a repo's `mcp.json`; run stdio servers in boxes | Core; scanners as plugins | 0.2.3 (with plugin signing) |
| 6 | **Enforced privacy zones** + a log of where each message went + local tokenizing of identifiers | Core; redactors as plugins | Backlog 9 |
| 7 | Malware detonation profile on the x86, Wine and Kali boxes | Plugin | With the RE plugin |
| 8 | Refusal-aware routing: retry a refused security task on a local model | Plugin | With the RE plugin |
| 9 | Context inspector (what each turn sent, what was cut); paged RE tool output and tool-group toggles | Core; paging in the RE plugin | 0.3.0 or later |
| 10–13 | Parallel-agent integrator, history import, cross-review, user-owned memory | Plugins | Crowded fields: for completeness, not to lead with |

Already crowded (don't lead with them): quota meters, side-by-side model comparison, portable memory,
front ends for parallel agents, redaction proxies. Unsolved by anyone, so QwO shouldn't claim it:
resistance to prompt injection, local-model accuracy on large binaries.

## Checks to do (not tied to a release)

- [ ] On the VM: GhidraMCP (reached over ssh on local :18089) and HexStrike (:8888) listen only on the
      VM's localhost, not 0.0.0.0 or the Tailscale interface (an audit found GhidraMCP open this way)
- [ ] The RE plugin marks output from analysed binaries as untrusted (injection through crafted binaries
      is documented)
