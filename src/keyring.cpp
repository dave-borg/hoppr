#include "keyring.h"

#include <QProcess>

namespace {
// The attributes a passphrase is filed under in the keyring.
QStringList attributes(const QString &keyPath) { return {"application", "hoppr", "ssh-key", keyPath}; }
}

Keyring::Keyring(const QString &program, QObject *parent) : QObject(parent), m_program(program) {}

void Keyring::store(const QString &keyPath, const QString &passphrase, Done done) {
    auto *process = new QProcess(this);
    connect(process, &QProcess::finished, this, [process, done](int code, QProcess::ExitStatus status) {
        process->deleteLater();
        const QString error = QString::fromUtf8(process->readAllStandardError()).trimmed();
        done(status == QProcess::NormalExit && code == 0, error);
    });
    connect(process, &QProcess::errorOccurred, this, [this, process, done](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        process->deleteLater();
        done(false, tr("%1 isn't installed, so the passphrase can't be kept in the keyring.").arg(m_program));
    });
    process->start(m_program, QStringList{"store", "--label", tr("Hoppr: passphrase for %1").arg(keyPath)}
                                  + attributes(keyPath));
    // Through stdin, so the passphrase never shows in a process list.
    process->write(passphrase.toUtf8());
    process->closeWriteChannel();
}

void Keyring::forget(const QString &keyPath, Done done) {
    auto *process = new QProcess(this);
    connect(process, &QProcess::finished, this, [process, done](int, QProcess::ExitStatus) {
        process->deleteLater();
        // secret-tool clear fails when there was nothing to clear, which is
        // what forgetting wanted anyway.
        done(true, {});
    });
    process->start(m_program, QStringList{"clear"} + attributes(keyPath));
}

void Keyring::has(const QString &keyPath, std::function<void(bool)> done) {
    auto *process = new QProcess(this);
    connect(process, &QProcess::finished, this, [process, done](int code, QProcess::ExitStatus status) {
        process->deleteLater();
        done(status == QProcess::NormalExit && code == 0 && !process->readAllStandardOutput().isEmpty());
    });
    connect(process, &QProcess::errorOccurred, this, [process, done](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            process->deleteLater();
            done(false);
        }
    });
    process->start(m_program, QStringList{"lookup"} + attributes(keyPath));
}

QString Keyring::lookupNow(const QString &keyPath, const QString &program) {
    QProcess process;
    process.start(program, QStringList{"lookup"} + attributes(keyPath));
    if (!process.waitForFinished(10000) || process.exitCode() != 0)
        return {};
    return QString::fromUtf8(process.readAllStandardOutput());
}
