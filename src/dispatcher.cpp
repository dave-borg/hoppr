#include "dispatcher.h"

#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUuid>

#include "log.h"

using namespace TicketState;

namespace {

// A word for the shell, quoted so nothing in it is read as shell syntax.
QString quoted(const QString &text) {
    QString inner = text;
    inner.replace('\'', "'\\''");
    return "'" + inner + "'";
}

QString resource(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

// A here-document that writes text to a file exactly as it is: the end marker
// is made up for each one, so nothing in the text can end it early.
QString writeFile(const QString &path, const QString &text) {
    const QString end = "HOPPR_" + QUuid::createUuid().toString(QUuid::Id128).left(12).toUpper();
    QString body = text;
    if (!body.endsWith('\n'))
        body += '\n';
    return "cat > " + path + " <<'" + end + "'\n" + body + end + "\n";
}

// The shell lines that put a repo's clone in place and up to date.
QString cloneLines() {
    return QStringLiteral(R"SH(if [ ! -d "$dir/.git" ]; then
  mkdir -p "$(dirname "$dir")"
  gh repo clone "$repo" "$dir" -- -q
else
  git -C "$dir" fetch -q --prune origin
fi
git -C "$dir" remote set-head origin -a >/dev/null 2>&1 || true
base=$(git -C "$dir" symbolic-ref --short refs/remotes/origin/HEAD)
base=${base#origin/}
)SH");
}

}  // namespace

Dispatcher::Dispatcher(Config *config, Backend *backend, GitHub *github, Remote *remote, QObject *parent)
    : QObject(parent), m_config(config), m_backend(backend), m_github(github), m_remote(remote) {
    // Several things change at once (a sync, a move, an event): look at the
    // queues once they've settled.
    m_tick.setSingleShot(true);
    m_tick.setInterval(300);
    connect(&m_tick, &QTimer::timeout, this, &Dispatcher::tick);
    m_refresh.setSingleShot(true);
    m_refresh.setInterval(1000);
    connect(&m_refresh, &QTimer::timeout, m_backend, [this] { m_backend->sync(); });
    connect(m_backend, &Backend::synced, this, &Dispatcher::schedule);
    connect(m_backend, &Backend::queueChanged, this, &Dispatcher::schedule);
    connect(m_backend, &Backend::projectsChanged, this, &Dispatcher::changed);
    m_activityTimer.setSingleShot(true);
    m_activityTimer.setInterval(100);
    connect(&m_activityTimer, &QTimer::timeout, this, &Dispatcher::activityChanged);
}

Dispatcher::~Dispatcher() {
    unwatch();
    for (const QPointer<QProcess> &process : std::as_const(m_follow))
        if (process) {
            process->disconnect();
            process->kill();
            process->waitForFinished(1000);
        }
}

// --- What a run is called and says ---------------------------------------

QString Dispatcher::slug(const QString &text, int maxLength) {
    QString out = text.toLower();
    out.replace(QRegularExpression("[^a-z0-9]+"), "-");
    out = out.left(maxLength);
    while (out.endsWith('-'))
        out.chop(1);
    while (out.startsWith('-'))
        out.remove(0, 1);
    return out.isEmpty() ? QString("x") : out;
}

QString Dispatcher::sessionName(const QString &project, const QString &tag, int number) {
    return QString("hoppr-%1-%2-%3").arg(slug(project, 20), slug(tag, 20)).arg(number);
}

QString Dispatcher::branchName(const QString &tag, int number, const QString &title) {
    return QString("hoppr/%1-%2-%3").arg(slug(tag, 20)).arg(number).arg(slug(title, 40));
}

QString Dispatcher::workspaceLine(const MachineConfig &machine) {
    QString workspace = machine.workspace.isEmpty() ? QString("~/dev/hoppr") : machine.workspace;
    if (workspace == "~")
        workspace = "$HOME";
    else if (workspace.startsWith("~/"))
        workspace = "$HOME" + workspace.mid(1);
    workspace.remove('"').remove('`');
    return "ws=\"" + workspace + "\"\n";
}

QString Dispatcher::installScript() {
    // The tools are written on every start, so a machine always has the
    // version this Hoppr expects.
    return "mkdir -p \"$ws/bin\"\n" + writeFile("\"$ws/bin/hoppr-ticket\"", resource(":/runner/hoppr-ticket"))
           + writeFile("\"$ws/bin/hoppr-run\"", resource(":/runner/hoppr-run"))
           + "chmod +x \"$ws/bin/hoppr-ticket\" \"$ws/bin/hoppr-run\"\n";
}

QString Dispatcher::freshPrompt(const Plan &p) {
    const QString body = p.body.trimmed().isEmpty() ? QString("(The issue has no description.)") : p.body.trimmed();
    return QString(R"(You're working on GitHub issue %1#%2 for the %3 project, on your own, with nobody watching. A person wrote this ticket; your job is to deliver it as a pull request that's ready to merge.

# %4

%5

# How to work

- You're in a git worktree on the branch `%6`, made for this ticket alone. Work only here and only on this branch: never commit to the default branch, and never switch branches.
- If the branch already has commits, they're earlier work on this ticket: read `git log` and carry on from there.
- Read the issue's comments too (`gh issue view %2 --repo %1 --comments`): answers and decisions may be there.
- Commit after every meaningful step, with a message that says what changed, and push (`git push -u origin HEAD`).
- Report what you're doing as you go: `hoppr-ticket progress "Writing the migration"`. Each report also commits and pushes.
- If you need a decision or a fact only the person can give (how the product should behave, a credential, a choice between designs), don't guess. Run `hoppr-ticket block "your question, with the options you see"` and stop. You'll be resumed with the answer.

# When it's done

1. Make sure the tests pass, and add tests for what you changed.
2. Push, then open a pull request with `gh pr create`: a title that says what it does, and a body that explains the change and ends with "Closes %1#%2".
3. Review your own diff (`gh pr diff`) as a strict reviewer would: bugs, missing tests, unclear names, leftover debugging. Fix what you find, and push.
4. If the repository has CI, wait for it (`gh pr checks --watch`) and fix any failure.
5. Run `hoppr-ticket review`, then stop.

Don't change the issue's labels or its hidden hoppr:state block: hoppr-ticket keeps them.
)")
        .arg(p.repo)
        .arg(p.number)
        .arg(p.project, p.title, body, p.branch);
}

QString Dispatcher::resumePrompt(const Plan &p) {
    const QString news =
        p.answer.isEmpty()
            ? QString("Check the issue's latest comments (`gh issue view %1 --repo %2 --comments`) for an answer or new "
                      "instructions, and `git log` for where you were.")
                  .arg(p.number)
                  .arg(p.repo)
            : "You asked a question, and the person answered:\n\n> " + QString(p.answer).replace("\n", "\n> ");
    return QString(R"(You're picking up GitHub issue %1#%2 (%3) where you left off, on the branch `%4`.

%5

Carry on with the ticket by the same rules as before: commit and push every step, report with `hoppr-ticket progress`, ask with `hoppr-ticket block` and stop, and finish with a reviewed pull request and `hoppr-ticket review`.
)")
        .arg(p.repo)
        .arg(p.number)
        .arg(p.title, p.branch, news);
}

QString Dispatcher::askPrompt(const Plan &p) {
    const QString body = p.body.trimmed().isEmpty() ? QString("(The issue has no description.)") : p.body.trimmed();
    return QString(R"(I'd like to talk about GitHub issue %1#%2: %3

You're in a checkout of %1 on its default branch, to read the code. Don't commit anything here.

# The ticket

%4

Start by reading the issue's comments (`gh issue view %2 --repo %1 --comments`) and the code the ticket touches. Then tell me in a few lines what it asks for, and what's unclear or missing. When we agree on a change to the ticket, make it on GitHub: a comment with `gh issue comment`, or a new description with `gh issue edit %2 --repo %1 --body-file`. The description ends with a hidden `<!-- hoppr:state … -->` block: keep it exactly as it is.
)")
        .arg(p.repo)
        .arg(p.number)
        .arg(p.title, body);
}

QString Dispatcher::startScript(const Plan &p, const MachineConfig &machine) {
    const QString project = slug(p.project, 20);
    const QString ticket = QString("%1-%2").arg(slug(p.tag, 20)).arg(p.number);
    QString script = "set -e\n" + workspaceLine(machine);
    script += "repo=" + quoted(p.repo) + "\n";
    script += "dir=\"$ws/repos/" + p.repo + "\"\n";
    script += "branch=" + quoted(p.branch) + "\n";
    script += "name=" + quoted(p.sessionName) + "\n";
    script += "wt=\"$ws/work/" + project + "/" + ticket + "\"\n";
    script += "prompt=\"$ws/prompts/" + project + "/" + ticket + ".md\"\n";
    script += "log=\"$ws/logs/" + project + "/" + ticket + ".jsonl\"\n";
    // A live session is the lock: whoever started it first has the ticket.
    script += "if tmux has-session -t \"=$name\" 2>/dev/null; then echo hoppr:already-running; exit 0; fi\n";
    script += installScript();
    script += "mkdir -p \"$ws/work/" + project + "\" \"$ws/prompts/" + project + "\" \"$ws/logs/" + project + "\"\n";
    script += cloneLines();
    // The ticket's own worktree on its own branch: from the pushed branch
    // when there is one (earlier work, perhaps from another machine), else
    // new from the default branch.
    script += QStringLiteral(R"SH(if [ ! -d "$wt" ]; then
  git -C "$dir" worktree prune
  if git -C "$dir" show-ref -q --verify "refs/remotes/origin/$branch"; then
    git -C "$dir" worktree add -q -B "$branch" "$wt" "origin/$branch"
  elif git -C "$dir" show-ref -q --verify "refs/heads/$branch"; then
    git -C "$dir" worktree add -q "$wt" "$branch"
  else
    git -C "$dir" worktree add -q -b "$branch" "$wt" "origin/$base"
  fi
fi
)SH");
    script += writeFile("\"$prompt\"", p.resume ? resumePrompt(p) : freshPrompt(p));
    script += "tmux new-session -d -s \"$name\" -x 200 -y 50 -c \"$wt\" \\\n";
    const QList<QPair<QString, QString>> env{{"HOPPR_WS", "\"$ws\""},
                                              {"HOPPR_WORKTREE", "\"$wt\""},
                                              {"HOPPR_REPO", quoted(p.repo)},
                                              {"HOPPR_ISSUE", QString::number(p.number)},
                                              {"HOPPR_TICKET", quoted(p.ticketId)},
                                              {"HOPPR_PROJECT", quoted(p.project)},
                                              {"HOPPR_BASE", "\"$base\""},
                                              {"HOPPR_SESSION", quoted(p.session)},
                                              {"HOPPR_RESUME", p.resume ? "1" : "0"},
                                              {"HOPPR_PROMPT", "\"$prompt\""},
                                              {"HOPPR_LOG", "\"$log\""}};
    for (const auto &[key, value] : env)
        script += "  -e " + key + "=" + value + " \\\n";
    script += "  \"$ws/bin/hoppr-run\"\n";
    script += "echo hoppr:started\n";
    return script;
}

QString Dispatcher::askScript(const Plan &p, const MachineConfig &machine) {
    QString script = "set -e\n" + workspaceLine(machine);
    script += "repo=" + quoted(p.repo) + "\n";
    script += "dir=\"$ws/repos/" + p.repo + "\"\n";
    script += cloneLines();
    script += "mkdir -p \"$ws/prompts/ask\"\n";
    script += writeFile(QString("\"$ws/prompts/ask/%1-%2.md\"").arg(slug(p.tag, 20)).arg(p.number), askPrompt(p));
    return script;
}

QString Dispatcher::columnPrompt(const Column &c) {
    QStringList repos;
    for (const Ticket &t : c.tickets)
        if (!repos.contains(t.repo))
            repos << t.repo;
    QString text = QString("I'd like to think through the %1 column of my %2 project with you (%3). It holds %4, "
                           "as my board shows them%5.\n\n")
                       .arg(c.title, c.project, c.hint.isEmpty() ? QString("a set of tickets") : c.hint)
                       .arg(c.tickets.size() == 1 ? QString("1 ticket") : QString("%1 tickets").arg(c.tickets.size()))
                       .arg(c.ordered ? QString(", in queue order: the top one runs next") : QString());
    text += "You're in a folder holding checkouts of their repos on the default branch, one folder per repo ("
            + QStringList(repos).replaceInStrings(QRegularExpression("^(.*)$"), "`\\1/`").join(", ")
            + "), to read the code. Don't commit anything here.\n\n# The tickets\n";
    // A whole column can be a long backlog: each description gets a share
    // of a fixed budget, so the first message stays a sensible size.
    const int share = std::clamp(40000 / int(std::max<qsizetype>(1, c.tickets.size())), 300, 3000);
    int index = 0;
    for (const Ticket &t : c.tickets) {
        text += QString("\n## %1. %2#%3: %4\n").arg(++index).arg(t.repo).arg(t.number).arg(t.title);
        QStringList facts;
        if (!t.labels.isEmpty())
            facts << "Labels: " + t.labels.join(", ");
        if (!t.state.value("question").toString().isEmpty())
            facts << "Waiting on my answer to: " + t.state.value("question").toString().simplified().left(400);
        else if (!t.state.value("step").toString().isEmpty())
            facts << "Last step: " + t.state.value("step").toString();
        if (!t.state.value("pr").toString().isEmpty())
            facts << "Pull request: " + t.state.value("pr").toString();
        if (!facts.isEmpty())
            text += facts.join("\n") + "\n";
        QString body = TicketState::withoutState(t.body).trimmed();
        if (body.isEmpty())
            body = "(No description.)";
        else if (body.size() > share)
            body = body.left(share).trimmed() + " […cut short]";
        text += "\n" + body + "\n";
    }
    text += QString(R"(
# What to do

Start with a short overview: what's here, which tickets depend on or overlap each other, and which look unclear or too big. Then help me with what I ask, such as what to do first. For a ticket's full description and comments, use `gh issue view <number> --repo <repo> --comments`.

When we agree on a change to a ticket, make it on GitHub: a comment with `gh issue comment`, labels with `gh issue edit --add-label` or `--remove-label`, or a new description with `gh issue edit --body-file`. A description ends with a hidden `<!-- hoppr:state … -->` block: keep it exactly as it is. Don't add or remove the `hoppr:` labels (they're the board's columns) unless I ask.
)");
    return text;
}

QString Dispatcher::columnScript(const Column &c, const MachineConfig &machine) {
    QString script = "set -e\n" + workspaceLine(machine);
    QStringList repos;
    for (const Ticket &t : c.tickets)
        if (!repos.contains(t.repo))
            repos << t.repo;
    for (const QString &repo : std::as_const(repos)) {
        script += "repo=" + quoted(repo) + "\n";
        script += "dir=\"$ws/repos/" + repo + "\"\n";
        script += cloneLines();
        // Up to date, so Claude reads today's code. Only ever a fast-forward
        // of a clean checkout: Hoppr's work happens in worktrees, not here.
        script += "if [ -z \"$(git -C \"$dir\" status --porcelain)\" ]; then git -C \"$dir\" checkout -q \"$base\" "
                  "2>/dev/null && git -C \"$dir\" merge -q --ff-only \"origin/$base\" 2>/dev/null || true; fi\n";
    }
    script += "mkdir -p \"$ws/prompts/column\"\n";
    script += writeFile("\"$ws/prompts/column/" + c.folder + ".md\"", columnPrompt(c));
    return script;
}

void Dispatcher::openColumnSession(const QString &title, const QString &hint, bool ordered,
                                   const QStringList &ticketIds) {
    const int index = m_backend->currentProject();
    if (index < 0 || index >= m_config->projects.size())
        return;
    const ProjectConfig project = m_config->projects[index];
    const MachineConfig *found = machineFor(project);
    if (!found) {
        m_backend->showError(tr("Pick a machine for %1 first, in its settings (S).").arg(project.name));
        return;
    }
    Column column{project.name, title, hint, slug(project.name, 20) + "-" + slug(title, 30), ordered, {}};
    for (const QString &id : ticketIds) {
        int p = -1;
        Ticket t;
        if (findTicket(id, &p, &t))
            column.tickets << t;
    }
    if (column.tickets.isEmpty()) {
        m_backend->showError(tr("There are no tickets in %1 to talk about.").arg(title));
        return;
    }
    const MachineConfig machine = *found;
    QString base = workspaceLine(machine).trimmed().mid(3);  // "$HOME/..."
    base.chop(1);
    qCInfo(lcRemote).noquote() << "session column" << project.name << title << "-" << column.tickets.size() << "tickets";
    m_remote->run(machine, columnScript(column, machine),
                  [this, machine, base, folder = column.folder](bool ok, const QByteArray &, const QString &error) {
                      if (!ok) {
                          m_backend->showError(tr("Couldn't open a session on %1: %2").arg(machine.name, error));
                          return;
                      }
                      m_remote->openTerminal(machine, "cd " + base + "/repos\" && claude \"$(cat " + base
                                                          + "/prompts/column/" + folder + ".md\")\"");
                  },
                  300000);
}

// --- Running the queues ----------------------------------------------------

QVariantList Dispatcher::projects() const {
    QVariantList list;
    for (const ProjectConfig &p : m_config->projects) {
        const Status status = m_status.value(p.name);
        list.append(QVariantMap{{"dispatching", p.dispatching},
                                {"state", p.dispatching ? status.state : QString("paused")},
                                {"ticket", status.ticket},
                                {"title", status.title},
                                {"detail", status.detail},
                                {"machine", p.runner}});
    }
    return list;
}

void Dispatcher::setDispatching(int project, bool on) {
    if (project < 0 || project >= m_config->projects.size())
        return;
    ProjectConfig &p = m_config->projects[project];
    if (p.dispatching == on)
        return;
    p.dispatching = on;
    m_config->save();
    qCInfo(lcRemote).noquote() << (on ? "running the queue of" : "paused") << p.name;
    emit changed();
    schedule();
}

void Dispatcher::schedule() { m_tick.start(); }

const MachineConfig *Dispatcher::machineFor(const ProjectConfig &project) const {
    for (const MachineConfig &m : m_config->machines)
        if (m.name == project.runner)
            return &m;
    return nullptr;
}

QString Dispatcher::tagOf(const ProjectConfig &project, const QString &repo) const {
    for (const RepoConfig &r : project.repos)
        if (r.fullName == repo)
            return r.tag;
    return repo.section('/', 1);
}

bool Dispatcher::findTicket(const QString &id, int *project, Ticket *ticket) const {
    for (int p = 0; p < m_config->projects.size(); ++p)
        for (const Ticket &t : m_backend->tickets(p))
            if (t.id == id) {
                *project = p;
                *ticket = t;
                return true;
            }
    return false;
}

Dispatcher::Plan Dispatcher::planFor(const ProjectConfig &project, const Ticket &t,
                                     const MachineConfig &machine) const {
    Plan plan;
    plan.ticketId = t.id;
    plan.repo = t.repo;
    plan.number = t.number;
    plan.title = t.title;
    plan.body = withoutState(t.body);
    plan.project = project.name;
    plan.tag = tagOf(project, t.repo);
    plan.sessionName = sessionName(project.name, plan.tag, t.number);
    plan.branch = t.state.value("branch").toString();
    if (plan.branch.isEmpty())
        plan.branch = branchName(plan.tag, t.number, t.title);
    plan.answer = t.state.value("answer").toString();
    // Claude's session lives on the machine that ran it: carry it on there,
    // and start a new one anywhere else.
    const QString session = t.state.value("session").toString();
    plan.resume = !session.isEmpty() && t.state.value("runner").toString() == machine.name;
    plan.session = plan.resume ? session : QUuid::createUuid().toString(QUuid::WithoutBraces);
    return plan;
}

void Dispatcher::setStatus(const QString &project, const Status &status) {
    m_status[project] = status;
    emit changed();
}

void Dispatcher::tick() {
    for (int p = 0; p < m_config->projects.size(); ++p)
        tickProject(p);
    follow();
}

void Dispatcher::tickProject(int index) {
    const ProjectConfig project = m_config->projects[index];
    if (!project.dispatching || m_busy.contains(project.name))
        return;
    const MachineConfig *found = machineFor(project);
    if (!found) {
        setStatus(project.name, {"no-machine", {}, {}, {}});
        return;
    }
    const MachineConfig machine = *found;
    m_busy.insert(project.name);
    // Which tickets are running is asked of the machine each time, so it is
    // never a guess: a session that died, or was started from another
    // laptop, shows as it is.
    m_remote->runScript(machine, "tmux ls -F '#{session_name}' 2>/dev/null; exit 0",
                  [this, index, name = project.name, machine](int code, const QByteArray &out, const QString &error) {
                      if (index >= m_config->projects.size() || m_config->projects[index].name != name) {
                          m_busy.remove(name);
                          return;
                      }
                      if (code == 255 || code == -1) {
                          m_busy.remove(name);
                          setStatus(name, {"unreachable", {}, {}, error});
                          return;
                      }
                      QSet<QString> live;
                      for (const QByteArray &line : out.split('\n'))
                          if (!line.trimmed().isEmpty())
                              live.insert(QString::fromUtf8(line.trimmed()));
                      m_live[machine.name] = live;
                      updateRunning();

                      const ProjectConfig &project = m_config->projects[index];
                      const QList<Ticket> queue = m_backend->queue(index);
                      for (const Ticket &t : queue)
                          if (live.contains(sessionName(project.name, tagOf(project, t.repo), t.number))) {
                              m_busy.remove(name);
                              setStatus(name, {"running", t.id, t.title, machine.name});
                              return;
                          }
                      if (queue.isEmpty() || !project.dispatching) {
                          m_busy.remove(name);
                          bool blocked = false;
                          for (const Ticket &t : m_backend->tickets(index))
                              blocked = blocked || t.column == Blocked;
                          setStatus(name, {blocked ? "waiting" : "idle", {}, {}, {}});
                          return;
                      }
                      start(index, queue.first(), machine);
                  },
                  20000);
}

void Dispatcher::start(int index, const Ticket &ticket, const MachineConfig &machine) {
    const ProjectConfig project = m_config->projects[index];
    const Plan plan = planFor(project, ticket, machine);
    qCInfo(lcRemote).noquote() << (plan.resume ? "resuming" : "starting") << plan.ticketId << "on" << machine.name
                               << "in" << plan.branch;
    setStatus(project.name, {"starting", plan.ticketId, plan.title, machine.name});

    // The claim goes on the issue first: the branch, the session and the
    // machine, so anyone can see where the ticket runs, and the answer it
    // starts with is used up.
    const QJsonObject claim{
        {"runner", machine.name},
        {"session", plan.session},
        {"branch", plan.branch},
        {"step", plan.resume ? tr("Resuming on %1").arg(machine.name) : tr("Starting on %1").arg(machine.name)},
        {"startedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {"answer", QJsonValue::Null},
        {"question", QJsonValue::Null}};
    m_github->updateState(
        plan.repo, plan.number, claim, {}, {},
        [this, plan, machine, name = project.name](bool ok, const QByteArray &, const QString &error) {
            if (!ok) {
                m_busy.remove(name);
                setStatus(name, {"unreachable", plan.ticketId, plan.title,
                                 tr("GitHub didn't take the claim: %1").arg(error)});
                return;
            }
            m_remote->runScript(
                machine, startScript(plan, machine),
                [this, plan, machine, name](int code, const QByteArray &out, const QString &error) {
                    m_busy.remove(name);
                    if (code == 0 && (out.contains("hoppr:started") || out.contains("hoppr:already-running"))) {
                        m_live[machine.name].insert(plan.sessionName);
                        updateRunning();
                        setStatus(name, {"running", plan.ticketId, plan.title, machine.name});
                        return;
                    }
                    // ssh's own failures leave the ticket queued: the
                    // machine is the problem, and the next sync tries again.
                    if (code == 255 || code == -1) {
                        setStatus(name, {"unreachable", plan.ticketId, plan.title, error});
                        return;
                    }
                    // The run itself failed (a clone, a branch): the ticket
                    // says why, and the queue pauses, since the next ticket
                    // would likely fail the same way.
                    const QString reason = error.trimmed().isEmpty() ? QString::fromUtf8(out).trimmed() : error.trimmed();
                    qCWarning(lcRemote).noquote() << "couldn't start" << plan.ticketId << ":" << reason;
                    m_backend->block(plan.ticketId, tr("Hoppr couldn't start this on %1: %2").arg(machine.name, reason));
                    for (int p = 0; p < m_config->projects.size(); ++p)
                        if (m_config->projects[p].name == name) {
                            m_config->projects[p].dispatching = false;
                            m_config->save();
                        }
                    setStatus(name, {"paused", plan.ticketId, plan.title,
                                     tr("Paused: %1 couldn't start. Fix it, then run the queue again.").arg(plan.ticketId)});
                },
                180000);
        });
}

void Dispatcher::updateRunning() {
    QSet<QString> running;
    for (int p = 0; p < m_config->projects.size(); ++p) {
        const ProjectConfig &project = m_config->projects[p];
        const QSet<QString> live = m_live.value(project.runner);
        for (const Ticket &t : m_backend->tickets(p))
            if (t.column == InProgress && live.contains(sessionName(project.name, tagOf(project, t.repo), t.number)))
                running.insert(t.id);
    }
    m_backend->setRunning(running);
}

// Follows events.log on every machine with a queue running, so a ticket that
// blocks or finishes is seen at once rather than at the next sync.
void Dispatcher::follow() {
    QHash<QString, MachineConfig> wanted;
    for (const ProjectConfig &p : m_config->projects)
        if (p.dispatching)
            if (const MachineConfig *m = machineFor(p))
                wanted.insert(m->name, *m);
    for (auto it = m_follow.begin(); it != m_follow.end();) {
        if (!wanted.contains(it.key()) || !it.value()) {
            if (it.value()) {
                it.value()->disconnect();
                it.value()->kill();
            }
            it = m_follow.erase(it);
        } else {
            ++it;
        }
    }
    for (const MachineConfig &machine : std::as_const(wanted)) {
        if (m_follow.contains(machine.name))
            continue;
        const QString script = workspaceLine(machine)
                               + "mkdir -p \"$ws\"\ntouch \"$ws/events.log\"\nexec tail -n 0 -F \"$ws/events.log\"\n";
        const QString name = machine.name;
        m_follow[name] = m_remote->stream(
            machine, script, [this](const QByteArray &line) { onEvent(line); },
            [this, name](const QString &error) {
                m_follow.remove(name);
                qCInfo(lcRemote).noquote() << "stopped following" << name << (error.isEmpty() ? "" : ": " + error);
                // Reconnect after a pause; the queue still runs from syncs
                // meanwhile.
                QTimer::singleShot(15000, this, &Dispatcher::follow);
            });
    }
}

void Dispatcher::onEvent(const QByteArray &line) {
    const QJsonObject event = QJsonDocument::fromJson(line).object();
    if (event.isEmpty())
        return;
    qCInfo(lcRemote).noquote() << "event" << event.value("event").toString() << event.value("ticket").toString();
    // GitHub already has what changed: Claude wrote it before announcing it.
    m_refresh.start();
}

// --- Sessions ----------------------------------------------------------------

QString Dispatcher::sessionKind(const QString &ticketId) const {
    int index = -1;
    Ticket t;
    if (!findTicket(ticketId, &index, &t))
        return "none";
    const ProjectConfig &project = m_config->projects[index];
    const MachineConfig *machine = machineFor(project);
    if (!machine)
        return "none";
    if (t.column == InProgress
        && m_live.value(machine->name).contains(sessionName(project.name, tagOf(project, t.repo), t.number)))
        return "watch";
    if (!t.state.value("session").toString().isEmpty() && t.state.value("runner").toString() == machine->name
        && (t.column == InProgress || t.column == Blocked || t.column == InReview))
        return "resume";
    return "ask";
}

QString Dispatcher::openSession(const QString &ticketId) {
    int index = -1;
    Ticket t;
    if (!findTicket(ticketId, &index, &t))
        return tr("That ticket is gone.");
    const ProjectConfig project = m_config->projects[index];
    const MachineConfig *found = machineFor(project);
    if (!found)
        return tr("Pick a machine for %1 first, in its settings (S).").arg(project.name);
    const MachineConfig machine = *found;
    const Plan plan = planFor(project, t, machine);
    QString ws = workspaceLine(machine).trimmed().mid(3);  // "$HOME/..."
    const QString kind = sessionKind(ticketId);
    qCInfo(lcRemote).noquote() << "session" << kind << ticketId;
    if (kind == "watch") {
        m_remote->openTerminal(machine, "tmux attach -t " + quoted("=" + plan.sessionName));
        return {};
    }
    const QString ticketDir = QString("%1-%2").arg(slug(plan.tag, 20)).arg(t.number);
    if (kind == "resume") {
        ws.chop(1);  // the closing quote, so the path can go on
        const QString worktree = ws + "/work/" + slug(project.name, 20) + "/" + ticketDir + "\"";
        m_remote->openTerminal(machine, "cd " + worktree + " && claude --resume " + quoted(plan.session));
        return {};
    }
    // Asking: a fresh Claude in Hoppr's clone of the repo, with the ticket.
    m_remote->run(machine, askScript(plan, machine),
                  [this, machine, ws, plan, ticketDir](bool ok, const QByteArray &, const QString &error) {
                      if (!ok) {
                          m_backend->showError(tr("Couldn't open a session on %1: %2").arg(machine.name, error));
                          return;
                      }
                      QString base = ws;
                      base.chop(1);
                      m_remote->openTerminal(machine, "cd " + base + "/repos/" + plan.repo + "\" && claude \"$(cat "
                                                          + base + "/prompts/ask/" + ticketDir + ".md\")\"");
                  },
                  120000);
    return {};
}

void Dispatcher::stop(const QString &ticketId) {
    int index = -1;
    Ticket t;
    if (!findTicket(ticketId, &index, &t))
        return;
    const ProjectConfig project = m_config->projects[index];
    const MachineConfig *machine = machineFor(project);
    if (!machine)
        return;
    const QString name = sessionName(project.name, tagOf(project, t.repo), t.number);
    qCInfo(lcRemote).noquote() << "stop" << ticketId;
    m_remote->run(*machine, "tmux kill-session -t " + quoted("=" + name) + " 2>/dev/null; exit 0",
                  [](bool, const QByteArray &, const QString &) {});
    m_live[machine->name].remove(name);
    m_backend->block(ticketId, tr("Stopped from Hoppr. Answer to carry on, or move it back to In Progress."));
    updateRunning();
    schedule();
}

// --- Watching a run -----------------------------------------------------------

namespace {

// The one line that says what a tool call is about.
QString toolDetail(const QString &name, const QJsonObject &input) {
    for (const char *key : {"description", "command", "file_path", "path", "pattern", "url", "query", "prompt"}) {
        const QString value = input.value(QLatin1String(key)).toString().trimmed();
        if (!value.isEmpty())
            return value.section('\n', 0, 0).left(200);
    }
    if (name == "TodoWrite") {
        const QJsonArray todos = input.value("todos").toArray();
        for (const QJsonValue &todo : todos)
            if (todo.toObject().value("status").toString() == "in_progress")
                return todo.toObject().value("content").toString();
    }
    return {};
}

// hoppr-ticket's own reports, picked out of the shell commands that make them.
QVariantMap hopprReport(const QString &command) {
    static const QRegularExpression report(R"(hoppr-ticket\s+(progress|block|review)\s*(?:["']([^"']*)["'])?)");
    const QRegularExpressionMatch m = report.match(command);
    if (!m.hasMatch())
        return {};
    const QString verb = m.captured(1);
    const QString text = m.captured(2);
    if (verb == "progress")
        return {{"kind", "progress"}, {"text", text}, {"detail", QString()}};
    if (verb == "block")
        return {{"kind", "progress"}, {"text", Dispatcher::tr("Asked you: %1").arg(text)}, {"detail", QString()}};
    return {{"kind", "progress"}, {"text", Dispatcher::tr("Sent for review")}, {"detail", QString()}};
}

}  // namespace

QVariantList Dispatcher::readActivity(const QByteArray &line) {
    const QJsonObject item = QJsonDocument::fromJson(line).object();
    const QString type = item.value("type").toString();
    QVariantList entries;
    auto add = [&](const QString &kind, const QString &text, const QString &detail = {}) {
        entries.append(QVariantMap{{"kind", kind}, {"text", text}, {"detail", detail}});
    };
    if (type == "system" && item.value("subtype").toString() == "init") {
        add("note", tr("Claude started"), item.value("model").toString());
    } else if (type == "assistant") {
        for (const QJsonValue &value : item.value("message").toObject().value("content").toArray()) {
            const QJsonObject part = value.toObject();
            const QString kind = part.value("type").toString();
            if (kind == "text" && !part.value("text").toString().trimmed().isEmpty()) {
                add("text", part.value("text").toString().trimmed());
            } else if (kind == "tool_use") {
                const QString name = part.value("name").toString();
                const QJsonObject input = part.value("input").toObject();
                const QVariantMap report = hopprReport(input.value("command").toString());
                if (!report.isEmpty())
                    entries.append(report);
                else
                    add("tool", name, toolDetail(name, input));
            }
        }
    } else if (type == "user") {
        // Only a tool's failure is worth a line; its output is the tool's.
        for (const QJsonValue &value : item.value("message").toObject().value("content").toArray()) {
            const QJsonObject part = value.toObject();
            if (part.value("type").toString() != "tool_result" || !part.value("is_error").toBool())
                continue;
            QJsonValue content = part.value("content");
            QString text = content.isString() ? content.toString()
                                              : content.toArray().first().toObject().value("text").toString();
            add("error", text.trimmed().section('\n', 0, 2).left(300));
        }
    } else if (type == "result") {
        const double cost = item.value("total_cost_usd").toDouble();
        const int minutes = qRound(item.value("duration_ms").toDouble() / 60000.0);
        QString detail = tr("%n turns", "", item.value("num_turns").toInt());
        if (minutes > 0)
            detail += " · " + tr("%n min", "", minutes);
        if (cost > 0)
            detail += " · $" + QString::number(cost, 'f', 2);
        const bool failed = item.value("is_error").toBool();
        entries.append(QVariantMap{{"kind", "result"},
                                   {"text", failed ? tr("Claude stopped with an error") : tr("Claude finished")},
                                   {"detail", detail},
                                   {"failed", failed}});
    }
    return entries;
}

void Dispatcher::watch(const QString &ticketId) {
    if (ticketId == m_watching && m_watch)
        return;
    unwatch();
    int index = -1;
    Ticket t;
    if (!findTicket(ticketId, &index, &t))
        return;
    const ProjectConfig project = m_config->projects[index];
    const MachineConfig *machine = machineFor(project);
    m_watching = ticketId;
    m_activity.clear();
    if (!machine || t.state.value("session").toString().isEmpty()) {
        m_activityState = "empty";
        emit activityChanged();
        return;
    }
    m_activityState = "connecting";
    emit activityChanged();
    const QString file = QString("\"$ws/logs/%1/%2-%3.jsonl\"").arg(slug(project.name, 20), slug(tagOf(project, t.repo), 20)).arg(t.number);
    // The log so far, then each line as Claude writes it. A marker says when
    // the history is in, and when there's no log at all yet.
    const QString script = workspaceLine(*machine) + "f=" + file + "\n"
                           + "if [ ! -f \"$f\" ]; then echo hoppr:none; exit 0; fi\n"
                           + "tail -n 400 \"$f\"\necho hoppr:live\nexec tail -n 0 -F \"$f\" 2>/dev/null\n";
    const QString watching = ticketId;
    m_watch = m_remote->stream(
        *machine, script,
        [this, watching](const QByteArray &line) {
            if (m_watching != watching)
                return;
            if (line == "hoppr:live" || line == "hoppr:none") {
                m_activityState = line == "hoppr:live" ? "live" : "empty";
                emit activityChanged();
                return;
            }
            const QVariantList entries = readActivity(line);
            if (entries.isEmpty())
                return;
            m_activity.append(entries);
            // Long runs keep the most recent part.
            if (m_activity.size() > 600)
                m_activity.remove(0, m_activity.size() - 600);
            m_activityTimer.start();
        },
        [this, watching](const QString &error) {
            if (m_watching != watching)
                return;
            m_watch.clear();
            if (!error.isEmpty() || m_activityState == "connecting") {
                m_activityState = error.isEmpty() ? QString("empty") : error;
                emit activityChanged();
            }
        });
}

void Dispatcher::unwatch() {
    m_watching.clear();
    if (m_watch) {
        m_watch->disconnect();
        m_watch->kill();
        m_watch->waitForFinished(1000);
        m_watch->deleteLater();
    }
    m_watch.clear();
}
