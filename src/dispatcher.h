#pragma once

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QTimer>
#include <QVariantList>

#include "backend.h"
#include "config.h"
#include "github.h"
#include "remote.h"

// Runs each project's queue: one ticket at a time, the top of In Progress,
// on the project's machine. Claude reports on the ticket itself (with
// hoppr-ticket on the machine) and announces it in the workspace's
// events.log; the dispatcher follows that log, and the moment a ticket
// blocks or goes to review, it reads GitHub again and starts the next one.
//
// It holds nothing of its own: whether a ticket is running is whether its
// tmux session is alive on the machine, and everything else is on the issue.
// Close Hoppr and open it again, or open it on another laptop, and it picks
// up where things are.
class Dispatcher : public QObject {
    Q_OBJECT
    // Per project, in the backend's order: {dispatching, state, ticket,
    // title, detail, machine}. state is paused, no-machine, unreachable,
    // starting, running, idle (nothing queued) or waiting (only Blocked left).
    Q_PROPERTY(QVariantList projects READ projects NOTIFY changed)
    // What Claude has done on the ticket being watched, oldest first: each
    // entry is {kind, text, detail}. kind is note, text, tool, progress,
    // error or result.
    Q_PROPERTY(QVariantList activity READ activity NOTIFY activityChanged)
    // connecting, live, empty (no run yet), or the reason it can't be read.
    Q_PROPERTY(QString activityState READ activityState NOTIFY activityChanged)

public:
    Dispatcher(Config *config, Backend *backend, GitHub *github, Remote *remote, QObject *parent = nullptr);
    ~Dispatcher() override;

    QVariantList projects() const;

    Q_INVOKABLE void setDispatching(int project, bool on);
    // Opens the ticket's Claude session in a terminal: the running one, the
    // one that stopped (resumed), or a new one to ask about the ticket.
    Q_INVOKABLE QString openSession(const QString &ticketId);
    // A Claude session about a whole column, to talk through questions like
    // "what should I do first?": the tickets as the board shows them, in
    // order, with checkouts of their repos to read. Problems show on the
    // board.
    Q_INVOKABLE void openColumnSession(const QString &title, const QString &hint, bool ordered,
                                       const QStringList &ticketIds);
    // What opening the session would do: watch, resume, ask, or none.
    Q_INVOKABLE QString sessionKind(const QString &ticketId) const;
    // Stops Claude on a running ticket and puts it in Blocked.
    Q_INVOKABLE void stop(const QString &ticketId);
    // Follows a ticket's run log on its machine, from the last few hundred
    // events, until unwatch. One ticket at a time: the one on screen.
    Q_INVOKABLE void watch(const QString &ticketId);
    Q_INVOKABLE void unwatch();
    QVariantList activity() const { return m_activity; }
    QString activityState() const { return m_activityState; }
    // The entries one line of Claude's stream-json output stands for. Pure,
    // for tests.
    static QVariantList readActivity(const QByteArray &line);

    // Everything a run needs to know, worked out from the ticket.
    struct Plan {
        QString ticketId, repo, title, body, project, tag, branch, session, sessionName, answer;
        int number = 0;
        bool resume = false;
    };
    // Pure, for tests: names, prompts and the scripts sent to the machine.
    static QString slug(const QString &text, int maxLength = 40);
    static QString sessionName(const QString &project, const QString &tag, int number);
    static QString branchName(const QString &tag, int number, const QString &title);
    static QString workspaceLine(const MachineConfig &machine);
    static QString installScript();
    static QString freshPrompt(const Plan &plan);
    static QString resumePrompt(const Plan &plan);
    static QString askPrompt(const Plan &plan);
    static QString startScript(const Plan &plan, const MachineConfig &machine);
    static QString askScript(const Plan &plan, const MachineConfig &machine);
    struct Column {
        QString project, title, hint, folder;
        bool ordered = false;
        QList<Ticket> tickets;
    };
    static QString columnPrompt(const Column &column);
    static QString columnScript(const Column &column, const MachineConfig &machine);

signals:
    void changed();
    void activityChanged();

private:
    struct Status {
        QString state = "paused";
        QString ticket, title, detail;
    };

    void schedule();
    void tick();
    void tickProject(int project);
    void start(int project, const Ticket &ticket, const MachineConfig &machine);
    void follow();
    void onEvent(const QByteArray &line);
    void setStatus(const QString &project, const Status &status);
    void updateRunning();
    const MachineConfig *machineFor(const ProjectConfig &project) const;
    QString tagOf(const ProjectConfig &project, const QString &repo) const;
    bool findTicket(const QString &id, int *project, Ticket *ticket) const;
    Plan planFor(const ProjectConfig &project, const Ticket &ticket, const MachineConfig &machine) const;

    Config *m_config;
    Backend *m_backend;
    GitHub *m_github;
    Remote *m_remote;
    QTimer m_tick;
    QTimer m_refresh;
    QHash<QString, Status> m_status;            // by project name
    QSet<QString> m_busy;                       // projects with a check or start under way
    QHash<QString, QSet<QString>> m_live;       // tmux sessions alive, by machine
    QHash<QString, QPointer<QProcess>> m_follow;  // events.log followers, by machine
    QPointer<QProcess> m_watch;
    QString m_watching;
    QVariantList m_activity;
    QString m_activityState;
    QTimer m_activityTimer;  // gathers a burst of lines into one update
};
