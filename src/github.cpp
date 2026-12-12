#include "github.h"
#include "log.h"
#include "ticketstate.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <QElapsedTimer>
#include <QEventLoopLocker>
#include <QProcess>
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
    connect(process, &QProcess::finished, this, [process, locker, done = job.done, command, timer, quiet = job.quiet](
                                                    int code, QProcess::ExitStatus status) {
        process->deleteLater();
        const QByteArray output = process->readAllStandardOutput();
        if (quiet) {
            done(status == QProcess::NormalExit && code == 0, output,
                 QString::fromUtf8(process->readAllStandardError()).trimmed());
        } else if (status != QProcess::NormalExit || code != 0) {
            QString error = QString::fromUtf8(process->readAllStandardError()).trimmed();
            if (error.isEmpty())
                error = tr("gh stopped with code %1").arg(code);
            qCWarning(lcGitHub).noquote() << "failed:" << command << "- exit" << code << "after" << timer.elapsed()
                                          << "ms:" << error;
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

void GitHub::write(const QStringList &args, const QByteArray &input, Done done) {
    m_writes.enqueue({args, input, std::move(done)});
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
    write(args, input, std::move(done));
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
              m_writes.prepend({args, body.toUtf8(), [done, body](bool ok, const QByteArray &out, const QString &error) {
                                    done(ok, ok ? body.toUtf8() : out, error);
                                }});
          });
}

void GitHub::comment(const QString &repo, int number, const QString &text, Done done) {
    write({"issue", "comment", QString::number(number), "--repo", repo, "--body-file", "-"}, text.toUtf8(),
          std::move(done));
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
