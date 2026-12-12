#pragma once

#include <QObject>
#include <QProcess>
#include <functional>

#include "config.h"

// Runs commands on a runner machine over ssh. Every command for a machine
// shares one connection, kept for ten minutes, so a key's passphrase is asked
// for once, not per command. When the key has a passphrase, ssh asks Hoppr
// itself for it (Hoppr runs as ssh's askpass helper), and Hoppr answers from
// the keyring; it answers nothing but a key's passphrase.
class Remote : public QObject {
    Q_OBJECT

public:
    // Tests pass a fake ssh; askpass is the program ssh runs for a passphrase.
    explicit Remote(const QString &ssh = "ssh", const QString &askpass = {}, const QString &controlDir = {},
                    QObject *parent = nullptr);
    ~Remote() override;

    using Done = std::function<void(bool ok, const QByteArray &output, const QString &error)>;

    // Runs a shell script on the machine (sent on stdin, so nothing needs
    // quoting), with the machine's extra PATH and the usual install folders
    // first, since a non-interactive shell on a Mac leaves out Homebrew.
    void run(const MachineConfig &machine, const QString &script, Done done, int timeoutMs = 60000);
    // The same, answering the exit code: 255 when ssh itself failed (the
    // error says why), -1 when ssh didn't run or the machine didn't answer in
    // time, otherwise the script's own.
    using Finished = std::function<void(int code, const QByteArray &output, const QString &error)>;
    void runScript(const MachineConfig &machine, const QString &script, Finished done, int timeoutMs = 60000);

    // Runs a script that keeps going (following a log), handing over each
    // line it prints as it comes. The process is the caller's to stop.
    QProcess *stream(const MachineConfig &machine, const QString &script,
                     std::function<void(const QByteArray &line)> onLine,
                     std::function<void(const QString &error)> onEnd);

    // Opens the user's terminal with an interactive ssh session to the
    // machine, running a command first when one is given (a login, an
    // install), then leaving a shell open.
    void openTerminal(const MachineConfig &machine, const QString &command);

    // ssh's arguments for a machine, before the remote command. Pure, so the
    // tests check exactly what is run.
    static QStringList sshArgs(const MachineConfig &machine, const QString &controlDir, bool interactive = false);
    static QString destination(const MachineConfig &machine);
    static QString expandHome(const QString &path);
    // What ssh's error means, in words a person can act on.
    static QString explain(const QString &sshError);
    // The PATH line every script starts with.
    static QString pathLine(const MachineConfig &machine);

    // Answers ssh's prompt when Hoppr runs as its askpass helper. Called from
    // main() before any window exists; returns the process's exit code.
    static int askpass(const QString &prompt);

private:
    QProcessEnvironment environment(const MachineConfig &machine) const;

    QString m_ssh;
    QString m_askpass;
    QString m_controlDir;
};
