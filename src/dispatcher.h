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

public:
    Dispatcher(Config *config, Backend *backend, GitHub *github, Remote *remote, QObject *parent = nullptr);
    ~Dispatcher() override;

    QVariantList projects() const;

    Q_INVOKABLE void setDispatching(int project, bool on);
    // Opens the ticket's Claude session in a terminal: the running one, the
    // one that stopped (resumed), or a new one to ask about the ticket.
    Q_INVOKABLE QString openSession(const QString &ticketId);
    // What opening the session would do: watch, resume, ask, or none.
    Q_INVOKABLE QString sessionKind(const QString &ticketId) const;
    // Stops Claude on a running ticket and puts it in Blocked.
    Q_INVOKABLE void stop(const QString &ticketId);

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

signals:
    void changed();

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
};
