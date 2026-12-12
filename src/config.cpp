#include "config.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

Config::Config(const QString &path) : m_path(path.isEmpty() ? defaultPath() : path) {}

QString Config::defaultPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/hoppr/config.json";
}

QString Config::defaultTag(const QString &project, const QString &fullName) {
    QString name = fullName.section('/', -1).toLower();
    const QString prefix = project.toLower().simplified().replace(' ', '-');
    for (const QString &separator : {QStringLiteral("-"), QStringLiteral("_"), QStringLiteral(".")})
        if (!prefix.isEmpty() && name.startsWith(prefix + separator) && name.size() > prefix.size() + 1)
            return name.mid(prefix.size() + 1);
    return name;
}

QJsonObject Config::toJson(const ProjectConfig &project) {
    QJsonArray repos;
    for (const RepoConfig &repo : project.repos)
        repos.append(QJsonObject{{"repo", repo.fullName}, {"tag", repo.tag}});
    QJsonArray sets;
    for (const LabelSet &set : project.labelSets)
        sets.append(QJsonObject{{"name", set.name}, {"labels", QJsonArray::fromStringList(set.labels)}});
    return {{"name", project.name}, {"repos", repos}, {"labelSets", sets}, {"runner", project.runner}, {"dispatching", project.dispatching}};
}

ProjectConfig Config::projectFromJson(const QJsonObject &json) {
    ProjectConfig project;
    project.name = json.value("name").toString();
    project.runner = json.value("runner").toString();
    project.dispatching = json.value("dispatching").toBool();
    for (const QJsonValue &value : json.value("repos").toArray()) {
        const QJsonObject repo = value.toObject();
        const QString full = repo.value("repo").toString();
        if (full.contains('/'))
            project.repos.append({full, repo.value("tag").toString(defaultTag(project.name, full))});
    }
    for (const QJsonValue &value : json.value("labelSets").toArray()) {
        const QJsonObject set = value.toObject();
        QStringList labels;
        for (const QJsonValue &label : set.value("labels").toArray())
            labels << label.toString();
        project.labelSets.append({set.value("name").toString(), labels});
    }
    return project;
}

QJsonObject Config::toJson(const MachineConfig &m) {
    return {{"name", m.name},         {"host", m.host},       {"user", m.user},
            {"port", m.port},         {"keyMode", m.keyMode}, {"keyPath", m.keyPath},
            {"workspace", m.workspace}, {"extraPath", m.extraPath}};
}

MachineConfig Config::machineFromJson(const QJsonObject &json) {
    MachineConfig m;
    m.name = json.value("name").toString();
    m.host = json.value("host").toString();
    m.user = json.value("user").toString();
    m.port = json.value("port").toInt();
    m.keyMode = json.value("keyMode").toString("agent");
    m.keyPath = json.value("keyPath").toString();
    m.workspace = json.value("workspace").toString("~/dev/hoppr");
    m.extraPath = json.value("extraPath").toString();
    return m;
}

bool Config::load() {
    projects.clear();
    machines.clear();
    QFile file(m_path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    for (const QJsonValue &value : root.value("projects").toArray())
        projects.append(projectFromJson(value.toObject()));
    for (const QJsonValue &value : root.value("machines").toArray())
        machines.append(machineFromJson(value.toObject()));
    return true;
}

bool Config::save(QString *error) const {
    QJsonArray projectList;
    for (const ProjectConfig &project : projects)
        projectList.append(toJson(project));
    QJsonArray machineList;
    for (const MachineConfig &m : machines)
        machineList.append(toJson(m));
    const QJsonObject root{{"version", 1}, {"projects", projectList}, {"machines", machineList}};

    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSaveFile file(m_path);
    // Fail rather than rewrite the file in place when the folder can't take
    // a temp file: a half-written config would lose every project.
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(root).toJson()) < 0 || !file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    return true;
}
