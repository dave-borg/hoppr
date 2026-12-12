#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

// The app's own setup: projects, the repos each one pulls from, the label sets
// it plans with, and the machines that run tickets. Ticket state is never
// kept here; it lives on GitHub.
struct RepoConfig {
    QString fullName;  // owner/name
    QString tag;       // the short name cards show: "api"
};

struct LabelSet {
    QString name;
    QStringList labels;
};

struct ProjectConfig {
    QString name;
    QList<RepoConfig> repos;
    QList<LabelSet> labelSets;
    QString runner;  // a machine's name, or empty while none is set
    bool dispatching = false;  // whether its queue is being run
};

struct MachineConfig {
    QString name;
    QString host;  // an address, or a Host from ~/.ssh/config
    QString user;  // empty: ssh's own default
    int port = 0;  // 0: ssh's own default
    // "agent": ssh's own config and agent. "file": keyPath, whose passphrase,
    // if it has one, is kept in the desktop's keyring, never here. Hoppr
    // never stores a private key, only where one is.
    QString keyMode = "agent";
    QString keyPath;
    // Where Hoppr keeps its clones and worktrees on the machine. Beside the
    // user's own checkouts, never inside them.
    QString workspace = "~/dev/hoppr";
    // Folders to put first on PATH for every command, for tools installed
    // somewhere a non-interactive shell doesn't look.
    QString extraPath;
};

class Config {
public:
    // Tests pass a temp file; the app uses ~/.config/hoppr/config.json.
    explicit Config(const QString &path = {});

    static QString defaultPath();
    // The tag a repo gets unless the user picks one: its name without the
    // project's prefix, "alcove-api" in project Alcove becoming "api".
    static QString defaultTag(const QString &project, const QString &fullName);

    bool load();
    bool save(QString *error = nullptr) const;

    QString path() const { return m_path; }
    QList<ProjectConfig> projects;
    QList<MachineConfig> machines;

    static QJsonObject toJson(const ProjectConfig &project);
    static ProjectConfig projectFromJson(const QJsonObject &json);
    static QJsonObject toJson(const MachineConfig &machine);
    static MachineConfig machineFromJson(const QJsonObject &json);

private:
    QString m_path;
};
