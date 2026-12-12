#include "ticketstate.h"

#include <QJsonDocument>
#include <QRegularExpression>

namespace TicketState {

namespace {
const char *const keys[] = {"backlog", "ready", "in-progress", "blocked", "in-review", "done"};
const QString opener = QStringLiteral("<!-- hoppr:state");
const QString closer = QStringLiteral("-->");
}

QString keyFor(Column column) { return QString::fromLatin1(keys[column]); }

Column columnFromKey(const QString &key) {
    for (int c = 0; c < ColumnCount; ++c)
        if (key == QLatin1String(keys[c]))
            return Column(c);
    return Backlog;
}

QString labelFor(Column column) {
    if (column == Backlog || column == Done)
        return {};
    return "hoppr:" + keyFor(column);
}

QStringList allLabels() {
    return {labelFor(Ready), labelFor(InProgress), labelFor(Blocked), labelFor(InReview)};
}

bool isHopprLabel(const QString &label) { return label.startsWith("hoppr:"); }

Column columnOf(const QStringList &labels, bool closed) {
    if (closed)
        return Done;
    Column found = Backlog;
    for (int c = Ready; c <= InReview; ++c)
        if (labels.contains(labelFor(Column(c))))
            found = Column(c);
    return found;
}

QJsonObject readState(const QString &body) {
    const qsizetype start = body.lastIndexOf(opener);
    if (start < 0)
        return {};
    const qsizetype end = body.indexOf(closer, start + opener.size());
    if (end < 0)
        return {};
    const QString json = body.mid(start + opener.size(), end - start - opener.size()).trimmed();
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

QString withoutState(const QString &body) {
    const qsizetype start = body.lastIndexOf(opener);
    if (start < 0)
        return body;
    const qsizetype end = body.indexOf(closer, start + opener.size());
    if (end < 0)
        return body;
    QString rest = body.left(start) + body.mid(end + closer.size());
    // Leave the writer's text as it was, without the blank lines the block
    // was separated by.
    while (rest.endsWith('\n') || rest.endsWith(' ') || rest.endsWith('\r'))
        rest.chop(1);
    return rest;
}

QString withState(const QString &body, const QJsonObject &state) {
    QString text = withoutState(body);
    while (text.endsWith('\n') || text.endsWith(' ') || text.endsWith('\r'))
        text.chop(1);
    const QString block = opener + "\n"
                          + QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Indented)).trimmed()
                          + "\n" + closer + "\n";
    return text.isEmpty() ? block : text + "\n\n" + block;
}

double rankBetween(double before, double after, bool hasBefore, bool hasAfter) {
    if (hasBefore && hasAfter)
        return (before + after) / 2;
    if (hasBefore)
        return before + 1;
    if (hasAfter)
        return after - 1;
    return 0;
}

}
