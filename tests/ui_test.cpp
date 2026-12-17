#include <QFile>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest>

#include "scanner.h"
#include "theme.h"

class UiTest : public QObject {
    Q_OBJECT

private slots:
    void populatedWindow() {
        QQuickStyle::setStyle("Basic");
        QTemporaryDir dir;
        QFile ping(dir.filePath("ping"));
        QVERIFY(ping.open(QIODevice::WriteOnly));
        ping.write("#!/bin/sh\necho 'time=0.123 ms'\nexit 0\n");
        ping.close();
        QVERIFY(ping.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

        const auto path = qgetenv("PATH");
        qputenv("PATH", dir.path().toUtf8());
        Scanner scanner;
        scanner.start("127.0.0.1-127.0.0.3", false, false, 200, 1);
        QTRY_VERIFY_WITH_TIMEOUT(!scanner.running(), 3000);
        qputenv("PATH", path);
        QCOMPARE(scanner.alive(), 3);

        QFile licenseFile(":/LICENSE");
        QVERIFY(licenseFile.open(QIODevice::ReadOnly));
        const QString licenseText = QString::fromUtf8(licenseFile.readAll());
        QVERIFY(licenseText.contains("MIT License"));

        Theme theme(dir.filePath("colors.toml"));
        HostFilter hosts;
        hosts.setSourceModel(&scanner);
        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &e : errors)
                warnings.append(e.toString());
        });
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("scanner", &scanner);
        engine.rootContext()->setContextProperty("hosts", &hosts);
        engine.rootContext()->setContextProperty("licenseText", licenseText);
        engine.loadFromModule("Lantern", "Main");

        QVERIFY2(!engine.rootObjects().isEmpty(), qPrintable(warnings.join('\n')));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        auto *results = window->findChild<QObject *>("results");
        QVERIFY(results);
        QTRY_COMPARE(results->property("count").toInt(), 3);
        QTest::qWait(150);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));

        auto *timer = window->findChild<QObject *>("scanTimer");
        QVERIFY(timer);
        QVERIFY(timer->property("text").toString().startsWith("Scanned in: "));

        // About dialog opens cleanly with bundled MIT license text.
        auto *about = window->findChild<QObject *>("aboutDialog");
        QVERIFY(about);
        QVERIFY(QMetaObject::invokeMethod(about, "open"));
        QTest::qWait(100);
        QVERIFY(about->property("visible").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QVERIFY(QMetaObject::invokeMethod(about, "close"));
        QTest::qWait(250);

        // Right-click opens shared context menu anchored near click coordinates (not (0, 0)).
        auto *listItem = qobject_cast<QQuickItem *>(results);
        QVERIFY(listItem);
        const QPoint clickPos = listItem->mapToScene(QPointF(120, 20)).toPoint();
        QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, clickPos);

        auto *menu = window->findChild<QObject *>("hostContextMenu");
        QVERIFY(menu);
        QTRY_VERIFY(menu->property("visible").toBool());
        QVERIFY(menu->property("width").toReal() >= 220);
        QVERIFY2(menu->property("x").toReal() >= 50 && menu->property("y").toReal() >= 100,
                 qPrintable(QString("Menu opened at (%1, %2) instead of near click (%3, %4)")
                                .arg(menu->property("x").toReal())
                                .arg(menu->property("y").toReal())
                                .arg(clickPos.x())
                                .arg(clickPos.y())));

        auto *copy = menu->findChild<QQuickItem *>("copyIpAction");
        QVERIFY(copy);
        QVERIFY(copy->height() >= 36);
        QTest::qWait(200);
        menu->setProperty("currentIndex", -1);
        QTest::keyClick(copy->window(), Qt::Key_Down);
        QTest::keyClick(copy->window(), Qt::Key_Down);
        QTRY_VERIFY(copy->property("highlighted").toBool());

        auto *label = copy->property("contentItem").value<QObject *>();
        QVERIFY(label);
        QCOMPARE(label->property("color").value<QColor>(),
                 QColor(theme.colors()["foreground"].toString()));
        auto *background = copy->property("background").value<QObject *>();
        QVERIFY(background);
        QCOMPARE(background->property("color").value<QColor>(),
                 QColor(theme.colors()["selection"].toString()));

        QVERIFY(window->grabWindow().save(dir.filePath("menu-preview.png")));
        QVERIFY(QMetaObject::invokeMethod(menu, "close"));

        // Filter & hideDead work cleanly.
        hosts.filter("nothing-matches", "");
        QTRY_COMPARE(results->property("count").toInt(), 0);
        hosts.filter("127.0.0.2", "Live");
        QTRY_COMPARE(results->property("count").toInt(), 1);

        // Escape closes open About dialog before stopping an active scan.
        QVERIFY(ping.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ping.write("#!/bin/sh\nwhile :; do :; done\n");
        ping.close();
        qputenv("PATH", dir.path().toUtf8());
        scanner.start("127.42.0.0/16", false, false, 5000, 1);
        qputenv("PATH", path);
        QVERIFY(scanner.running());
        QCOMPARE(scanner.total(), 65534);

        QVERIFY(QMetaObject::invokeMethod(about, "open"));
        QTRY_VERIFY(about->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!about->property("visible").toBool());
        QVERIFY(scanner.running());

        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!scanner.running());

        hosts.filter("", "");
        QTRY_COMPARE(results->property("count").toInt(), 65534);
        hosts.filter("127.42.255.254", "Cancelled");
        QTRY_COMPARE(results->property("count").toInt(), 1);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }
};

QTEST_MAIN(UiTest)
#include "ui_test.moc"
