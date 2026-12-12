#include "remote.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoopLocker>
#include <QProcess>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>
#include <memory>

#include "keyring.h"
#include "log.h"

Remote::Remote(const QString &ssh, const QString &askpass, const QString &controlDir, QObject *parent)
    : QObject(parent),
      m_ssh(ssh),
      m_askpass(askpass.isEmpty() ? QCoreApplication::applicationFilePath() : askpass),
      m_controlDir(controlDir.isEmpty()
                       ? QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/hoppr/ssh"
                       : controlDir) {}

Remote::~Remote() {
    // Commands still running when Hoppr quits are left to finish on the
    // machine; only the local ssh goes.
    for (QProcess *process : findChildren<QProcess *>()) {
        process->disconnect();
        process->kill();
        process->waitForFinished(1000);
    }
}

QString Remote::expandHome(const QString &path) {
    if (path == "~")
        return QDir::homePath();
    if (path.startsWith("~/"))
        return QDir::homePath() + path.mid(1);
    return path;
}

QString Remote::destination(const MachineConfig &machine) {
    return machine.user.isEmpty() ? machine.host : machine.user + "@" + machine.host;
}

QStringList Remote::sshArgs(const MachineConfig &machine, const QString &controlDir, bool interactive) {
    QStringList args;
    if (machine.port > 0)
        args << "-p" << QString::number(machine.port);
    if (machine.keyMode == "file" && !machine.keyPath.isEmpty())
        // Only this key: with an agent or other keys about, ssh would try
        // those first and a server may give up before reaching it.
        args << "-i" << expandHome(machine.keyPath) << "-o" << "IdentitiesOnly=yes";
    args << "-o" << "ConnectTimeout=10" << "-o" << "ServerAliveInterval=15" << "-o" << "ServerAliveCountMax=3";
    if (interactive) {
        args << "-t";
        return args << destination(machine);
    }
    // One shared connection per machine, kept ten minutes after the last
    // command, so the key is unlocked once rather than for every command.
    args << "-o" << "ControlMaster=auto" << "-o" << "ControlPath=" + controlDir + "/%C" << "-o"
         << "ControlPersist=600";
    // Never wait on a question nobody will see. With an agent, ssh may not
    // prompt at all; with a key file, the only prompt allowed is the
    // passphrase, answered by Hoppr, and a password prompt fails.
    if (machine.keyMode == "file")
        args << "-o" << "PreferredAuthentications=publickey" << "-o" << "NumberOfPasswordPrompts=1";
    else
        args << "-o" << "BatchMode=yes";
    return args << destination(machine);
}

QString Remote::pathLine(const MachineConfig &machine) {
    QStringList folders;
    for (const QString &folder : machine.extraPath.split(':', Qt::SkipEmptyParts))
        folders << (folder.startsWith("~/") ? "$HOME" + folder.mid(1) : folder);
    folders << "$HOME/.local/bin" << "/opt/homebrew/bin" << "/usr/local/bin" << "$PATH";
    return "export PATH=\"" + folders.join(':') + "\"\n";
}

QString Remote::explain(const QString &error) {
    if (error.contains("Host key verification failed"))
        return tr("This laptop hasn't confirmed the machine's fingerprint yet. Open a terminal to it once and answer yes.");
    if (error.contains("REMOTE HOST IDENTIFICATION HAS CHANGED"))
        return tr("The machine's fingerprint has changed since this laptop last saw it. If you reinstalled it, remove its old line from ~/.ssh/known_hosts.");
    if (error.contains("Permission denied"))
        return tr("The machine refused the key. Check that the key's public half is in ~/.ssh/authorized_keys there, and if the key has a passphrase, that it's saved here.");
    if (error.contains("Could not resolve hostname"))
        return tr("The machine's name couldn't be found. Check the host.");
    if (error.contains("Connection refused"))
        return tr("The machine refused the connection. Turn on Remote Login (System Settings, General, Sharing) on the Mac.");
    if (error.contains("timed out") || error.contains("No route to host"))
        return tr("The machine didn't answer. Check that it's on and on the network.");
    if (error.contains("Identity file") && error.contains("not accessible"))
        return tr("The key file isn't there. Check its path.");
    return error;
}

QProcessEnvironment Remote::environment(const MachineConfig &machine) const {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    if (machine.keyMode == "file") {
        env.insert("SSH_ASKPASS", m_askpass);
        env.insert("SSH_ASKPASS_REQUIRE", "force");
        env.insert("HOPPR_ASKPASS", expandHome(machine.keyPath));
    }
    return env;
}

QProcess *Remote::stream(const MachineConfig &machine, const QString &script,
                         std::function<void(const QByteArray &)> onLine, std::function<void(const QString &)> onEnd) {
    QDir().mkpath(m_controlDir);
    auto *process = new QProcess(this);
    process->setProcessEnvironment(environment(machine));
    auto buffer = std::make_shared<QByteArray>();
    connect(process, &QProcess::readyReadStandardOutput, this, [process, buffer, onLine]() {
        buffer->append(process->readAllStandardOutput());
        qsizetype end;
        while ((end = buffer->indexOf('\n')) >= 0) {
            const QByteArray line = buffer->left(end).trimmed();
            buffer->remove(0, end + 1);
            if (!line.isEmpty())
                onLine(line);
        }
    });
    auto ended = std::make_shared<bool>(false);
    auto end = [process, ended, onEnd](const QString &error) {
        if (*ended)
            return;
        *ended = true;
        process->deleteLater();
        onEnd(error);
    };
    connect(process, &QProcess::errorOccurred, this, [end, this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            end(tr("ssh (%1) isn't installed.").arg(m_ssh));
    });
    connect(process, &QProcess::finished, this, [process, end](int code, QProcess::ExitStatus) {
        end(code == 0 ? QString() : explain(QString::fromUtf8(process->readAllStandardError()).trimmed()));
    });
    qCInfo(lcRemote).noquote() << "following" << machine.name;
    process->start(m_ssh, sshArgs(machine, m_controlDir) << "/bin/sh -s");
    process->write(pathLine(machine).toUtf8() + script.toUtf8());
    process->closeWriteChannel();
    return process;
}

void Remote::run(const MachineConfig &machine, const QString &script, Done done, int timeoutMs) {
    runScript(machine, script, [done](int code, const QByteArray &out, const QString &error) {
        done(code == 0, out, error);
    }, timeoutMs);
}

void Remote::runScript(const MachineConfig &machine, const QString &script, Finished done, int timeoutMs) {
    QDir().mkpath(m_controlDir);
    auto *process = new QProcess(this);
    auto locker = std::make_shared<QEventLoopLocker>();
    process->setProcessEnvironment(environment(machine));
    const QStringList args = sshArgs(machine, m_controlDir) << "/bin/sh -s";
    QElapsedTimer timer;
    timer.start();
    qCInfo(lcRemote).noquote() << "run on" << machine.name << ":" << script.section('\n', 0, 0).left(80);

    auto finished = std::make_shared<bool>(false);
    auto *timeout = new QTimer(process);
    timeout->setSingleShot(true);
    connect(timeout, &QTimer::timeout, process, [process, machine]() {
        qCWarning(lcRemote).noquote() << "timed out on" << machine.name;
        process->kill();
    });
    connect(process, &QProcess::errorOccurred, this, [process, locker, done, finished, this](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart || *finished)
            return;
        *finished = true;
        process->deleteLater();
        done(-1, {}, tr("ssh (%1) isn't installed.").arg(m_ssh));
    });
    connect(process, &QProcess::finished, this, [process, locker, done, finished, machine, timer](
                                                    int code, QProcess::ExitStatus status) {
        if (*finished)
            return;
        *finished = true;
        process->deleteLater();
        const QByteArray output = process->readAllStandardOutput();
        const QString error = QString::fromUtf8(process->readAllStandardError()).trimmed();
        // 255 is ssh's own failure; anything else is the script's.
        if (status != QProcess::NormalExit || code == 255) {
            qCWarning(lcRemote).noquote() << "ssh to" << machine.name << "failed after" << timer.elapsed() << "ms:" << error;
            done(status != QProcess::NormalExit ? -1 : 255, output,
                 status != QProcess::NormalExit ? tr("No answer from %1 in time.").arg(machine.name) : explain(error));
            return;
        }
        qCInfo(lcRemote).noquote() << "done on" << machine.name << "- exit" << code << "in" << timer.elapsed() << "ms";
        done(code, output, error);
    });
    process->start(m_ssh, args);
    process->write(pathLine(machine).toUtf8() + script.toUtf8());
    process->closeWriteChannel();
    timeout->start(timeoutMs);
}

void Remote::openTerminal(const MachineConfig &machine, const QString &command) {
    QStringList args = sshArgs(machine, m_controlDir, true);
    // A login shell, so the session has the machine's own PATH, after the
    // command has run.
    const QString shell = command.isEmpty() ? QString("exec $SHELL -l")
                                            : pathLine(machine).trimmed() + "; " + command + "; exec $SHELL -l";
    args << shell;
    qCInfo(lcRemote).noquote() << "terminal to" << machine.name << (command.isEmpty() ? QString() : ": " + command);
    // xdg-terminal-exec opens the desktop's own terminal, the one Omarchy
    // is set to use.
    QProcess::startDetached("xdg-terminal-exec", QStringList{m_ssh} + args);
}

int Remote::askpass(const QString &prompt) {
    // ssh asks for other things through askpass too (whether to trust a new
    // host, a password). Answer only a key's passphrase: anything else is
    // refused, so ssh fails rather than accepting what nobody saw.
    if (!prompt.contains("passphrase", Qt::CaseInsensitive))
        return 1;
    const QString passphrase = Keyring::lookupNow(qEnvironmentVariable("HOPPR_ASKPASS"));
    if (passphrase.isEmpty())
        return 1;
    QTextStream(stdout) << passphrase << '\n';
    return 0;
}
