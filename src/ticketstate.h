#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

// What Hoppr keeps on a GitHub issue, and how to read it back. Everything here
// is pure, so the rules for columns, the state block and the queue are tested
// without GitHub.
namespace TicketState {

enum Column { Backlog, Ready, InProgress, Blocked, InReview, Done, ColumnCount };

// The label that puts an issue in a column. Backlog has none (an issue Hoppr
// has never touched is in the backlog) and Done Done is a closed issue.
QString labelFor(Column column);
QStringList allLabels();
bool isHopprLabel(const QString &label);
QString keyFor(Column column);
Column columnFromKey(const QString &key);

// The column an issue is in. A closed issue is done whatever its labels say,
// and when someone left two column labels on it, the later column wins, since
// work only moves forward on its own.
Column columnOf(const QStringList &labels, bool closed);

// The hidden block at the end of an issue body. It is HTML comment so GitHub
// doesn't show it, and JSON inside so any tool can read it.
QJsonObject readState(const QString &body);
QString withState(const QString &body, const QJsonObject &state);
QString withoutState(const QString &body);

// Queue ranks are numbers: lower runs first. A ticket dropped between two
// others takes the midpoint, so a move rewrites only the ticket that moved.
double rankBetween(double before, double after, bool hasBefore, bool hasAfter);

}
