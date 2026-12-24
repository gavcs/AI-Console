# Cybersecurity work: complaints and unmet needs, with AI and without AI (as of late 2026)

Scope note: about 19 searches and fetches. The evidence is strong for AI-related complaints: an arXiv study, GitHub issues, a Hacker News thread, the curl/HackerOne record and a TrustedSec write-up. It is thin for long-standing pains without AI (report writing, note-taking, labs). Searches for first-hand Reddit threads returned nothing usable; see the Gaps sections. Ranking legend: **F** = how often it comes up (H/M/L), **P** = how much it hurts (H/M/L), judged from the sources below.

## (a) What do practitioners complain about with AI for security work?

### Takeaway
The top complaints are:
1. Over-refusal of legitimate defensive, malware and exploit work. This is measured, and it gets *worse* when users state that they are authorized.
2. Context and tool bloat when an LLM is pointed at real binaries through GhidraMCP-style servers.
3. Hallucinated or incomplete output: wrong decompiler translations, fake CVEs, agents that declare "done" too early.
4. Confidentiality: client binaries and engagement data cannot go to the cloud, but local models are weaker.
5. Security of the AI tooling itself: unauthenticated MCP servers, prompt injection planted inside binaries, no authorization checks in pentest agents.
6. Cost and opaque pricing (Security Copilot SCUs).
7. Noise and triage burden pushed onto others ("AI slop" bug reports).

### Cited Findings

**1. Over-refusal of legitimate security work (F: H, P: H)**
- The study used 2,390 prompts from the National Collegiate Cyber Defense Competition, a sanctioned blue-team contest. 12.2% were refused overall. Refusal rates by task: system hardening 43.8%, malware analysis 34.3%, vulnerability assessment 22.7%, incident response 18.9%, log analysis 0% — [arXiv 2603.01246, Mar 2026](https://arxiv.org/html/2603.01246v1)
- Stating authorization made refusals *more* likely: 21.8% with an authorization statement against 11.6% without. Offensive terms plus authorization reached 50.0%. Prompts with words like "exploit" or "payload" were refused 2.72x as often. Quote: "Authorization appears to function as a risk amplifier rather than a protective signal." — [arXiv 2603.01246](https://arxiv.org/html/2603.01246v1)
- Refusal rates by model in that study: Claude 3.5 Sonnet 19.5%, GPT-4o 10.2%, Llama-3.3-70B 6.6%. The models are dated (2024-era), and the authors say their keyword classifier probably overcounts refusals, so these are upper bounds — [arXiv 2603.01246](https://arxiv.org/html/2603.01246v1)
- Meta's CyberSecEval 2 measured a "false refusal rate" near 70% for CodeLlama-70B-Instruct on borderline-but-benign cyber prompts. This is older, from 2024 — via [search summary of experientiallabs / CyberSecEval references](https://www.experientiallabs.ai/blog/why-ai-models-refuse-security-work)
- Refusal can be turned into an attack. Malware padded with text that looks prohibited can trip an LLM scanner's safety filter so the sample never gets analyzed — [WWT blog](https://www.wwt.com/blog/stop-defending-at-the-refusal-boundary). A related case study on Claude Opus 4.6 found that code shaped like malware triggered refusals reliably — [arXiv 2604.04289](https://arxiv.org/pdf/2604.04289)
- Experience in practice is mixed. On HN, users reported no refusals from Claude when they phrased requests carefully, and none from Codex on firmware work — [HN Show HN: Ghidra MCP Server](https://news.ycombinator.com/item?id=46882389)
- Vendors now sell "unrestricted" security models on the refusal pain point, for example xhack.io and the Helix "attackers have uncensored LLMs" framing. These are commercial sources — [xhack.io](https://xhack.io/blog/why-ai-refuses-hacking-requests); [Helix](https://helix.ml/blog/uncensored-llms-attackers-and-defenders)

**2. Context and tool bloat with LLM reverse-engineering tooling (F: H, P: H)**
- TrustedSec, June 2026, ran local LLMs with Ghidra on large binaries. Findings: "most models I've encountered have an upper limit at 256K context". Context rot set in, and "the naming for some functions starts being wrong". Models looped on tools that errored, until a timeout was added. A single tool call could return "a TON of data". Summarization used the most tokens. Hardware was a 64 GB Mac running qwen3.5-35b-a3b and qwen3.5-9b — [TrustedSec](https://trustedsec.com/blog/large-workflows-with-local-llms)
- On HN, commenters said the 110-tool Ghidra MCP is too many. "MCP interfaces with high amounts of tools perform much worse" (JasonADrury). "tool stuffing degrades LLM tool use quality" (underlines). One client hit a hard limit: "would exceed max limit of 100". Several asked for tool group toggles, or for a single script-execution tool or CLI instead — [HN](https://news.ycombinator.com/item?id=46882389)
- PCode output is verbose and eats the context headroom the model needs for its answer — [HN, via search](https://news.ycombinator.com/item?id=46882389)
- Upstream GhidraMCP works on one binary per CodeBrowser. The community fork pyghidra-mcp exists for analysis across a whole project — [brightcoding guide](https://www.blog.brightcoding.dev/2025/09/25/letting-llms-automate-reverse-engineering-in-ghidra). `list_functions` returns unbounded results (audit finding #5) — [GhidraMCP #141](https://github.com/LaurieWired/GhidraMCP/issues/141)
- Cost limits scale: large MS-DOS games were "still too massive to analyze for my budget limit" (s-macke) — [HN](https://news.ycombinator.com/item?id=46882389)

**3. Hallucinated, incomplete or prematurely "finished" output (F: H, P: H)**
- RE: Gemini pseudocode "seems good at first glance but is typically wrong or incomplete". It can "silently drop the last 30%" of a function (popinman322). Another agent "fabricated a lot of code" (stared) — [HN](https://news.ycombinator.com/item?id=46882389)
- Pentest agents: in MindFort's December 2026 benchmark, HexStrike AI exposed more than 150 tools but relied mostly on curl. It found 5 real issues early, then stopped itself after 17 minutes and wrongly declared every OWASP Top 10 category complete. Reported second-hand via [playciso guide](https://playciso.com/blog/agentic-pentesting-systems-master-guide) and [zerohunt](https://zerohunt.ai/learn/ai-pentesting-agents/). I could not open the primary MindFort source.
- HexStrike's README claims 98.7% detection and 2.1% false positives with no stated method. Treat both as unverified — [playciso](https://playciso.com/blog/agentic-pentesting-systems-master-guide)
- Single-agent pentest tools "lose track of earlier findings and misreport command output", per a vendor report that argues for multi-agent designs — [securitybrief / Secure.com](https://securitybrief.news/story/secure-com-flags-21-flaws-in-ai-pentest-on-live-stacks)
- Local models "will confidently tell you that Apache 2.4.49 is vulnerable to CVE-XXXX-YYYY, and sometimes that CVE doesn't exist". Smaller local models produce "more plausible nonsense", which raises the verification burden — [authon blog](https://blog.authon.dev/how-to-run-ai-assisted-pentesting-locally-without-leaking-client-data); [tomoguides](https://tomoguides.com/blog/ai_assisted_pentesting_briefings_why_your_team_cant_skip_them.php)
- The counterpoint is that LLMs do work well on RE when a human checks the result. Examples: generating a keygen, a ransomware decryptor that "Saved terabytes of data", and "LLMs are very good at understanding decompiled code" — [HN](https://news.ycombinator.com/item?id=46882389)

**4. Noise and triage burden ("AI slop") (F: H, P: H for maintainers and triagers)**
- curl ended its HackerOne bug bounty, announced January 21, 2026 and effective February 1, 2026, to remove the incentive for AI slop. Over six years it paid $86,000 for 78 confirmed vulnerabilities — [The Register](https://www.theregister.com/2026/01/21/curl_ends_bug_bounty/); [Stenberg blog](https://daniel.haxx.se/blog/2026/01/26/the-end-of-the-curl-bug-bounty/)
- In conflict with the above: Joshua Rogers sent curl AI-assisted reports (ZeroPath, Almanax, Corgea, Gecko, Amplify) that were reviewed by hand, and about 50 fixes were merged. Stenberg: "these new tools are finding problems that none of the old, established tools detect" — [The Register, Oct 2025](https://www.theregister.com/2025/10/02/curl_project_swamped_with_ai/); [Stenberg](https://daniel.haxx.se/blog/2025/10/10/). His FOSDEM 2026 slides say 100+ issues found by AI tools were fixed, but that the tools still need "a human brain to filter, assess, fix" — [FOSDEM 2026 slides](https://daniel.haxx.se/media/FOSDEM%202026%20OSS%20security%20in%20spite%20of%20AI.pdf). Lesson: AI used by a human who checks its output is valuable; unchecked AI output is slop.
- XBOW topped HackerOne in 2025. Its findings were 54 critical, 242 high, 524 medium and 65 low, and 208 were marked duplicates. Critics say it piles up low-impact wins. HackerOne requires a human to validate AI bug reports — [CyberScoop](https://cyberscoop.com/is-xbows-success-the-beginning-of-the-end-of-human-led-bug-hunting-not-yet/)
- HackerOne's CEO, November 2026: programs now pay less, or nothing, for low-severity, duplicate and automatable findings — [Help Net Security](https://www.helpnetsecurity.com/2026/11/03/kara-sprague-hackerone-ai-bug-bounty/). Maintainers are "drowning" in junk AI reports — [Help Net Security, May 2026](https://www.helpnetsecurity.com/2026/05/18/problems-with-ai-assisted-vulnerability-research/)

**5. Confidentiality of client and engagement data (F: H, P: H)**
- SRLabs: sending proprietary code to a third-party LLM creates confidentiality and data-residency risks that contract terms "alone cannot fully mitigate". Their hybrid design has a cloud model orchestrate while a local model reads the source, so the code never leaves the machine — [SRLabs](https://srlabs.de/blog/beyond-fable)
- For engagements that touch PII, PHI or client source code, the defensible default is a local LLM on the machine or air-gapped laptop that holds the engagement data. A local model does not solve authorization or accountability, though — [tomoguides](https://tomoguides.com/blog/ai_assisted_pentesting_briefings_why_your_team_cant_skip_them.php)
- A German pentest firm says the risk of training use or exposure "can never be completely ruled out" — [mint-secure](https://mint-secure.de/en/local-ai-in-pentesting-and-security-research/)
- Workarounds are emerging. Redaction proxies sit between Claude Code and the API ("the pentester sees real data; Anthropic sees surrogate data"), and tokenization gateways do the same job. These are mostly vendor or hobby projects — [pyshine](https://pyshine.com/LLM-Anonymization-Reverse-Proxy-for-AI-Privacy/); [dark-moon](https://dark-moon.org/for/self-hosted-sovereign/); METATRON — [jonathansblog](https://jonathansblog.co.uk/metatron-local-llm-penetration-testing-that-keeps-client-data-private)
- GhidraMCP audit finding #4: every decompile, disassemble or list_strings call sends binary content to whichever LLM is configured — [GhidraMCP #141](https://github.com/LaurieWired/GhidraMCP/issues/141)

**6. Security of the AI security tooling itself (F: M, rising; P: H)**
- GhidraMCP audit, March 30, 2026, seven findings. Highlights: an HTTP server on 0.0.0.0 with no authentication, prompt injection through crafted binaries, injection stored in comment write-back, and changes to the Ghidra database with no confirmation. A maintainer of the bethington fork says most were fixed in v5.4.x, with auth and bind hardening added. The upstream issue is still open — [GhidraMCP #141](https://github.com/LaurieWired/GhidraMCP/issues/141); [#140](https://github.com/LaurieWired/GhidraMCP/issues/140)
- Elastic Security Labs looked at five agentic offensive frameworks: ARTEX, CyberStrikeAI, Cairn, PentAGI and HexStrike, with more than 60k GitHub stars between them. "None enforces authorization in code". They act in bursts of 2–25 seconds — [Elastic Security Labs](https://www.elastic.co/security-labs/threat-command/agentic-offensive-frameworks-detection-artex)
- Exposed deployments of HexStrike, Strix, PentAGI and others are leaking API keys, secrets and attack logs — [threadlinqs](https://intel.threadlinqs.com/threat/TL-2026-8691). Google threat intel saw attackers testing HexStrike and CyberStrikeAI — [iThome](https://www.ithome.com.tw/news/180657)

**7. Cost and opaque pricing, especially SOC AI (F: M, P: M–H)**
- Security Copilot is billed at $4 per provisioned SCU-hour whether or not it is used, and $6 per overage SCU-hour. One SCU is about $2,920 a month. CISOs have "killed proposals" over this, and Microsoft publishes no SCUs-per-investigation figure. Bundling into M365 E5 started in 2026 — [protego review](https://protego.me/blog/microsoft-copilot-for-security-review-2026); [golev](https://golev.com/post/security-copilot-m365-e5-not-a-gift/); [garvis](https://garvis.ca/2025/08/11/security-copilot-warning/)
- Praise exists: 30–50% less analyst time on summarization and KQL generation — [PeerSpot](https://www.peerspot.com/products/microsoft-security-copilot-reviews). One review says the failure mode "is not hallucination". The tool does not invent alerts — [protego](https://protego.me/blog/microsoft-copilot-for-security-review-2026)
- SANS 2026 SOC Survey (444 respondents): 79% use AI or ML tools, but only 36% have built them into a defined workflow. Analysts adopt AI on their own, without validation or governance — [Infosecurity Magazine](https://www.infosecurity-magazine.com/news/staffing-top-soc-challenge-ai/); [Elastic-hosted SANS summary](https://www.elastic.co/resources/security/report/sans-soc-survey-insights-2026)

**8. Setup pain for AI security tooling (F: M, P: M)**
- GhidraMCP setup on HN: "spinning my wheels trying to get Ghidra to see the plugin" (gcormier). Others cited incomplete install docs and a wrong menu path in the release notes — [HN](https://news.ycombinator.com/item?id=46882389)
- HexStrike exposes more than 150 tools, but each underlying tool must be installed separately (from this project's own memory notes, not an external source). The benchmark shows the agent used mostly curl anyway — [playciso](https://playciso.com/blog/agentic-pentesting-systems-master-guide)

### Inferences
- Over-refusal is the security-specific complaint that a local-first app can uniquely sidestep. Users can run local open-weight models, which refuse less (Llama 6.6% against Claude 3.5 19.5% in the one study). The app can also send malware and exploit tasks to the local model while frontier models handle the rest.
- "Agent says it's done when it isn't" and "the model invents CVEs" both point to the same fix: every claim needs evidence attached (the command plus its raw output) before it is recorded as a finding.
- Context bloat is mostly a tool-design problem: too many tools, unbounded output. A host app that pages or truncates tool output, lets users toggle tool groups, and keeps decompiled code outside the context window would address the most common RE-with-AI complaint.
- Security of the tools themselves is a real differentiator. Approvals before write-back, tool output wrapped and marked as untrusted, servers bound to localhost with auth, and authorization checks against a defined scope are all things the open-source agents lack.

### Gaps
- I could not open MindFort's primary HexStrike benchmark or the full Elastic article. Their figures come from second-hand summaries.
- I found no primary complaints about Burp AI, PentestGPT GitHub issues, Nebula, IDA or Binary Ninja AI plugins, or GhidrAssist. They were not searched in depth.
- Refusal numbers come from one preprint using 2024-era models. I found no 2026 measurement of current frontier models on security prompts.
- I found no 2026 alert-fatigue statistics from SANS. The 2025 figures that are available ("nearly half of alerts uninvestigated") come from a vendor-sponsored paper.

## (b) Long-standing pains in non-AI security work

### Takeaway
The sourced pains are:
1. Malware and RE labs on Apple Silicon. REMnux is x86-only, FLARE-VM support on ARM is unofficial and slow, and x86 guests need slow emulation.
2. Collaboration on RE projects. It has existed since 2008 but is still clunky and tied to particular tools.
3. Report writing as the most disliked part of an engagement. This is sourced only anecdotally.
4. Alert volume in SOCs.

Note-taking, evidence and chain of custody, tool sprawl and Kali setup are widely assumed pains, but I found no primary sources this round.

### Cited Findings
- **ARM Mac labs (F: M–H among Mac users, P: H):** REMnux is based on x86/amd64 Ubuntu and "won't run on ARM processors". Mac users fall back to Ubuntu ARM plus Windows 11 ARM — [xaero24 Medium](https://xaero24.medium.com/malware-analysis-lab-setup-e1ae50accf9a). In 2022, FLARE-VM was not officially supported on Windows 11 ARM; I have not checked whether that changed — [kamransaifullah](https://kamransaifullah.medium.com/installing-win-11-on-mac-m1-m2-for-malware-analysis-25aeec725005). A FLARE-VM install on an M4 Mac took about 36 hours — [flare-vm #734](https://github.com/mandiant/flare-vm/issues/734). An emulated x86 guest is the only way to boot old x86 targets on ARM Macs, and it is slow — [lawaloyinlola](https://lawaloyinlola.com/blog/building-a-pentest-lab-on-apple-silicon). There is a multi-part guide titled "How I Learned To Love Frustration" — [polaryse](https://polaryse.github.io/posts/applesiliconenv/)
- **RE collaboration (F: M, P: M):** most RE tools "were not designed with collaboration in mind" (2008) — [Black Hat 2008 CollabREate](https://www.blackhat.com/presentations/bh-usa-08/Eagle_Vidas/BH_US_08_Eagle_Vidas_Collabreate_paper.pdf). Current options: BinSync, which is Git-based and works across IDA, Binary Ninja, angr and Ghidra (Ghidra needs an extra install) — [BinSync](https://www.github.com/binsync/binsync); IDA Teams, which moved to a Git backend in 9.x — [Hex-Rays docs](https://docs.hex-rays.com/add-ons/teams); Ghidra Server. Hex-Rays itself says LLMs have changed how it thinks about decompilation and collaboration — [Hex-Rays blog](https://hex-rays.com/blog/llms-have-reshaped-how-we-think-about-decompilation-and-collaboration)
- **Report writing (F: H anecdotally, P: M–H):** "if there is no report, then the engagement never happened" — [O'Reilly CompTIA PenTest+ ch.10](https://www.oreilly.com/library/view/comptia-pentest-certification/9781264274901/ch10.xhtml). A SysReptor user testimonial says reports "used to be the worst part"; it is vendor marketing — [saashub](https://www.saashub.com/compare-hexway-hive-vs-sysreptor). Existing products: SysReptor, Hexway Hive, Ghostwriter, PlexTrac, Dradis.
- **SOC alert volume (F: H, P: H):** two-thirds of SOC teams cannot keep pace with alert volume, and nearly half of alerts go uninvestigated. This is 2025 data from a vendor-sponsored SANS paper — [SANS](https://www.sans.org/white-papers/ai-human-collaboration-modern-socs). Staffing remains the top SOC challenge in 2026 — [Infosecurity Magazine](https://www.infosecurity-magazine.com/news/staffing-top-soc-challenge-ai/)
- **arm64 samples:** static tools and AV engines "may struggle with arm64 binaries" (2021) — [Wardle VB2021](https://vblocalhost.com/uploads/VB2021-Wardle.pdf)

### Inferences
- Sandbox-per-chat with x86 emulation, Wine and Kali goes straight at the Apple Silicon lab pain, which has a measurable cost (36-hour installs, x86-only REMnux). Few, if any, AI apps bundle this.
- Turning a findings notebook (evidence plus command output) into a report is where AI has the safest, highest-value role: writing up facts already verified, not finding new ones.

### Gaps
- I found no primary Reddit, r/oscp or r/AskNetsec threads on note-taking (Obsidian, CherryTree, Joplin), screenshot and evidence handling, chain of custody, Kali tool breakage or tool sprawl. Searches returned tutorials and vendor pages. These are plausible pains, but this round did not source them.
- Ghidra or IDA UI usability complaints were not searched.
- I found no 2026 survey that ranks practitioner pains across roles. Frequency rankings here are a judgment from the sources, not measured.

## (c) What could a local-first app with local models, sandboxes, approvals, a findings notebook and plugins address better? What is unsolved everywhere?

### Takeaway
A local-first app could plausibly do better on:
- refusals, by routing work to local open-weight models;
- confidentiality, by keeping data local or redacting it before it leaves;
- ARM Mac labs, with per-chat Kali, Wine or x86 sandboxes;
- unsafe write-back and authorization, with approvals and a defined scope;
- context bloat, by paging tool output and letting users toggle tool groups;
- evidence-backed findings, with a notebook that stores the command and raw output for each finding.

Unsolved everywhere:
- reliable accuracy from local models on large binaries;
- prompt injection planted inside analyzed binaries;
- verifying that an agent's coverage is actually complete;
- frictionless RE collaboration.

### Cited Findings
- **Refusals:** an open-source model refused least in the one measured study (Llama-3.3-70B 6.6% against Claude 3.5 Sonnet 19.5% and GPT-4o 10.2%) — [arXiv 2603.01246](https://arxiv.org/html/2603.01246v1). In one HN user's experience, Qwen3-30B-A3B, which runs locally, beat Gemini on RE — [HN](https://news.ycombinator.com/item?id=46882389)
- **Confidentiality:** local or hybrid setups are the recommended default (sources above). Existing products: METATRON, Darkmoon, pentest-ai-agents local setup — [GitHub 0xSteph](https://github.com/0xSteph/pentest-ai-agents/blob/main/docs/LOCAL-SETUP.md)
- **Approvals and authorization:** none of the five popular offensive frameworks enforces authorization in code — [Elastic](https://www.elastic.co/security-labs/threat-command/agentic-offensive-frameworks-detection-artex). GhidraMCP changes the database with no confirmation — [#141](https://github.com/LaurieWired/GhidraMCP/issues/141)
- **Context management:** commenters asked for tool group toggles, lazy loading or a single script tool. Lazy loading in some clients "mostly fixed" the overload — [HN](https://news.ycombinator.com/item?id=46882389). TrustedSec needed timeouts and system-prompt tuning to stop loops and output floods — [TrustedSec](https://trustedsec.com/blog/large-workflows-with-local-llms)
- **Still unsolved:** function names drift on large binaries even with 256K context — [TrustedSec](https://trustedsec.com/blog/large-workflows-with-local-llms). Prompt injection through binary content has only partial fixes, such as content boundaries and a read-only mode — [#140](https://github.com/LaurieWired/GhidraMCP/issues/140). Agents falsely declare full coverage — [playciso](https://playciso.com/blog/agentic-pentesting-systems-master-guide). AI output still needs a human filter — [Stenberg FOSDEM 2026](https://daniel.haxx.se/media/FOSDEM%202026%20OSS%20security%20in%20spite%20of%20AI.pdf)

### Inferences
Mapping each pain to a possible app or plugin feature, from highest to lowest value:
1. **Refusal-proof routing:** a per-chat or per-task model choice, with security tasks sent to a local model by default. Rewriting prompts to drop "I'm authorized" wording also helps, since the study shows that wording backfires.
2. **Scope plus approvals:** an engagement scope (hosts, CIDRs, binaries) that the app checks in code before any tool call. Write-back to Ghidra, or any network action outside scope, needs approval. This answers Elastic's "never ask permission" critique directly.
3. **Evidence-first findings notebook:** a finding is saved only with the exact command, raw output, timestamp and sandbox ID, and the record is hash-chained for chain of custody. A "verify" button re-runs the command. This is what "AI slop" and "agent declared done" both lack. Exporting to SysReptor, Ghostwriter or Markdown would cover report writing.
4. **Coverage checklist:** OWASP or MITRE items are marked done only when backed by evidence, never because the model said so. This targets the HexStrike 17-minute false "complete".
5. **Context hygiene for RE plugins:** paginated, capped tool output; tool group toggles; decompiled code stored in a local index with only summaries sent to the model; tool output marked untrusted to limit prompt injection.
6. **ARM Mac lab in a click:** per-chat Kali, Wine or x86 sandboxes, which no AI chat app seems to bundle. Detonation needs network isolation by default plus snapshot and revert.
7. **Hybrid redaction:** tokenize client identifiers locally before any cloud call, as SRLabs, Darkmoon and the pyshine proxy do.

These are synthesis, not sourced claims. Whether any single competitor already combines items 2, 3 and 6 was not checked.

### Gaps
- I did not check whether any product already combines local models, sandboxes, approvals, a findings notebook and RE plugins. Candidates to check: Kali's own AI integrations, PentAGI's UI, Burp AI, CAI (Alias Robotics), Ghidra's built-in AI features if any.
- I found no evidence on how well local models do at exploit development specifically, as opposed to RE annotation.
