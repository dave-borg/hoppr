#include "runners.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>

#include "log.h"

Runners::Runners(Config *config, Remote *remote, Keyring *keyring, QObject *parent)
    : QObject(parent),
      m_config(config),
      m_remote(remote ? remote : new Remote("ssh", {}, {}, this)),
      m_keyring(keyring ? keyring : new Keyring("secret-tool", this)) {
    for (const MachineConfig &m : m_config->machines)
        refreshPassphrase(m);
}

const MachineConfig *Runners::find(const QString &name) const {
    for (const MachineConfig &m : m_config->machines)
        if (m.name == name)
            return &m;
    return nullptr;
}

QStringList Runners::names() const {
    QStringList list;
    for (const MachineConfig &m : m_config->machines)
        list << m.name;
    return list;
}

QVariantList Runners::machines() const {
    QVariantList list;
    for (const MachineConfig &m : m_config->machines) {
        const QVariantList checks = m_checks.value(m.name);
        QString summary = "unknown";
        if (m_checking.value(m.name))
            summary = "checking";
        else if (!m_checkError.value(m.name).isEmpty())
            summary = "unreachable";
        else if (!checks.isEmpty())
            summary = std::any_of(checks.begin(), checks.end(),
                                  [](const QVariant &c) { return c.toMap().value("state") == "fail"; })
                          ? "problems"
                          : "ready";
        list.append(QVariantMap{{"name", m.name},
                                {"host", m.host},
                                {"user", m.user},
                                {"port", m.port},
                                {"keyMode", m.keyMode},
                                {"keyPath", m.keyPath},
                                {"workspace", m.workspace},
                                {"extraPath", m.extraPath},
                                {"destination", Remote::destination(m)},
                                {"hasPassphrase", m_hasPassphrase.value(Remote::expandHome(m.keyPath))},
                                {"checks", checks},
                                {"error", m_checkError.value(m.name)},
                                {"summary", summary}});
    }
    return list;
}

QStringList Runners::keyFiles() const {
    QStringList keys;
    const QDir ssh(QDir::homePath() + "/.ssh");
    for (const QFileInfo &pub : ssh.entryInfoList({"*.pub"}, QDir::Files)) {
        const QString key = pub.absolutePath() + "/" + pub.completeBaseName();
        if (QFileInfo::exists(key))
            keys << "~/.ssh/" + pub.completeBaseName();
    }
    return keys;
}

void Runners::refreshPassphrase(const MachineConfig &machine) {
    if (machine.keyMode != "file" || machine.keyPath.isEmpty())
        return;
    const QString key = Remote::expandHome(machine.keyPath);
    m_keyring->has(key, [this, key](bool has) {
        m_hasPassphrase[key] = has;
        emit machinesChanged();
    });
}

QString Runners::saveMachine(const QVariantMap &values, const QString &originalName, const QString &passphrase) {
    MachineConfig m;
    m.name = values.value("name").toString().trimmed();
    m.host = values.value("host").toString().trimmed();
    m.user = values.value("user").toString().trimmed();
    m.port = values.value("port").toInt();
    m.keyMode = values.value("keyMode").toString() == "file" ? "file" : "agent";
    m.keyPath = values.value("keyPath").toString().trimmed();
    m.workspace = values.value("workspace").toString().trimmed();
    m.extraPath = values.value("extraPath").toString().trimmed();
    if (m.workspace.isEmpty())
        m.workspace = "~/dev/hoppr";

    static const QRegularExpression word("^[A-Za-z0-9._-]+$");
    if (!word.match(m.name).hasMatch())
        return tr("Give the machine a short name: letters, digits, dots and dashes.");
    if (m.host.isEmpty() || m.host.contains(QRegularExpression("\\s")))
        return tr("Give the machine's address or ssh host.");
    if (m.port < 0 || m.port > 65535)
        return tr("The port is a number up to 65535.");
    if (m.keyMode == "file") {
        if (m.keyPath.isEmpty())
            return tr("Pick the key file.");
        if (!QFileInfo::exists(Remote::expandHome(m.keyPath)))
            return tr("There's no key at %1.").arg(m.keyPath);
    }
    // A workspace in /tmp is cleared by the system, taking unpushed work and
    // Claude's session with it.
    if (m.workspace == "/tmp" || m.workspace.startsWith("/tmp/") || m.workspace.startsWith("/private/tmp"))
        return tr("Choose a workspace outside /tmp: the system clears it, and work in progress with it.");
    for (const MachineConfig &other : m_config->machines)
        if (other.name == m.name && other.name != originalName)
            return tr("There is already a machine called %1.").arg(m.name);

    bool replaced = false;
    for (MachineConfig &existing : m_config->machines)
        if (existing.name == originalName && !originalName.isEmpty()) {
            existing = m;
            replaced = true;
        }
    if (!replaced)
        m_config->machines.append(m);
    // A renamed machine keeps its projects.
    if (replaced && originalName != m.name)
        for (ProjectConfig &p : m_config->projects)
            if (p.runner == originalName)
                p.runner = m.name;
    m_checks.remove(originalName);
    m_checkError.remove(originalName);
    QString error;
    if (!m_config->save(&error))
        return tr("Couldn't save settings: %1").arg(error);
    qCInfo(lcRemote).noquote() << (replaced ? "changed machine" : "added machine") << m.name;
    emit machinesChanged();

    if (m.keyMode == "file" && !passphrase.isEmpty()) {
        const QString key = Remote::expandHome(m.keyPath);
        const QString name = m.name;
        m_keyring->store(key, passphrase, [this, key, name](bool ok, const QString &problem) {
            m_hasPassphrase[key] = ok;
            if (!ok)
                m_checkError[name] = tr("The passphrase couldn't be saved in the keyring: %1").arg(problem);
            emit machinesChanged();
            if (ok)
                check(name);
        });
    } else {
        refreshPassphrase(m);
        check(m.name);
    }
    return {};
}

void Runners::removeMachine(const QString &name) {
    m_config->machines.removeIf([&](const MachineConfig &m) { return m.name == name; });
    for (ProjectConfig &p : m_config->projects)
        if (p.runner == name)
            p.runner.clear();
    m_config->save();
    m_checks.remove(name);
    m_checkError.remove(name);
    qCInfo(lcRemote).noquote() << "removed machine" << name;
    emit machinesChanged();
    emit machineRemoved(name);
}

void Runners::forgetPassphrase(const QString &name) {
    const MachineConfig *m = find(name);
    if (!m)
        return;
    const QString key = Remote::expandHome(m->keyPath);
    m_keyring->forget(key, [this, key](bool, const QString &) {
        m_hasPassphrase[key] = false;
        emit machinesChanged();
    });
}

void Runners::openTerminal(const QString &name, const QString &command) {
    if (const MachineConfig *m = find(name))
        m_remote->openTerminal(*m, command);
}

void Runners::check(const QString &name) {
    const MachineConfig *m = find(name);
    if (!m || m_checking.value(name))
        return;
    m_checking[name] = true;
    m_checkError.remove(name);
    emit machinesChanged();
    m_remote->run(*m, checkScript(*m), [this, name](bool, const QByteArray &out, const QString &error) {
        m_checking[name] = false;
        const QVariantList checks = readChecks(QString::fromUtf8(out));
        // No answers at all means ssh itself failed.
        if (checks.isEmpty()) {
            m_checks.remove(name);
            m_checkError[name] = error.isEmpty() ? tr("The machine gave no answer.") : error;
        } else {
            m_checks[name] = checks;
        }
        QStringList failing;
        for (const QVariant &c : checks)
            if (c.toMap().value("state") != "ok")
                failing << c.toMap().value("key").toString();
        qCInfo(lcRemote).noquote() << "checked" << name << "-"
                                   << (checks.isEmpty() ? "unreachable"
                                       : failing.isEmpty() ? "ready"
                                                           : "needs " + failing.join(", "));
        emit machinesChanged();
    });
}

QString Runners::checkScript(const MachineConfig &machine) {
    QString workspace = machine.workspace;
    if (workspace.startsWith("~/"))
        workspace = "$HOME" + workspace.mid(1);
    workspace.replace('"', "");
    // Each line answers one check: name|ok, warn or fail|detail.
    return QString(R"SH(ws="%1"
say() { printf '%s|%s|%s\n' "$1" "$2" "$3"; }
os=$(uname -s)
say os ok "$(uname -sm) $(sw_vers -productVersion 2>/dev/null)"
if [ "$os" = Darwin ]; then
  if command -v brew >/dev/null 2>&1; then say brew ok "$(brew --version | head -1 | awk '{print $2}')"; else say brew warn missing; fi
fi
if command -v git >/dev/null 2>&1; then say git ok "$(git --version | awk '{print $3}')"; else say git fail missing; fi
if [ -n "$(git config --global user.name)" ] && [ -n "$(git config --global user.email)" ]; then say identity ok "$(git config --global user.name)"; else say identity fail missing; fi
if command -v gh >/dev/null 2>&1; then
  v=$(gh --version | head -1 | awk '{print $3}')
  st=$(gh auth status -h github.com 2>&1)
  if [ $? -ne 0 ]; then say gh fail signed-out
  elif ! printf '%s' "$st" | grep -q "'repo'"; then say gh fail scope
  else say gh ok "$v"; fi
  if git config --global --get-regexp '^credential.*helper' 2>/dev/null | grep -q gh; then say gitauth ok ""; else say gitauth fail missing; fi
else
  say gh fail missing
  say gitauth fail missing
fi
if command -v claude >/dev/null 2>&1; then
  v=$(claude --version 2>/dev/null | awk '{print $1}')
  if claude auth status 2>/dev/null | grep -q '"loggedIn": *true'; then say claude ok "$v"; else say claude fail signed-out; fi
else
  say claude fail missing
fi
if command -v python3 >/dev/null 2>&1 && python3 -c 'import sys; sys.exit(sys.version_info < (3, 8))' 2>/dev/null; then say python ok "$(python3 -V 2>&1 | awk '{print $2}')"; else say python fail missing; fi
if command -v tmux >/dev/null 2>&1; then say tmux ok "$(tmux -V | awk '{print $2}')"; else say tmux fail missing; fi
# Mobile development: warn only, since most projects do not build iOS or Android apps.
if [ "$os" = Darwin ]; then
  xc=""
  dev=$(xcode-select -p 2>/dev/null)
  case "$dev" in
    *.app/*)
      v=$(xcodebuild -version 2>/dev/null | head -1 | awk '{print $2}')
      if [ -n "$v" ] && xcodebuild -checkFirstLaunchStatus >/dev/null 2>&1; then say xcode ok "$v"; xc=1; else say xcode warn setup; fi ;;
    *)
      if ls -d /Applications/Xcode*.app >/dev/null 2>&1; then say xcode warn selected; else say xcode warn missing; fi ;;
  esac
  if [ -n "$xc" ]; then
    ios=$(xcrun simctl list runtimes 2>/dev/null | grep '^iOS' | tail -1 | awk '{print $2}')
    if [ -n "$ios" ]; then say simulator ok "$ios"; else say simulator warn missing; fi
  fi
  if command -v pod >/dev/null 2>&1; then say cocoapods ok "$(pod --version 2>/dev/null)"; else say cocoapods warn missing; fi
  studio="/Applications/Android Studio.app"
  jbr="$studio/Contents/jbr/Contents/Home/bin/java"
  sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
else
  studio=""
  for p in /opt/android-studio /usr/local/android-studio "$HOME/android-studio" /snap/android-studio/current/android-studio; do
    [ -d "$p" ] && studio="$p" && break
  done
  jbr="$studio/jbr/bin/java"
  sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}"
fi
if [ -n "$studio" ] && [ -d "$studio" ]; then say studio ok ""; else say studio warn missing; fi
if [ -x "$sdk/platform-tools/adb" ]; then
  if ls "$sdk"/cmdline-tools/*/bin/sdkmanager >/dev/null 2>&1; then say androidsdk ok "$sdk"; else say androidsdk warn cmdline-tools; fi
else
  say androidsdk warn missing
fi
# The version is the third word of java -version, once the double quotes around it (octal
# 042) are gone. Nothing in this script may hold a lone quote: the catalog test reads it.
if java -version >/dev/null 2>&1; then say jdk ok "$(java -version 2>&1 | head -1 | tr -d '\042' | awk '{print $3}')"
elif [ -x "$jbr" ]; then say jdk ok "$("$jbr" -version 2>&1 | head -1 | tr -d '\042' | awk '{print $3}'), from Android Studio"
else say jdk warn missing; fi
if mkdir -p "$ws" 2>/dev/null && [ -w "$ws" ]; then
  free=$(df -Pk "$ws" | awk 'NR==2 {print $4}')
  gb=$((free / 1048576))
  if [ "$gb" -lt 10 ]; then say disk warn "$gb"; else say disk ok "$gb"; fi
  say workspace ok "$ws"
else
  say workspace fail "$ws"
fi
)SH")
        .arg(workspace);
}

QVariantList Runners::readChecks(const QString &output) {
    QHash<QString, QPair<QString, QString>> answers;
    bool mac = false;
    for (const QString &line : output.split('\n', Qt::SkipEmptyParts)) {
        const QStringList parts = line.split('|');
        if (parts.size() < 3)
            continue;
        answers.insert(parts[0], {parts[1], parts.mid(2).join('|')});
        if (parts[0] == "os" && parts[2].startsWith("Darwin"))
            mac = true;
    }
    if (answers.isEmpty())
        return {};

    const QString install = mac ? "brew install " : "sudo apt install ";
    QVariantList list;
    auto add = [&](const QString &key, const QString &label, const QString &okDetail, const QString &problem,
                   const QString &fix) {
        if (!answers.contains(key))
            return;
        const auto [state, detail] = answers.value(key);
        const auto fill = [&detail](const QString &text) { return text.contains("%1") ? text.arg(detail) : text; };
        list.append(QVariantMap{{"key", key},
                                {"label", label},
                                {"state", state},
                                {"detail", state == "ok" ? fill(okDetail) : fill(problem)},
                                {"fix", state == "ok" ? QString() : fix}});
    };
    const QString signedOut = answers.value("gh").second;
    add("os", tr("System"), "%1", "%1", {});
    add("brew", tr("Homebrew"), tr("version %1"), tr("Not installed. The fixes below use it."),
        R"CMD(/bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)")CMD");
    add("git", tr("git"), tr("version %1"), tr("Not installed."), mac ? "xcode-select --install" : install + "git");
    add("identity", tr("git identity"), tr("commits as %1"),
        tr("No name and email for commits. Set them, with your own details, in the terminal."),
        R"CMD(git config --global user.name "Your Name" && git config --global user.email "you@example.com")CMD");
    add("gh", tr("GitHub CLI"), tr("version %1, signed in"),
        signedOut == "signed-out" ? tr("Not signed in.")
        : signedOut == "scope"    ? tr("Signed in without access to repos.")
                                  : tr("Not installed."),
        signedOut == "signed-out" ? "gh auth login -h github.com -p https -w"
        : signedOut == "scope"    ? "gh auth refresh -h github.com -s repo"
                                  : install + "gh");
    add("gitauth", tr("git through gh"), tr("git pushes with gh's login"),
        tr("git can't push with gh's login yet."), "gh auth setup-git");
    add("claude", tr("Claude Code"), tr("version %1, signed in"),
        answers.value("claude").second == "signed-out" ? tr("Not signed in.") : tr("Not installed."),
        answers.value("claude").second == "signed-out" ? "claude auth login"
                                                       : "curl -fsSL https://claude.ai/install.sh | bash");
    add("python", tr("Python 3"), tr("version %1"), tr("Not installed. Claude reports on tickets with it."),
        mac ? "xcode-select --install" : install + "python3");
    add("tmux", tr("tmux"), tr("version %1"), tr("Not installed. Sessions need it to outlive the connection."),
        install + "tmux");
    const QString xcode = answers.value("xcode").second;
    add("xcode", tr("Xcode"), tr("version %1"),
        xcode == "selected" ? tr("Installed, but the Command Line Tools are selected instead of it.")
        : xcode == "setup"  ? tr("The licence isn't accepted, or first launch isn't done.")
                            : tr("Not installed. iOS apps need it: get it from the App Store."),
        xcode == "selected" ? "sudo xcode-select -s /Applications/Xcode.app"
        : xcode == "setup"  ? "sudo xcodebuild -license accept && sudo xcodebuild -runFirstLaunch"
                            : QString());
    add("simulator", tr("iOS Simulator"), tr("iOS %1"), tr("No iOS simulator runtime."),
        "xcodebuild -downloadPlatform iOS");
    add("cocoapods", tr("CocoaPods"), tr("version %1"), tr("Not installed. Many iOS projects use it."),
        install + "cocoapods");
    add("studio", tr("Android Studio"), tr("Installed"), tr("Not installed. Android apps need it."),
        mac ? "brew install --cask android-studio" : "sudo snap install android-studio --classic");
    const QString sdk = answers.value("androidsdk").second;
    add("androidsdk", tr("Android SDK"), "%1",
        sdk == "cmdline-tools"
            ? tr("No command-line tools. Add them in Android Studio's SDK Manager, under SDK Tools.")
            : tr("No SDK with platform-tools. Open Android Studio once to install it."),
        {});
    add("jdk", tr("Java (JDK)"), tr("version %1"), tr("Not installed. Gradle needs it to build Android apps."),
        mac ? "brew install --cask temurin" : install + "openjdk-17-jdk");
    add("workspace", tr("Workspace"), "%1", tr("Can't write to %1."), {});
    add("disk", tr("Disk"), tr("%1 GB free"), tr("Only %1 GB free."), {});
    return list;
}
