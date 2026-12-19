#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QVariantList>
#include <functional>

#include "config.h"
#include "github.h"
#include "ticketstate.h"

struct Ticket {
    QString id;  // owner/name#number, unique across every project
    QString repo;
    int number = 0;
    QString title;
    QString body;
    QString url;
    QStringList labels;  // without Hoppr's own
    TicketState::Column column = TicketState::Backlog;
    bool closed = false;
    QDateTime updatedAt;
    QDateTime closedAt;
    QJsonObject state;
};

// The boards. Every project's tickets, read from GitHub, laid out for the
// window as the Flow board (columns by where the work is) or the Plan board
// (columns by label), filtered by repo and label. A move shows at once and is
// written to GitHub behind it; if GitHub refuses, the board reloads and says so.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList projects READ projects NOTIFY projectsChanged)
    Q_PROPERTY(int currentProject READ currentProject WRITE setCurrentProject NOTIFY currentProjectChanged)
    Q_PROPERTY(QString view READ view WRITE setView NOTIFY viewChanged)
    Q_PROPERTY(QVariantList repos READ repos NOTIFY boardChanged)
    Q_PROPERTY(QVariantList labels READ labels NOTIFY boardChanged)
    Q_PROPERTY(QString labelFilter READ labelFilter WRITE setLabelFilter NOTIFY boardChanged)
    Q_PROPERTY(QVariantList columns READ columns NOTIFY boardChanged)
    Q_PROPERTY(QStringList labelSets READ labelSets NOTIFY boardChanged)
    Q_PROPERTY(int currentLabelSet READ currentLabelSet WRITE setCurrentLabelSet NOTIFY boardChanged)
    Q_PROPERTY(QVariantList planColumns READ planColumns NOTIFY boardChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY statusChanged)
    Q_PROPERTY(QString error READ error NOTIFY statusChanged)
    Q_PROPERTY(QDateTime lastSynced READ lastSynced NOTIFY statusChanged)
    Q_PROPERTY(int pendingWrites READ pendingWrites NOTIFY statusChanged)
    Q_PROPERTY(bool checkingRepos READ checkingRepos NOTIFY checkingReposChanged)
    Q_PROPERTY(QString logPath READ logPath CONSTANT)

public:
    // Tests pass their own config file and a fake gh.
    explicit Backend(Config *config = nullptr, GitHub *github = nullptr, QObject *parent = nullptr);

    QVariantList projects() const;
    int currentProject() const { return m_current; }
    void setCurrentProject(int index);
    QString view() const { return m_view; }
    void setView(const QString &view);
    QVariantList repos() const;
    QVariantList labels() const;
    QString labelFilter() const { return m_labelFilter; }
    void setLabelFilter(const QString &label);
    QVariantList columns() const;
    QStringList labelSets() const;
    int currentLabelSet() const;
    void setCurrentLabelSet(int index);
    QVariantList planColumns() const;
    bool loading() const { return m_loading > 0; }
    QString error() const { return m_error; }
    QDateTime lastSynced() const { return m_lastSynced; }
    int pendingWrites() const { return m_github->pendingWrites(); }
    bool checkingRepos() const { return m_checkingRepos; }
    QString logPath() const;

    // owner/name from anything that names a GitHub repo (an address, an ssh
    // remote, owner/name), or nothing when it doesn't name one.
    static QString repoName(const QString &text);

    // Reads every project's issues and labels from GitHub.
    // Reads every repo again in full: the R key, and after a failed write.
    Q_INVOKABLE void refresh();
    // Asks each repo whether anything changed, and reads only those that did.
    // Cheap enough to run every minute, focused or not.
    void sync(bool full = false);
    // "owner/name" per line, optionally followed by the tag to show. Answers
    // a problem with what was typed at once; otherwise checks each repo with
    // GitHub, then emits projectAdded or projectProblem.
    Q_INVOKABLE QString addProject(const QString &name, const QString &repoLines);
    Q_INVOKABLE void removeProject(int index);
    // The current project's settings. addRepos checks the repos like
    // addProject, then emits reposAdded or reposProblem.
    Q_INVOKABLE QString addRepos(const QString &repoLines);
    Q_INVOKABLE void removeRepo(const QString &repo);
    Q_INVOKABLE QString setRepoTag(const QString &repo, const QString &tag);
    Q_INVOKABLE QString renameProject(const QString &name);
    // The machine the current project's tickets run on; empty for none.
    Q_INVOKABLE void setProjectRunner(const QString &machine);
    void reloadProjects();
    Q_INVOKABLE void toggleRepo(const QString &repo);
    // Moves a ticket to a Flow column, before another ticket (or to the end
    // when beforeId is empty). Only In Progress keeps an order you set: it is
    // the queue.
    Q_INVOKABLE void moveTicket(const QString &id, const QString &columnKey, const QString &beforeId);
    // Moves a ticket between Plan columns: takes off the label it was under,
    // when that is one of the set's, and puts on the new one. An empty label
    // is the "not planned" column.
    Q_INVOKABLE void planMove(const QString &id, const QString &fromLabel, const QString &toLabel);
    Q_INVOKABLE QString addPlanColumn(const QString &label);
    Q_INVOKABLE void removePlanColumn(const QString &label);
    Q_INVOKABLE void dismissError();
    Q_INVOKABLE QString ticketUrl(const QString &id) const;

    QList<Ticket> tickets(int project) const { return m_tickets.value(project); }
    // A project's In Progress column in queue order: the top one runs.
    QList<Ticket> queue(int project) const;
    // The ticket, for the ticket window; empty when it's gone.
    Q_INVOKABLE QVariantMap ticket(const QString &id) const;
    // Answers Claude's question on a Blocked ticket: the answer goes on the
    // issue as a comment and into the ticket's state, and the ticket goes to
    // the top of the queue, to run next with the answer.
    Q_INVOKABLE QString answer(const QString &id, const QString &text);
    // Puts a ticket in Blocked with a reason, as Claude does when it asks.
    void block(const QString &id, const QString &reason);
    // Which tickets have Claude working on them right now, from the dispatcher.
    void setRunning(const QSet<QString> &ids);
    void showError(const QString &message);

signals:
    void projectsChanged();
    void currentProjectChanged();
    void viewChanged();
    void boardChanged();
    void statusChanged();
    void checkingReposChanged();
    void projectAdded();
    void projectProblem(const QString &problem);
    void reposAdded();
    void reposProblem(const QString &problem);
    // GitHub has been read again, for every project.
    void synced();
    // A project's queue changed here (a move, an answer), before GitHub has it.
    void queueChanged();

private:
    const ProjectConfig *project() const;
    ProjectConfig *project();
    Ticket *find(const QString &id);
    QString tagOf(const QString &repo) const;
    int repoIndex(const QString &repo) const;
    QVariantMap toVariant(const Ticket &ticket, int queuePosition) const;
    bool shown(const Ticket &ticket) const;
    QList<const Ticket *> inColumn(int project, TicketState::Column column) const;
    // Replaces a repo's tickets with a full read, or, for an incremental
    // one, adds and updates only the issues it carries.
    void setTickets(int project, const QString &repo, const QJsonArray &issues, bool whole);
    void fail(const QString &message);
    void saveConfig();
    QString parseRepos(const QString &lines, const QString &project, QList<RepoConfig> *repos);
    void checkRepos(const QList<RepoConfig> &repos,
                    std::function<void(const QStringList &problems, const QList<RepoConfig> &checked)> done);
    void started();
    void finished();
    // Creates Hoppr's column labels in a repo once per run, so the first move
    // into a column never fails for want of its label.
    void ensureColumnLabels(const QString &repo);

    Config *m_config;
    GitHub *m_github;
    int m_current = 0;
    QString m_view = "flow";
    QHash<int, QList<Ticket>> m_tickets;
    QHash<QString, QString> m_labelColors;  // name to hex, across every repo
    QHash<int, QSet<QString>> m_hiddenRepos;
    QHash<int, int> m_labelSet;
    QSet<QString> m_labelledRepos;
    QString m_labelFilter;
    QSet<QString> m_running;
    int m_loading = 0;
    bool m_checkingRepos = false;
    QString m_error;
    // The repo whose failed read m_error tells of, if that is what it tells
    // of: the next good read of the repo takes the message away again.
    QString m_errorRepo;
    QDateTime m_lastSynced;
    // GitHub's etag for each repo's most recently updated issue, from the
    // last change check whose read went through. Kept only once the read
    // succeeds, so a failed read is tried again at the next check.
    QHash<QString, QString> m_etags;
    QTimer *m_poll = nullptr;
    // A sync asked for while one was running runs straight after it, so an
    // update from a runner is never dropped.
    bool m_syncAgain = false;
    bool m_fullAgain = false;
    // Closed tickets whose column label Hoppr has already taken off.
    QSet<QString> m_tidied;
    // When each repo was last read in full, and the newest update time seen
    // in it: where the next incremental read starts. GitHub's own times, so
    // the laptop's clock doesn't matter.
    QHash<QString, QDateTime> m_readWhole;
    QHash<QString, QDateTime> m_newest;
    void fetchRepo(const QString &repo, bool whole, const QString &etag);
    void readFailed(const QString &repo, const QString &error);
    void readWorked(const QString &repo, const QString &etag);
    void readIssues(const QString &repo, const QJsonArray &issues, bool whole);
    void tidyClosed(const QString &repo, const QJsonArray &issues);
};
