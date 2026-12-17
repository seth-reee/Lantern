#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QFile>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>

#include "scanner.h"
#include "theme.h"

namespace {

QString loadLicenseText() {
    QFile file(":/LICENSE");
    if (file.open(QIODevice::ReadOnly))
        return QString::fromUtf8(file.readAll());
    return QStringLiteral("MIT License · Copyright (c) 2026 seth-reee");
}

} // namespace

int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    app.setApplicationName("Lantern");
    app.setOrganizationName("Lantern");
    app.setApplicationVersion(LANTERN_VERSION);
    app.setWindowIcon(QIcon(":/Lantern.png"));
    app.setDesktopFileName("lantern");

    QCommandLineParser parser;
    parser.setApplicationDescription("A lightweight network IP scanner for Omarchy.");
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption smokeOption("smoke-test", "Launch offscreen and exit after rendering.");
    QCommandLineOption screenshotOption(
        "screenshot", "Save a window screenshot to <path> during --smoke-test.", "path");
    parser.addOption(smokeOption);
    parser.addOption(screenshotOption);
    parser.process(app);

    QQuickStyle::setStyle("Basic");

    Theme theme;
    Scanner scanner;
    HostFilter hosts;
    hosts.setSourceModel(&scanner);

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("scanner", &scanner);
    engine.rootContext()->setContextProperty("hosts", &hosts);
    engine.rootContext()->setContextProperty("licenseText", loadLicenseText());
    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed, &app,
        []() { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.loadFromModule("Lantern", "Main");

    if (parser.isSet(smokeOption)) {
        const QString screenshotPath = parser.isSet(screenshotOption)
                                           ? parser.value(screenshotOption)
                                           : qEnvironmentVariable("LANTERN_SCREENSHOT");
        QTimer::singleShot(700, &app, [&engine, &app, screenshotPath]() {
            if (!screenshotPath.isEmpty()) {
                if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0)))
                    window->grabWindow().save(screenshotPath);
            }
            app.quit();
        });
    }

    return app.exec();
}
