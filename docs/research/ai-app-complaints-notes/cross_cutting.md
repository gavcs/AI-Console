# Cross-cutting complaints and unmet needs across AI assistants (late 2026)

Scope note: about 16 searches and fetches. Many sources are secondary blogs, vendor pages or listicles, flagged where it matters. Dates are given where the source states one. Items from 2025 are marked [2025].

Rough ranking by how often each pain shows up and how much it hurts, judged from the volume and intensity of the coverage found (my judgment, not a measured count):
1. Usage caps and opaque, shifting limits (very loud: lawsuits, repeated news cycles, GitHub issues)
2. Accuracy and "almost right" answers, with no checking (survey-backed, the largest single frustration)
3. Privacy, retention and training defaults (recurring news cycles: court orders, policy changes)
4. Memory and continuity lock-in across tools (strong niche signal, many startups, no standard)
5. Juggling several subscriptions and APIs: cost and quota (a large tool ecosystem, so the demand is real)
6. Background, scheduled and unattended work (fast-moving, vendor-specific, cloud-only)
7. Vendor lock-in in general (shows up through memory, through subscription-only access, and through outages)

---

## 1. How do people with several subscriptions and APIs cope with limits? What tracks quota or routes between them, and what is missing?

### Takeaway
Every major consumer plan now uses opaque "5-hour window plus weekly cap" limits with no published message counts. This has caused repeated backlash, including a class action over Claude Max. People cope with a patchwork: menu-bar quota meters (CodexBar and its clones), log-based cost tools (ccusage), and gray-area proxies that expose subscriptions as APIs (CLIProxyAPI). API gateways such as LiteLLM and OpenRouter handle per-minute rate limits, not consumer-plan quotas. Nothing found combines "see every subscription's remaining quota" with "route the next task to whichever plan or key has headroom."

### Cited Findings
**Limits are opaque and shift:**
- None of the three big services publishes a fixed message count. Claude uses a 5-hour session window plus a weekly cap, and Claude Code shares the pool with the chat apps. Gemini plans also refresh every 5 hours up to a weekly cap. OpenAI says Plus, Pro and Business will share one allowance across ChatGPT and Codex from December 2026 — [digialps comparison, Dec 2026](https://digialps.com/chatgpt-claude-gemini-usage-limits-compared-december-2026/); [morphllm comparison, Dec 2026](https://www.morphllm.com/comparisons/chatgpt-vs-claude-vs-gemini). Caveat: these are blogs, and they give inconsistent tier names and prices (for example Claude "Ultra" versus "Max 20x", and ChatGPT Pro at $100, $200 or $500).
- [2025] Anthropic's July 2025 announcement of weekly limits on top of the 5-hour limits drew 609 points and 705 comments on HN — [HN item 44713757](https://news.ycombinator.com/item?id=44713757). TechCrunch reported Anthropic tightened Claude Code limits "without telling users" — [TechCrunch, 2025-07-17](https://techcrunch.com/2025/07/17/anthropic-tightens-usage-limits-for-claude-code-without-telling-users/).
- A class action alleges Anthropic added weekly limits in late July 2025, months after Max launched in April, "while continuing to market the plans with its 5x and 20x usage claims" — [The New Stack](https://thenewstack.io/claude-code-usage-limits/); [Digg summary](https://digg.com/tech/0a951fa4-8f55-44ad-8a06-e8a03387e3c4).
- A GitHub issue reports weekly limits "depleted in 1-2 days of normal use across Pro, Max x5 and Max x20", with complaints escalating after the Claude 4.5 release (Oct 2025) — [anthropics/claude-code#9424](https://github.com/anthropics/claude-code/issues/9424).
- Further waves: January 2026, users hit limits within 10–15 minutes on Sonnet, and Anthropic blamed an expiring bonus — [The Register, 2026-01-05](https://www.theregister.com/2026/01/05/claude_devs_usage_limits/). March 2026, a suspected rapid-drain bug, and Anthropic confirmed peak-hour changes to 5-hour session limits — [MacRumors, 2026-03-26](https://macrumors.com/2026/03/26/claude-code-users-rapid-rate-limit-drain-bug); [PCWorld](https://www.pcworld.com/article/3100787/anthropic-confirms-its-been-adjusting-claude-usage-limits.html). June 2026, Max x5 weekly limits "draining in two to three days" — [The Daily Claude, 2026-06-29](https://buttondown.com/thedailyclaude/archive/the-daily-claude-2026-06-29/).
- One analysis ties the May 2026 backlash to a new Opus 4.7 tokenizer producing "approximately 35% more tokens for identical input text", which shrinks effective caps silently — [dev.to, May 2026](https://dev.to/owen_fox/why-claude-max-users-are-leaving-in-may-2026-a-data-driven-look-at-the-throttling-backlash-159p). This is a single blogger's analysis and unverified.
- Overnight cloud work spends the same allowance: OpenAI warns that Codex cloud tasks "may use more of your allowance" than local messages — [developertoolkit.ai comparison](https://developertoolkit.ai/en/workflows/automate/background-agents/).

**Quota and cost trackers that exist:**
- ccusage (npm, by ryoppippi) analyzes Claude Code's local JSONL logs for tokens and cost, but does not report remaining quota. A separate PyPI package also named "ccusage" fetches real rate-limit data and shows session and weekly percentages with reset times in the statusline — [npm ccusage](https://npmjs.com/package/ccusage); [PyPI ccusage](https://pypi.org/project/ccusage/0.1.10/). There is also a Raycast extension — [Raycast](https://www.raycast.com/nyatinte/ccusage).
- CodexBar (steipete, MIT, macOS 14+) shows session and weekly meters with reset countdowns for each provider in the menu bar. It reads Claude through OAuth or browser cookies and Gemini through Gemini CLI credentials, and its bundled `codexbar usage` CLI returns JSON. Claimed provider counts vary between sources (20+, 29, 57, 69) — [steipete/CodexBar](https://github.com/steipete/CodexBar); [fork README with feature list](https://github.com/sibbl/CodexBar); [Mintlify docs](https://www.mintlify.com/steipete/codexbar).
- Clones and competitors: QuotaBar, CCMB (Codex, Claude, Gemini, Grok), TokenBar ($4.99), and the "usage" app for Claude Code and Codex — [QuotaBar](https://github.com/gentpan/QuotaBar); [CCMB on Product Hunt](https://www.producthunt.com/posts/1236693); [dev.to on TokenBar](https://dev.to/jamie_b714bfb128f0fd9ce03/openai-codex-has-usage-limits-now-heres-how-i-track-mine-bpo); [aqua5230/usage wiki](https://github.com/aqua5230/usage/wiki).

**Routing and pooling that exist:**
- CLIProxyAPI is a proxy that exposes OpenAI-, Gemini-, Claude-, Codex- and Grok-compatible APIs backed by CLI OAuth logins, so a Claude Max or ChatGPT subscription can be used as an "API" without API bills. It has dozens of forks — [router-for-me/CLIProxyAPI README](https://cdn.jsdelivr.net/gh/router-for-me/CLIProxyAPI@main/README.md); [pkg.go.dev v6](https://pkg.go.dev/github.com/router-for-me/CLIProxyAPI/v6@v6.2.8). claude-max-api-proxy offers an OpenAI-compatible endpoint on :3456 through the Claude Code CLI — [docs mirror](https://huggingface.co/spaces/darkfire514/OpenClawBot/blob/main/docs/providers/claude-max-api-proxy.md). Caveat in the same docs: Anthropic has blocked some subscription use outside Claude Code before, so this is a terms-of-service risk.
- LiteLLM proxy supports fallbacks when a per-model RPM or TPM limit is exceeded, skips fallback targets that are themselves over limit (PR #50994), and has beta "dynamic allocation" that routes away from saturated models — [LiteLLM budgets and rate limits docs](https://docs.litellm.ai/docs/proxy/users); [PR #50994](https://github.com/BerriAI/litellm/pull/50994); [dynamic TPM/RPM docs](https://docs.litellm.ai/docs/proxy/dynamic_rate_limit).
- LiteLLM's weak spots for quota-style limits: a 429 caused by a monthly or quota cap gets the same cooldown as an RPM throttle, so it keeps retrying until reset. 429s are not retriable by default. When every provider fails, only the last provider's error comes back — [dev.to "How multi-provider LLM routers silently fail"](https://dev.to/eleata/how-multi-provider-llm-routers-silently-fail-5fdd); [Perun Engineering "LiteLLM in production"](https://perun.au/insights/litellm-production/); [old bug #3274: no immediate fallback when Groq is rate limited](https://github.com/BerriAI/litellm/issues/3274).

### Inferences
- The trackers only show quota and the routers only do routing. No tool found joins them: none reads CodexBar-style "you have 18% of the weekly Claude cap left, resets Thu 9am" and then automatically sends the next job to Codex, Gemini, a pay-per-token key or a local model. It is the clearest product gap in this area.
- Because providers keep changing limits without notice (and tokenizer changes shift effective caps), a tool that measures actual burn rate and forecasts "you'll run out Wednesday at this pace" adds value over static percentages.
- Subscription-as-API proxies show strong demand to use flat-rate plans programmatically. Building on them carries terms-of-service and breakage risk. A safer design drives each vendor's own CLI (Claude Code, Codex CLI, Gemini CLI) as a subprocess, which is within each vendor's terms, rather than spoofing OAuth.

### Gaps
- I found no reliable survey counting how many people hold two or more paid AI subscriptions.
- I did not verify OpenRouter's own fallback and quota behavior. My search returned nothing on it.
- claude-code-router's details are unconfirmed (no source found in this pass).

---

## 2. What do people want for privacy (local data, redaction, enforced local-only routing), and what exists?

### Takeaway
Privacy worries are driven by concrete events: court-ordered retention of ChatGPT logs (2025) and Anthropic's default-on training with 5-year retention (Aug 2025). Redaction proxies exist (PrivAiTe, LLM-Shield-Proxy, LiteLLM's Presidio guardrail), but they scrub and forward to the cloud, and their own docs call detection best-effort. No search result showed a mainstream tool that classifies a request as sensitive and enforces routing to a local model.

### Cited Findings
- [2025] On May 13, 2025, a court ordered OpenAI to preserve output logs, "including supposedly temporary private chats and API outputs" — [Simon Willison, 2025-06-05](https://simonwillison.net/2025/Jun/5/openai-court-order); [Malwarebytes, 2025-06](https://www.malwarebytes.com/blog/news/2025/06/openai-forced-to-preserve-chatgpt-chats). OpenAI says those obligations ended on 2025-09-26, and that Zero Data Retention API customers were never affected — [OpenAI, response to NYT data demands](https://openai.com/index/response-to-nyt-data-demands/). A later ruling ordered 20 million ChatGPT logs handed over, de-identified first — [TechRadar](https://www.techradar.com/ai-platforms-assistants/chatgpt/your-chatgpt-chats-could-be-less-private-than-you-thought-heres-what-a-new-openai-court-ruling-means-for-you); [OpenAI, "fighting NYT user privacy invasion"](https://openai.com/index/fighting-nyt-user-privacy-invasion/).
- Simon Willison: paying API customers "may well switch to other providers who can offer retention policies that aren't subverted by this court order" — [simonwillison.net](https://simonwillison.net/2025/Jun/5/openai-court-order).
- [2025] Anthropic's consumer terms (Aug 28, 2025): training on chats and coding sessions is on by default. If allowed, retention is 5 years. Opting out keeps the 30-day window. Enterprise and API are excluded. The deadline was 2025-09-28 — [Anthropic, "Updates to our consumer terms"](https://anthropic.com/news/updates-to-our-consumer-terms); [The Register, 2025-08-28](https://www.theregister.com/2025/08/28/anthropic_five_year_data_retention/). Criticism: "by setting training to 'on' by default, the company puts the burden on users to opt out" — [TechCrunch, 2025-08-28](https://www.techcrunch.com/2025/08/28/anthropic-users-face-a-new-choice-opt-out-or-share-your-data-for-ai-training/).
- Aggregators add yet another party: Poe's policy warns that information given to bots "will be shared with third-party AI model providers and developers" — [lilachbullock Poe alternatives](https://www.lilachbullock.com/poe-alternatives/).
- PrivAiTe is a self-hosted, OpenAI-compatible proxy that reversibly pseudonymizes PII (including in tool-call arguments) using Presidio plus OpenAI's open privacy-filter model, and has a gateway mode for agent CLIs. Its docs say it is pseudonymization, not anonymization, that detection is best-effort, and that it "protects the egress, not the agent" — [PyPI privaite 0.4.0](https://pypi.org/project/privaite/0.4.0/).
- LLM-Shield-Proxy (Apache 2.0) redacts PII using regex plus a local ONNX name model and re-hydrates responses — [PyPI llm-shield-proxy](https://pypi.org/project/llm-shield-proxy/1.0.3/).
- LiteLLM has a Presidio PII guardrail, with open bugs on request and response scrubbing, per search-result summaries (not verified directly) — [LiteLLM docs](https://docs.litellm.ai/docs/proxy/users).
- Msty is positioned for privacy-minded users who run models locally — [geekflare multi-AI clients](https://geekflare.com/ai/top-multi-ai-chat-clients/).

### Inferences
- What people actually want is a policy layer: "this project, folder, or anything matching these patterns never leaves the machine." The existing pieces are redaction (lossy, best-effort) and fully local apps (all-or-nothing). Per-project local-only enforcement, plus a visible audit of what was sent where, is unfilled.
- A per-request "sent to: local / Anthropic / OpenAI" label with a log is cheap to build and directly answers the "what goes to the cloud" anxiety.

### Gaps
- I found no recent (2026) quantitative survey on consumer privacy concerns about AI assistants.
- I could not confirm the current status of the NYT v. OpenAI logs order as of late 2026.
- "PII Guard" appeared only in a LinkedIn post and was not verified.

---

## 3. Cross-checking answers with several models: councils and comparison tools. Does anyone do it automatically and well?

### Takeaway
Distrust of AI accuracy is the most solidly documented pain. In the 2025 Stack Overflow survey, the top frustration was "almost right" answers, and distrust rose to 46%. Side-by-side multi-model chat is a commodity (ChatHub, TypingMind, Poe). Automatic cross-checking exists mainly as Karpathy's "weekend hack" LLM Council and its clones, which have known judge biases. No mainstream product does selective, automatic verification (checking only claims that matter, with evidence) well.

### Cited Findings
- [2025] Stack Overflow 2025 survey (about 49k respondents): 46% distrust AI accuracy (up from 31%), and only 3% "highly trust" it. 84% use or plan to use AI. Favorability fell from 72% to 60% — [Stack Overflow blog](https://stackoverflow.blog/2025/07/29/developers-remain-willing-but-reluctant-to-use-ai-the-2025-developer-survey-results-are-here/); [VentureBeat on the "almost right" productivity tax](https://venturebeat.com/ai/stack-overflow-data-reveals-the-hidden-productivity-tax-of-almost-right-ai-code). The top frustration, "AI solutions that are almost right, but not quite", is reported at 66% by most outlets — [ADMIN Magazine](https://www.admin-magazine.com/index.php/News/Stack-Overflow-Survey-66-of-Developers-Frustrated-by-AI-Inaccuracy). The search summary said one Stack Overflow post gives 45%, but I did not confirm that in the source. Debugging AI-generated code is the next most cited frustration, at about 45%.
- Karpathy's LLM Council works in three stages: council models answer independently, then anonymously rank each other, then a "Chairman" model synthesizes the final answer. It runs locally, needs an OpenRouter key, has no auth, and Karpathy calls it a "weekend hack" — [Analytics Vidhya, Dec 2025](https://www.analyticsvidhya.com/blog/2025/12/llm-council-by-andrej-karpathy/); [Medium explainer](https://medium.com/@nisarg.nargund/andrej-karpathys-llm-council-fully-explained-5251bdc9a95f).
- Known weaknesses: models favor verbose answers and may rank "a long, vague answer higher than a short, accurate one", and the outcome depends heavily on the Chairman model — [Analytics Vidhya](https://www.analyticsvidhya.com/blog/2025/12/llm-council-by-andrej-karpathy/); [Language Log](https://languagelog.ldc.upenn.edu/nll/?p=72058).
- Side-by-side tools: ChatHub (up to 6 models in a grid, about $6.99/mo) — [tooljunction](https://www.tooljunction.io/ai-tools/chathub); TypingMind multi-model responses (Premium license, bring your own key) — [TypingMind docs](https://docs.typingmind.com/manage-and-connect-ai-models/activate-multi-model-responses); Poe "compare with other models" — [lilachbullock](https://www.lilachbullock.com/poe-alternatives/); plus many "ask every model at once" aggregators — [talkory](https://www.talkory.ai/blog/best-ai-aggregator-apps-ask-every-model-at-once); [geekflare list of 16 multi-AI clients](https://geekflare.com/ai/top-multi-ai-chat-clients/).
- Even professional bodies publish manual guides for comparing outputs across models (NC Bar, July 2025), which suggests the workflow is still manual — [NC Bar](https://www.ncbar.org/2025/07/22/how-to-compare-outputs-from-multiple-genai-models/).

### Inferences
- Side-by-side comparison puts the checking work back on the user: you read 3–6 answers. Councils automate it but cost N times the tokens on every query and inherit judge bias. The unfilled product is targeted verification. It would pull out checkable claims (code that runs, facts, numbers, citations), check them with a second model or tool (run tests, fetch sources), and show only disagreements. It would run only when stakes or uncertainty are high.
- For someone with several flat-rate subscriptions, the cost objection to councils mostly disappears: idle quota on a second subscription can do the cross-check. That ties gap 1 (quota) to gap 3 (verification).

### Gaps
- I found no rigorous 2026 benchmark showing that council-style setups beat a single strong model on real user tasks. The "MIT debating LLMs" study cited by Analytics Vidhya was not verified.
- I found no product reviews documenting complaints about ChatHub, TypingMind or Poe specifically.

---

## 4. Memory and continuity across sessions and tools

### Takeaway
Memory is now the main switching cost, and it is locked in. A July 2026 test of 7 memory products found none truly portable. MCP memory servers (Mem0/OpenMemory, MemoryRouter) and browser extensions give a shared store, but they cannot reach the vendors' native memory or chat history, and no neutral format or protocol has been adopted.

### Cited Findings
- Tested: ChatGPT Memory, Claude Projects and memory, Claude Tag channel memory, Gemini saved info, Cursor rules and memories, Cognee, ByteRover. "AI memory portability, as a practical capability, does not exist in July 2026." ChatGPT saved memories have no export. The open-source options keep structure but are "dialects". The author notes MCP's 2026 roadmap does not mention memory — [dev.to, 2026-07-16](https://dev.to/stantyan/i-tested-7-ai-memory-products-for-portability-all-7-lock-you-in-31pm).
- The same piece argues model switching is cheap while memory is the switching cost, citing a June 2026 incident when a frontier model was offline for 19 days and teams swapped models — [dev.to, 2026-07-16](https://dev.to/stantyan/i-tested-7-ai-memory-products-for-portability-all-7-lock-you-in-31pm). This rests on a single source and I did not verify the 19-day outage.
- Mem0's OpenMemory Chrome extension adds memory across ChatGPT, Claude, Perplexity, Grok and Gemini (manual activation in Claude). Mem0 MCP runs a local memory server for any MCP client — [Mem0 blog](https://mem0.ai/blog/introducing-the-openmemory-chrome-extension); [Mem0 portable memory guide](https://mem0.ai/guide/how-to-build-portable-ai-agent-memory).
- MemoryRouter offers a hosted vault shared across ChatGPT, Claude, Codex and Cursor over MCP — [mcpservers.org](https://mcpservers.org/servers/memoryrouter-ai-mcp).
- Standards work: MacPaw has proposed an open, vendor-neutral memory standard (a proposal, not adopted) — [MacPaw research PDF](https://research.macpaw.com/publications/portable-memory/portable-memory.pdf). An "Open Memory Protocol" was reported in June 2026 — [WinBuzzer, 2026-06-30](https://winbuzzer.com/2026/06/30/open-memory-protocol-gives-compatible-ai-tools-one-memory-st-xcxwbn/). I did not check its adoption.
- Commentary calls this the "memory walled garden" — [Asimov Addendum](https://asimovaddendum.substack.com/p/the-memory-walled-garden); [TNW on a portable personal context layer](https://thenextweb.com/news/llms-remember-code-not-life-portable-context-layer).

### Inferences
- A local app that already sits in front of several models (and local ones) can own the memory layer: one user-owned store, plain files or SQLite, exposed over MCP to every backend. That beats vendor memory because it survives model switches by construction. The hard, unsolved parts are provenance (who said what, when) and expiry of stale facts.

### Gaps
- I found no quantitative data on how many users actively want cross-tool memory, as opposed to commentators.

---

## 5. Long-running, background, overnight and scheduled agent work

### Takeaway
By November 2026, all the major vendors offer scheduled or background agents: Claude Code cloud scheduled tasks, desktop tasks and /loop; Codex scheduled tasks and Automations; Cursor Automations; Grok Bot routines. Each is tied to its own vendor, and most run only in the vendor's cloud. Local scheduled runs need the machine awake and the app open. Overnight runs spend the same capped allowance, and there is no cross-vendor scheduler or "run when quota resets" feature.

### Cited Findings
- Claude Code: `/loop` (in-session, 1-minute minimum, expires after 7 days), cloud scheduled tasks (formerly routines, 1-hour minimum interval, fresh repo clones) and desktop scheduled tasks (local files, machine must be on). Teams and Enterprise can disable cloud tasks — [flaviocopes, checked Nov 2026](https://flaviocopes.com/ai-glossary/scheduled-agent-tasks/).
- Codex: scheduled tasks in ChatGPT web and mobile with Gmail, Slack and GitHub triggers on eligible plans. Web tasks cannot touch local files. Desktop tasks need the computer awake and the app running. The CLI and IDE lack the scheduling UI. Event triggers can't be combined with a clock on one task — [flaviocopes](https://flaviocopes.com/ai-glossary/scheduled-agent-tasks/).
- Cursor: `/loop` and cloud Automations triggered by schedules, GitHub, GitLab, Slack, webhooks, Linear, Sentry, PagerDuty and others. Billed as cloud agent usage, with PR creation on by default — [flaviocopes](https://flaviocopes.com/ai-glossary/scheduled-agent-tasks/).
- Grok: Grok Build `/loop` plus cloud Grok Bot routines with many event triggers. "Running a Test can cause real external actions" — [flaviocopes](https://flaviocopes.com/ai-glossary/scheduled-agent-tasks/).
- Jules is triggered mainly from GitHub, with little public scheduling information. Gemini CLI reportedly ships no scheduler — [developertoolkit.ai](https://developertoolkit.ai/en/workflows/automate/background-agents/). Market roundups list 12 or so "task-to-PR" background agents — [rework.com, 2026](https://resources.rework.com/tools/ai-coding/best-background-coding-agents-2026); [ssojet / Security Boulevard, June 2026](https://securityboulevard.com/2026/06/6-background-ai-agents-for-async-development/).
- Codex cloud tasks "may use more of your allowance" — [developertoolkit.ai](https://developertoolkit.ai/en/workflows/automate/background-agents/).

### Inferences
- Unfilled: a local-first scheduler that runs jobs on whichever backend has quota (or on a local model overnight) and pushes results to a review queue. Also missing: quota-aware deferral ("start this when my Claude weekly cap resets at 9am"), and local scheduled jobs against private files without uploading the repo to a vendor cloud. Safety for unattended runs (approval policy "never") is a weak spot that an approvals and sandbox layer could address.

### Gaps
- I found no user surveys on how often people use scheduled agents or how satisfied they are. Most sources are secondary 2026 blogs.

---

## 6. Needs that are loudly expressed but have no good product yet

### Takeaway
The loudest unmet needs sit where categories meet, not inside them. Point tools exist for quota meters, routers, redaction, side-by-side chat, MCP memory and vendor schedulers. The integrated, local-first layer above them, which knows your subscriptions, your privacy rules and your memory, does not exist in any product found.

### Cited Findings (evidence that each piece exists only in isolation)
- Quota visibility exists (CodexBar and clones), but these tools only display — [steipete/CodexBar](https://github.com/steipete/CodexBar).
- Routing exists (LiteLLM, OpenRouter), but it is blind to subscription windows and treats a quota 429 like a throttle — [dev.to router failures](https://dev.to/eleata/how-multi-provider-llm-routers-silently-fail-5fdd).
- Subscription pooling exists only through terms-of-service gray-area proxies — [CLIProxyAPI README](https://cdn.jsdelivr.net/gh/router-for-me/CLIProxyAPI@main/README.md).
- Redaction exists but is best-effort and cloud-forwarding — [PrivAiTe](https://pypi.org/project/privaite/0.4.0/).
- Cross-checking exists as a weekend hack with judge bias — [Analytics Vidhya](https://www.analyticsvidhya.com/blog/2025/12/llm-council-by-andrej-karpathy/).
- Portable memory "does not exist in July 2026" — [dev.to](https://dev.to/stantyan/i-tested-7-ai-memory-products-for-portability-all-7-lock-you-in-31pm).
- Scheduling is vendor-siloed and mostly cloud-only — [flaviocopes](https://flaviocopes.com/ai-glossary/scheduled-agent-tasks/).

### Inferences (candidate gaps, ranked by pain times how unsolved they are)
1. **A quota-aware router across subscriptions.** It would read the remaining 5-hour and weekly quota for every plan, forecast burn, and automatically send work to the plan, API key or local model with headroom, using vendor CLIs rather than spoofed OAuth. Nobody joins the meter to the router.
2. **Enforced local-only zones with a send log.** Per-project or per-folder rules that guarantee data stays on a local model, plus a per-message "where did this go" audit trail. Today the options are best-effort redaction or fully local apps.
3. **Selective, automatic verification.** A second model or tool checks only the claims that matter (runs the code, fetches the cited source), using idle subscription quota so it costs little, and shows disagreements rather than N full answers.
4. **User-owned memory shared over MCP with every backend.** It would carry provenance and expiry. This is a known gap, but crowded with startups (Mem0, MemoryRouter, Cognee, ByteRover), so it is weaker as a unique angle unless tied to the local app.
5. **A cross-vendor, local-first scheduler.** Overnight or scheduled jobs that run when quota resets or on local models, with an approvals and review queue.
- The combination of 1, 2, 3 and 5 in one local app is the most defensible "unique" position. Each single piece has at least one existing tool.

### Gaps
- I could not reach Reddit or the HN comment threads directly in this pass, so frequency ranking relies on news coverage, GitHub issues and one survey rather than counted user complaints.
- I found no 2026 survey covering multi-subscription users specifically.
