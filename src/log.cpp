#include "log.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QStandardPaths>

Q_LOGGING_CATEGORY(lcGitHub, "hoppr.github", QtInfoMsg)
Q_LOGGING_CATEGORY(lcBoard, "hoppr.board", QtInfoMsg)
Q_LOGGING_CATEGORY(lcRemote, "hoppr.remote", QtInfoMsg)

namespace {
constexpr qint64 maxSize = 1024 * 1024;
QMutex mutex;
QString logPath;
QtMessageHandler previous = nullptr;

const char *levelName(QtMsgType type) {
    switch (type) {
    case QtDebugMsg: return "debug";
    case QtInfoMsg: return "info";
    case QtWarningMsg: return "warning";
    case QtCriticalMsg: return "critical";
    case QtFatalMsg: return "fatal";
    }
    return "?";
}

void handler(QtMsgType type, const QMessageLogContext &context, const QString &message) {
    {
        QMutexLocker lock(&mutex);
        if (QFileInfo(logPath).size() > maxSize) {
            QFile::remove(logPath + ".1");
            QFile::rename(logPath, logPath + ".1");
        }
        QFile file(logPath);
        if (file.open(QIODevice::Append | QIODevice::Text)) {
            const QString line = QString("%1 %2 %3: %4\n")
                                     .arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs),
                                          QLatin1String(levelName(type)),
                                          QLatin1String(context.category ? context.category : "default"), message);
            file.write(line.toUtf8());
        }
    }
    if (previous)
        previous(type, context, message);
}
}

namespace Log {

QString defaultPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation) + "/hoppr/hoppr.log";
}

void install(const QString &path) {
    logPath = path;
    QDir().mkpath(QFileInfo(path).absolutePath());
    previous = qInstallMessageHandler(handler);
}

QString path() { return logPath; }

}
