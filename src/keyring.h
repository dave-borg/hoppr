#pragma once

#include <QObject>
#include <functional>

// SSH key passphrases, kept in the desktop's keyring (the Secret Service,
// through secret-tool) and never in Hoppr's own files. A passphrase belongs
// to a key, so it is filed by the key's path: two machines that share a key
// share its passphrase.
class Keyring : public QObject {
    Q_OBJECT

public:
    // Tests pass a fake secret-tool.
    explicit Keyring(const QString &program = "secret-tool", QObject *parent = nullptr);

    using Done = std::function<void(bool ok, const QString &error)>;
    void store(const QString &keyPath, const QString &passphrase, Done done);
    void forget(const QString &keyPath, Done done);
    void has(const QString &keyPath, std::function<void(bool)> done);

    // For ssh's passphrase prompt, which runs Hoppr as a separate process with
    // no event loop to wait in. Empty when there is none.
    static QString lookupNow(const QString &keyPath, const QString &program = "secret-tool");

private:
    QString m_program;
};
