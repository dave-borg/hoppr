#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QtTest>

#include "backend.h"
#include "config.h"
#include "github.h"
#include "log.h"
#include "keyring.h"
#include "remote.h"
#include "runners.h"
#include "dispatcher.h"
#include "ticketstate.h"
#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

// A stand-in for the gh command line tool: it logs every call, answers
// "issue list" from a file per repo, and keeps each body it is sent.
struct FakeGitHub {
    QTemporaryDir dir;
    QString program() const { return dir.path() + "/gh"; }
    QString path(const QString &name) const { return dir.path() + "/" + name; }

    FakeGitHub() {
        const QByteArray script = "#!/bin/bash\n"
                                  "dir='" + dir.path().toUtf8() + "'\n"
                                  "echo \"$*\" >> \"$dir/log\"\n"
                                  // failNext: fail this command a number of times, as gh would.
                                  "f=\"$dir/fail-$1-$2\"\n"
                                  "if [ -f \"$f\" ]; then n=$(sed -n 1p \"$f\"); msg=$(sed -n 2p \"$f\")\n"
                                  "  if [ \"$n\" -gt 0 ]; then printf '%s\\n%s\\n' $((n-1)) \"$msg\" > \"$f\"; echo \"$msg\" >&2; exit 1; fi\n"
                                  "fi\n"
                                  "case \"$1 $2\" in\n"
                                  "  'issue list') cat \"$dir/${4//\\//_}.json\" ;;\n"
                                  "  'repo view') if [[ \"$3\" == *missing* ]]; then echo 'GraphQL: Could not resolve to a Repository' >&2; exit 1; fi\n"
                                  "               echo \"{\\\"nameWithOwner\\\":\\\"$3\\\",\\\"hasIssuesEnabled\\\":true}\" ;;\n"
                                  "  'issue view') if [[ \"$*\" == *'--json labels'* ]]; then python3 -c 'import json,sys; print(json.dumps({\"labels\": next(i[\"labels\"] for i in json.load(open(sys.argv[1])) if i[\"number\"] == int(sys.argv[2]))}))' \"$dir/${5//\\//_}.json\" \"$3\"; \n"
                                  "               elif [ -f \"$dir/body-$3\" ]; then python3 -c 'import json,sys; print(json.dumps({\"body\": open(sys.argv[1]).read()}))' \"$dir/body-$3\"; \n"
                                  "               else python3 -c 'import json,sys; print(json.dumps({\"body\": next(i[\"body\"] for i in json.load(open(sys.argv[1])) if i[\"number\"] == int(sys.argv[2]))}))' \"$dir/${5//\\//_}.json\" \"$3\"; fi ;;\n"
                                  "  'issue comment') cat >> \"$dir/comments-$3\" ;;\n"
                                  "  'api --paginate') cat \"$dir/since\" 2>/dev/null ;;\n"
                                  "  'api --include') tag=$(cat \"$dir/etag\" 2>/dev/null || echo e1)\n"
                                  "               if [[ \"$*\" == *\"If-None-Match: $tag \"* ]]; then echo 'HTTP/2.0 304 Not Modified'; exit 1; fi\n"
                                  "               printf 'HTTP/2.0 200 OK\\nEtag: %s\\n\\n[]\\n' \"$tag\" ;;\n"
                                  "  'label list') echo '[{\"name\":\"v1\",\"color\":\"e0af68\"}]' ;;\n"
                                  "  'issue edit') if [[ \"$*\" == *'--body-file -'* ]]; then cat > \"$dir/body-$3\"; fi ;;\n"
                                  "esac\n";
        write(program(), script);
        QFile::setPermissions(program(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    // The next calls of a command ("issue list", "api --paginate") fail with
    // this error on stderr, as many times as asked.
    void failNext(const QString &command, int times, const QString &error) {
        write(path("fail-" + QString(command).replace(' ', '-')), QString("%1\n%2\n").arg(times).arg(error).toUtf8());
    }
    void issues(const QString &repo, const QJsonArray &list) {
        write(path(QString(repo).replace('/', '_') + ".json"), QJsonDocument(list).toJson());
    }
    QStringList calls() const {
        QFile file(path("log"));
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()).split('\n', Qt::SkipEmptyParts)
                                              : QStringList();
    }
    QString body(int number) const {
        QFile file(path("body-" + QString::number(number)));
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
    }
};

QJsonObject issue(int number, const QString &title, const QStringList &labels, const QString &body = {},
                  bool closed = false) {
    QJsonArray names;
    for (const QString &label : labels)
        names.append(QJsonObject{{"name", label}});
    const QString now = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    return {{"number", number}, {"title", title}, {"state", closed ? "CLOSED" : "OPEN"}, {"labels", names},
            {"body", body}, {"url", "https://github.com/acme/api/issues/" + QString::number(number)},
            {"updatedAt", now}, {"closedAt", closed ? QJsonValue(now) : QJsonValue()}};
}

// The sample board: an idea, a queue of two, a blocked ticket and a shipped one.
QJsonArray sampleIssues() {
    return {issue(1, "Idea", {}),
            issue(2, "Queued second", {"hoppr:in-progress", "v1"}, "Text.\n\n<!-- hoppr:state\n{\"rank\": 2}\n-->"),
            issue(3, "Queued first", {"hoppr:in-progress"}, "<!-- hoppr:state {\"rank\": 1} -->"),
            issue(4, "Stuck", {"hoppr:blocked"}, "<!-- hoppr:state {\"question\": \"Which way?\"} -->"),
            issue(5, "Shipped", {"v1"}, {}, true)};
}

// Adds a project and waits for GitHub's answer about its repos.
bool addProject(Backend &backend, const QString &name, const QString &repos) {
    QSignalSpy added(&backend, &Backend::projectAdded);
    if (!backend.addProject(name, repos).isEmpty())
        return false;
    return added.wait(5000);
}

QStringList titles(const QVariantList &columns, int column) {
    QStringList list;
    for (const QVariant &t : columns[column].toMap().value("tickets").toList())
        list << t.toMap().value("title").toString();
    return list;
}

} // namespace

class HopprTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    void columnsComeFromLabels() {
        using namespace TicketState;
        QCOMPARE(columnOf({}, false), Backlog);
        QCOMPARE(columnOf({"bug", "hoppr:ready"}, false), Ready);
        QCOMPARE(columnOf({"hoppr:blocked"}, true), Done);
        // Two column labels left on an issue: the later column wins.
        QCOMPARE(columnOf({"hoppr:in-review", "hoppr:in-progress"}, false), InReview);
        QCOMPARE(labelFor(Backlog), QString());
        QCOMPARE(labelFor(InProgress), QString("hoppr:in-progress"));
        QCOMPARE(columnFromKey(keyFor(Blocked)), Blocked);
    }

    void stateBlockRoundTrips() {
        using namespace TicketState;
        QVERIFY(readState("Just a description.").isEmpty());
        const QString body = withState("Do the thing.\n", {{"rank", 1.5}, {"branch", "hoppr/api-1"}});
        QVERIFY(body.startsWith("Do the thing.\n\n<!-- hoppr:state\n"));
        QCOMPARE(readState(body).value("rank").toDouble(), 1.5);
        QCOMPARE(readState(body).value("branch").toString(), QString("hoppr/api-1"));
        // Writing again replaces the block rather than adding a second one.
        const QString again = withState(body, {{"rank", 3}});
        QCOMPARE(again.count("hoppr:state"), 1);
        QCOMPARE(withoutState(again), QString("Do the thing."));
        QCOMPARE(withState(QString(), {{"rank", 1}}).count("hoppr:state"), 1);
    }

    void queueRanksFallBetween() {
        using namespace TicketState;
        QCOMPARE(rankBetween(1, 2, true, true), 1.5);
        QCOMPARE(rankBetween(4, 0, true, false), 5.0);
        QCOMPARE(rankBetween(0, 1, false, true), 0.0);
        QCOMPARE(rankBetween(0, 0, false, false), 0.0);
    }

    void configRoundTrips() {
        QTemporaryDir dir;
        Config config(dir.path() + "/sub/config.json");
        QVERIFY(!config.load());
        config.projects.append({"Alcove", {{"alcove/alcove-api", "api"}}, {{"Releases", {"v1", "v2"}}}, "mini-02"});
        MachineConfig mini;
        mini.name = "mini-02";
        mini.host = "mini-02.lab";
        mini.user = "dev";
        mini.port = 2222;
        mini.keyMode = "file";
        mini.keyPath = "~/.ssh/id_ed25519";
        config.machines.append(mini);
        QVERIFY(config.save());

        Config again(dir.path() + "/sub/config.json");
        QVERIFY(again.load());
        QCOMPARE(again.projects.size(), 1);
        QCOMPARE(again.projects[0].repos[0].tag, QString("api"));
        QCOMPARE(again.projects[0].labelSets[0].labels, QStringList({"v1", "v2"}));
        QCOMPARE(again.projects[0].runner, QString("mini-02"));
        QCOMPARE(again.machines[0].host, QString("mini-02.lab"));
        QCOMPARE(again.machines[0].port, 2222);
        QCOMPARE(again.machines[0].keyMode, QString("file"));
        QCOMPARE(again.machines[0].workspace, QString("~/dev/hoppr"));
    }

    void tagsDropTheProjectsName() {
        QCOMPARE(Config::defaultTag("Alcove", "acme/alcove-api"), QString("api"));
        QCOMPARE(Config::defaultTag("Alcove", "acme/alcove_ios"), QString("ios"));
        QCOMPARE(Config::defaultTag("Alcove", "acme/website"), QString("website"));
        QCOMPARE(Config::defaultTag("Alcove", "acme/alcove"), QString("alcove"));
    }

    void repoNamesComeFromAnyAddress() {
        QCOMPARE(Backend::repoName("acme/api"), QString("acme/api"));
        QCOMPARE(Backend::repoName(" https://github.com/acme/api/ "), QString("acme/api"));
        QCOMPARE(Backend::repoName("https://github.com/acme/api.git"), QString("acme/api"));
        QCOMPARE(Backend::repoName("git@github.com:acme/api.git"), QString("acme/api"));
        QCOMPARE(Backend::repoName("ssh://git@github.com/acme/api"), QString("acme/api"));
        QCOMPARE(Backend::repoName("https://github.com/acme/api/issues/12"), QString("acme/api"));
        QCOMPARE(Backend::repoName("api"), QString());
        QCOMPARE(Backend::repoName("acme/a pi"), QString());
    }

    void addingAProjectChecksItsRepos() {
        QTemporaryDir dir;
        FakeGitHub gh;
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        QVERIFY(!backend.addProject("", "acme/api").isEmpty());
        QVERIFY(!backend.addProject("Acme", "").isEmpty());
        QVERIFY(!backend.addProject("Acme", "not-a-repo").isEmpty());

        // A repo GitHub can't find is reported, and nothing is saved.
        QSignalSpy problem(&backend, &Backend::projectProblem);
        QCOMPARE(backend.addProject("Acme", "acme/api\nacme/missing"), QString());
        QVERIFY(backend.checkingRepos());
        QVERIFY(problem.wait(5000));
        QVERIFY(problem[0][0].toString().contains("acme/missing: not found"));
        QVERIFY(!backend.checkingRepos());
        QCOMPARE(backend.projects().size(), 0);

        QVERIFY(addProject(backend, "Acme", "https://github.com/acme/acme-api.git, git@github.com:acme/web.git site\n"));
        QVERIFY(!backend.addProject("acme", "acme/api").isEmpty());
        QCOMPARE(backend.projects().size(), 1);
        const QVariantList repos = backend.repos();
        QCOMPARE(repos[0].toMap().value("repo").toString(), QString("acme/acme-api"));
        QCOMPARE(repos[0].toMap().value("tag").toString(), QString("api"));
        QCOMPARE(repos[1].toMap().value("repo").toString(), QString("acme/web"));
        QCOMPARE(repos[1].toMap().value("tag").toString(), QString("site"));
        QTRY_VERIFY(!backend.loading());
        // It was saved.
        Config saved(dir.path() + "/config.json");
        QVERIFY(saved.load());
        QCOMPARE(saved.projects.size(), 1);
    }

    void projectSettingsChangeTheProject() {
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        gh.issues("acme/web", {issue(9, "Web ticket", {"hoppr:ready"})});
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());

        // More repos are checked the same way, and a bad one adds none.
        QVERIFY(!backend.addRepos("acme/api").isEmpty());
        QVERIFY(!backend.addRepos("nonsense").isEmpty());
        QSignalSpy problem(&backend, &Backend::reposProblem);
        QCOMPARE(backend.addRepos("acme/web\nacme/missing"), QString());
        QVERIFY(problem.wait(5000));
        QCOMPARE(backend.repos().size(), 1);
        QSignalSpy added(&backend, &Backend::reposAdded);
        QCOMPARE(backend.addRepos("https://github.com/acme/web frontend"), QString());
        QVERIFY(added.wait(5000));
        QTRY_VERIFY(!backend.loading());
        QCOMPARE(backend.repos().size(), 2);
        QCOMPARE(backend.repos()[1].toMap().value("tag").toString(), QString("frontend"));
        QCOMPARE(titles(backend.columns(), TicketState::Ready), QStringList({"Web ticket"}));

        QVERIFY(!backend.setRepoTag("acme/web", "two words").isEmpty());
        QCOMPARE(backend.setRepoTag("acme/web", "web"), QString());
        QCOMPARE(backend.columns()[TicketState::Ready].toMap().value("tickets").toList()[0].toMap()
                     .value("tag").toString(), QString("web"));

        QCOMPARE(backend.renameProject("Acme Corp"), QString());
        QVERIFY(!backend.renameProject("").isEmpty());
        QCOMPARE(backend.projects()[0].toMap().value("name").toString(), QString("Acme Corp"));

        // Taking a repo off the board takes its tickets with it.
        backend.removeRepo("acme/web");
        QCOMPARE(backend.repos().size(), 1);
        QVERIFY(titles(backend.columns(), TicketState::Ready).isEmpty());

        Config saved(dir.path() + "/config.json");
        QVERIFY(saved.load());
        QCOMPARE(saved.projects[0].name, QString("Acme Corp"));
        QCOMPARE(saved.projects[0].repos.size(), 1);
    }

    void sshUsesTheKeyAndOneConnection() {
        MachineConfig mini;
        mini.name = "mini-01";
        mini.host = "192.168.1.73";
        mini.user = "dev";
        mini.keyMode = "file";
        mini.keyPath = "~/.ssh/id_ed25519";
        const QStringList args = Remote::sshArgs(mini, "/run/ctl");
        QVERIFY(args.contains(QDir::homePath() + "/.ssh/id_ed25519"));
        QVERIFY(args.contains("IdentitiesOnly=yes"));
        QVERIFY(args.contains("ControlPath=/run/ctl/%C"));
        QVERIFY(args.contains("ControlPersist=600"));
        // A key file may ask for its passphrase (Hoppr answers), so no batch mode.
        QVERIFY(!args.contains("BatchMode=yes"));
        QCOMPARE(args.last(), QString("dev@192.168.1.73"));

        MachineConfig agent;
        agent.host = "mini-02";
        agent.port = 2222;
        const QStringList agentArgs = Remote::sshArgs(agent, "/run/ctl");
        QVERIFY(agentArgs.contains("BatchMode=yes"));
        QCOMPARE(agentArgs.mid(0, 2), QStringList({"-p", "2222"}));
        QVERIFY(!agentArgs.contains("-i"));
        QCOMPARE(agentArgs.last(), QString("mini-02"));

        // Every script gets Homebrew's folders, which a Mac leaves off for ssh.
        agent.extraPath = "~/bin:/opt/tools";
        QCOMPARE(Remote::pathLine(agent),
                 QString("export PATH=\"$HOME/bin:/opt/tools:$HOME/.local/bin:/opt/homebrew/bin:/usr/local/bin:$PATH\"\n"));
        QVERIFY(Remote::explain("Host key verification failed.").contains("fingerprint"));
        QVERIFY(Remote::explain("dev@mini: Permission denied (publickey).").contains("refused the key"));
    }

    void askpassOnlyAnswersPassphrases() {
        QTemporaryDir dir;
        // A fake secret-tool that knows one passphrase.
        const QString tool = dir.path() + "/secret-tool";
        QVERIFY(write(tool, "#!/bin/bash\n[ \"$1\" = lookup ] && printf 'hunter2'\n"));
        QFile::setPermissions(tool, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QCOMPARE(Keyring::lookupNow("/k", tool), QString("hunter2"));
        // A host-key question or a password prompt is refused outright.
        QCOMPARE(Remote::askpass("Are you sure you want to continue connecting (yes/no)?"), 1);
        QCOMPARE(Remote::askpass("dev@mini's password:"), 1);
    }

    void machineChecksSayHowToFix() {
        const QVariantList checks = Runners::readChecks(
            "os|ok|Darwin arm64 15.2\nbrew|ok|4.4.1\ngit|ok|2.47.1\nidentity|ok|Dev\n"
            "gh|fail|signed-out\ngitauth|fail|missing\nclaude|fail|missing\ntmux|ok|3.5a\n"
            "disk|warn|8\nworkspace|ok|/Users/dev/dev/hoppr\n");
        QMap<QString, QVariantMap> byKey;
        for (const QVariant &c : checks)
            byKey.insert(c.toMap().value("key").toString(), c.toMap());
        QCOMPARE(byKey["git"].value("state").toString(), QString("ok"));
        QCOMPARE(byKey["git"].value("detail").toString(), QString("version 2.47.1"));
        QCOMPARE(byKey["gh"].value("fix").toString(), QString("gh auth login -h github.com -p https -w"));
        QCOMPARE(byKey["gitauth"].value("fix").toString(), QString("gh auth setup-git"));
        QCOMPARE(byKey["claude"].value("fix").toString(), QString("curl -fsSL https://claude.ai/install.sh | bash"));
        QCOMPARE(byKey["disk"].value("detail").toString(), QString("Only 8 GB free."));
        QVERIFY(byKey["tmux"].value("fix").toString().isEmpty());
        QVERIFY(Runners::readChecks("ssh: connect to host mini port 22: Connection refused").isEmpty());

        MachineConfig mini;
        mini.workspace = "~/dev/hoppr";
        QVERIFY(Runners::checkScript(mini).startsWith("ws=\"$HOME/dev/hoppr\""));
    }

    void mobileChecksWarnAndSayHowToFix() {
        // iOS and Android tooling only warns: a machine without it still runs other projects.
        auto byKey = [](const QVariantList &checks) {
            QMap<QString, QVariantMap> out;
            for (const QVariant &c : checks)
                out.insert(c.toMap().value("key").toString(), c.toMap());
            return out;
        };
        auto mac = byKey(Runners::readChecks(
            "os|ok|Darwin arm64 15.2\nxcode|warn|selected\ncocoapods|warn|missing\nstudio|warn|missing\n"
            "androidsdk|warn|cmdline-tools\njdk|ok|17.0.12, from Android Studio\n"));
        QCOMPARE(mac["xcode"].value("state").toString(), QString("warn"));
        QCOMPARE(mac["xcode"].value("fix").toString(), QString("sudo xcode-select -s /Applications/Xcode.app"));
        QCOMPARE(mac["cocoapods"].value("fix").toString(), QString("brew install cocoapods"));
        QCOMPARE(mac["studio"].value("fix").toString(), QString("brew install --cask android-studio"));
        QVERIFY(mac["androidsdk"].value("detail").toString().contains("command-line tools"));
        QVERIFY(mac["androidsdk"].value("fix").toString().isEmpty());
        QCOMPARE(mac["jdk"].value("detail").toString(), QString("version 17.0.12, from Android Studio"));
        QVERIFY(!mac.contains("simulator"));

        auto setup = byKey(Runners::readChecks("os|ok|Darwin arm64\nxcode|warn|setup\n"));
        QCOMPARE(setup["xcode"].value("fix").toString(),
                 QString("sudo xcodebuild -license accept && sudo xcodebuild -runFirstLaunch"));
        auto missing = byKey(Runners::readChecks("os|ok|Darwin arm64\nxcode|warn|missing\nsimulator|warn|missing\n"));
        QVERIFY(missing["xcode"].value("detail").toString().contains("App Store"));
        QVERIFY(missing["xcode"].value("fix").toString().isEmpty());
        QCOMPARE(missing["simulator"].value("fix").toString(), QString("xcodebuild -downloadPlatform iOS"));
        auto ready = byKey(Runners::readChecks("os|ok|Darwin arm64\nxcode|ok|16.2\nsimulator|ok|18.2\n"));
        QCOMPARE(ready["xcode"].value("detail").toString(), QString("version 16.2"));
        QCOMPARE(ready["simulator"].value("detail").toString(), QString("iOS 18.2"));

        auto onLinux = byKey(Runners::readChecks(
            "os|ok|Linux x86_64\nstudio|warn|missing\nandroidsdk|ok|/home/dev/Android/Sdk\njdk|warn|missing\n"));
        QCOMPARE(onLinux["studio"].value("fix").toString(), QString("sudo snap install android-studio --classic"));
        QCOMPARE(onLinux["androidsdk"].value("detail").toString(), QString("/home/dev/Android/Sdk"));
        QCOMPARE(onLinux["jdk"].value("fix").toString(), QString("sudo apt install openjdk-17-jdk"));

        const QString script = Runners::checkScript(MachineConfig());
        for (const QString &key : QStringList{"xcode", "simulator", "cocoapods", "studio", "androidsdk", "jdk"}) {
            QVERIFY2(script.contains("say " + key + " "), qPrintable(key));
            QVERIFY2(!script.contains("say " + key + " fail"), qPrintable(key));
        }
    }

    void machinesAreCheckedOverSsh() {
        QTemporaryDir dir;
        // A fake ssh that answers the check script as a Mac missing Claude.
        const QString ssh = dir.path() + "/ssh";
        QVERIFY(write(ssh, "#!/bin/bash\necho \"$*\" >> \"$(dirname \"$0\")/ssh.log\"\ncat > \"$(dirname \"$0\")/script\"\n"
                           "printf 'os|ok|Darwin arm64\\ngit|ok|2.47\\nclaude|fail|missing\\n'\n"));
        QFile::setPermissions(ssh, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const QString tool = dir.path() + "/secret-tool";
        QVERIFY(write(tool, "#!/bin/bash\necho \"$*\" >> \"$(dirname \"$0\")/keyring.log\"\ncat >> \"$(dirname \"$0\")/stored\"\n"));
        QFile::setPermissions(tool, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QVERIFY(write(dir.path() + "/id_test", "key"));

        Config config(dir.path() + "/config.json");
        config.projects.append({"Acme", {{"acme/api", "api"}}, {}, ""});
        Remote remote(ssh, "/bin/false", dir.path() + "/ctl");
        Keyring keyring(tool);
        Runners runners(&config, &remote, &keyring);

        QVERIFY(!runners.saveMachine({{"name", "mini 1"}, {"host", "m"}}, {}, {}).isEmpty());
        QVERIFY(!runners.saveMachine({{"name", "mini-01"}, {"host", ""}}, {}, {}).isEmpty());
        QVERIFY(!runners.saveMachine({{"name", "mini-01"}, {"host", "m"}, {"keyMode", "file"}, {"keyPath", dir.path() + "/nope"}}, {}, {}).isEmpty());
        QVERIFY(!runners.saveMachine({{"name", "mini-01"}, {"host", "m"}, {"workspace", "/tmp/hoppr"}}, {}, {}).isEmpty());

        QCOMPARE(runners.saveMachine({{"name", "mini-01"}, {"host", "192.168.1.73"}, {"keyMode", "file"},
                                      {"keyPath", dir.path() + "/id_test"}},
                                     {}, "s3cret"),
                 QString());
        QCOMPARE(runners.names(), QStringList({"mini-01"}));
        // The passphrase went to the keyring on stdin, never to the config.
        QTRY_VERIFY(QFile::exists(dir.path() + "/stored"));
        QFile stored(dir.path() + "/stored");
        QVERIFY(stored.open(QIODevice::ReadOnly));
        QCOMPARE(stored.readAll(), QByteArray("s3cret"));
        QFile saved(dir.path() + "/config.json");
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QVERIFY(!saved.readAll().contains("s3cret"));

        // Saving checks it: Claude is missing, so it needs setup.
        QTRY_COMPARE(runners.machines()[0].toMap().value("summary").toString(), QString("problems"));
        QFile script(dir.path() + "/script");
        QVERIFY(script.open(QIODevice::ReadOnly));
        const QByteArray sent = script.readAll();
        QVERIFY(sent.startsWith("export PATH="));
        QVERIFY(sent.contains("claude auth status"));

        // Renaming keeps the projects that ran on it; removing frees them.
        config.projects[0].runner = "mini-01";
        QCOMPARE(runners.saveMachine({{"name", "mini-1"}, {"host", "192.168.1.73"}}, "mini-01", {}), QString());
        QCOMPARE(config.projects[0].runner, QString("mini-1"));
        QSignalSpy removed(&runners, &Runners::machineRemoved);
        runners.removeMachine("mini-1");
        QCOMPARE(removed.size(), 1);
        QVERIFY(config.projects[0].runner.isEmpty());
        QVERIFY(runners.machines().isEmpty());
    }

    void projectsPickTheirRunner() {
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        backend.setProjectRunner("mini-01");
        QCOMPARE(backend.projects()[0].toMap().value("runner").toString(), QString("mini-01"));
        Config saved(dir.path() + "/config.json");
        QVERIFY(saved.load());
        QCOMPARE(saved.projects[0].runner, QString("mini-01"));
        QTRY_VERIFY(!backend.loading());
    }

    void syncReadsOnlyWhatChanged() {
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());
        const auto reads = [&] { return gh.calls().filter("issue list").size(); };
        const qsizetype before = reads();

        // Nothing changed on GitHub: the check answers 304 and nothing is read.
        QSignalSpy synced(&backend, &Backend::synced);
        backend.sync();
        QVERIFY(synced.wait(5000));
        QCOMPARE(reads(), before);
        QVERIFY(gh.calls().last().contains("If-None-Match: e1"));

        // The PR was merged: the issue closed, still labelled In Review. The
        // next check sees it, and only what changed since the newest update
        // already seen is read. The ticket is Done Done, the others are
        // still there, and the stale label comes off.
        const QString merged = QString::fromUtf8(
            QJsonDocument(issue(6, "Merged", {"hoppr:in-review"}, {}, true)).toJson(QJsonDocument::Compact));
        QVERIFY(write(gh.path("since"), (merged + "\n").toUtf8()));
        QVERIFY(write(gh.path("etag"), "e2"));
        backend.sync();
        QVERIFY(synced.wait(5000));
        QCOMPARE(reads(), before);
        const QStringList since = gh.calls().filter("api --paginate");
        QCOMPARE(since.size(), 1);
        QVERIFY(since[0].contains("repos/acme/api/issues?state=all&per_page=100&since=20"));
        QCOMPARE(backend.ticket("acme/api#6").value("column").toString(), QString("done"));
        QCOMPARE(backend.ticket("acme/api#4").value("column").toString(), QString("blocked"));
        QTRY_VERIFY(gh.calls().contains("issue edit 6 --repo acme/api --remove-label hoppr:in-review"));

        // A later change to a ticket already on the board replaces it rather
        // than adding a second copy.
        const QString reopened = QString::fromUtf8(
            QJsonDocument(issue(6, "Merged", {"hoppr:ready"})).toJson(QJsonDocument::Compact));
        QVERIFY(write(gh.path("since"), (reopened + "\n").toUtf8()));
        QVERIFY(write(gh.path("etag"), "e3"));
        backend.sync();
        QVERIFY(synced.wait(5000));
        QCOMPARE(backend.ticket("acme/api#6").value("column").toString(), QString("ready"));
        int copies = 0;
        for (const QVariant &t : backend.columns())
            for (const QVariant &c : t.toMap().value("tickets").toList())
                copies += c.toMap().value("id").toString() == "acme/api#6";
        QCOMPARE(copies, 1);

        // A sync asked for while one runs isn't dropped: it runs after, and
        // finds the full read already brought the board up to date.
        const auto checks = [&] { return gh.calls().filter("api --include").size(); };
        const qsizetype checked = checks();
        backend.refresh();
        backend.sync();
        QTRY_COMPARE(checks(), checked + 2);
        QTRY_VERIFY(!backend.loading());
        QCOMPARE(reads(), before + 1);
    }

    void networkFailuresAreSortedByWhetherTheyWereSent() {
        using F = GitHub::Failure;
        const QString api = "Get \"https://api.github.com/repos/acme/api/issues?state=all\": ";
        QCOMPARE(GitHub::classify(api + "net/http: TLS handshake timeout"), F::NotSent);
        QCOMPARE(GitHub::classify(api + "dial tcp: lookup api.github.com: no such host"), F::NotSent);
        QCOMPARE(GitHub::classify(api + "dial tcp 140.82.112.6:443: i/o timeout"), F::NotSent);
        QCOMPARE(GitHub::classify(api + "dial tcp 140.82.112.6:443: connect: connection refused"), F::NotSent);
        QCOMPARE(GitHub::classify(api + "read tcp 10.0.0.2:5000->140.82.112.6:443: read: connection reset by peer"),
                 F::Transient);
        QCOMPARE(GitHub::classify(api + "net/http: timeout awaiting response headers"), F::Transient);
        QCOMPARE(GitHub::classify(api + "unexpected EOF"), F::Transient);
        QCOMPARE(GitHub::classify("HTTP 502: Bad Gateway (https://api.github.com/graphql)"), F::Transient);
        QCOMPARE(GitHub::classify("HTTP 401: Bad credentials (https://api.github.com/user)"), F::Permanent);
        QCOMPARE(GitHub::classify("GraphQL: Could not resolve to a Repository with the name 'acme/missing'."),
                 F::Permanent);
        QCOMPARE(GitHub::classify("To get started with GitHub CLI, please run:  gh auth login"), F::Permanent);
    }

    void readsRetryANetworkBlip() {
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        gh.failNext("issue list", 1, "Get \"https://api.github.com/graphql\": net/http: TLS handshake timeout");
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        github.setRetryDelays({10, 10});
        Backend backend(&config, &github);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());
        QCOMPARE(gh.calls().filter("issue list").size(), 2);
        QCOMPARE(backend.ticket("acme/api#3").value("title").toString(), QString("Queued first"));
        QCOMPARE(backend.error(), QString());
    }

    void writesRetryOnlyWhatCantLandTwice() {
        FakeGitHub gh;
        GitHub github(gh.program());
        github.setRetryDelays({10, 10});
        const auto send = [&](auto call) {
            bool finished = false, worked = false;
            call([&](bool ok, const QByteArray &, const QString &) { finished = true; worked = ok; });
            return QTest::qWaitFor([&] { return finished; }, 5000) && worked;
        };
        const auto comments = [&] { return gh.calls().filter("issue comment").size(); };

        // Never sent: sent again, and lands once.
        gh.failNext("issue comment", 1, "Post \"https://api.github.com/graphql\": net/http: TLS handshake timeout");
        QVERIFY(send([&](GitHub::Done d) { github.comment("acme/api", 1, "Hi", d); }));
        QCOMPARE(comments(), 2);

        // Reset after sending: GitHub may have it, so a comment isn't sent twice.
        gh.failNext("issue comment", 1, "Post \"https://api.github.com/graphql\": read: connection reset by peer");
        QVERIFY(!send([&](GitHub::Done d) { github.comment("acme/api", 1, "Hi", d); }));
        QCOMPARE(comments(), 3);

        // Labels land the same however often they're sent.
        gh.failNext("issue edit", 1, "HTTP 502: Bad Gateway (https://api.github.com/graphql)");
        QVERIFY(send([&](GitHub::Done d) { github.editIssue("acme/api", 1, {"v1"}, {}, QString(), d); }));
        QCOMPARE(gh.calls().filter("issue edit").size(), 2);

        // A missing login isn't a blip: asked once.
        gh.failNext("issue close", 1, "HTTP 401: Bad credentials (https://api.github.com/graphql)");
        QVERIFY(!send([&](GitHub::Done d) { github.setClosed("acme/api", 1, true, d); }));
        QCOMPARE(gh.calls().filter("issue close").size(), 1);

        // Two retries, then the failure is the caller's.
        gh.failNext("label list", 5, "dial tcp: lookup api.github.com: no such host");
        QVERIFY(!send([&](GitHub::Done d) { github.fetchLabels("acme/api", d); }));
        QCOMPARE(gh.calls().filter("label list").size(), 3);
    }

    void aFailedReadIsReadAgainAndItsMessageGoes() {
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        github.setRetryDelays({10, 10});
        Backend backend(&config, &github);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());
        QSignalSpy synced(&backend, &Backend::synced);

        // A ticket changes, and reading it fails past every retry.
        const QString merged = QString::fromUtf8(
            QJsonDocument(issue(6, "Merged", {}, {}, true)).toJson(QJsonDocument::Compact));
        QVERIFY(write(gh.path("since"), (merged + "\n").toUtf8()));
        QVERIFY(write(gh.path("etag"), "e2"));
        gh.failNext("api --paginate", 3, "Get \"https://api.github.com/repos/acme/api/issues\": i/o timeout");
        backend.sync();
        QVERIFY(synced.wait(5000));
        QVERIFY(backend.error().startsWith("Couldn't read acme/api"));
        QVERIFY(backend.ticket("acme/api#6").isEmpty());

        // The next check still sees the change, as nothing read it yet. The
        // read works, the ticket arrives and the message goes by itself.
        backend.sync();
        QVERIFY(synced.wait(5000));
        QCOMPARE(backend.ticket("acme/api#6").value("column").toString(), QString("done"));
        QCOMPARE(backend.error(), QString());
    }

    void stateWritesKeepWhatOthersWrote() {
        // The runner wrote progress after the board read the ticket; a queue
        // move must keep it, and the user's own text.
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());
        QVERIFY(write(gh.path("body-2"), "Edited by hand.\n\n<!-- hoppr:state {\"rank\": 2, \"step\": \"Writing tests\"} -->"));

        backend.moveTicket("acme/api#2", "in-progress", "acme/api#3");
        QTRY_COMPARE(backend.pendingWrites(), 0);
        const QStringList calls = gh.calls();
        const qsizetype view = calls.indexOf("issue view 2 --repo acme/api --json body");
        QVERIFY(view >= 0);
        QCOMPARE(calls.value(view + 1), QString("issue edit 2 --repo acme/api --body-file -"));
        const QString body = gh.body(2);
        QVERIFY(body.startsWith("Edited by hand."));
        QCOMPARE(TicketState::readState(body).value("step").toString(), QString("Writing tests"));
        QCOMPARE(TicketState::readState(body).value("rank").toDouble(), 0.0);
        QCOMPARE(backend.error(), QString());
    }

    void columnSessionsKnowTheColumn() {
        Dispatcher::Column column;
        column.project = "Acme";
        column.title = "In Progress";
        column.hint = "the queue: top runs next";
        column.folder = "acme-in-progress";
        column.ordered = true;
        Ticket first;
        first.repo = "acme/api";
        first.number = 7;
        first.title = "Add export";
        first.labels = {"v1"};
        first.body = "Export as CSV.\n\n<!-- hoppr:state {\"rank\": 1} -->";
        Ticket second;
        second.repo = "acme/web";
        second.number = 3;
        second.title = "Show the export";
        second.state = QJsonObject{{"question", "Which button?"}};
        second.body = QString(5000, 'x');
        column.tickets = {first, second};

        const QString prompt = Dispatcher::columnPrompt(column);
        QVERIFY(prompt.contains("In Progress column of my Acme project with you (the queue: top runs next)"));
        QVERIFY(prompt.contains("2 tickets"));
        QVERIFY(prompt.contains("the top one runs next"));
        QVERIFY(prompt.indexOf("## 1. acme/api#7: Add export") < prompt.indexOf("## 2. acme/web#3: Show the export"));
        QVERIFY(prompt.contains("Labels: v1"));
        QVERIFY(prompt.contains("Waiting on my answer to: Which button?"));
        QVERIFY(prompt.contains("Export as CSV."));
        QVERIFY(!prompt.contains("\"rank\""));
        QVERIFY(prompt.contains("[…cut short]"));
        QVERIFY(prompt.contains("`acme/api/`, `acme/web/`"));

        MachineConfig mini;
        mini.name = "mini";
        mini.workspace = "~/dev/hoppr";
        const QString script = Dispatcher::columnScript(column, mini);
        QCOMPARE(script.count("gh repo clone"), 2);
        QVERIFY(script.contains("dir=\"$ws/repos/acme/web\""));
        QVERIFY(script.contains("merge -q --ff-only"));
        QVERIFY(script.contains("\"$ws/prompts/column/acme-in-progress.md\""));
    }

    void columnSessionsNeedAMachine() {
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        Remote remote("ssh");
        Dispatcher dispatcher(&config, &backend, &github, &remote);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());
        dispatcher.openColumnSession("Ready", "specced", false, {"acme/api#1"});
        QVERIFY(backend.error().contains("Pick a machine for Acme"));
    }

    void runsAreNamedAndToldWhatToDo() {
        QCOMPARE(Dispatcher::slug("Fix: the Login page!"), QString("fix-the-login-page"));
        QCOMPARE(Dispatcher::sessionName("Alcove", "api", 219), QString("hoppr-alcove-api-219"));
        QCOMPARE(Dispatcher::branchName("api", 219, "Paginate /v2/collections"),
                 QString("hoppr/api-219-paginate-v2-collections"));

        Dispatcher::Plan plan;
        plan.ticketId = "acme/api#7";
        plan.repo = "acme/api";
        plan.number = 7;
        plan.title = "Add it's export";
        plan.body = "Export as CSV.\nHOPPR_END\n";
        plan.project = "Acme";
        plan.tag = "api";
        plan.branch = "hoppr/api-7-add-it-s-export";
        plan.session = "11111111-2222-3333-4444-555555555555";
        plan.sessionName = "hoppr-acme-api-7";
        const QString fresh = Dispatcher::freshPrompt(plan);
        QVERIFY(fresh.contains("Export as CSV."));
        QVERIFY(fresh.contains("`hoppr/api-7-add-it-s-export`"));
        QVERIFY(fresh.contains("Closes acme/api#7"));
        QVERIFY(fresh.contains("hoppr-ticket block"));
        QVERIFY(fresh.contains("hoppr-ticket review"));

        plan.answer = "Use commas.\nAnd quotes.";
        plan.resume = true;
        QVERIFY(Dispatcher::resumePrompt(plan).contains("> Use commas.\n> And quotes."));

        MachineConfig mini;
        mini.name = "mini";
        mini.workspace = "~/dev/hoppr";
        const QString script = Dispatcher::startScript(plan, mini);
        QVERIFY(script.startsWith("set -e\nws=\"$HOME/dev/hoppr\"\n"));
        QVERIFY(script.contains("branch='hoppr/api-7-add-it-s-export'"));
        QVERIFY(script.contains("-e HOPPR_RESUME=1"));
        QVERIFY(script.contains("-e HOPPR_TICKET='acme/api#7'"));
        QVERIFY(script.contains("def block(question"));  // hoppr-ticket goes with it
        QVERIFY(script.contains("Use commas."));
        // The whole script is valid shell, whatever the ticket says.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/start.sh", script.toUtf8()));
        QProcess sh;
        sh.start("sh", {"-n", dir.path() + "/start.sh"});
        QVERIFY(sh.waitForFinished());
        QCOMPARE(sh.exitCode(), 0);
    }

    void hopprTicketReportsOnTheIssue() {
        // The script Claude runs on the machine, with a fake gh.
        QTemporaryDir ws;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        QVERIFY(QFile::copy(gh.program(), ws.path() + "/gh"));
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("PATH", ws.path() + ":" + env.value("PATH"));
        env.insert("HOPPR_REPO", "acme/api");
        env.insert("HOPPR_ISSUE", "3");
        env.insert("HOPPR_TICKET", "acme/api#3");
        env.insert("HOPPR_WS", ws.path());
        env.insert("HOPPR_NO_GIT", "1");
        const QString script = QFINDTESTDATA("../src/runner/hoppr-ticket");
        auto run = [&](const QStringList &args, const QByteArray &input = {}) {
            QProcess p;
            p.setProcessEnvironment(env);
            p.start("python3", QStringList{script} + args);
            p.write(input);
            p.closeWriteChannel();
            p.waitForFinished();
            return QPair<int, QString>(p.exitCode(), QString::fromUtf8(p.readAllStandardOutput() + p.readAllStandardError()));
        };

        QCOMPARE(run({"progress", "Writing tests", "--checks", "2/5"}).first, 0);
        QJsonObject state = TicketState::readState(gh.body(3));
        QCOMPARE(state.value("step").toString(), QString("Writing tests"));
        QCOMPARE(state.value("checksTotal").toInt(), 5);
        QCOMPARE(state.value("rank").toInt(), 1);  // what the app wrote stays

        QCOMPARE(run({"block", "CSV or JSON?"}).first, 0);
        QVERIFY(gh.calls().contains("issue edit 3 --repo acme/api --body-file - --add-label hoppr:blocked --remove-label hoppr:in-progress"));
        state = TicketState::readState(gh.body(3));
        QCOMPARE(state.value("question").toString(), QString("CSV or JSON?"));
        QVERIFY(!state.contains("step"));
        QFile comments(gh.path("comments-3"));
        QVERIFY(comments.open(QIODevice::ReadOnly));
        QVERIFY(comments.readAll().contains("CSV or JSON?"));
        QFile events(ws.path() + "/events.log");
        QVERIFY(events.open(QIODevice::ReadOnly));
        const QList<QByteArray> lines = events.readAll().trimmed().split('\n');
        QCOMPARE(lines.size(), 2);
        QCOMPARE(QJsonDocument::fromJson(lines[1]).object().value("event").toString(), QString("blocked"));

        // A ticket that's still In Progress when Claude exits goes to Blocked.
        QCOMPARE(run({"finished", "1"}).first, 0);
        QVERIFY(TicketState::readState(gh.body(3)).value("question").toString().contains("stopped without finishing"));

        const auto shown = run({"show"}, "{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"Looking.\"},"
                                         "{\"type\":\"tool_use\",\"name\":\"Bash\",\"input\":{\"command\":\"npm test\"}}]}}\n"
                                         "{\"type\":\"result\",\"subtype\":\"success\",\"num_turns\":4}\n");
        QVERIFY(shown.second.contains("Looking."));
        QVERIFY(shown.second.contains("→ Bash npm test"));
        QVERIFY(shown.second.contains("success after 4 turns"));
        QVERIFY(run({"teleport"}).first != 0);
    }

    void aTicketRunsEndToEnd() {
        // The real start script, worktree, tmux session, hoppr-run and
        // hoppr-ticket, on this machine, with a stand-in gh and Claude: the
        // Claude reports progress, opens a "pull request" and goes to review.
        QTemporaryDir t;
        const QString root = t.path();
        auto sh = [&](const QString &script, const QProcessEnvironment &env = QProcessEnvironment::systemEnvironment()) {
            QProcess p;
            p.setProcessEnvironment(env);
            p.start("sh", {"-c", script});
            p.waitForFinished(30000);
            return QPair<int, QString>(p.exitCode(), QString::fromUtf8(p.readAllStandardOutput() + p.readAllStandardError()));
        };
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("HOME", root + "/home");
        env.insert("TMUX_TMPDIR", root);
        env.remove("TMUX");
        env.insert("PATH", root + "/bin:" + env.value("PATH"));
        for (const char *key : {"GIT_AUTHOR_NAME", "GIT_COMMITTER_NAME"})
            env.insert(key, "Hoppr Test");
        for (const char *key : {"GIT_AUTHOR_EMAIL", "GIT_COMMITTER_EMAIL"})
            env.insert(key, "test@example.com");
        QVERIFY(QDir().mkpath(root + "/home") && QDir().mkpath(root + "/bin"));
        const auto made = sh("set -e; cd '" + root + "'; git init -q --bare -b main origin.git; git clone -q origin.git seed 2>/dev/null; "
                             "cd seed; echo hi > README; git add README; git commit -q -m first; git push -q origin main", env);
        QVERIFY2(made.first == 0, qPrintable(made.second));

        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        QVERIFY(write(root + "/bin/gh", ("#!/bin/bash\n"
                                         "case \"$1 $2\" in\n"
                                         "  'repo clone') exec git clone -q '" + root + "/origin.git' \"$4\" ;;\n"
                                         "  'pr view') echo '{\"url\":\"https://example.com/pr/1\"}'; exit 0 ;;\n"
                                         "esac\n"
                                         "[[ \"$*\" == *'--json labels'* ]] && { echo '{\"labels\":[{\"name\":\"hoppr:in-review\"}]}'; exit 0; }\n"
                                         "exec '" + gh.program() + "' \"$@\"\n").toUtf8()));
        QVERIFY(write(root + "/bin/claude", "#!/bin/bash\n"
                                            "echo \"$*\" > \"$HOPPR_WS/claude-args\"\n"
                                            "echo '{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"On it.\"}]}}'\n"
                                            "echo done > feature.txt\n"
                                            "hoppr-ticket progress 'Wrote the feature' >/dev/null\n"
                                            "hoppr-ticket review >/dev/null\n"));
        for (const char *tool : {"gh", "claude"})
            QFile::setPermissions(root + "/bin/" + QString::fromLatin1(tool), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

        Dispatcher::Plan plan;
        plan.ticketId = "acme/api#3";
        plan.repo = "acme/api";
        plan.number = 3;
        plan.title = "Queued first";
        plan.project = "Acme";
        plan.tag = "api";
        plan.branch = Dispatcher::branchName("api", 3, plan.title);
        plan.session = "11111111-2222-3333-4444-555555555555";
        plan.sessionName = Dispatcher::sessionName("Acme", "api", 3);
        MachineConfig machine;
        machine.workspace = root + "/ws";
        const auto started = sh(Dispatcher::startScript(plan, machine), env);
        QVERIFY2(started.first == 0 && started.second.contains("hoppr:started"), qPrintable(started.second));
        // Starting again while it runs is refused by the live session.
        const auto again = sh(Dispatcher::startScript(plan, machine), env);
        QVERIFY2(again.second.contains("hoppr:already-running") || again.second.contains("hoppr:started"), qPrintable(again.second));

        QTRY_VERIFY_WITH_TIMEOUT(QFile(root + "/ws/events.log").size() > 0 &&
                                     sh("grep -q exited '" + root + "/ws/events.log'").first == 0, 20000);
        const auto events = sh("cat '" + root + "/ws/events.log'");
        QVERIFY2(events.second.contains("\"progress\"") && events.second.contains("\"review\""), qPrintable(events.second));
        QVERIFY(!events.second.contains("\"blocked\""));
        // The work is on its own branch on GitHub's side, never on main.
        const auto log = sh("git --git-dir='" + root + "/origin.git' log --format=%s " + plan.branch);
        QVERIFY2(log.second.contains("hoppr: Wrote the feature"), qPrintable(log.second));
        QCOMPARE(sh("git --git-dir='" + root + "/origin.git' log --format=%s main").second.trimmed(), QString("first"));
        // The issue says In Review, with the pull request.
        QVERIFY(gh.calls().contains("issue edit 3 --repo acme/api --body-file - --add-label hoppr:in-review --remove-label hoppr:in-progress,hoppr:blocked"));
        QCOMPARE(TicketState::readState(gh.body(3)).value("pr").toString(), QString("https://example.com/pr/1"));
        const auto args = sh("cat '" + root + "/ws/claude-args'");
        QVERIFY2(args.second.contains("--session-id 11111111-2222-3333-4444-555555555555"), qPrintable(args.second));
        QVERIFY(args.second.contains("--dangerously-skip-permissions"));
        QVERIFY(QFile::exists(root + "/ws/logs/acme/api-3.jsonl"));
        sh("tmux kill-server 2>/dev/null; true", env);
    }

    void runsReadAsActivity() {
        auto one = [](const char *json) { return Dispatcher::readActivity(QByteArray(json)); };
        QVariantList e = one("{\"type\":\"system\",\"subtype\":\"init\",\"model\":\"claude-opus-5-5\"}");
        QCOMPARE(e.size(), 1);
        QCOMPARE(e[0].toMap().value("kind").toString(), QString("note"));
        QCOMPARE(e[0].toMap().value("detail").toString(), QString("claude-opus-5-5"));

        e = one("{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"Reading the handler.\"}, {\"type\":\"tool_use\",\"name\":\"Read\",\"input\":{\"file_path\":\"src/api.ts\"}}, {\"type\":\"tool_use\",\"name\":\"Bash\",\"input\":{\"command\":\"hoppr-ticket progress \\\"Writing tests\\\" --checks 2/5\"}}, {\"type\":\"tool_use\",\"name\":\"Bash\",\"input\":{\"command\":\"hoppr-ticket block 'CSV or JSON?'\"}}]}}");
        QCOMPARE(e.size(), 4);
        QCOMPARE(e[0].toMap().value("text").toString(), QString("Reading the handler."));
        QCOMPARE(e[1].toMap().value("kind").toString(), QString("tool"));
        QCOMPARE(e[1].toMap().value("detail").toString(), QString("src/api.ts"));
        QCOMPARE(e[2].toMap().value("kind").toString(), QString("progress"));
        QCOMPARE(e[2].toMap().value("text").toString(), QString("Writing tests"));
        QCOMPARE(e[3].toMap().value("text").toString(), QString("Asked you: CSV or JSON?"));

        e = one("{\"type\":\"user\",\"message\":{\"content\":[{\"type\":\"tool_result\",\"is_error\":true,\"content\":\"npm ERR! test failed\\nmore\"}, {\"type\":\"tool_result\",\"content\":\"fine\"}]}}");
        QCOMPARE(e.size(), 1);
        QCOMPARE(e[0].toMap().value("kind").toString(), QString("error"));
        QVERIFY(e[0].toMap().value("text").toString().startsWith("npm ERR! test failed"));

        e = one("{\"type\":\"result\",\"subtype\":\"success\",\"num_turns\":12,\"duration_ms\":300000,\"total_cost_usd\":1.234}");
        QCOMPARE(e[0].toMap().value("text").toString(), QString("Claude finished"));
        QCOMPARE(e[0].toMap().value("detail").toString(), QString("12 turns · 5 min · $1.23"));
        QVERIFY(one("not json").isEmpty());
        QVERIFY(one("{\"type\":\"stream_event\"}").isEmpty());
    }

    void watchingFollowsTheRunLog() {
        QTemporaryDir dir;
        FakeGitHub gh;
        QJsonArray issues = sampleIssues();
        issues[2] = issue(3, "Queued first", {"hoppr:in-progress"},
                          "<!-- hoppr:state {\"rank\": 1, \"session\": \"abc\", \"runner\": \"mini\"} -->");
        gh.issues("acme/api", issues);
        // A machine whose run log has two lines, then one more as it goes.
        const QString ssh = dir.path() + "/ssh";
        QVERIFY(write(ssh, "#!/bin/bash\nscript=$(cat)\necho \"$script\" > \"$(dirname \"$0\")/watch-script\"\n"
                           "case \"$script\" in\n"
                           "  *'logs/acme/api-3.jsonl'*)\n"
                           "    echo '{\"type\":\"system\",\"subtype\":\"init\",\"model\":\"m\"}'\n"
                           "    echo '{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"Hello.\"}]}}'\n"
                           "    echo hoppr:live; sleep 0.3\n"
                           "    echo '{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"tool_use\",\"name\":\"Edit\",\"input\":{\"file_path\":\"a.ts\"}}]}}'\n"
                           "    exec sleep 30 ;;\n"
                           "  *) echo hoppr:none ;;\n"
                           "esac\n"));
        QFile::setPermissions(ssh, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        Remote remote(ssh, "/bin/false", dir.path() + "/ctl");
        Dispatcher dispatcher(&config, &backend, &github, &remote);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());
        MachineConfig mini;
        mini.name = "mini";
        mini.host = "mini.local";
        config.machines.append(mini);
        backend.setProjectRunner("mini");

        // A ticket that has never run has nothing to show, and asks nothing.
        dispatcher.watch("acme/api#1");
        QCOMPARE(dispatcher.activityState(), QString("empty"));
        QVERIFY(!QFile::exists(dir.path() + "/watch-script"));

        dispatcher.watch("acme/api#3");
        QCOMPARE(dispatcher.activityState(), QString("connecting"));
        QTRY_COMPARE(dispatcher.activityState(), QString("live"));
        QTRY_COMPARE(dispatcher.activity().size(), 3);
        QCOMPARE(dispatcher.activity()[1].toMap().value("text").toString(), QString("Hello."));
        QCOMPARE(dispatcher.activity()[2].toMap().value("detail").toString(), QString("a.ts"));
        dispatcher.unwatch();
        QFile script(dir.path() + "/watch-script");
        QVERIFY(script.open(QIODevice::ReadOnly));
        QVERIFY(script.readAll().contains("tail -n 0 -F"));
    }

    void queueRunsOneTicketAtATime() {
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        // A machine that runs nothing: it keeps each script, answers tmux ls
        // from its list of live sessions, and starts one by adding to it.
        const QString ssh = dir.path() + "/ssh";
        QVERIFY(write(ssh, "#!/bin/bash\nd=\"$(dirname \"$0\")\"\nscript=$(cat)\n"
                           "n=$(ls \"$d\"/script-* 2>/dev/null | wc -l)\nprintf '%s' \"$script\" > \"$d/script-$n\"\n"
                           "case \"$script\" in\n"
                           "  *'tail -n 0 -F'*) exec sleep 30 ;;\n"
                           "  *'tmux new-session'*) echo \"$script\" | sed -n \"s/^name='\\(.*\\)'$/\\1/p\" >> \"$d/live\"; echo hoppr:started ;;\n"
                           "  *'tmux ls'*) cat \"$d/live\" 2>/dev/null; exit 0 ;;\n"
                           "  *'kill-session'*) : > \"$d/live\" ;;\n"
                           "esac\n"));
        QFile::setPermissions(ssh, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        Remote remote(ssh, "/bin/false", dir.path() + "/ctl");
        Dispatcher dispatcher(&config, &backend, &github, &remote);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());
        MachineConfig mini;
        mini.name = "mini";
        mini.host = "mini.local";
        config.machines.append(mini);
        backend.setProjectRunner("mini");
        QCOMPARE(dispatcher.projects()[0].toMap().value("state").toString(), QString("paused"));

        dispatcher.setDispatching(0, true);
        QTRY_COMPARE(dispatcher.projects()[0].toMap().value("state").toString(), QString("running"));
        // The top of the queue, #3, was claimed on its issue, then started.
        const QJsonObject claim = TicketState::readState(gh.body(3));
        QCOMPARE(claim.value("runner").toString(), QString("mini"));
        QCOMPARE(claim.value("branch").toString(), QString("hoppr/api-3-queued-first"));
        QCOMPARE(claim.value("rank").toInt(), 1);
        QVERIFY(!claim.value("session").toString().isEmpty());
        QFile live(dir.path() + "/live");
        QVERIFY(live.open(QIODevice::ReadOnly));
        QCOMPARE(live.readAll().trimmed(), QByteArray("hoppr-acme-api-3"));
        QCOMPARE(dispatcher.sessionKind("acme/api#3"), QString("watch"));
        QCOMPARE(dispatcher.sessionKind("acme/api#1"), QString("ask"));
        QVERIFY(backend.ticket("acme/api#3").value("running").toBool());

        // Looking again starts nothing new while #3 runs.
        auto starts = [&]() {
            int count = 0;
            for (const QFileInfo &f : QDir(dir.path()).entryInfoList({"script-*"})) {
                QFile file(f.filePath());
                count += file.open(QIODevice::ReadOnly) && file.readAll().contains("tmux new-session");
            }
            return count;
        };
        backend.refresh();
        QTRY_VERIFY(!backend.loading());
        QTest::qWait(500);
        QCOMPARE(starts(), 1);

        // Stopping it blocks it, and the next one in the queue starts.
        dispatcher.stop("acme/api#3");
        QCOMPARE(backend.ticket("acme/api#3").value("column").toString(), QString("blocked"));
        QTRY_COMPARE(starts(), 2);
        QTRY_COMPARE(dispatcher.projects()[0].toMap().value("title").toString(), QString("Queued second"));
        QTRY_COMPARE(backend.pendingWrites(), 0);
    }

    void answeringQueuesTheTicketFirst() {
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());

        QVERIFY(!backend.answer("acme/api#4", "  ").isEmpty());
        QSignalSpy queued(&backend, &Backend::queueChanged);
        QCOMPARE(backend.answer("acme/api#4", "The second way."), QString());
        QCOMPARE(titles(backend.columns(), TicketState::InProgress).first(), QString("Stuck"));
        QVERIFY(queued.wait(5000));
        QTRY_COMPARE(backend.pendingWrites(), 0);
        const QJsonObject state = TicketState::readState(gh.body(4));
        QCOMPARE(state.value("answer").toString(), QString("The second way."));
        QVERIFY(!state.contains("question"));
        QVERIFY(state.value("rank").toDouble() < 1);
        QVERIFY(gh.calls().contains("issue edit 4 --repo acme/api --add-label hoppr:in-progress --remove-label hoppr:blocked --body-file -"));
        QFile comments(gh.path("comments-4"));
        QVERIFY(comments.open(QIODevice::ReadOnly));
        QVERIFY(comments.readAll().contains("The second way."));
    }

    void boardReadsGitHub() {
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());
        QCOMPARE(backend.error(), QString());

        const QVariantList columns = backend.columns();
        QCOMPARE(columns.size(), 6);
        QCOMPARE(titles(columns, TicketState::Backlog), QStringList({"Idea"}));
        // The queue runs by rank, not by number.
        QCOMPARE(titles(columns, TicketState::InProgress), QStringList({"Queued first", "Queued second"}));
        QCOMPARE(titles(columns, TicketState::Blocked), QStringList({"Stuck"}));
        QCOMPARE(titles(columns, TicketState::Done), QStringList({"Shipped"}));
        const QVariantMap stuck = columns[TicketState::Blocked].toMap().value("tickets").toList()[0].toMap();
        QCOMPARE(stuck.value("question").toString(), QString("Which way?"));
        QCOMPARE(stuck.value("tag").toString(), QString("api"));
        // Hoppr's own labels never show as the ticket's labels.
        const QVariantMap second = columns[TicketState::InProgress].toMap().value("tickets").toList()[1].toMap();
        QCOMPARE(second.value("labels").toList().size(), 1);
        QCOMPARE(second.value("queuePosition").toInt(), 2);
        QCOMPARE(backend.projects()[0].toMap().value("blocked").toInt(), 1);

        backend.setLabelFilter("v1");
        QCOMPARE(titles(backend.columns(), TicketState::InProgress), QStringList({"Queued second"}));
        // A filtered queue still numbers tickets by their place in the whole queue.
        QCOMPARE(backend.columns()[TicketState::InProgress].toMap().value("tickets").toList()[0].toMap()
                     .value("queuePosition").toInt(), 2);
        backend.setLabelFilter({});
        backend.toggleRepo("acme/api");
        QVERIFY(titles(backend.columns(), TicketState::Backlog).isEmpty());
    }

    void movingIntoTheQueueWritesLabelAndRank() {
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());

        // The idea goes between the two queued tickets, and shows there at once.
        backend.moveTicket("acme/api#1", "in-progress", "acme/api#2");
        QCOMPARE(titles(backend.columns(), TicketState::InProgress),
                 QStringList({"Queued first", "Idea", "Queued second"}));
        QTRY_COMPARE(backend.pendingWrites(), 0);
        const QStringList calls = gh.calls();
        QVERIFY(calls.contains("label create hoppr:in-progress --repo acme/api --color 9ece6a --description Hoppr board column --force"));
        QVERIFY(calls.contains("issue edit 1 --repo acme/api --add-label hoppr:in-progress --body-file -"));
        QCOMPARE(TicketState::readState(gh.body(1)).value("rank").toDouble(), 1.5);

        // Blocked back to the top of the queue: label swapped, ranked first.
        backend.moveTicket("acme/api#4", "in-progress", "acme/api#3");
        QTRY_COMPARE(backend.pendingWrites(), 0);
        QVERIFY(gh.calls().contains(
            "issue edit 4 --repo acme/api --add-label hoppr:in-progress --remove-label hoppr:blocked --body-file -"));
        QCOMPARE(TicketState::readState(gh.body(4)).value("rank").toDouble(), 0.0);
        QCOMPARE(TicketState::readState(gh.body(4)).value("question").toString(), QString("Which way?"));

        // Done Done closes the issue; out of it reopens.
        backend.moveTicket("acme/api#2", "done", {});
        QTRY_COMPARE(backend.pendingWrites(), 0);
        QVERIFY(gh.calls().contains("issue edit 2 --repo acme/api --remove-label hoppr:in-progress"));
        QVERIFY(gh.calls().contains("issue close 2 --repo acme/api"));
        backend.moveTicket("acme/api#5", "ready", {});
        QTRY_COMPARE(backend.pendingWrites(), 0);
        QVERIFY(gh.calls().contains("issue reopen 5 --repo acme/api"));
        QCOMPARE(backend.error(), QString());
    }

    void planningSwapsLabels() {
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());

        QCOMPARE(backend.planColumns().size(), 1);  // only "not planned"
        QCOMPARE(backend.addPlanColumn("v1"), QString());
        QCOMPARE(backend.addPlanColumn("v2"), QString());
        QVERIFY(!backend.addPlanColumn("v1").isEmpty());
        QVERIFY(!backend.addPlanColumn("hoppr:ready").isEmpty());
        QCOMPARE(backend.labelSets(), QStringList({"Plan"}));

        QVariantList plan = backend.planColumns();
        QCOMPARE(plan.size(), 3);
        QCOMPARE(titles(plan, 0), QStringList({"Stuck", "Queued first", "Idea"}));
        // v1 is the queued ticket and the shipped one: one of two done.
        QCOMPARE(titles(plan, 1), QStringList({"Queued second", "Shipped"}));
        QCOMPARE(plan[1].toMap().value("done").toInt(), 1);
        QCOMPARE(plan[1].toMap().value("total").toInt(), 2);

        backend.planMove("acme/api#2", "v1", "v2");
        plan = backend.planColumns();
        QCOMPARE(titles(plan, 2), QStringList({"Queued second"}));
        backend.planMove("acme/api#1", "", "v1");
        QTRY_COMPARE(backend.pendingWrites(), 0);
        QVERIFY(gh.calls().contains("issue edit 2 --repo acme/api --add-label v2 --remove-label v1"));
        QVERIFY(gh.calls().contains("issue edit 1 --repo acme/api --add-label v1"));
        QVERIFY(gh.calls().contains("label create v2 --repo acme/api --color e0af68 --description  --force"));

        backend.removePlanColumn("v2");
        QCOMPARE(backend.planColumns().size(), 2);
        Config saved(dir.path() + "/config.json");
        QVERIFY(saved.load());
        QCOMPARE(saved.projects[0].labelSets[0].labels, QStringList({"v1"}));
    }

    void gitHubProblemsAreShown() {
        QTemporaryDir dir;
        Config config(dir.path() + "/config.json");
        GitHub github(dir.path() + "/no-such-gh");
        Backend backend(&config, &github);
        QSignalSpy problem(&backend, &Backend::projectProblem);
        backend.addProject("Acme", "acme/api");
        QVERIFY(problem.wait(5000));
        QVERIFY(problem[0][0].toString().contains("isn't installed"));
    }

    void logKeepsEveryGhCall() {
        QTemporaryDir dir;
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        const QString previousPath = Log::path();
        Log::install(dir.path() + "/state/hoppr.log");
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        QVERIFY(addProject(backend, "Acme", "acme/api"));
        QTRY_VERIFY(!backend.loading());
        QFile log(dir.path() + "/state/hoppr.log");
        QVERIFY(log.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(log.readAll());
        QVERIFY2(text.contains("hoppr.github: run: gh repo view acme/api"), qPrintable(text));
        QVERIFY(text.contains("hoppr.github: done: gh issue list --repo acme/api"));
        QVERIFY(text.contains("hoppr.board: added project Acme"));
        QCOMPARE(backend.logPath(), dir.path() + "/state/hoppr.log");
        if (!previousPath.isEmpty())
            Log::install(previousPath);
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowShowsTheBoards() {
        // A temp language, theme, config and gh, so the test never depends on
        // the desktop's or touches GitHub.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        FakeGitHub gh;
        gh.issues("acme/api", sampleIssues());
        Config config(dir.path() + "/config.json");
        GitHub github(gh.program());
        Backend backend(&config, &github);
        Remote remote(dir.path() + "/no-ssh", "/bin/false", dir.path() + "/ctl");
        Keyring keyring(dir.path() + "/no-secret-tool");
        Runners runners(&config, &remote, &keyring);
        Dispatcher dispatcher(&config, &backend, &github, &remote);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("runners", &runners);
        engine.rootContext()->setContextProperty("dispatcher", &dispatcher);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        // No projects: the window says how to add one, and N opens the dialog.
        auto *first = item(window->contentItem(), "firstProject");
        QVERIFY(first && first->isVisible());
        auto *dialog = window->findChild<QObject *>("addProject");
        QTest::keyClick(window, Qt::Key_N);
        QTRY_VERIFY(dialog->property("opened").toBool());
        // Typing in the dialog doesn't fire the single-key shortcuts.
        for (const char c : QByteArray("Acme")) QTest::keyClick(window, c);
        QVERIFY(dialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // A bad repo keeps the dialog open and says why; a good one adds it.
        QTest::keyClick(window, Qt::Key_N);
        QTRY_VERIFY(dialog->property("opened").toBool());
        for (const char c : QByteArray("Acme")) QTest::keyClick(window, c);
        QTest::keyClick(window, Qt::Key_Return);
        for (const char c : QByteArray("acme/missing")) QTest::keyClick(window, c);
        QMetaObject::invokeMethod(dialog, "submit");
        QTRY_VERIFY(dialog->property("problem").toString().contains("not found"));
        QVERIFY(dialog->property("opened").toBool());
        QVERIFY(backend.projects().isEmpty());
        QCOMPARE(backend.addProject("Acme", "acme/api"), QString());
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!backend.loading());
        QTRY_VERIFY(item(window->contentItem(), "column-in-progress"));
        QVERIFY(item(window->contentItem(), "projectTab0"));
        // The blocked ticket's question is on its card.
        QTRY_VERIFY(item(window->contentItem(), "column-blocked")->isVisible());

        QTest::keyClick(window, Qt::Key_P);
        QCOMPARE(backend.view(), QString("plan"));
        QTRY_VERIFY(item(window->contentItem(), "plan-none"));
        auto *addColumn = window->findChild<QObject *>("addColumn");
        QTest::keyClick(window, Qt::Key_L);
        QTRY_VERIFY(addColumn->property("opened").toBool());
        for (const char c : QByteArray("v1")) QTest::keyClick(window, c);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!addColumn->property("visible").toBool());
        QTRY_VERIFY(item(window->contentItem(), "plan-v1"));
        QTest::keyClick(window, Qt::Key_P);
        QCOMPARE(backend.view(), QString("flow"));

        // S opens the project's settings, which list its repos.
        auto *settings = window->findChild<QObject *>("projectSettings");
        QTest::keyClick(window, Qt::Key_S);
        QTRY_VERIFY(settings->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!settings->property("visible").toBool());

        // M opens the machines, which start empty.
        auto *machines = window->findChild<QObject *>("machinesDialog");
        QTest::keyClick(window, Qt::Key_M);
        QTRY_VERIFY(machines->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!machines->property("visible").toBool());

        // A blocked ticket opens with its question, and answering it queues it.
        auto *ticket = window->findChild<QObject *>("ticketDialog");
        QMetaObject::invokeMethod(window, "openTicket", Q_ARG(QVariant, QString("acme/api#4")));
        QTRY_VERIFY(ticket->property("opened").toBool());
        QCOMPARE(ticket->property("kind").toString(), QString("none"));  // no machine yet
        for (const char c : QByteArray("Second way"))
            QTest::keyClick(window, c);
        QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY(!ticket->property("visible").toBool());
        QCOMPARE(backend.ticket("acme/api#4").value("column").toString(), QString("in-progress"));
        // Space runs the queue, which says it has no machine.
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(dispatcher.projects()[0].toMap().value("state").toString(), QString("no-machine"));
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(dispatcher.projects()[0].toMap().value("dispatching").toBool(), false);

        auto *help = window->findChild<QObject *>("help");
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        QTRY_COMPARE(backend.pendingWrites(), 0);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(HopprTests)
#include "hoppr_tests.moc"
