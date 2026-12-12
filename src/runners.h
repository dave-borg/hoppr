#pragma once

#include <QHash>
#include <QObject>
#include <QVariantList>

#include "config.h"
#include "keyring.h"
#include "remote.h"

// The runner machines: their settings, kept app-wide (each project picks one
// to run on), and whether each is ready to run tickets. A check runs one
// script on the machine that looks for every tool a ticket needs, and says
// how to fix whatever is missing.
class Runners : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList machines READ machines NOTIFY machinesChanged)
    Q_PROPERTY(QStringList names READ names NOTIFY machinesChanged)

public:
    explicit Runners(Config *config, Remote *remote = nullptr, Keyring *keyring = nullptr, QObject *parent = nullptr);

    QVariantList machines() const;
    QStringList names() const;

    // Saves a machine, new or changed (originalName names the one it
    // replaces). A passphrase, when given, goes to the keyring; the machine
    // is checked once it is saved. Answers a problem, or nothing.
    Q_INVOKABLE QString saveMachine(const QVariantMap &machine, const QString &originalName,
                                    const QString &passphrase);
    Q_INVOKABLE void removeMachine(const QString &name);
    Q_INVOKABLE void forgetPassphrase(const QString &name);
    Q_INVOKABLE void check(const QString &name);
    Q_INVOKABLE void openTerminal(const QString &name, const QString &command);
    // Private keys in ~/.ssh: the files that have a .pub beside them.
    Q_INVOKABLE QStringList keyFiles() const;

    // The script a check runs, and what its answer means. Public for tests.
    static QString checkScript(const MachineConfig &machine);
    static QVariantList readChecks(const QString &output);

signals:
    void machinesChanged();
    // A machine is gone, so projects that ran on it run nowhere.
    void machineRemoved(const QString &name);

private:
    const MachineConfig *find(const QString &name) const;
    void refreshPassphrase(const MachineConfig &machine);

    Config *m_config;
    Remote *m_remote;
    Keyring *m_keyring;
    QHash<QString, QVariantList> m_checks;
    QHash<QString, QString> m_checkError;
    QHash<QString, bool> m_checking;
    QHash<QString, bool> m_hasPassphrase;  // by key path
};
