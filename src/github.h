#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QQueue>
#include <QStringList>
#include <functional>

// GitHub, through the gh command line tool. Hoppr never sees a token: gh
// keeps the login. Every call is asynchronous, and writes go out one at a
// time, in order, so two quick moves of one ticket land as made.
class GitHub : public QObject {
    Q_OBJECT

public:
    // Tests pass a fake gh script.
    explicit GitHub(const QString &program = "gh", QObject *parent = nullptr);
    ~GitHub() override;

    using Done = std::function<void(bool ok, const QByteArray &output, const QString &error)>;

    void fetchIssues(const QString &repo, Done done);
    // Asks GitHub whether any issue in a repo changed since the answer that
    // carried this etag, without fetching them: the issue most recently
    // updated, asked for conditionally. GitHub answers 304 when nothing
    // changed, and that answer is free (it doesn't count against the API
    // limit). Status is the HTTP status, or -1 when gh couldn't ask.
    // Only the issues updated at or after a time, in fetchIssues' shape,
    // one JSON object per line. Pull requests, which GitHub's issues API
    // also lists, are left out.
    void fetchIssuesSince(const QString &repo, const QDateTime &since, Done done);
    using Checked = std::function<void(int status, const QString &etag)>;
    void checkIssues(const QString &repo, const QString &etag, Checked done);
    void fetchLabels(const QString &repo, Done done);
    // Whether the login can see a repo, and its name as GitHub spells it.
    void viewRepo(const QString &repo, Done done);
    // Labels to add and take off, and the new body when it changes (a null
    // QString leaves the body alone).
    void editIssue(const QString &repo, int number, const QStringList &add, const QStringList &remove,
                   const QString &body, Done done);
    // Changes some of the ticket's state fields, and its labels, without
    // losing anything someone else wrote meanwhile: reads the issue as it is
    // now, sets only these fields in its state block (a null value removes
    // one), keeps the rest of the body as found, and writes it straight after.
    // Answers the body that was written.
    void updateState(const QString &repo, int number, const QJsonObject &fields, const QStringList &add,
                     const QStringList &remove, Done done);
    // Adds a comment to an issue: what a person reads on GitHub, and never
    // overwrites anything.
    void comment(const QString &repo, int number, const QString &text, Done done);
    void setClosed(const QString &repo, int number, bool closed, Done done);
    void createLabel(const QString &repo, const QString &name, const QString &color, const QString &description,
                     Done done);

    int pendingWrites() const { return m_writes.size() + (m_writing ? 1 : 0); }

    // What a failed gh call's error says about the request. NotSent: the
    // connection never got as far as sending it (a TLS handshake timeout, no
    // DNS, refused), so sending again can't do anything twice. Transient: the
    // network or GitHub failed partway (a reset, a timeout waiting for the
    // answer, a 5xx), so the request may have landed. Permanent: anything
    // else, such as a missing login, no access or a bad request, which
    // asking again won't change.
    enum class Failure { NotSent, Transient, Permanent };
    static Failure classify(const QString &error);
    // The waits before each retry, in milliseconds: two retries, after 2s
    // and 8s, unless a test asks for shorter ones.
    void setRetryDelays(const QList<int> &delays) { m_retryDelays = delays; }

signals:
    void pendingWritesChanged();

private:
    // When a failed call is sent again. Reads, and writes that land the same
    // however often they're made, retry any network failure. A write that
    // would do something twice (a comment, a body written from a read that
    // may since be stale) retries only when it was never sent.
    enum class Retry { Never, IfNotSent, IfTransient };
    struct Job {
        QStringList args;
        QByteArray input;
        Done done;
        // Not logged: a change check runs every minute and mostly says
        // nothing changed; Backend logs one line for the round instead.
        bool quiet = false;
        Retry retry = Retry::IfTransient;
        int attempt = 0;
    };
    void run(const Job &job);
    bool shouldRetry(const Job &job, const QString &error) const;
    void write(const QStringList &args, const QByteArray &input, Done done, Retry retry = Retry::IfTransient);
    void nextWrite();

    QString m_program;
    QList<int> m_retryDelays{2000, 8000};
    QQueue<Job> m_writes;
    bool m_writing = false;
};
