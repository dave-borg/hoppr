// hoppr — a Kanban board for GitHub issues that feeds tickets to Claude Code one at a time.

#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

#include "backend.h"
#include "config.h"
#include "github.h"
#include "log.h"
#include "remote.h"
#include "runners.h"
#include "dispatcher.h"
#include "theme.h"
#include "translator.h"

int main(int argc, char *argv[]) {
    // ssh runs Hoppr as its askpass helper to unlock a key: answer from the
    // keyring and exit, before anything needs a display.
    if (qEnvironmentVariableIsSet("HOPPR_ASKPASS")) {
        QCoreApplication helper(argc, argv);
        return Remote::askpass(argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString());
    }

    QGuiApplication app(argc, argv);
    app.setApplicationName("hoppr");
    app.setApplicationVersion("0.1.0");

    // Matches the window to hoppr.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon. The compiled-in copy covers
    // a run from build/, and needs qt6-svg's icon engine.
    app.setDesktopFileName("hoppr");

    // Everything logged from here on also goes to ~/.local/state/hoppr/hoppr.log.
    Log::install(qEnvironmentVariable("HOPPR_LOG", Log::defaultPath()));
    qCInfo(lcBoard).noquote() << "Hoppr" << app.applicationVersion() << "starting";
    app.setWindowIcon(QIcon::fromTheme("hoppr", QIcon(":/hoppr.svg")));

    QQuickStyle::setStyle("Material");

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    // HOPPR_CONFIG, HOPPR_GH and HOPPR_SSH point the app at another setup,
    // gh and ssh, for demos and screenshots that must not touch the user's own.
    Config config(qEnvironmentVariable("HOPPR_CONFIG"));
    GitHub github(qEnvironmentVariable("HOPPR_GH", "gh"));
    Backend backend(&config, &github);
    Remote remote(qEnvironmentVariable("HOPPR_SSH", "ssh"));
    Runners runners(&config, &remote);
    Dispatcher dispatcher(&config, &backend, &github, &remote);
    QObject::connect(&runners, &Runners::machinesChanged, &dispatcher, &Dispatcher::changed);
    QObject::connect(&runners, &Runners::machineRemoved, &backend, &Backend::reloadProjects);

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.rootContext()->setContextProperty("runners", &runners);
    engine.rootContext()->setContextProperty("dispatcher", &dispatcher);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;
    backend.refresh();

    // `omarchy agent look app` runs the app offscreen with these set, to see
    // the window without a display: size it to OMARCHY_LOOK_SIZE when given,
    // press the keys in OMARCHY_LOOK_KEYS through the window's Shortcuts,
    // save it once it has settled, and quit.
    if (const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT"); !shot.isEmpty()) {
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()); window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : engine.rootObjects().constFirst()->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [&engine, shot] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
                window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
