#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <functional>
#include "Plugins.h"

// The programs of the plugins that are on (docs/plugin-protocol.md): each started when the app
// starts or the plugin is turned on, stopped when it quits or the plugin is turned off, removed
// or changed, and started again (with growing waits) if it crashes. The host speaks JSON-RPC
// with each over its stdin and stdout, checks every request a program makes against what you
// allowed it, and hands the app's side of each request to the chat it names (PluginChats).
// Programs never run inside the app.

// What the host needs from the app's chats: the one shown, and what a plugin may do to it.
class PluginChats {
public:
    virtual ~PluginChats() = default;
    virtual QString openChat() const = 0;                       // the chat shown (its id), or ""
    virtual bool draft(const QString &chat, const QString &text) = 0;
    virtual bool note(const QString &chat, const QString &plugin, const QString &text) = 0;
    virtual bool send(const QString &chat, const QString &plugin, const QString &text) = 0;
    virtual bool show(const QString &chat, const QString &plugin, const QString &text) = 0;
};

class PluginHost : public QObject {
    Q_OBJECT
public:
    using Reply = std::function<void(const QJsonValue &result, const QJsonObject &error)>;

    static PluginHost &instance();

    // Start the programs of the plugins that are on and stop the others (call after a change).
    void sync();
    // Stop every program (the app is quitting): app.quitting, then shutdown.
    void stopAll();

    // Ask a plugin's program something; `reply` gets the result, or an error (its own, or the
    // host's: not running, timed out). `timeoutMs` 0: the protocol's 30 s.
    void call(const QString &plugin, const QString &method, const QJsonObject &params, Reply reply,
              int timeoutMs = 0);
    void notify(const QString &plugin, const QString &method, const QJsonObject &params);
    // An event (docs/plugin-protocol.md section 6) to the programs that asked for it and may see it.
    void event(const QString &name, const QString &chat, const QJsonObject &data);

    bool running(const QString &plugin) const;
    bool wants(const QString &event) const;                    // a running program asked for it
    QString status(const QString &plugin) const;               // in words, for Settings → Plugins
    QString logPath(const QString &plugin) const;
    QString name(const QString &plugin) const;                 // its name, as its manifest says

    void setChats(PluginChats *chats) { m_chats = chats; }
    void forgetChats(PluginChats *chats) {
        if (m_chats == chats)
            m_chats = nullptr;
    }
    // How the host asks you something (app/start, app/open); tests answer it themselves.
    void setAsker(std::function<bool(const QString &title, const QString &text)> asker) { m_ask = std::move(asker); }

signals:
    void panelUpdated(const QString &plugin, const QString &panel, const QString &chat, const QJsonObject &content);
    void notified(const QString &plugin, const QString &title, const QString &text);
    void statusChanged(const QString &plugin);

private:
    struct Pending {
        Reply reply;
        QTimer *timer = nullptr;
    };
    struct Program {
        plugins::Plugin plugin;
        QPointer<QProcess> process;
        QByteArray buffer;
        bool ready = false;                    // the handshake answered
        bool stopping = false;
        QStringList events;                    // what it subscribed to
        QHash<qint64, Pending> pending;
        qint64 nextId = 1;
        QList<qint64> crashes;                 // when it crashed (ms since epoch)
        QString problem;                       // why it isn't running
        QTimer *restart = nullptr;
        struct Queued {
            QString method;
            QJsonObject params;
            Reply reply;
            int timeoutMs = 0;
        };
        QList<Queued> queued;                  // calls made before the handshake answered
        bool asking = false;                   // one of its questions to you is open (app/start, app/open)
        qint64 lastNotify = 0;                 // ui/notify: at most one every 2 s
    };
    void failQueued(Program &prog, const QString &why);

    explicit PluginHost(QObject *parent = nullptr);
    void start(const QString &id);
    void stop(const QString &id, const QString &why);
    void onOutput(const QString &id);
    void onFinished(const QString &id);
    void handle(const QString &id, const QJsonObject &message);
    void request(const QString &id, const QJsonObject &message);
    void respond(const QString &id, const QJsonValue &requestId, const QJsonValue &result);
    void fail(const QString &id, const QJsonValue &requestId, int code, const QString &message,
              const QJsonObject &data = {});
    void write(const QString &id, const QJsonObject &message);
    void send(const QString &id, const QString &method, const QJsonObject &params, Reply reply, int timeoutMs);
    void log(const QString &id, const QByteArray &text);
    // Ask you something for a plugin: 1 yes, 0 no, -1 one of its questions is open already.
    int ask(const QString &id, const QString &title, const QString &text);
    QString chatWorkspace(const QString &chat) const;

    QHash<QString, Program> m_programs;
    PluginChats *m_chats = nullptr;
    std::function<bool(const QString &, const QString &)> m_ask;
};
