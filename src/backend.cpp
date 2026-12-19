#include "backend.h"
#include "log.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <algorithm>
#include <memory>

using namespace TicketState;

namespace {
// Done Done shows what finished lately; older closed issues still count
// towards a plan's progress.
constexpr int doneDays = 14;

double rankOf(const Ticket &ticket) {
    // A ticket queued by hand on GitHub has no rank yet: it goes after the
    // ranked ones, oldest first.
    const QJsonValue rank = ticket.state.value("rank");
    return rank.isDouble() ? rank.toDouble() : 1e9 + ticket.number;
}

bool recentlyDone(const Ticket &ticket) {
    return ticket.closedAt.isValid() && ticket.closedAt.daysTo(QDateTime::currentDateTimeUtc()) <= doneDays;
}
}

Backend::Backend(Config *config, GitHub *github, QObject *parent)
    : QObject(parent), m_config(config ? config : new Config), m_github(github ? github : new GitHub("gh", this)) {
    m_config->load();
    connect(m_github, &GitHub::pendingWritesChanged, this, &Backend::statusChanged);
    // GitHub can't call a laptop, so Hoppr asks. Asking whether anything
    // changed is free when nothing did, so it asks every minute whether the
    // window is in front or not, and the board is current when you look.
    m_poll = new QTimer(this);
    m_poll->setInterval(60000);
    connect(m_poll, &QTimer::timeout, this, [this] { sync(); });
    m_poll->start();
}

const ProjectConfig *Backend::project() const {
    return m_current >= 0 && m_current < m_config->projects.size() ? &m_config->projects[m_current] : nullptr;
}

ProjectConfig *Backend::project() {
    return m_current >= 0 && m_current < m_config->projects.size() ? &m_config->projects[m_current] : nullptr;
}

QVariantList Backend::projects() const {
    QVariantList list;
    for (int p = 0; p < m_config->projects.size(); ++p) {
        const QList<const Ticket *> blocked = inColumn(p, Blocked);
        const QList<const Ticket *> queued = inColumn(p, InProgress);
        list.append(QVariantMap{{"name", m_config->projects[p].name},
                                {"runner", m_config->projects[p].runner},
                                {"blocked", int(blocked.size())},
                                {"queued", int(queued.size())}});
    }
    return list;
}

void Backend::setCurrentProject(int index) {
    if (index == m_current || index < 0 || index >= m_config->projects.size())
        return;
    m_current = index;
    m_labelFilter.clear();
    emit currentProjectChanged();
    emit boardChanged();
}

void Backend::setView(const QString &view) {
    if (view == m_view || (view != "flow" && view != "plan"))
        return;
    m_view = view;
    emit viewChanged();
}

QString Backend::tagOf(const QString &repo) const {
    if (const ProjectConfig *p = project())
        for (const RepoConfig &r : p->repos)
            if (r.fullName == repo)
                return r.tag;
    return repo.section('/', -1);
}

int Backend::repoIndex(const QString &repo) const {
    if (const ProjectConfig *p = project())
        for (int i = 0; i < p->repos.size(); ++i)
            if (p->repos[i].fullName == repo)
                return i;
    return 0;
}

QVariantList Backend::repos() const {
    QVariantList list;
    const ProjectConfig *p = project();
    if (!p)
        return list;
    for (int i = 0; i < p->repos.size(); ++i) {
        const RepoConfig &repo = p->repos[i];
        int open = 0;
        for (const Ticket &t : m_tickets.value(m_current))
            if (t.repo == repo.fullName && !t.closed)
                ++open;
        list.append(QVariantMap{{"repo", repo.fullName},
                                {"tag", repo.tag},
                                {"index", i},
                                {"open", open},
                                {"shown", !m_hiddenRepos.value(m_current).contains(repo.fullName)}});
    }
    return list;
}

QVariantList Backend::labels() const {
    QStringList names;
    for (const Ticket &t : m_tickets.value(m_current))
        for (const QString &label : t.labels)
            if (!names.contains(label))
                names << label;
    names.sort(Qt::CaseInsensitive);
    QVariantList list;
    for (const QString &name : names)
        list.append(QVariantMap{{"name", name}, {"color", "#" + m_labelColors.value(name, "8a93bd")}});
    return list;
}

void Backend::setLabelFilter(const QString &label) {
    if (label == m_labelFilter)
        return;
    m_labelFilter = label;
    emit boardChanged();
}

void Backend::toggleRepo(const QString &repo) {
    QSet<QString> &hidden = m_hiddenRepos[m_current];
    if (!hidden.remove(repo))
        hidden.insert(repo);
    emit boardChanged();
}

bool Backend::shown(const Ticket &ticket) const {
    if (m_hiddenRepos.value(m_current).contains(ticket.repo))
        return false;
    return m_labelFilter.isEmpty() || ticket.labels.contains(m_labelFilter);
}

QList<const Ticket *> Backend::inColumn(int project, Column column) const {
    QList<const Ticket *> list;
    const QList<Ticket> &all = m_tickets[project];
    for (const Ticket &t : all)
        if (t.column == column && (column != Done || recentlyDone(t)))
            list << &t;
    std::stable_sort(list.begin(), list.end(), [column](const Ticket *a, const Ticket *b) {
        if (column == InProgress)
            return rankOf(*a) < rankOf(*b);
        if (column == Done)
            return a->closedAt > b->closedAt;
        return a->updatedAt > b->updatedAt;
    });
    return list;
}

QVariantMap Backend::toVariant(const Ticket &t, int queuePosition) const {
    QVariantList labels;
    for (const QString &label : t.labels)
        labels.append(QVariantMap{{"name", label}, {"color", "#" + m_labelColors.value(label, "8a93bd")}});
    return {{"id", t.id},
            {"repo", t.repo},
            {"tag", tagOf(t.repo)},
            {"repoIndex", repoIndex(t.repo)},
            {"number", t.number},
            {"title", t.title},
            {"url", t.url},
            {"labels", labels},
            {"column", keyFor(t.column)},
            {"queuePosition", queuePosition},
            {"running", m_running.contains(t.id)},
            {"session", t.state.value("session").toString()},
            {"runner", t.state.value("runner").toString()},
            {"pr", t.state.value("pr").toString()},
            {"body", withoutState(t.body)},
            {"question", t.state.value("question").toString()},
            {"step", t.state.value("step").toString()},
            {"checksDone", t.state.value("checksDone").toInt()},
            {"checksTotal", t.state.value("checksTotal").toInt()}};
}

QVariantList Backend::columns() const {
    QVariantList list;
    for (int c = 0; c < ColumnCount; ++c) {
        QVariantList tickets;
        int position = 0;
        for (const Ticket *t : inColumn(m_current, Column(c))) {
            // The queue number counts every queued ticket, shown or not, so
            // a filter never makes the third ticket look like the first.
            ++position;
            if (shown(*t))
                tickets.append(toVariant(*t, c == InProgress ? position : 0));
        }
        list.append(QVariantMap{{"key", keyFor(Column(c))}, {"tickets", tickets}});
    }
    return list;
}

QStringList Backend::labelSets() const {
    QStringList names;
    if (const ProjectConfig *p = project())
        for (const LabelSet &set : p->labelSets)
            names << set.name;
    return names;
}

int Backend::currentLabelSet() const {
    const ProjectConfig *p = project();
    if (!p || p->labelSets.isEmpty())
        return -1;
    return qBound(0, m_labelSet.value(m_current), int(p->labelSets.size()) - 1);
}

void Backend::setCurrentLabelSet(int index) {
    if (index == currentLabelSet())
        return;
    m_labelSet[m_current] = index;
    emit boardChanged();
}

QVariantList Backend::planColumns() const {
    QVariantList list;
    const ProjectConfig *p = project();
    const int set = currentLabelSet();
    const QStringList columnLabels = set >= 0 ? p->labelSets[set].labels : QStringList();

    auto build = [&](const QString &label) {
        QVariantList tickets;
        int total = 0, done = 0;
        for (const Ticket &t : m_tickets.value(m_current)) {
            const bool belongs = label.isEmpty()
                                     ? std::none_of(columnLabels.begin(), columnLabels.end(),
                                                    [&](const QString &l) { return t.labels.contains(l); })
                                     : t.labels.contains(label);
            if (!belongs || m_hiddenRepos.value(m_current).contains(t.repo))
                continue;
            ++total;
            if (t.closed)
                ++done;
            // An old closed ticket counts towards the plan but isn't shown,
            // and the not-planned column shows only open work.
            if (t.closed && (label.isEmpty() || !recentlyDone(t)))
                continue;
            tickets.append(toVariant(t, 0));
        }
        // Open work first, furthest along first, so a release reads as a
        // progress list.
        std::stable_sort(tickets.begin(), tickets.end(), [](const QVariant &a, const QVariant &b) {
            const int ca = columnFromKey(a.toMap().value("column").toString());
            const int cb = columnFromKey(b.toMap().value("column").toString());
            const int wa = ca == Done ? -1 : ca, wb = cb == Done ? -1 : cb;
            return wa > wb;
        });
        return QVariantMap{{"label", label},
                           {"color", label.isEmpty() ? QString() : "#" + m_labelColors.value(label, "8a93bd")},
                           {"tickets", tickets},
                           {"total", total},
                           {"done", done}};
    };

    list.append(build(QString()));
    for (const QString &label : columnLabels)
        list.append(build(label));
    return list;
}

Ticket *Backend::find(const QString &id) {
    for (auto it = m_tickets.begin(); it != m_tickets.end(); ++it)
        for (Ticket &t : it.value())
            if (t.id == id)
                return &t;
    return nullptr;
}

QString Backend::ticketUrl(const QString &id) const {
    for (const QList<Ticket> &list : m_tickets)
        for (const Ticket &t : list)
            if (t.id == id)
                return t.url;
    return {};
}

void Backend::started() {
    if (m_loading++ == 0)
        emit statusChanged();
}

void Backend::finished() {
    if (--m_loading == 0) {
        m_lastSynced = QDateTime::currentDateTimeUtc();
        emit statusChanged();
        emit projectsChanged();
        emit boardChanged();
        emit synced();
        if (m_syncAgain) {
            const bool full = m_fullAgain;
            m_syncAgain = m_fullAgain = false;
            sync(full);
        }
    }
}

void Backend::refresh() {
    sync(true);
}

void Backend::sync(bool full) {
    if (m_loading > 0) {
        m_syncAgain = true;
        m_fullAgain = m_fullAgain || full;
        return;
    }
    QStringList repos;
    for (const ProjectConfig &project : std::as_const(m_config->projects))
        for (const RepoConfig &repo : project.repos)
            if (!repos.contains(repo.fullName))
                repos << repo.fullName;
    if (repos.isEmpty())
        return;
    // Counted across the round's checks, for one log line at its end.
    auto changed = std::make_shared<QStringList>();
    auto left = std::make_shared<int>(int(repos.size()));
    for (const QString &repo : std::as_const(repos)) {
        started();
        // A full read still checks first: the etag it brings back is the
        // starting point for the next round's checks.
        m_github->checkIssues(repo, full ? QString() : m_etags.value(repo),
                              [this, repo, full, changed, left](int status, const QString &etag) {
                                  // When the check itself fails, read the repo anyway, so a real
                                  // problem shows up as the read's own error. The new etag is
                                  // kept only once that read works: kept before, a failed read
                                  // would leave the next check saying nothing changed.
                                  if (full || status != 304) {
                                      *changed << repo;
                                      fetchRepo(repo, full, status == 200 ? etag : QString());
                                  }
                                  if (--*left == 0 && !full)
                                      qCInfo(lcBoard).noquote()
                                          << "sync:" << (changed->isEmpty() ? "nothing changed" : "changed " + changed->join(", "));
                                  finished();
                              });
    }
}

void Backend::readFailed(const QString &repo, const QString &error) {
    m_error = tr("Couldn't read %1: %2").arg(repo, error);
    m_errorRepo = repo;
    qCWarning(lcBoard).noquote() << m_error;
}

void Backend::readWorked(const QString &repo, const QString &etag) {
    if (!etag.isEmpty())
        m_etags.insert(repo, etag);
    // The read that failed works again: its message is out of date.
    if (!m_errorRepo.isEmpty() && m_errorRepo == repo) {
        m_error.clear();
        m_errorRepo.clear();
        emit statusChanged();
    }
}

void Backend::fetchRepo(const QString &repo, bool whole, const QString &etag) {
    // A full read now and then catches what an incremental one can't see:
    // an issue deleted or moved to another repo never shows as updated.
    const QDateTime last = m_readWhole.value(repo);
    if (!m_newest.contains(repo) || !last.isValid() || last.secsTo(QDateTime::currentDateTimeUtc()) > 3600)
        whole = true;
    started();
    if (whole) {
        m_readWhole.insert(repo, QDateTime::currentDateTimeUtc());
        m_github->fetchIssues(repo, [this, repo, etag](bool ok, const QByteArray &out, const QString &error) {
            if (ok) {
                readWorked(repo, etag);
                readIssues(repo, QJsonDocument::fromJson(out).array(), true);
            } else {
                m_readWhole.remove(repo);
                readFailed(repo, error);
            }
            finished();
        });
        started();
        m_github->fetchLabels(repo, [this](bool ok, const QByteArray &out, const QString &) {
            if (ok)
                for (const QJsonValue &v : QJsonDocument::fromJson(out).array())
                    m_labelColors.insert(v.toObject().value("name").toString(),
                                         v.toObject().value("color").toString());
            finished();
        });
    } else {
        m_github->fetchIssuesSince(repo, m_newest.value(repo),
                                   [this, repo, etag](bool ok, const QByteArray &out, const QString &error) {
                                       if (ok) {
                                           readWorked(repo, etag);
                                           QJsonArray issues;
                                           for (const QByteArray &line : out.split('\n'))
                                               if (!line.trimmed().isEmpty())
                                                   issues.append(QJsonDocument::fromJson(line).object());
                                           readIssues(repo, issues, false);
                                       } else {
                                           readFailed(repo, error);
                                       }
                                       finished();
                                   });
    }
}

void Backend::readIssues(const QString &repo, const QJsonArray &issues, bool whole) {
    QDateTime newest = whole ? QDateTime() : m_newest.value(repo);
    for (const QJsonValue &value : issues) {
        const QDateTime at = QDateTime::fromString(value.toObject().value("updatedAt").toString(), Qt::ISODate);
        if (at.isValid() && (!newest.isValid() || at > newest))
            newest = at;
    }
    if (newest.isValid())
        m_newest.insert(repo, newest);
    else if (whole)
        m_newest.insert(repo, QDateTime::currentDateTimeUtc().addSecs(-60));
    for (int p = 0; p < m_config->projects.size(); ++p)
        for (const RepoConfig &r : m_config->projects[p].repos)
            if (r.fullName == repo)
                setTickets(p, repo, issues, whole);
    tidyClosed(repo, issues);
}

// A closed issue is Done Done whatever its labels say, but a column label
// left on it (a PR merged straight from In Review) reads wrongly on GitHub,
// so it comes off. Once per ticket: a failure isn't retried every minute.
void Backend::tidyClosed(const QString &repo, const QJsonArray &issues) {
    for (const QJsonValue &value : issues) {
        const QJsonObject issue = value.toObject();
        if (issue.value("state").toString().compare("closed", Qt::CaseInsensitive) != 0)
            continue;
        QStringList stale;
        for (const QJsonValue &label : issue.value("labels").toArray()) {
            const QString name = label.toObject().value("name").toString();
            if (isHopprLabel(name))
                stale << name;
        }
        const QString id = repo + "#" + QString::number(issue.value("number").toInt());
        if (stale.isEmpty() || m_tidied.contains(id))
            continue;
        m_tidied.insert(id);
        qCInfo(lcBoard).noquote() << "closed, taking off" << stale.join(", ") << "from" << id;
        m_github->editIssue(repo, issue.value("number").toInt(), {}, stale, QString(), [](bool, const QByteArray &, const QString &) {});
    }
}

void Backend::setTickets(int project, const QString &repo, const QJsonArray &issues, bool whole) {
    QList<Ticket> &list = m_tickets[project];
    if (whole)
        list.removeIf([&](const Ticket &t) { return t.repo == repo; });
    for (const QJsonValue &value : issues) {
        const QJsonObject issue = value.toObject();
        if (!whole) {
            const int number = issue.value("number").toInt();
            list.removeIf([&](const Ticket &t) { return t.repo == repo && t.number == number; });
        }
        Ticket t;
        t.repo = repo;
        t.number = issue.value("number").toInt();
        t.id = repo + "#" + QString::number(t.number);
        t.title = issue.value("title").toString();
        t.body = issue.value("body").toString();
        t.url = issue.value("url").toString();
        t.closed = issue.value("state").toString().compare("closed", Qt::CaseInsensitive) == 0;
        t.updatedAt = QDateTime::fromString(issue.value("updatedAt").toString(), Qt::ISODate);
        t.closedAt = QDateTime::fromString(issue.value("closedAt").toString(), Qt::ISODate);
        QStringList all;
        for (const QJsonValue &label : issue.value("labels").toArray())
            all << label.toObject().value("name").toString();
        t.column = columnOf(all, t.closed);
        for (const QString &label : all)
            if (!isHopprLabel(label))
                t.labels << label;
        t.state = readState(t.body);
        // Closed long ago and never planned: not Hoppr's business.
        if (t.closed && !recentlyDone(t) && t.labels.isEmpty())
            continue;
        list.append(t);
    }
}

void Backend::fail(const QString &message) {
    qCWarning(lcBoard).noquote() << message;
    m_error = message;
    m_errorRepo.clear();
    emit statusChanged();
    refresh();
}

void Backend::dismissError() {
    m_error.clear();
    m_errorRepo.clear();
    emit statusChanged();
}

void Backend::ensureColumnLabels(const QString &repo) {
    if (m_labelledRepos.contains(repo))
        return;
    m_labelledRepos.insert(repo);
    const QList<QPair<Column, QString>> colors{
        {Ready, "7aa2f7"}, {InProgress, "9ece6a"}, {Blocked, "f7768e"}, {InReview, "bb9af7"}};
    for (const auto &[column, color] : colors)
        m_github->createLabel(repo, labelFor(column), color, tr("Hoppr board column"),
                              [this, repo](bool ok, const QByteArray &, const QString &error) {
                                  if (!ok) {
                                      m_labelledRepos.remove(repo);
                                      fail(tr("Couldn't create Hoppr's labels in %1: %2").arg(repo, error));
                                  }
                              });
}

void Backend::moveTicket(const QString &id, const QString &columnKey, const QString &beforeId) {
    Ticket *t = find(id);
    if (!t)
        return;
    const Column from = t->column;
    const Column to = columnFromKey(columnKey);
    if (from == to && to != InProgress)
        return;

    QJsonObject fields;  // the state fields this move changes
    if (to == InProgress) {
        QList<const Ticket *> queue = inColumn(m_current, InProgress);
        queue.removeIf([&](const Ticket *q) { return q->id == id; });
        qsizetype at = queue.size();
        for (qsizetype i = 0; i < queue.size(); ++i)
            if (queue[i]->id == beforeId)
                at = i;
        const bool hasBefore = at > 0, hasAfter = at < queue.size();
        const double rank = rankBetween(hasBefore ? rankOf(*queue[at - 1]) : 0, hasAfter ? rankOf(*queue[at]) : 0,
                                        hasBefore, hasAfter);
        t->state.insert("rank", rank);
        fields.insert("rank", rank);
    }

    const QString repo = t->repo;
    const int number = t->number;
    QStringList add, remove;
    if (!labelFor(to).isEmpty() && from != to)
        add << labelFor(to);
    if (!labelFor(from).isEmpty() && from != to)
        remove << labelFor(from);

    qCInfo(lcBoard).noquote() << "move" << id << keyFor(from) << "->" << keyFor(to);
    t->column = to;
    t->closed = to == Done;
    t->updatedAt = QDateTime::currentDateTimeUtc();
    if (to == Done)
        t->closedAt = t->updatedAt;
    emit boardChanged();
    emit projectsChanged();
    if (from == InProgress || to == InProgress)
        emit queueChanged();

    auto check = [this](bool ok, const QByteArray &, const QString &error) {
        if (!ok)
            fail(tr("GitHub didn't take the move: %1").arg(error));
    };
    if (!add.isEmpty())
        ensureColumnLabels(repo);
    if (fields.isEmpty()) {
        m_github->editIssue(repo, number, add, remove, QString(), check);
    } else {
        // The queue order is Hoppr's to write, but the rest of the body may
        // have changed since the board read it (the runner's progress, the
        // user's own edits): only the rank is written over what is there now.
        m_github->updateState(repo, number, fields, add, remove,
                              [this, id, check](bool ok, const QByteArray &body, const QString &error) {
                                  if (ok)
                                      if (Ticket *t = find(id)) {
                                          t->body = QString::fromUtf8(body);
                                          t->state = readState(t->body);
                                      }
                                  check(ok, body, error);
                              });
    }
    if ((to == Done) != (from == Done))
        m_github->setClosed(repo, number, to == Done, check);
}

void Backend::planMove(const QString &id, const QString &fromLabel, const QString &toLabel) {
    Ticket *t = find(id);
    if (!t || fromLabel == toLabel)
        return;
    QStringList add, remove;
    if (!fromLabel.isEmpty() && t->labels.contains(fromLabel)) {
        remove << fromLabel;
        t->labels.removeAll(fromLabel);
    }
    if (!toLabel.isEmpty() && !t->labels.contains(toLabel)) {
        add << toLabel;
        t->labels << toLabel;
    }
    if (add.isEmpty() && remove.isEmpty())
        return;
    qCInfo(lcBoard).noquote() << "plan" << id << (fromLabel.isEmpty() ? "-" : fromLabel) << "->"
                              << (toLabel.isEmpty() ? "-" : toLabel);
    emit boardChanged();
    m_github->editIssue(t->repo, t->number, add, remove, QString(),
                        [this](bool ok, const QByteArray &, const QString &error) {
                            if (!ok)
                                fail(tr("GitHub didn't take the label: %1").arg(error));
                        });
}

QString Backend::addPlanColumn(const QString &label) {
    ProjectConfig *p = project();
    const QString name = label.trimmed();
    if (!p)
        return tr("Add a project first.");
    if (name.isEmpty())
        return tr("Type a label.");
    if (isHopprLabel(name))
        return tr("Labels starting with hoppr: are Hoppr's own.");
    if (p->labelSets.isEmpty())
        p->labelSets.append({tr("Plan"), {}});
    LabelSet &set = p->labelSets[currentLabelSet()];
    if (set.labels.contains(name))
        return tr("%1 is already a column.").arg(name);
    set.labels << name;
    saveConfig();
    // The label has to exist in every repo before a card can be dragged under
    // it. --force leaves one that does as it is, colour included.
    const QString color = m_labelColors.value(name, "e0af68");
    m_labelColors.insert(name, color);
    for (const RepoConfig &repo : p->repos)
        m_github->createLabel(repo.fullName, name, color, QString(),
                              [this](bool ok, const QByteArray &, const QString &error) {
                                  if (!ok)
                                      fail(tr("Couldn't create the label: %1").arg(error));
                              });
    emit boardChanged();
    return {};
}

void Backend::removePlanColumn(const QString &label) {
    ProjectConfig *p = project();
    const int set = currentLabelSet();
    if (!p || set < 0)
        return;
    // The label stays on GitHub and on its issues: this only stops planning
    // with it.
    p->labelSets[set].labels.removeAll(label);
    saveConfig();
    emit boardChanged();
}

QString Backend::repoName(const QString &text) {
    QString repo = text.trimmed();
    // Every way GitHub shows a repo's address: https, ssh, git@, with or
    // without .git, a trailing slash, or a page inside the repo.
    repo.remove(QRegularExpression("^(https?://|ssh://)?(git@)?(www\\.)?github\\.com[:/]"));
    const QStringList parts = repo.split('/', Qt::SkipEmptyParts);
    if (parts.size() < 2)
        return {};
    QString name = parts[1];
    if (name.endsWith(".git"))
        name.chop(4);
    static const QRegularExpression valid("^[A-Za-z0-9_.-]+$");
    if (!valid.match(parts[0]).hasMatch() || !valid.match(name).hasMatch())
        return {};
    return parts[0] + "/" + name;
}

QString Backend::parseRepos(const QString &lines, const QString &project, QList<RepoConfig> *repos) {
    // One repo per line, or several separated by commas. A word after the
    // repo, on its line, is the tag to show on its cards.
    for (const QString &line : lines.split(QRegularExpression("[\\n,]"), Qt::SkipEmptyParts)) {
        const QStringList words = line.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
        if (words.isEmpty())
            continue;
        const QString full = repoName(words[0]);
        if (full.isEmpty())
            return tr("%1 isn't a repo. Write it as owner/name.").arg(words[0]);
        if (std::any_of(repos->begin(), repos->end(),
                        [&](const RepoConfig &r) { return r.fullName.compare(full, Qt::CaseInsensitive) == 0; }))
            continue;
        repos->append({full, words.size() > 1 ? words[1] : Config::defaultTag(project, full)});
    }
    return {};
}

void Backend::checkRepos(const QList<RepoConfig> &repos,
                         std::function<void(const QStringList &problems, const QList<RepoConfig> &checked)> done) {
    // Ask GitHub about every repo before saving, so a typo or a private repo
    // the gh login can't see is said now, not as an empty board.
    m_checkingRepos = true;
    emit checkingReposChanged();
    auto pending = std::make_shared<int>(int(repos.size()));
    auto problems = std::make_shared<QStringList>();
    auto checked = std::make_shared<QList<RepoConfig>>(repos);
    for (int i = 0; i < repos.size(); ++i) {
        const QString repo = repos[i].fullName;
        m_github->viewRepo(repo, [this, i, repo, pending, problems, checked, done](bool ok, const QByteArray &out,
                                                                                  const QString &error) {
            const QJsonObject info = QJsonDocument::fromJson(out).object();
            if (!ok) {
                *problems << (error.contains("Could not resolve", Qt::CaseInsensitive)
                                  ? tr("%1: not found. Check the spelling, or that your gh login can see it if it's private.").arg(repo)
                                  : tr("%1: %2").arg(repo, error));
            } else if (!info.value("hasIssuesEnabled").toBool(true)) {
                *problems << tr("%1 has issues turned off on GitHub.").arg(repo);
            } else {
                // GitHub's spelling, so tickets match the repo they came from.
                (*checked)[i].fullName = info.value("nameWithOwner").toString(repo);
            }
            if (--*pending > 0)
                return;
            m_checkingRepos = false;
            emit checkingReposChanged();
            done(*problems, *checked);
        });
    }
}

QString Backend::addProject(const QString &name, const QString &repoLines) {
    if (m_checkingRepos)
        return tr("Still checking the last repos.");
    const QString title = name.trimmed();
    if (title.isEmpty())
        return tr("Give the project a name.");
    for (const ProjectConfig &p : m_config->projects)
        if (p.name.compare(title, Qt::CaseInsensitive) == 0)
            return tr("There is already a project called %1.").arg(title);
    QList<RepoConfig> repos;
    if (const QString problem = parseRepos(repoLines, title, &repos); !problem.isEmpty())
        return problem;
    if (repos.isEmpty())
        return tr("Add at least one repo.");

    qCInfo(lcBoard).noquote() << "adding project" << title << "- checking" << repos.size() << "repos";
    checkRepos(repos, [this, title](const QStringList &problems, const QList<RepoConfig> &checked) {
        if (!problems.isEmpty()) {
            qCWarning(lcBoard).noquote() << "project" << title << "not added:" << problems.join("; ");
            emit projectProblem(problems.join('\n'));
            return;
        }
        ProjectConfig project;
        project.name = title;
        project.repos = checked;
        m_config->projects.append(project);
        saveConfig();
        qCInfo(lcBoard).noquote() << "added project" << title;
        m_current = m_config->projects.size() - 1;
        emit projectsChanged();
        emit currentProjectChanged();
        emit boardChanged();
        emit projectAdded();
        refresh();
    });
    return {};
}

QString Backend::addRepos(const QString &repoLines) {
    ProjectConfig *p = project();
    if (!p)
        return tr("Add a project first.");
    if (m_checkingRepos)
        return tr("Still checking the last repos.");
    QList<RepoConfig> repos;
    if (const QString problem = parseRepos(repoLines, p->name, &repos); !problem.isEmpty())
        return problem;
    repos.removeIf([p](const RepoConfig &r) {
        return std::any_of(p->repos.begin(), p->repos.end(),
                           [&](const RepoConfig &have) { return have.fullName.compare(r.fullName, Qt::CaseInsensitive) == 0; });
    });
    if (repos.isEmpty())
        return tr("Those repos are already in this project.");

    // The project is remembered by name, since another could be added or
    // removed before GitHub answers.
    const QString name = p->name;
    qCInfo(lcBoard).noquote() << "adding" << repos.size() << "repos to" << name;
    checkRepos(repos, [this, name](const QStringList &problems, const QList<RepoConfig> &checked) {
        if (!problems.isEmpty()) {
            qCWarning(lcBoard).noquote() << "repos not added to" << name << ":" << problems.join("; ");
            emit reposProblem(problems.join('\n'));
            return;
        }
        for (ProjectConfig &p : m_config->projects)
            if (p.name == name)
                p.repos.append(checked);
        saveConfig();
        qCInfo(lcBoard).noquote() << "added repos to" << name;
        emit boardChanged();
        emit reposAdded();
        refresh();
    });
    return {};
}

void Backend::removeRepo(const QString &repo) {
    ProjectConfig *p = project();
    if (!p)
        return;
    // The issues stay on GitHub, labels and all: the board just stops
    // showing them.
    p->repos.removeIf([&](const RepoConfig &r) { return r.fullName == repo; });
    m_tickets[m_current].removeIf([&](const Ticket &t) { return t.repo == repo; });
    m_hiddenRepos[m_current].remove(repo);
    saveConfig();
    qCInfo(lcBoard).noquote() << "removed repo" << repo << "from" << p->name;
    emit projectsChanged();
    emit boardChanged();
}

QString Backend::setRepoTag(const QString &repo, const QString &tag) {
    ProjectConfig *p = project();
    const QString cleaned = tag.trimmed();
    if (!p)
        return {};
    if (cleaned.isEmpty() || cleaned.contains(QRegularExpression("\\s")))
        return tr("A tag is one word.");
    for (RepoConfig &r : p->repos)
        if (r.fullName == repo && r.tag != cleaned) {
            r.tag = cleaned;
            saveConfig();
            emit boardChanged();
        }
    return {};
}

QString Backend::renameProject(const QString &name) {
    ProjectConfig *p = project();
    const QString title = name.trimmed();
    if (!p)
        return {};
    if (title.isEmpty())
        return tr("Give the project a name.");
    if (title == p->name)
        return {};
    for (const ProjectConfig &other : m_config->projects)
        if (&other != p && other.name.compare(title, Qt::CaseInsensitive) == 0)
            return tr("There is already a project called %1.").arg(title);
    qCInfo(lcBoard).noquote() << "renamed project" << p->name << "to" << title;
    p->name = title;
    saveConfig();
    emit projectsChanged();
    return {};
}

void Backend::removeProject(int index) {
    if (index < 0 || index >= m_config->projects.size())
        return;
    qCInfo(lcBoard).noquote() << "removed project" << m_config->projects[index].name;
    m_config->projects.removeAt(index);
    // Tickets are kept by project position, so read them again rather than
    // shuffle them.
    m_tickets.clear();
    m_hiddenRepos.clear();
    m_labelSet.clear();
    m_current = qMax(0, qMin(m_current, int(m_config->projects.size()) - 1));
    saveConfig();
    emit projectsChanged();
    emit currentProjectChanged();
    emit boardChanged();
    refresh();
}

void Backend::saveConfig() {
    QString error;
    if (!m_config->save(&error)) {
        m_error = tr("Couldn't save settings: %1").arg(error);
        m_errorRepo.clear();
        emit statusChanged();
    }
}

QString Backend::logPath() const { return Log::path(); }

void Backend::setProjectRunner(const QString &machine) {
    ProjectConfig *p = project();
    if (!p || p->runner == machine)
        return;
    p->runner = machine;
    saveConfig();
    qCInfo(lcBoard).noquote() << "project" << p->name << "runs on" << (machine.isEmpty() ? "nothing" : machine);
    emit projectsChanged();
}

void Backend::reloadProjects() {
    // Another part of the app changed the shared config (a machine removed
    // or renamed): show the projects as they are now.
    emit projectsChanged();
}

QList<Ticket> Backend::queue(int project) const {
    QList<Ticket> list;
    for (const Ticket *t : inColumn(project, InProgress))
        list << *t;
    return list;
}

QVariantMap Backend::ticket(const QString &id) const {
    for (auto it = m_tickets.begin(); it != m_tickets.end(); ++it)
        for (const Ticket &t : it.value())
            if (t.id == id) {
                QVariantMap map = toVariant(t, 0);
                map.insert("question", t.state.value("question").toString());
                return map;
            }
    return {};
}

void Backend::setRunning(const QSet<QString> &ids) {
    if (ids == m_running)
        return;
    m_running = ids;
    emit boardChanged();
}

void Backend::showError(const QString &message) {
    qCWarning(lcBoard).noquote() << message;
    m_error = message;
    m_errorRepo.clear();
    emit statusChanged();
}

QString Backend::answer(const QString &id, const QString &text) {
    const QString answer = text.trimmed();
    if (answer.isEmpty())
        return tr("Write an answer first.");
    Ticket *t = find(id);
    if (!t)
        return tr("That ticket is gone.");
    int project = -1;
    for (auto it = m_tickets.begin(); it != m_tickets.end(); ++it)
        for (const Ticket &other : it.value())
            if (other.id == id)
                project = it.key();
    // Top of the queue: it runs next, with the answer.
    const QList<const Ticket *> queue = inColumn(project, InProgress);
    const double rank = rankBetween(0, queue.isEmpty() ? 0 : rankOf(*queue.first()), false, !queue.isEmpty());
    const Column from = t->column;
    const QString repo = t->repo;
    const int number = t->number;

    qCInfo(lcBoard).noquote() << "answer" << id << "-" << answer.size() << "characters";
    t->column = InProgress;
    t->state.insert("rank", rank);
    t->state.insert("answer", answer);
    t->state.remove("question");
    t->updatedAt = QDateTime::currentDateTimeUtc();
    emit boardChanged();
    emit projectsChanged();

    auto check = [this](bool ok, const QByteArray &, const QString &error) {
        if (!ok)
            fail(tr("GitHub didn't take the answer: %1").arg(error));
    };
    ensureColumnLabels(repo);
    m_github->comment(repo, number, tr("**Answer:** %1").arg(answer), check);
    QStringList remove;
    if (!labelFor(from).isEmpty() && from != InProgress)
        remove << labelFor(from);
    m_github->updateState(repo, number,
                          QJsonObject{{"rank", rank}, {"answer", answer}, {"question", QJsonValue::Null}},
                          {labelFor(InProgress)}, remove,
                          [this, id, check](bool ok, const QByteArray &body, const QString &error) {
                              if (ok)
                                  if (Ticket *t = find(id)) {
                                      t->body = QString::fromUtf8(body);
                                      t->state = readState(t->body);
                                  }
                              check(ok, body, error);
                              // The queue runs once the answer is on GitHub,
                              // so the run reads it there.
                              if (ok)
                                  emit queueChanged();
                          });
    return {};
}

void Backend::block(const QString &id, const QString &reason) {
    Ticket *t = find(id);
    if (!t)
        return;
    qCInfo(lcBoard).noquote() << "block" << id << ":" << reason;
    const Column from = t->column;
    t->column = Blocked;
    t->state.insert("question", reason);
    t->state.remove("step");
    emit boardChanged();
    emit projectsChanged();
    ensureColumnLabels(t->repo);
    QStringList remove;
    if (!labelFor(from).isEmpty() && from != Blocked)
        remove << labelFor(from);
    m_github->updateState(t->repo, t->number,
                          QJsonObject{{"question", reason},
                                      {"step", QJsonValue::Null},
                                      {"blockedBy", "hoppr"},
                                      {"blockedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}},
                          {labelFor(Blocked)}, remove, [this](bool ok, const QByteArray &, const QString &error) {
                              if (!ok)
                                  fail(tr("GitHub didn't take the move: %1").arg(error));
                          });
}
