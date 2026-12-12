#pragma once

#include <QLoggingCategory>
#include <QString>

Q_DECLARE_LOGGING_CATEGORY(lcGitHub)
Q_DECLARE_LOGGING_CATEGORY(lcBoard)
Q_DECLARE_LOGGING_CATEGORY(lcRemote)

// Hoppr's log: every message Qt or Hoppr logs, with the time and where it came
// from, appended to a file so a problem can be looked at after the fact. The
// file is kept to about a megabyte: when it grows past that, it becomes
// hoppr.log.1 and a new one starts.
namespace Log {

QString defaultPath();
// Starts writing to the file, and keeps sending messages wherever Qt sent
// them before (the terminal or the journal).
void install(const QString &path);
QString path();

}
