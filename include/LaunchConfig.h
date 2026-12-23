#pragma once
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

// One MCP tool the user ticked on the launch screen, and which of its
// locations (ToolLocation::id in Commands.h, e.g. "local" / "remote") to use.
// A local model always runs on this Mac.
struct ToolChoice {
    QString name;
    QString location;
};

// A model the session's model may hand tasks to (python/mcp_delegate.py): one
// of the API providers in the settings and a model it serves, or Claude Code
// and a Claude model. A model is a worker once: `subagents` does not make
// another one.
struct WorkerChoice {
    QString provider;
    QString model;
    bool subagents = false;   // Claude Code: may use its own sub-agents for parts of a task
    bool operator==(const WorkerChoice &o) const { return provider == o.provider && model == o.model; }

    QJsonObject toJson() const {
        QJsonObject o{{"provider", provider}, {"model", model}};
        if (subagents)
            o["subagents"] = true;
        return o;
    }
    static WorkerChoice fromJson(const QJsonObject &o) {
        return {o["provider"].toString(), o["model"].toString(), o["subagents"].toBool()};
    }
};

// ---------------------------------------------------------------------------
// The Claude models offered by name. `id` is what the claude CLI is given, so
// the number shown is the model that answers (an alias such as "opus" would
// move to the next release on its own). Anything else can still be typed.
// ---------------------------------------------------------------------------
struct ClaudeModel {
    const char *id;
    const char *name;
    const char *note = nullptr;   // shown as the entry's tooltip (e.g. what it needs)
};

namespace claude {

inline const QList<ClaudeModel> &models() {
    // Every version Claude Code can run, newest first in each family (so a bare
    // "opus" picks the newest). Fable needs usage credits on a Claude plan.
    static const char *const fableNote = "Needs usage credits on your Claude plan (claude.ai > Settings > Usage)";
    static const QList<ClaudeModel> list = {
        {"claude-fable-5-2", "Fable 5.2", fableNote},
        {"claude-fable-5-1", "Fable 5.1", fableNote},
        {"claude-fable-5", "Fable 5", fableNote},
        {"claude-opus-5-5", "Opus 5.5"},
        {"claude-opus-5", "Opus 5"},
        {"claude-opus-4-8", "Opus 4.8"},
        {"claude-opus-4-7", "Opus 4.7"},
        {"claude-opus-4-6", "Opus 4.6"},
        {"claude-opus-4-5", "Opus 4.5", "Deprecated: Anthropic retires it on January 22, 2027"},
        {"claude-sonnet-5-5", "Sonnet 5.5"},
        {"claude-sonnet-5", "Sonnet 5"},
        {"claude-sonnet-4-6", "Sonnet 4.6"},
        {"claude-haiku-5-5", "Haiku 5.5"},
        {"claude-haiku-4-5", "Haiku 4.5"},
    };
    return list;
}

// "Opus 5.5" for "claude-opus-5-5"; empty for a model that is not in the list.
inline QString name(const QString &id) {
    for (const ClaudeModel &m : models())
        if (id == QLatin1String(m.id))
            return QString::fromLatin1(m.name);
    return {};
}

// The id behind a name or a bare alias ("Opus 5.5", "opus"); otherwise `text` as it is.
inline QString idFor(const QString &text) {
    const QString t = text.trimmed();
    for (const ClaudeModel &m : models()) {
        const QString full = QString::fromLatin1(m.name);
        if (t.compare(full, Qt::CaseInsensitive) == 0 || t.compare(full.section(' ', 0, 0), Qt::CaseInsensitive) == 0)
            return QString::fromLatin1(m.id);
    }
    return t;
}

} // namespace claude

// OpenAI Codex's models: the ones it lists for the signed-in account, from the
// list it keeps ($CODEX_HOME/models_cache.json), in its order.
namespace codex {

struct Model {
    QString id, name, description;
    bool older = false;   // one Codex no longer lists, but still runs
    QStringList efforts;  // the reasoning levels it has ("persistent" included where it has it)
};

inline QList<Model> models() {
    QString home = qEnvironmentVariable("CODEX_HOME");
    if (home.isEmpty())
        home = QDir::homePath() + QStringLiteral("/.codex");
    QFile f(home + QStringLiteral("/models_cache.json"));
    QList<Model> list;
    if (!f.open(QIODevice::ReadOnly))
        return list;
    // The ones it lists first, then the older ones it keeps but no longer lists
    // (not its own reviewer model, which is not for chatting).
    QList<Model> older;
    for (const QJsonValue &v : QJsonDocument::fromJson(f.readAll()).object()["models"].toArray()) {
        const QJsonObject m = v.toObject();
        const QString id = m["slug"].toString();
        if (id.isEmpty() || id.contains(QLatin1String("auto-review")))
            continue;
        QStringList efforts;
        for (const QJsonValue &lv : m["supported_reasoning_levels"].toArray())
            efforts << lv.toObject()["effort"].toString();
        const Model model{id, m["display_name"].toString(id), m["description"].toString(),
                          m["visibility"].toString() != QLatin1String("list"), efforts};
        (model.older ? older : list).append(model);
    }
    return list + older;
}

// Can this model run in Persistent mode (work on one task for hours)? Codex's
// list says; its default model (empty) is not assumed to.
inline bool hasPersistent(const QString &id) {
    for (const Model &m : models())
        if (m.id == id)
            return m.efforts.contains(QLatin1String("persistent"));
    return false;
}

// "GPT-6-Luna" for "gpt-6-luna"; empty for a model it does not list.
inline QString name(const QString &id) {
    for (const Model &m : models())
        if (m.id == id)
            return m.name;
    return {};
}

// The id Codex wants for what may be a model's name: "gpt-6-astra" for
// "GPT-6-Astra" (as an older start page saved it); anything else as it is.
inline QString idFor(const QString &text) {
    const QString t = text.trimmed();
    for (const Model &m : models())
        if (m.id == t)
            return t;
    for (const Model &m : models())
        if (m.name.compare(t, Qt::CaseInsensitive) == 0 || m.id.compare(t, Qt::CaseInsensitive) == 0)
            return m.id;
    return t;
}

} // namespace codex

// What the user picked on the launch screen. Handed to whichever session
// page (chat or script) gets shown next.
struct LaunchConfig {
    enum class Backend      { LocalModel, ClaudeCode, Codex };
    enum class PromptMode   { Chat, Script };
    enum class ScriptSource { ExistingFile, Generate };

    // Who answers: one of the providers in the settings (ProviderConfig::id).
    // `backend` follows from its kind: Claude Code (the `claude` CLI with the
    // user's own login), OpenAI Codex (the `codex` CLI, the user's ChatGPT
    // login; its model is in `model`), or an OpenAI-compatible API answered
    // through python/agent.py ("LocalModel" for historical reasons: it may as
    // well be OpenAI). Scripts always use an API provider.
    QString           provider;         // empty: Claude Code, or the first API provider
    Backend           backend = Backend::LocalModel;
    QString           model;            // API provider: the model id it serves; Codex: its model (empty = its default)
    QString           claudeModel;      // ClaudeCode: model id or alias; empty = Claude Code's default
    QString           effort;           // how hard the model thinks (see `effort` below); empty = its default
    bool              persistent = false; // Codex: Persistent mode (works on one task for hours); only
                                          // when ticked for this chat, and only on a model that has it
    PromptMode        mode = PromptMode::Chat;
    QList<ToolChoice> tools;
    QList<WorkerChoice> workers;        // models it may delegate tasks to (none = no delegate tool)
    bool              runCode = false;  // chat: the code runner (python/mcp_sandbox.py), each run approved in the chat
    QString           preset;           // a new chat: a plugin's chat-preset, "<plugin id>\n<preset id>" (not saved)

    ScriptSource scriptSource = ScriptSource::ExistingFile;
    QString      scriptPath;      // ExistingFile: the script to run. Generate: where to write it.
    QString      scriptPrompt;    // Generate: what the script should do.

    QString shortModel() const {
        if (backend == Backend::ClaudeCode) {
            if (claudeModel.isEmpty())
                return QStringLiteral("Claude Code");
            const QString known = claude::name(claudeModel);
            return known.isEmpty() ? QStringLiteral("Claude Code (%1)").arg(claudeModel)
                                   : QStringLiteral("Claude %1").arg(known);
        }
        if (backend == Backend::Codex) {
            if (model.isEmpty())
                return QStringLiteral("Codex");
            const QString known = codex::name(model);
            return QStringLiteral("Codex %1").arg(known.isEmpty() ? model : known);
        }
        return model.section('/', -1);
    }

    QString summary() const;
};

// ---------------------------------------------------------------------------
// Effort: how much the model thinks before it answers. One scale, of which
// each backend takes the part it understands:
//
//   Claude Code   low · medium · high · xhigh · max   (the CLI's --effort)
//   Codex         low · medium · high · xhigh · max · ultra   (model_reasoning_effort;
//                 a model without a level gets the nearest one below it). Persistent
//                 mode is not a level on this scale but LaunchConfig::persistent,
//                 a box of its own, so that it is never chosen by sliding too far.
//   local model   off · low · medium · high           (thinking switched off, or
//                 asked for at that level; see "Effort" in python/agent.py)
//
// The empty level means "say nothing": the model's or the server's own default.
// ---------------------------------------------------------------------------
namespace effort {

inline QStringList levels(LaunchConfig::Backend backend) {
    if (backend == LaunchConfig::Backend::Codex)
        return {QString(), "low", "medium", "high", "xhigh", "max", "ultra"};
    return backend == LaunchConfig::Backend::ClaudeCode
               ? QStringList{QString(), "low", "medium", "high", "xhigh", "max"}
               : QStringList{QString(), "off", "low", "medium", "high"};
}

inline QString label(const QString &level) {
    if (level.isEmpty())   return QStringLiteral("Default");
    if (level == "off")    return QStringLiteral("Off");
    if (level == "low")    return QStringLiteral("Low");
    if (level == "medium") return QStringLiteral("Medium");
    if (level == "high")   return QStringLiteral("High");
    if (level == "xhigh")  return QStringLiteral("Extra high");
    if (level == "max")    return QStringLiteral("Max");
    if (level == "ultra")  return QStringLiteral("Ultra");
    if (level == "persistent") return QStringLiteral("Persistent");
    return level;
}

// The nearest level `backend` has: Claude always thinks, so "off" becomes
// "low"; a local model has nothing above "high".
inline QString clamp(const QString &level, LaunchConfig::Backend backend) {
    if (levels(backend).contains(level))
        return level;
    if (level == "off")
        return QStringLiteral("low");
    if (level == "ultra" || level == "persistent")
        return backend == LaunchConfig::Backend::LocalModel ? QStringLiteral("high") : QStringLiteral("max");
    if (level == "xhigh" || level == "max")
        return QStringLiteral("high");
    return {};
}

} // namespace effort

inline QString LaunchConfig::summary() const {
    QString s = shortModel();
    if (persistent)
        s += QStringLiteral(" · persistent");
    else if (!effort.isEmpty())
        s += QStringLiteral(" · effort: %1").arg(effort::label(effort).toLower());
    QStringList t;
    for (const ToolChoice &c : tools)
        t << QStringLiteral("%1 (%2)").arg(c.name, c.location);
    if (!t.isEmpty())
        s += QStringLiteral(" · tools: %1").arg(t.join(", "));
    if (runCode)
        s += QStringLiteral(" · runs code (sandboxed)");
    QStringList w;
    for (const WorkerChoice &c : workers)
        w << (!claude::name(c.model).isEmpty() ? claude::name(c.model)
              : !codex::name(c.model).isEmpty() ? codex::name(c.model) : c.model.section('/', -1));
    if (!w.isEmpty())
        s += QStringLiteral(" · workers: %1").arg(w.join(", "));
    return s;
}
