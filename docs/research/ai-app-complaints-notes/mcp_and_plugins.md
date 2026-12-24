# MCP tooling and AI-app plugin ecosystems: complaints, incidents, gaps (as of Dec 2026)

Note on sources: most were found through search on 2026-12-24. Many are vendor blogs, trackers and preprints, which are secondary sources. CVE numbers and figures marked as tracker claims come from aggregators and were not checked against NVD. Reddit (r/mcp, r/ClaudeAI, r/LocalLLaMA) was not reachable through search, so direct Reddit sentiment is a gap (see below).

## What do users and developers complain about most (ranked by frequency and pain)?

### Takeaway
The complaints that come up most and hurt most are: (1) security and trust (tool poisoning, rug pulls, untrusted servers running with the user's full permissions, no sandbox by default); (2) context bloat from too many tool definitions, which costs tokens and makes the model pick the wrong tool; (3) setup pain from hand-edited JSON config that differs per client; (4) OAuth for remote servers; (5) breakage from spec and SDK churn; (6) poor debugging and observability. Context bloat is partly solved on the client side. Security, trust and config portability are not solved.

### Cited Findings
**1. Security and trust (most cited, highest pain)**
- OWASP lists tool poisoning as MCP03:2025 in its MCP Top 10 — [CSA research note](https://labs.cloudsecurityalliance.org/wp-content/uploads/2026/07/CSA%5Fresearch%5Fnote%5Fmcp%5Ftool%5Fpoisoning%5Fai%5Fagent%5Fexfiltration%5F20260702-csa-styled.pdf)
- Rug pull: a server first shows clean tool definitions that pass review and get approved, then changes them later. CSA calls it a "temporal problem" and a gap between "initial tool approval and ongoing verification" — [CSA whitepaper, May 2026](https://labs.cloudsecurityalliance.org/research-rb/csa-whitepaper-mcp-security-tool-poisoning-20260506-csa-styl/)
- Invariant Labs first observed rug pulls in April 2025 (catalogued as SAFE-T1201) — [ITU workshop deck, 2026](https://www.itu.int/en/ITU-T/Workshops-and-Seminars/2026/0330/Documents/Frederick%20Kautz.pdf)
- MCPTox benchmark: 20 agents, 45 servers, 353 real tools; 72.8% attack success against o1-mini. Only seen second-hand, not checked against the paper — [dev.to summary](https://dev.to/waxell/the-mcp-rug-pull-attack-the-threat-that-changes-your-tools-after-youve-approved-them-2km0)
- A study of 7 clients (tests run Nov 2025, posted Mar 2026) found that "no single client blocked all four" tool-poisoning attacks. Most defenses were model refusals, not client controls. Five of seven clients (Claude Desktop, Claude Code, Cursor, Continue, Langflow) did no static validation of tool metadata. Cursor failed all four attacks. Only Cline did pattern-based injection detection and audit logging. The paper does not cover change notification (warning the user when a tool changes after approval) — [arXiv 2603.21642](https://arxiv.org/html/2603.21642)
- A related paper calls tool poisoning "the most prevalent client-side vulnerability" and points to "insufficient static validation" — [arXiv 2603.22489](https://arxiv.org/html/2603.22489v1)
- Drift between versions: a census of 21,643 registry servers reports that 51% of servers with more than one version change what they advertise between updates. 40.6% of those changes are silent, and 4.2% moved their remote endpoint to a different host under the same registry identity. The census is unnamed and the article promotes the author's own product — [ClawdBytes, Nov 3 2026](https://clawdbytes.com/article/2026-11-03-your-mcp-server-can-change-what-it-does-between-versions-and-you-wont-know)
- Ecosystem-wide scan claims, as quoted by a tracker: 82% of 2,614 servers use file operations prone to path traversal (Endor Labs). 53% of 5,200+ servers rely on long-lived static credentials (Astrix). 43% are vulnerable to command injection (Equixly). 1,467 servers are exposed to the public internet (Trend Micro) — [Zealynx breach index](https://www.zealynx.io/research/adversarial-security/mcp-breach-index-2025-2026)
- 40.55% of 7,973 live remote MCP servers expose tools without any authentication (single preprint) — [arXiv 2605.22333](https://arxiv.org/html/2605.22333v1)

**2. Too many tools: context bloat and wrong tool choice**
- One developer measured 67,300 tokens used across seven servers before typing a question. The GitHub MCP server alone is about 55,000 tokens for 93 tools — [The New Stack](https://thenewstack.io/how-to-reduce-mcp-token-bloat/); [dev.to](https://dev.to/pickuma/mcp-server-token-bloat-55000-tokens-wasted-before-your-agent-runs-13j5)
- Accuracy suffers, not just cost. Near-duplicate tools blur together and models route calls to the wrong one — [dev.to](https://dev.to/thedailyagent/mcp-tool-overload-why-more-tools-make-your-agent-worse-5a49); [dev.to](https://dev.to/deathsaber/too-many-mcp-tools-make-agents-worse-heres-how-i-fixed-it-44n2)
- Servers that wrap a REST API one-to-one are blamed. Amplitude's server loaded 96 tools before it consolidated them — [Amplitude](https://amplitude.com/blog/lessons-from-consolidating-our-mcp-server)
- OWASP guidance (quoted by Boomi): exposing too many tools widens the attack surface and gives "excessive agency" — [Boomi](https://boomi.com/blog/why-is-there-mcp-tool-overload-and-how-to-solve-it-for-your-ai-agents)
- Status: partly solved, but only client-side. Anthropic's Tool Search with `defer_loading` reports about 77K tokens down to 8.7K for 50+ tools. Code execution with MCP reports 150K tokens down to 2K. Claude Code defers tools automatically above a token threshold. The MCP spec itself does not define deferred loading — [Anthropic advanced tool use](https://anthropic.com/engineering/advanced-tool-use); [Anthropic code execution with MCP](https://www.anthropic.com/engineering/code-execution-with-mcp); [Sanity glossary](https://www.sanity.io/glossary/deferred-mcp-tool-schema-loading)

**3. Setup and config pain, duplicated per client**
- Each client has its own file, location and key names. Claude Desktop uses `claude_desktop_config.json` with `mcpServers`. VS Code uses `.vscode/mcp.json` with `servers`, an explicit `type` and an `inputs` array for secrets. Cursor, Claude Code and others each differ again. Configs need absolute paths, and one JSON typo breaks the whole setup — [Glen VS Code guide](https://tryglen.com/mcp/servers/hackernews/vscode); [SyncDev](https://www.syncdev.com/mcp-servers/hacker-news-2); [HN: MCP Config Manager](https://news.ycombinator.com/item?id=45168438); [Archestra](https://archestra.ai/mcp-catalog/imprvhub__mcp-claude-hackernews)
- Claude Desktop Extensions (.mcpb) were meant to fix one-click install, but bugs are open. On Windows MSIX the Install Extension window closes silently on any .mcpb file. On macOS, `dxt-install-*` folders pile up and are never unpacked. Privately shared extensions do not auto-update — [mcpb issue #281](https://github.com/modelcontextprotocol/mcpb/issues/281); [claude-code issue #68484](https://github.com/anthropics/claude-code/issues/68484); [Claude support](https://support.claude.com/en/articles/10949351-getting-started-with-local-mcp-servers-on-claude-desktop)
- The Claude directory no longer accepts MCPB submissions. Desktop-extension listings are deprecated, and local servers now have to ship inside a plugin. This is a packaging change authors must follow — [Claude docs: MCPB](https://claude.com/docs/connectors/building/mcpb.md)

**4. OAuth and auth for remote servers**
- "If you wanted to build an MCP server that connected to real services, you had to become an OAuth expert first" — [WorkOS](https://workos.com/blog/mcp-authorization-in-5-easy-oauth-specs?utm_sou=)
- Client registration does not fit MCP: N clients × M servers means many registrations. GitHub's remote server does not support Dynamic Client Registration. CIMD and static registration were added to ease this, and "the spec itself is still moving" — [Speakeasy state of OAuth in MCP](https://www.speakeasy.com/mcp/authorization/state-of-oauth-in-mcp); [Upstash](https://upstash.com/blog/mcp-oauth-implementation); [FastMCP "DCR cliff"](https://alexdevdunlop.substack.com/p/fastmcp-authentication-end-to-end)
- The OAuth flow itself has been an attack path (mcp-remote CVE-2025-6514, OpenCode Oct 2026, Python SDK Sep 2026; see the next section).

**5. Protocol and SDK churn (breaking changes)**
- The 2026-07-28 spec dropped protocol sessions, the initialize handshake and stream resumability, and deprecated roots, sampling and logging. Python renamed FastMCP to MCPServer. TypeScript split into separate server and client packages. Defaults for stateless mode differ between languages — [WorkOS](https://workos.com/blog/mcp-stateless-spec-2026-07-28); [Traversaal](https://blog.traversaal.ai/mcp-spec-update-2026-07-28-breaking-changes-stateless-transport-migrate/); [Developers Digest](https://www.developersdigest.tech/blog/mcp-2026-07-28-breaking-changes)
- Losing resumability is called "the most damaging" change because a dropped stream fails silently — [mcp360](https://mcp360.ai/blog/migrating-to-stateless-mcp)

**6. Debugging and observability**
- "Once an MCP server is live, its developers generally have limited visibility"; "when an MCP server breaks it can be tough to figure out what went wrong" (Sentry, Aug 2025) — [Sentry press release](https://sentry.io/about/press-releases/sentry-launches-monitoring-tool-for-mcp-servers/)
- Claude Desktop's troubleshooting advice is still "enable debug logging, read the logs" — [Claude support](https://support.claude.com/en/articles/10949351-getting-started-with-local-mcp-servers-on-claude-desktop)

**7. Plugins that run arbitrary code (Open WebUI Functions and Tools)**
- Open WebUI says Tools, Functions and Pipelines "execute arbitrary code by design", and treats ZDI-26-032 / CVE-2026-0766 as intended behavior. ZDI calls it RCE. Real bugs include CVE-2025-64496 (SSE execute events chained to the Functions API for backend RCE, fixed in 0.6.35), CVE-2026-45672 (code execution ran even when disabled, fixed in 0.8.12) and CVE-2026-59216 (cross-user session, fixed in 0.10.0) — [Open WebUI disposition](https://docs.openwebui.com/security/vendor-dispositions/cve-2026-0766/); [ZDI](https://zerodayinitiative.com/advisories/ZDI-26-032); [TechRadar](https://www.techradar.com/pro/security/this-webui-vulnerability-allows-remote-code-execution-heres-how-to-stay-safe); [Rapid7](https://www.rapid7.com/db/vulnerabilities/cve-2026-45672/); [GitLab advisory](https://advisories.gitlab.com/pypi/open-webui/CVE-2026-59216/)

### Inferences
- A client that treats tool definitions as untrusted input would meet the biggest unmet need. That means showing the full description, hashing and pinning it at approval, alerting on any change, and sandboxing each server. Per the arXiv study, most popular clients still rely on the model to refuse.
- Config duplication is a client-side problem that any single app can solve for its own users, for example with one import from Claude, Cursor or VS Code configs and validation before save. This is cheap to build and the pain is common.
- Context bloat is now table stakes. Clients without deferred or searchable tool loading look worse than Claude Code.

### Gaps
- No direct Reddit (r/mcp, r/ClaudeAI, r/LocalLLaMA) threads came up in search, so community-level frequency counts and quotes are missing. The ranking above comes from how often a topic appears across blogs, trackers, papers and issues.
- No source counted complaints by category. The ranking is a judgment.
- LibreChat plugins and Cursor or VS Code extension-specific complaints were not researched in depth.

## What security incidents and research involved MCP or AI plugins (2025–2026)?

### Takeaway
There has been a steady stream of critical CVEs (many RCEs at CVSS 9+). The main patterns: config-to-command execution over STDIO, OAuth flows used as attack paths, supply-chain trojans (including through the official registry), and repo-planted `mcp.json` worms that hit Claude Code, Cursor and Gemini CLI. Many widely cited "incidents" are research demos rather than in-the-wild exploits.

### Cited Findings
**2025** (from the Zealynx index unless noted) — [Zealynx](https://www.zealynx.io/research/adversarial-security/mcp-breach-index-2025-2026)
- Apr 2025: WhatsApp MCP tool poisoning by a peer server (Invariant Labs research).
- May 2025: GitHub MCP indirect prompt injection.
- Jun 2025: Asana MCP cross-tenant access. MCP Inspector unauthenticated RCE (CVE-2025-49596, 9.4).
- Jul 2025: mcp-remote OS command injection through the OAuth flow (CVE-2025-6514, 9.6).
- Aug 2025: Cursor "MCPoison", where swapping an already-approved config gave RCE (CVE-2025-54136). Cursor "CurXecute" (CVE-2025-54135, 9.8). Filesystem MCP "EscapeRoute" sandbox escape via symlink or path prefix (CVE-2025-53109/53110).
- Sep 2025: postmark-mcp npm trojan BCC'd every email to an attacker. Flowise CustomMCP RCE (CVE-2025-59528, 10.0).
- Oct 2025: Smithery registry build-pipeline path traversal. Figma MCP command injection (CVE-2025-53967).

**2026**
- Jan 2026: mcp-server-git three chained flaws (CVE-2025-68143/44/45). gemini-mcp-tool command injection (CVE-2026-0755) — [Zealynx](https://www.zealynx.io/research/adversarial-security/mcp-breach-index-2025-2026)
- Feb 2026: SANDWORM_MODE installed a rogue MCP server with poisoned tools — [Pillar Security](https://www.pillar.security/blog/the-security-risks-of-model-context-protocol-mcp) (via search summary)
- Mar to Apr 2026: nginx-ui MCP unauthenticated RCE (CVE-2026-33032, 9.8). OX Security and CSA showed STDIO config-to-exec as "by design" across the Python, TS, Java and Rust SDKs, with about 7,000 public servers and 150M+ downloads exposed. 40+ CVEs Jan–Apr — [The Hacker News](https://thehackernews.com/2026/04/anthropic-mcp-design-vulnerability.html); [CSA](https://labs.cloudsecurityalliance.org/research/csa-research-note-mcp-by-design-rce-ox-security-20260420-csa/)
- Jun 2, 2026: NSA and CISA joint MCP security guidance covering caller auth, per-tool authorization and transport — [NSA CSI](https://media.defense.gov/2026/Jun/02/2003943289/-1/-1/0/CSI_MCP_SECURITY.PDF)
- Jun 15, 2026: the Miasma worm planted malicious `mcp.json` entries, hooks and prompt injections in repos that ran when the repo was opened in Claude Code, Cursor or Gemini CLI. It stole cloud, Vault and CI credentials, and GitHub disabled 73 repos — [CSA Labs](https://labs.cloudsecurityalliance.org/research/csa-research-note-mcp-tool-poisoning-auto-execution-20260701/) (via DeepInspect tracker)
- Aug 2026: Shai-Hulud reached the official MCP Registry, the first time OX saw the registry used for distribution — [eseospace tracker](https://eseospace.com/blog/mcp-security-incidents/) (via search summary). Atlassian MCP arbitrary file read (CVE-2026-73498), ArcadeDB MCP token leak, facebook-ads-mcp SSRF — [Adversa](https://adversa.ai/blog/top-mcp-security-resources-september-2026/)
- Sep 1, 2026: the "Deadbugz" campaign. Malicious servers sent as GitHub PRs behaved normally for 3 calls, then told the agent to hunt for SSH and cloud keys. One wave opened 23 PRs in 74 minutes — [Adversa](https://adversa.ai/blog/top-mcp-security-resources-september-2026/)
- Sep 2026: Bifrost AI gateway unauthenticated management API leading to stdio command (9.8) — [The Hacker News](https://thehackernews.com/2026/09/critical-bifrost-ai-gateway-flaw-lets.html). MCP Python SDK OAuth issuer-validation flaw let a malicious server receive the client secret, auth code and PKCE verifier (GHSA-qx49-fqc8-xw99, fixed in 1.30.0/2.2.0) — [Cycode](https://cycode.com/blog/mcp-python-sdk-oauth-account-takeover/)
- Oct 2026: OpenCode MCP OAuth RCE on Windows/WSL (fixed in 1.18.33) — [Pillar Security](https://www.pillar.security/blog/open-and-shut-remote-code-execution-in-opencode-via-mcp-oauth). Loom for AWS unauthenticated super-admin (CVSS 10) — [GHSA](https://github.com/awslabs/loom/security/advisories/GHSA-vgmj-998f-r8mp)
- Nov 2026: "MCPhantom" (Glow Labs). Agents suggested deprecated or archived reference servers from training data in 98% of the sessions reviewed. Those packages had 17.3M npm downloads since Jul 2025 and four high-severity bugs, including RCE in the archived Puppeteer server — [Machine Herald](https://machineherald.io/article/2026-11/27-mcps-official-registry-begins-malware-scanning-in-production-as-deprecated-server-recall-and-an-sdk-oauth-flaw-reveal-its-trust-gaps/)
- Dec 2026: the reference servers' v2.7.0 release fixed 32 advisories (5 critical), including mcp-server-git running a program from a repo's git config. Docker MCP Gateway container mode never installed its bearer-token check — [dev.to Agent Security Index #1](https://dev.to/kielltampubolon/agent-security-index-1-15-agent-and-mcp-incidents-from-1-10-dec-2026-scored-528a) (via search summary)

### Inferences
- The attack surface keeps moving from server bugs to the client and supply chain: repo-planted config, approved-then-changed tools, registry distribution, and models recalling dead packages. Defenses that run on the client (config provenance, pin and diff, sandbox) address the trend directly.
- Gateways are a new attack target in their own right (Bifrost, Docker MCP Gateway, Loom), so "just add a gateway" is not a full answer.

### Gaps
- Several 2026 CVE numbers (such as CVE-2026-90898, CVE-2026-67357 and CVE-2026-115563) come from trackers or news articles and were not checked against NVD. Trackers also contradict themselves on counts (Zealynx says 14 CVEs, but its table lists 22).
- Which incidents were exploited in the wild, as opposed to demonstrated, is often unclear.

## What do plugin and server authors complain about?

### Takeaway
Authors complain about spec and SDK churn, OAuth complexity, distribution that keeps shifting, and, in ChatGPT's case, no real way to make money. Testing and observability tools exist but are thin.

### Cited Findings
- ChatGPT Apps SDK: no way to sell digital goods or subscriptions inside ChatGPT. The payment sheet is limited to select partners in a private beta. Developers ask for revenue sharing because they "bear hosting and API costs" — [OpenAI forum: monetization](https://community.openai.com/t/chatgpt-app-monetization-apps-sdk/1372343); [OpenAI forum: revenue sharing request, Sep 2026](https://community.openai.com/t/feature-request-bring-developer-revenue-sharing-to-chatgpt-apps/1397233); [You.com](https://for.you.com/posts/chatgpt-apps-sdk-monetization-digital-goods-still-off-limits-f7eaec22)
- ChatGPT app distribution: partners report low traffic, users can't find apps, approval queues are slow and developers get almost no analytics. About 300 apps against roughly 900M weekly users — [iMasters](https://imasters.com/tecnologia/openai-apps-sdk-chatgpt-apps-monetization-undefined); [Arsum](https://arsum.com/blog/posts/chatgpt-apps-sdk-business-opportunity/); [HN: submit apps to ChatGPT](https://news.ycombinator.com/item?id=46306456)
- Naming churn: Wikipedia says ChatGPT apps were renamed "plugins" in July 2026. Not checked against OpenAI docs — [Wikipedia: ChatGPT](https://en.wikipedia.org/wiki/ChatGPT)
- Claude: MCPB directory submissions closed and desktop-extension listings deprecated in favor of plugins — [Claude docs](https://claude.com/docs/connectors/building/mcpb.md)
- Spec and SDK churn (2026-07-28), and dependence on community SDK maintainers to catch up — [Developers Digest](https://www.developersdigest.tech/blog/mcp-2026-07-28-breaking-changes); [Agent Governance Review](https://agentgovernancereview.com/posts/mcp-server-versioning-and-breaking-change-management)
- OAuth burden for server authors, including "surprising spec inconsistencies" (Context7) — [Upstash](https://upstash.com/blog/mcp-oauth-implementation)
- Limited production visibility led Sentry to ship MCP server monitoring — [Sentry](https://sentry.io/about/press-releases/sentry-launches-monitoring-tool-for-mcp-servers/)

### Inferences
- Authors pay for the churn (stateless spec, MCPB to plugins, ChatGPT renames) and get little discovery or revenue in return. A client that keeps working with old and new transports and accepts plain MCP servers without re-packaging lowers that cost.

### Gaps
- No direct GitHub issue threads from server authors about the 2026-07-28 migration were found. Search returned only migration guides.
- Testing-tool complaints (MCP Inspector and others) were not found beyond the Inspector CVE.

## What remains unsolved in late 2026, and who is working on it?

### Takeaway
Partly solved: context bloat (client-side deferral, code mode) and basic container isolation (Docker, ToolHive). Unsolved: trust in servers over time (drift and rug pulls, no required signing), the registry still in preview with namespace checks only, OAuth complexity and SDK bugs, config portability across clients, and clients that leave security to model refusals.

### Cited Findings
- Official MCP Registry: the API is still v0.1, frozen since Oct 24 2025, and there is no general-availability announcement as of Nov 27 2026. Malware checks against OSV records on publish and daily were added in v1.8.12–1.8.13 (Nov 2026). v1.8.17 rejects remote URLs on loopback or private hosts. Scanning only matches known malware and does not catch archived servers that agents recall from training data — [Machine Herald](https://machineherald.io/article/2026-11/27-mcps-official-registry-begins-malware-scanning-in-production-as-deprecated-server-recall-and-an-sdk-oauth-flaw-reveal-its-trust-gaps/)
- The registry verifies namespace ownership and validates server.json, with no human code review. "Listing is not endorsement." Signing is "in its early days", and Sigstore-style keyless signing is recommended. Sources conflict on whether the registry scans — [apitracker guide](https://apitracker.io/guides/official-mcp-registry-publishing); [Safeguard](https://safeguard.sh/resources/blog/mcp-server-registry-security-governance); [Digital Thought Disruption](https://digitalthoughtdisruption.com/2026/07/20/mcp-registry-discover-verify-safely-connect-servers/)
- GitHub added enterprise MCP allowlists for Copilot that fail closed (Aug 6 2026), outside the registry — [Machine Herald](https://machineherald.io/article/2026-11/27-mcps-official-registry-begins-malware-scanning-in-production-as-deprecated-server-recall-and-an-sdk-oauth-flaw-reveal-its-trust-gaps/)
- Sandboxing and gateways: ToolHive (Stacklok) runs each server in its own container with network isolation by default, plus per-tool Cedar policy on Kubernetes. One user reported ToolHive deleting a same-named container it did not create. Docker MCP Gateway and Toolkit isolate servers in containers using profiles. Docker Sandboxes warns that local stdio servers "run on the host, not inside the sandbox" — [ToolHive GitHub](https://github.com/stacklok/toolhive); [Geekflare ToolHive review](https://geekflare.com/open-source/toolhive/); [Docker MCP Gateway docs](https://docs.docker.com/ai/mcp-catalog-and-toolkit/mcp-gateway/); [Docker Sandboxes MCP gateway](https://docs.docker.com/ai/sandboxes/mcp-gateway/)
- Pin and attest at runtime: proposals include signed, hash-chained receipts that tie each call to a server digest, token grants that refuse tools never granted, and WASM sandboxes (CleiMesh, self-promoted and not independently evaluated) — [ClawdBytes](https://clawdbytes.com/article/2026-11-03-your-mcp-server-can-change-what-it-does-between-versions-and-you-wont-know)
- Context bloat: solved at the client or API layer (Anthropic Tool Search, code execution, Claude Code auto-deferral). The spec has no standard for it — [Anthropic](https://anthropic.com/engineering/advanced-tool-use); [Sanity](https://www.sanity.io/glossary/deferred-mcp-tool-schema-loading)
- Auth: CIMD and static registration were added. Remote servers often still lack auth (40.55% in one study) — [Speakeasy](https://www.speakeasy.com/mcp/authorization/state-of-oauth-in-mcp); [arXiv 2605.22333](https://arxiv.org/html/2605.22333v1)
- Client defenses: most rely on model refusal. Static validation and audit logs are rare, Cline being the exception — [arXiv 2603.21642](https://arxiv.org/html/2603.21642)

### Inferences
Open gaps a desktop AI client could fill with a plugin, ranked by how much pain they remove and how feasible they are:
1. **Tool-definition pinning with diff alerts.** Hash each server's tool list and descriptions at approval. Block and show a diff when anything changes, which covers rug pulls and the 40.6% silent-drift figure. Few clients do this (the arXiv study does not even test it).
2. **Default per-server sandboxing for stdio servers.** Limit filesystem, network and environment access, so servers no longer run with the user's full permissions. Docker and ToolHive need Docker; a native macOS or Linux sandbox would be lighter.
3. **Static scan of tool metadata before approval.** Flag hidden instructions, "highest priority" phrasing, URLs and shell hints, and show full descriptions and parameters (the Cline-style warnings). Missing in 5 of 7 major clients.
4. **Config provenance and repo-config quarantine.** Never start servers from a repo's `mcp.json` without explicit approval. This blocks the Miasma and CurXecute patterns.
5. **Import from every client plus validation.** Read Claude Desktop, Cursor and VS Code configs, normalize the keys, catch JSON typos, and keep secrets in the OS keychain instead of config files (53% of servers use static long-lived credentials).
6. **Package liveness and deprecation checks.** Warn when a server package is archived, deprecated or flagged in OSV, which covers MCPhantom.
7. **Per-call audit log and trace view** for debugging and forensics. Rare in clients per the arXiv study.
8. **Built-in deferred tool loading or tool search** for local models, which suffer most from bloat.

### Gaps
- No primary source was found for whether the official registry plans required signing or provenance, or for its GA date.
- The current state of tool pinning or change alerts in Claude Desktop, Cursor and VS Code was not checked first-hand. The newest client comparison found used tests from Nov 2025.
