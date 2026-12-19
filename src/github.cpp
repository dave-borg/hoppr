#include "github.h"
#include "log.h"
#include "ticketstate.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <QElapsedTimer>
#include <QEventLoopLocker>
#include <QProcess>
#include <QRegularExpression>
#include <QTimer>
#include <memory>

GitHub::GitHub(const QString &program, QObject *parent) : QObject(parent), m_program(program) {}

GitHub::~GitHub() {
    // The app holds the event loop open until writes finish, so anything
    // still running here is a read nobody will look at. Stop it quietly.
    for (QProcess *process : findChildren<QProcess *>()) {
        process->disconnect();
        process->kill();
        process->waitForFinished(1000);
    }
}

void GitHub::run(const Job &job) {
    auto *process = new QProcess(this);
    // A write still on its way to GitHub keeps the app alive after its
    // window closes, so a move is never lost halfway. The handlers below own
    // the locker, so it is let go when the process is deleted or disconnected.
    auto locker = std::make_shared<QEventLoopLocker>();
    // The command as it would be typed, for the log. A body sent on stdin is
    // logged by its size only: it is the user's text.
    const QString command = "gh " + job.args.join(' ')
                            + (job.input.isEmpty() ? QString() : QString(" (%1 bytes on stdin)").arg(job.input.size()));
    QElapsedTimer timer;
    timer.start();
    if (!job.quiet)
        qCInfo(lcGitHub).noquote() << "run:" << command;
    connect(process, &QProcess::errorOccurred, this, [process, locker, done = job.done, program = m_program,
                                                      command](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        qCWarning(lcGitHub).noquote() << "couldn't start" << program << "for:" << command << "-" << process->errorString();
        process->deleteLater();
        done(false, {}, tr("The GitHub CLI (%1) isn't installed. Install github-cli and run gh auth login.").arg(program));
    });
    connect(process, &QProcess::finished, this, [this, process, locker, job, command, timer](
                                                    int code, QProcess::ExitStatus status) {
        process->deleteLater();
        const QByteArray output = process->readAllStandardOutput();
        const Done &done = job.done;
        if (job.quiet) {
            done(status == QProcess::NormalExit && code == 0, output,
                 QString::fromUtf8(process->readAllStandardError()).trimmed());
        } else if (status != QProcess::NormalExit || code != 0) {
            QString error = QString::fromUtf8(process->readAllStandardError()).trimmed();
            if (error.isEmpty())
                error = tr("gh stopped with code %1").arg(code);
            qCWarning(lcGitHub).noquote() << "failed:" << command << "- exit" << code << "after" << timer.elapsed()
                                          << "ms:" << error;
            if (shouldRetry(job, error)) {
                // Sent again after a wait, as the same job: a write keeps its
                // place at the head of the queue, and the locker keeps the
                // app alive for it meanwhile.
                const int delay = m_retryDelays.at(job.attempt);
                qCInfo(lcGitHub).noquote() << "retrying in" << delay << "ms:" << command;
                Job again = job;
                ++again.attempt;
                QTimer::singleShot(delay, this, [this, again, locker] { run(again); });
                return;
            }
            done(false, output, error);
        } else {
            qCInfo(lcGitHub).noquote() << "done:" << command << "-" << output.size() << "bytes in" << timer.elapsed()
                                       << "ms";
            done(true, output, {});
        }
    });
    process->start(m_program, job.args);
    if (!job.input.isEmpty()) {
        process->write(job.input);
    }
    process->closeWriteChannel();
}

GitHub::Failure GitHub::classify(const QString &error) {
    const QString e = error.toLower();
    // Go's net/http words these, and gh passes them on. The connection never
    // got as far as carrying the request.
    static const QRegularExpression notSent(
        "tls handshake timeout|no such host|connection refused|network is unreachable|no route to host"
        "|temporary failure in name resolution|dial tcp");
    if (notSent.match(e).hasMatch())
        return Failure::NotSent;
    static const QRegularExpression transient(
        "i/o timeout|timeout awaiting response headers|client\\.timeout exceeded|connection reset|broken pipe"
        "|connection timed out|\\beof\\b|stream error|http 5\\d\\d");
    if (transient.match(e).hasMatch())
        return Failure::Transient;
    return Failure::Permanent;
}

bool GitHub::shouldRetry(const Job &job, const QString &error) const {
    if (job.retry == Retry::Never || job.attempt >= m_retryDelays.size())
        return false;
    const Failure failure = classify(error);
    return failure == Failure::NotSent || (failure == Failure::Transient && job.retry == Retry::IfTransient);
}

void GitHub::write(const QStringList &args, const QByteArray &input, Done done, Retry retry) {
    Job job{args, input, std::move(done)};
    job.retry = retry;
    m_writes.enqueue(job);
    emit pendingWritesChanged();
    if (!m_writing)
        nextWrite();
}

void GitHub::nextWrite() {
    if (m_writes.isEmpty()) {
        m_writing = false;
        emit pendingWritesChanged();
        return;
    }
    m_writing = true;
    Job job = m_writes.dequeue();
    const Done done = job.done;
    job.done = [this, done](bool ok, const QByteArray &output, const QString &error) {
        done(ok, output, error);
        nextWrite();
    };
    run(job);
}

void GitHub::fetchIssues(const QString &repo, Done done) {
    run({{"issue", "list", "--repo", repo, "--state", "all", "--limit", "500", "--json",
          "number,title,state,labels,body,url,updatedAt,closedAt"},
         {},
         std::move(done)});
}

void GitHub::fetchIssuesSince(const QString &repo, const QDateTime &since, Done done) {
    // The REST API is the one that filters by time; jq turns its answer
    // into the shape gh issue list gives, so both read the same way.
    run({{"api", "--paginate",
          QString("repos/%1/issues?state=all&per_page=100&since=%2")
              .arg(repo, since.toUTC().toString(Qt::ISODate)),
          "--jq",
          ".[] | select(.pull_request | not) | {number, title, state: (.state | ascii_upcase), "
          "labels: [.labels[] | {name}], body: (.body // \"\"), url: .html_url, updatedAt: .updated_at, "
          "closedAt: .closed_at}"},
         {},
         std::move(done)});
}

void GitHub::checkIssues(const QString &repo, const QString &etag, Checked done) {
    QStringList args{"api", "--include"};
    if (!etag.isEmpty())
        args << "--header" << "If-None-Match: " + etag;
    args << QString("repos/%1/issues?state=all&sort=updated&direction=desc&per_page=1").arg(repo);
    Job job{args, {}, [done = std::move(done)](bool, const QByteArray &output, const QString &error) {
                // gh exits 1 on a 304, so the answer is read from the
                // status line it prints with --include, not its exit code.
                int status = -1;
                QString tag;
                for (const QByteArray &raw : output.split('\n')) {
                    const QString line = QString::fromUtf8(raw).trimmed();
                    if (line.isEmpty())
                        break; // the end of the headers
                    if (status < 0 && line.startsWith("HTTP/"))
                        status = line.section(' ', 1, 1).toInt();
                    else if (line.startsWith("etag:", Qt::CaseInsensitive))
                        tag = line.mid(5).trimmed();
                }
                if (status < 0)
                    qCWarning(lcGitHub).noquote() << "change check failed:" << (error.isEmpty() ? "no answer" : error);
                done(status, tag);
            }};
    job.quiet = true;
    // A failed check is followed by a read anyway, and the read retries.
    job.retry = Retry::Never;
    run(job);
}

void GitHub::viewRepo(const QString &repo, Done done) {
    run({{"repo", "view", repo, "--json", "nameWithOwner,visibility,hasIssuesEnabled"}, {}, std::move(done)});
}

void GitHub::fetchLabels(const QString &repo, Done done) {
    run({{"label", "list", "--repo", repo, "--limit", "500", "--json", "name,color"}, {}, std::move(done)});
}

void GitHub::editIssue(const QString &repo, int number, const QStringList &add, const QStringList &remove,
                       const QString &body, Done done) {
    QStringList args{"issue", "edit", QString::number(number), "--repo", repo};
    if (!add.isEmpty())
        args << "--add-label" << add.join(',');
    if (!remove.isEmpty())
        args << "--remove-label" << remove.join(',');
    QByteArray input;
    if (!body.isNull()) {
        // Through stdin, so a body of any length or content is passed as is.
        args << "--body-file" << "-";
        input = body.toUtf8();
        if (input.isEmpty())
            input = " ";
    }
    if (add.isEmpty() && remove.isEmpty() && body.isNull()) {
        done(true, {}, {});
        return;
    }
    // A body was written from what Hoppr read earlier: sent twice, the second
    // could overwrite what someone wrote in between.
    write(args, input, std::move(done), body.isNull() ? Retry::IfTransient : Retry::IfNotSent);
}

void GitHub::updateState(const QString &repo, int number, const QJsonObject &fields, const QStringList &add,
                         const QStringList &remove, Done done) {
    // The read is a write job too, so nothing of Hoppr's can land between it
    // and the write it leads to. Its answer puts the edit at the front of
    // the queue, before the next job starts.
    write({"issue", "view", QString::number(number), "--repo", repo, "--json", "body"}, {},
          [this, repo, number, fields, add, remove, done](bool ok, const QByteArray &out, const QString &error) {
              if (!ok) {
                  done(false, {}, error);
                  return;
              }
              const QString current = QJsonDocument::fromJson(out).object().value("body").toString();
              QJsonObject state = TicketState::readState(current);
              for (auto it = fields.begin(); it != fields.end(); ++it) {
                  if (it.value().isNull())
                      state.remove(it.key());
                  else
                      state.insert(it.key(), it.value());
              }
              const QString body = TicketState::withState(current, state);
              QStringList args{"issue", "edit", QString::number(number), "--repo", repo};
              if (!add.isEmpty())
                  args << "--add-label" << add.join(',');
              if (!remove.isEmpty())
                  args << "--remove-label" << remove.join(',');
              args << "--body-file" << "-";
              Job edit{args, body.toUtf8(), [done, body](bool ok, const QByteArray &out, const QString &error) {
                           done(ok, ok ? body.toUtf8() : out, error);
                       }};
              // The body comes from the read just before: a second send after
              // it may have landed could undo a write made in between.
              edit.retry = Retry::IfNotSent;
              m_writes.prepend(edit);
          });
}

void GitHub::comment(const QString &repo, int number, const QString &text, Done done) {
    // A comment sent twice shows twice.
    write({"issue", "comment", QString::number(number), "--repo", repo, "--body-file", "-"}, text.toUtf8(),
          std::move(done), Retry::IfNotSent);
}

void GitHub::setClosed(const QString &repo, int number, bool closed, Done done) {
    write({"issue", closed ? "close" : "reopen", QString::number(number), "--repo", repo}, {}, std::move(done));
}

void GitHub::createLabel(const QString &repo, const QString &name, const QString &color, const QString &description,
                         Done done) {
    // --force updates a label that already exists instead of failing.
    write({"label", "create", name, "--repo", repo, "--color", color, "--description", description, "--force"}, {},
          std::move(done));
}
