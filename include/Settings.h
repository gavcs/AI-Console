#pragma once
#include "Paths.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QRegularExpression>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QSaveFile>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <algorithm>

#define AI_CONSOLE_VERSION "0.2.1"

// ---------------------------------------------------------------------------
// What differs from one machine to the next: which providers answer (Claude
// Code, OpenAI, a local model server, ...), and where a few programs are.
// Edited in the app (the setup window on first run, then SettingsDialog) and
// kept in settings.json in the app's data folder, next to mcp_servers.json;
// nothing here is ever read from the project folder.
//
// A missing file, or a missing key, means the default, so the app works before
// anything has been set.
// ---------------------------------------------------------------------------

// A kind of OpenAI-compatible API the app can fill in for you: a cloud service,
// or a model server on this Mac. These are starting points: every field of the
// provider made from one can be edited afterwards.
struct ProviderPreset {
    QString id;
    QString name;           // shown in lists
    QString baseUrl;        // its OpenAI-compatible API
    QString startCommand;   // what "Start server" runs; {model}, {port} and {host} are filled in. Empty = never started from here
    QString model;          // a model id in the form this server expects (may be empty)
    QString note;           // one line shown with it
    QString stopCommand;    // run when the app closes, for a server that outlives its start command (usually empty)
    QString keyUrl;         // where to get an API key (cloud services only)
    bool cloud() const { return !keyUrl.isEmpty(); }
};

// One provider the user has set up. Claude Code is the `claude` CLI with its
// own login, OpenAI Codex the `codex` CLI with the user's ChatGPT login; every
// other provider is an OpenAI-compatible chat API, answered through python/agent.py.
struct ProviderConfig {
    QString     id;             // unique and stable: "claude-code", "openai", "local", ...
    QString     kind;           // "claude-code", "codex" or "api"
    QString     preset;         // the ProviderPreset it was made from (api only)
    QString     name;           // shown in the app
    QString     baseUrl;
    QString     apiKey;         // sent as a Bearer token (empty = none)
    QString     startCommand;   // "Start server"; empty = it runs elsewhere, the app only connects
    QString     stopCommand;
    QStringList models;         // offered for this provider (anything else can be typed)
    bool isClaudeCode() const { return kind == QLatin1String("claude-code"); }
    bool isCodex() const { return kind == QLatin1String("codex"); }
    bool isCli() const { return isClaudeCode() || isCodex(); }   // a program with its own login, not an API
    bool isApi() const { return !isCli(); }
};

struct AppSettings {
    QList<ProviderConfig> providers;   // in the order they are shown
    QString     python;         // interpreter that runs python/*.py and scripts ("python3" = the default)
    QString     claude;         // the claude CLI (empty = searched for)
    QString     scriptsDir;     // where generated scripts go (empty = Documents/AI Console/scripts)
    QString     theme;          // a style::themes() id (Style.h); unknown = the first theme
    QString     appearance;     // "system" (follow macOS), "light" or "dark"
    int         recentHours = 24;   // the folded sidebar lists the chats used in this many hours (0 = none)
    QString     sandbox = QStringLiteral("auto");   // the code runner's: "auto" (an Apple container if this
                                                    // Mac can, else Docker if running, else Seatbelt),
                                                    // "apple", "docker", "seatbelt", or a plugin's
                                                    // backend id (once it passed the probes)
    QStringList sandboxExtras;      // switches turned on (Settings → Sandbox; Contributions.h): "intel",
                                    // "cpus", "windows" ...; none until the user turns one on
    bool        setupDone = false;   // the first-run setup window was finished (or skipped)
    bool        checkUpdates = true;  // ask GitHub once a day whether a newer QwO is out (AppUpdate.h)
    bool        autoUpdate = false;   // and, if one is, download and prepare it; it goes in place at quit
};

namespace settings {

inline const QList<ProviderPreset> &presets() {
    static const QList<ProviderPreset> list = {
        {"vllm-mlx", "vllm-mlx (Apple Silicon)", "http://127.0.0.1:8000/v1",
         "vllm-mlx serve {model} --enable-auto-tool-choice --tool-call-parser auto --port {port}",
         "mlx-community/Qwen3.5-9B-MLX-4bit",
         "Serves one model, downloaded from Hugging Face the first time it is started."},
        {"mlx-lm", "mlx-lm (Apple Silicon)", "http://127.0.0.1:8080/v1",
         "mlx_lm.server --model {model} --port {port}",
         "mlx-community/Qwen3.5-9B-MLX-4bit",
         "Serves one model, downloaded from Hugging Face the first time it is started."},
        {"ollama", "Ollama", "http://127.0.0.1:11434/v1",
         "ollama serve",
         "qwen3:8b",
         "Pull the model first (ollama pull <model>). If the Ollama app is already running, so is the server, "
         "and Start is not needed."},
        {"lmstudio", "LM Studio", "http://127.0.0.1:1234/v1",
         "lms server start --port {port}",
         "",
         "Load a model in LM Studio. The model list shows what the running server offers.",
         "lms server stop"},
        {"llama.cpp", "llama.cpp (llama-server)", "http://127.0.0.1:8080/v1",
         "llama-server -hf {model} --jinja --port {port}",
         "ggml-org/gemma-3-4b-it-GGUF",
         "The model is a Hugging Face GGUF repository. --jinja is what makes tool calls work."},
        {"openai", "OpenAI", "https://api.openai.com/v1",
         "", "",
         "Needs an API key. Use “Get models” to list the models your key can use.",
         "", "https://platform.openai.com/api-keys"},
        {"anthropic", "Claude API", "https://api.anthropic.com/v1",
         "", "claude-sonnet-5-5",
         "Claude through Anthropic’s OpenAI-compatible endpoint, with a Developer API key (billed per use). "
         "Anthropic offers it for trying and comparing models; Claude Code is the fuller way to use Claude here.",
         "", "https://platform.claude.com/keys/api-keys"},
        {"other", "Other OpenAI-compatible API", "http://127.0.0.1:8000/v1",
         "",
         "",
         "Any server or service with an OpenAI-compatible chat API, started elsewhere (also on another machine): "
         "the app only connects to it. Give an API key if it wants one."},
    };
    return list;
}

inline const ProviderPreset &preset(const QString &id) {
    for (const ProviderPreset &p : presets())
        if (p.id == id)
            return p;
    return presets().last();                  // "other"
}

inline ProviderConfig claudeCodeProvider() {
    ProviderConfig p;
    p.id   = QStringLiteral("claude-code");
    p.kind = QStringLiteral("claude-code");
    p.name = QStringLiteral("Claude Code");
    return p;
}

inline ProviderConfig codexProvider() {
    ProviderConfig p;
    p.id   = QStringLiteral("codex");
    p.kind = QStringLiteral("codex");
    p.name = QStringLiteral("OpenAI Codex");
    return p;
}

// A provider filled in from a preset, with the given id.
inline ProviderConfig fromPreset(const QString &presetId, const QString &id) {
    const ProviderPreset &pre = preset(presetId);
    ProviderConfig p;
    p.id           = id;
    p.kind         = QStringLiteral("api");
    p.preset       = pre.id;
    p.name         = pre.name.section(QStringLiteral(" ("), 0, 0);   // "vllm-mlx (Apple Silicon)" -> "vllm-mlx"
    p.baseUrl      = pre.baseUrl;
    p.startCommand = pre.startCommand;
    p.stopCommand  = pre.stopCommand;
    if (!pre.model.isEmpty())
        p.models << pre.model;
    return p;
}

// An id not used by any of `taken`, based on `wanted`.
inline QString freeId(const QString &wanted, const QList<ProviderConfig> &taken) {
    const auto used = [&](const QString &id) {
        return std::any_of(taken.cbegin(), taken.cend(), [&](const ProviderConfig &p) { return p.id == id; });
    };
    QString id = wanted;
    for (int n = 2; used(id); ++n)
        id = QStringLiteral("%1-%2").arg(wanted).arg(n);
    return id;
}

// Before anything is set up: Claude Code and a local model server, as earlier
// versions had.
inline AppSettings defaults() {
    AppSettings s;
    s.providers  = {claudeCodeProvider(), fromPreset(QStringLiteral("vllm-mlx"), QStringLiteral("local"))};
    s.python     = QStringLiteral("python3");
    s.theme      = QStringLiteral("indigo");
    s.appearance = QStringLiteral("system");
    return s;
}

inline QString path() { return paths::dataDir() + "/settings.json"; }

inline QJsonObject toJson(const ProviderConfig &p) {
    QJsonObject o{{"id", p.id}, {"kind", p.kind}, {"name", p.name}};
    if (p.isApi()) {
        o["preset"]       = p.preset;
        o["baseUrl"]      = p.baseUrl;
        o["apiKey"]       = p.apiKey;
        o["startCommand"] = p.startCommand;
        o["stopCommand"]  = p.stopCommand;
        o["models"]       = QJsonArray::fromStringList(p.models);
    }
    return o;
}

inline ProviderConfig providerFromJson(const QJsonObject &o) {
    ProviderConfig p;
    p.id           = o["id"].toString().trimmed();
    const QString kind = o["kind"].toString();
    p.kind         = kind == QLatin1String("claude-code") || kind == QLatin1String("codex") ? kind : QStringLiteral("api");
    p.preset       = o["preset"].toString();
    p.name         = o["name"].toString().trimmed();
    p.baseUrl      = o["baseUrl"].toString().trimmed();
    p.apiKey       = o["apiKey"].toString().trimmed();
    p.startCommand = o["startCommand"].toString().trimmed();
    p.stopCommand  = o["stopCommand"].toString().trimmed();
    for (const QJsonValue &v : o["models"].toArray())
        if (!v.toString().trimmed().isEmpty())
            p.models << v.toString().trimmed();
    if (p.name.isEmpty())
        p.name = p.isClaudeCode() ? QStringLiteral("Claude Code") : p.isCodex() ? QStringLiteral("OpenAI Codex") : p.id;
    return p;
}

inline AppSettings load() {
    AppSettings s = defaults();
    QFile f(path());
    if (!f.open(QIODevice::ReadOnly))
        return s;                             // nothing set up yet: the setup window opens
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    const auto text = [&o](const char *key, QString *into) {
        if (o.contains(QLatin1String(key)))
            *into = o[QLatin1String(key)].toString().trimmed();
    };
    text("python", &s.python);
    text("claude", &s.claude);
    text("scriptsDir", &s.scriptsDir);
    text("theme", &s.theme);
    text("appearance", &s.appearance);
    if (o.contains("checkUpdates"))
        s.checkUpdates = o["checkUpdates"].toBool(true);
    if (o.contains("autoUpdate"))
        s.autoUpdate = o["autoUpdate"].toBool(false);
    if (o.contains("recentHours"))
        s.recentHours = qBound(0, o["recentHours"].toInt(24), 24 * 30);
    // The app's own sandboxes, or a plugin's (its backend's id: Contributions.h sandboxBackends()).
    static const QRegularExpression backendId(QStringLiteral("^[a-z0-9][a-z0-9-]{0,31}$"));
    if (const QString sb = o["sandbox"].toString(); backendId.match(sb).hasMatch())
        s.sandbox = sb;
    // (Which switches exist, and what each requires, is Contributions.h's: switchesOn().)
    static const QRegularExpression switchId(QStringLiteral("^[a-z0-9][a-z0-9-]{0,31}$"));
    for (const QJsonValue &v : o["sandboxExtras"].toArray())
        if (const QString e = v.toString(); switchId.match(e).hasMatch() && !s.sandboxExtras.contains(e))
            s.sandboxExtras << e;
    if (o.contains("providers")) {
        s.providers.clear();
        for (const QJsonValue &v : o["providers"].toArray()) {
            ProviderConfig p = providerFromJson(v.toObject());
            if (!p.id.isEmpty() && std::none_of(s.providers.cbegin(), s.providers.cend(),
                                                [&](const ProviderConfig &q) { return q.id == p.id; }))
                s.providers << p;
        }
        s.setupDone = o["setupDone"].toBool();
    } else if (o.contains("baseUrl") || o.contains("provider") || o.contains("startCommand")) {
        // settings.json from an earlier version: one model server. It becomes
        // the "local" provider next to Claude Code, and setup counts as done.
        ProviderConfig local = fromPreset(o["provider"].toString(), QStringLiteral("local"));
        text("baseUrl", &local.baseUrl);
        text("startCommand", &local.startCommand);
        text("stopCommand", &local.stopCommand);
        text("apiKey", &local.apiKey);
        if (o.contains("models")) {
            local.models.clear();
            for (const QJsonValue &v : o["models"].toArray())
                if (!v.toString().trimmed().isEmpty())
                    local.models << v.toString().trimmed();
        }
        if (local.baseUrl.isEmpty())
            local.baseUrl = preset(local.preset).baseUrl;
        s.providers = {claudeCodeProvider(), local};
        s.setupDone = true;
    } else {
        s.setupDone = o["setupDone"].toBool();
    }
    if (s.python.isEmpty())
        s.python = defaults().python;
    return s;
}

// The settings in use. Loaded on first use; replaced by save().
inline AppSettings &current() {
    static AppSettings s = load();
    return s;
}

inline bool save(const AppSettings &s, QString *error = nullptr) {
    QJsonArray providers;
    for (const ProviderConfig &p : s.providers)
        providers.append(toJson(p));
    const QJsonObject o{{"providers", providers},
                        {"python", s.python},
                        {"claude", s.claude},
                        {"scriptsDir", s.scriptsDir},
                        {"theme", s.theme},
                        {"appearance", s.appearance},
                        {"recentHours", s.recentHours},
                        {"sandbox", s.sandbox},
                        {"sandboxExtras", QJsonArray::fromStringList(s.sandboxExtras)},
                        {"checkUpdates", s.checkUpdates},
                        {"autoUpdate", s.autoUpdate},
                        {"setupDone", s.setupDone}};
    QSaveFile f(path());
    // API keys are in this file: readable by you only.
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(o).toJson(QJsonDocument::Indented)) < 0 || !f.commit()) {
        if (error)
            *error = f.errorString();
        return false;
    }
    QFile::setPermissions(path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    current() = s;
    return true;
}

// ---- looking providers up ----------------------------------------------------
inline const ProviderConfig *findProvider(const QString &id) {
    for (const ProviderConfig &p : current().providers)
        if (p.id == id)
            return &p;
    return nullptr;
}

inline const ProviderConfig *firstApiProvider() {
    for (const ProviderConfig &p : current().providers)
        if (p.isApi())
            return &p;
    return nullptr;
}

} // namespace settings
