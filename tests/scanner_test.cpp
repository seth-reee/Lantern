#include <QFile>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>

#include "scanner.h"
#include "theme.h"

class ScannerTest : public QObject {
    Q_OBJECT

    QTemporaryDir fakeDir;
    QByteArray originalPath;

    void fakePing(const QByteArray &body) {
        QFile fake(fakeDir.filePath("ping"));
        QVERIFY(fake.open(QIODevice::WriteOnly | QIODevice::Truncate));
        fake.write("#!/bin/sh\n" + body);
        fake.close();
        QVERIFY(fake.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    }

private slots:
    void init() {
        originalPath = qgetenv("PATH");
        fakePing("echo '64 bytes: time=0.123 ms'\nexit 0\n");
        qputenv("PATH", fakeDir.path().toUtf8());
    }

    void cleanup() {
        qputenv("PATH", originalPath);
    }

    void portalviewHandoff() {
        Scanner scanner;
        QVERIFY(!scanner.addToPortalview("127.0.0.1", "Localhost"));
        QVERIFY(scanner.message().contains("Install Portalview"));

        QFile app(fakeDir.filePath("portalview"));
        QVERIFY(app.open(QIODevice::WriteOnly));
        app.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$0.args\"\n");
        app.close();
        QVERIFY(app.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

        QVERIFY(!scanner.addToPortalview("bad host", "Office"));
        QVERIFY(!scanner.addToPortalview("192.168.1.42", "bad\nname"));
        QVERIFY(!scanner.addToPortalview("192.168.1.42", "bad\tname"));
        QVERIFY(!scanner.addToPortalview("192.168.1.42", "--injected-flag"));
        QVERIFY(!scanner.addToPortalview("192.168.1.42", "-x"));
        QVERIFY(scanner.addToPortalview("192.168.1.42", "Office PC"));

        QFile args(fakeDir.filePath("portalview.args"));
        QTRY_VERIFY(args.exists() && args.size() > 0);
        QVERIFY(args.open(QIODevice::ReadOnly));
        QCOMPARE(args.readAll(), QByteArray("--add-host\n192.168.1.42\n--name\nOffice PC\n"));
    }

    void arpEntries() {
        const QString table =
            "IP address HW type Flags HW address Mask Device\n"
            "192.168.1.2 0x1 0x2 aa:bb:cc:dd:ee:ff * eth0\n"
            "192.168.1.3 0x1 0x0 00:00:00:00:00:00 * eth0\n"
            "192.168.1.4 0x1 0x2 invalid * eth0\n";
        QCOMPARE(Scanner::macFromArp(table, "192.168.1.2"), QString("AA:BB:CC:DD:EE:FF"));
        QVERIFY(Scanner::macFromArp(table, "192.168.1.3").isEmpty());
        QVERIFY(Scanner::macFromArp(table, "192.168.1.4").isEmpty());
        QVERIFY(Scanner::macFromArp(table, "192.168.1.20").isEmpty());

        const auto parsed = Scanner::parseArpTable(table);
        QCOMPARE(parsed.size(), 1);
        QCOMPARE(parsed.value("192.168.1.2"), QString("AA:BB:CC:DD:EE:FF"));
    }

    void elapsedTime() {
        fakePing("while :; do :; done\n");
        Scanner scanner;
        QSignalSpy elapsedSpy(&scanner, &Scanner::elapsedChanged);
        QCOMPARE(scanner.elapsedMs(), 0);

        scanner.start("127.0.0.1", false, false, 5000, 1);
        QTest::qWait(150);
        QVERIFY(scanner.elapsedMs() >= 100);
        QVERIFY(elapsedSpy.count() >= 1);

        scanner.stop();
        const auto stopped = scanner.elapsedMs();
        QTest::qWait(120);
        QCOMPARE(scanner.elapsedMs(), stopped);

        fakePing("echo 'time=0.123 ms'\nexit 0\n");
        scanner.start("127.0.0.1", false, false, 200, 1);
        QVERIFY(scanner.elapsedMs() < stopped);
        QTRY_VERIFY_WITH_TIMEOUT(!scanner.running(), 3000);
        const auto finished = scanner.elapsedMs();
        QTest::qWait(120);
        QCOMPARE(scanner.elapsedMs(), finished);
    }

    void ranges() {
        QString error;
        auto addresses = Scanner::parseRange("192.168.7.123/24", error);
        QCOMPARE(addresses.size(), 254);
        QCOMPARE(addresses.first(), quint32(0xc0a80701));
        QCOMPARE(Scanner::parseRange("10.0.0.0/31", error).size(), 2);
        QCOMPARE(Scanner::parseRange("255.255.255.255/32", error).size(), 1);
        QCOMPARE(Scanner::parseRange("127.0.0.1-127.0.0.3", error).size(), 3);
        for (auto bad : {"10.0.0.0/8", "1.2.3.4/33", "1.2.3.5-1.2.3.4", "localhost", "::1",
                         "1.2.3.4;echo bad"}) {
            QVERIFY(Scanner::parseRange(bad, error).isEmpty());
            QVERIFY(!error.isEmpty());
        }
    }

    void localRangeFormat() {
        Scanner scanner;
        const QString range = scanner.localRange();
        QVERIFY(range.endsWith("/24"));
        QString error;
        const auto addresses = Scanner::parseRange(range, error);
        QVERIFY(error.isEmpty());
        QCOMPARE(addresses.size(), 254);
    }

    void largeRanges() {
        QString error;
        const auto subnet = Scanner::parseRange("192.168.42.99/16", error);
        QVERIFY(error.isEmpty());
        QCOMPARE(subnet.size(), 65534);
        QCOMPARE(subnet.first(), quint32(0xc0a80001));
        QCOMPARE(subnet.last(), quint32(0xc0a8fffe));
        QVERIFY(subnet.contains(0xc0a80100));
        QVERIFY(subnet.contains(0xc0a800ff));

        const auto high = Scanner::parseRange("255.255.0.0/16", error);
        QCOMPARE(high.size(), 65534);
        QCOMPARE(high.last(), quint32(0xfffffffe));

        const auto full = Scanner::parseRange("255.255.0.0-255.255.255.255", error);
        QCOMPARE(full.size(), Scanner::MaxTargets);
        QCOMPARE(full.last(), quint32(0xffffffff));

        for (auto oversized : {"10.0.0.0/15", "0.0.0.0/0", "10.0.0.0-10.1.0.0"}) {
            QVERIFY(Scanner::parseRange(oversized, error).isEmpty());
            QVERIFY(error.contains("65,536"));
        }
    }

    void largeScanCancellation() {
        fakePing("while :; do :; done\n");
        Scanner scanner;
        HostFilter filter;
        filter.setSourceModel(&scanner);
        scanner.start("127.42.0.0/16", false, false, 5000, 2);
        QVERIFY(scanner.running());
        QCOMPARE(scanner.total(), 65534);
        QCOMPARE(filter.rowCount(), 65534);

        QSignalSpy updates(&scanner, &QAbstractItemModel::dataChanged);
        scanner.stop();
        QVERIFY(!scanner.running());
        QCOMPARE(scanner.completed(), 0);
        QCOMPARE(updates.size(), 1);
        for (int i = 0; i < scanner.total(); ++i)
            QCOMPARE(scanner.data(scanner.index(i), Scanner::Status).toString(), QString("Cancelled"));

        filter.filter("127.42.255.254", "Cancelled");
        QCOMPARE(filter.rowCount(), 1);

        fakePing("echo 'time=0.123 ms'\nexit 0\n");
        scanner.start("127.0.0.1", false, false, 200, 1);
        QTRY_VERIFY_WITH_TIMEOUT(!scanner.running(), 3000);
        QCOMPARE(scanner.alive(), 1);
        QCOMPARE(scanner.total(), 1);
    }

    void scanLifecycle() {
        Scanner scanner;
        scanner.start("127.0.0.1", true, false, 300, 1);
        QTRY_VERIFY_WITH_TIMEOUT(!scanner.running(), 5000);
        QCOMPARE(scanner.completed(), 1);
        QCOMPARE(scanner.alive(), 1);
        QCOMPARE(scanner.data(scanner.index(0), Scanner::Status).toString(), QString("Live"));
        QVERIFY(scanner.hostDetails("127.0.0.1").contains("127.0.0.1"));
        QVERIFY(scanner.hostDetails("127.0.0.1").contains("Live"));

        QTemporaryDir dir;
        QVERIFY(scanner.exportCsv(QUrl::fromLocalFile(dir.filePath("hosts.csv"))));
        QFile csv(dir.filePath("hosts.csv"));
        QVERIFY(csv.open(QIODevice::ReadOnly));
        QVERIFY(csv.readAll().contains("\"127.0.0.1\",\"Live\""));

        scanner.start("127.0.0.1-127.0.0.10", true, true, 200, 2);
        scanner.stop();
        QVERIFY(!scanner.running());
        QCOMPARE(scanner.data(scanner.index(9), Scanner::Status).toString(), QString("Cancelled"));

        scanner.start("127.0.0.1", false, false, 200, 1);
        QTRY_VERIFY_WITH_TIMEOUT(!scanner.running(), 3000);
        QCOMPARE(scanner.alive(), 1);
    }

    void tcpWithoutPing() {
        fakePing("exit 1\n");
        QTcpServer server;
        int boundPort = 0;
        for (int candidate : {8080, 8000, 8443, 5900, 3389, 5432}) {
            if (server.listen(QHostAddress::LocalHost, quint16(candidate))) {
                boundPort = candidate;
                break;
            }
        }
        if (boundPort == 0)
            QSKIP(qPrintable("Loopback networking unavailable: " + server.errorString()));

        Scanner scanner;
        scanner.start("127.0.0.1", false, true, 200, 1);
        QTRY_VERIFY_WITH_TIMEOUT(!scanner.running(), 3000);
        QCOMPARE(scanner.alive(), 1);
        QVERIFY(scanner.data(scanner.index(0), Scanner::Ports)
                    .toString()
                    .contains(QString::number(boundPort)));
    }

    void silentAndErrors() {
        fakePing("exit 1\n");
        Scanner scanner;
        scanner.start("127.0.0.1", false, false, 200, 1);
        QTRY_VERIFY_WITH_TIMEOUT(!scanner.running(), 3000);
        QCOMPARE(scanner.silent(), 1);
        QCOMPARE(scanner.errors(), 0);

        fakePing("echo 'permission denied' >&2\nexit 2\n");
        scanner.start("127.0.0.1", false, false, 200, 1);
        QTRY_VERIFY_WITH_TIMEOUT(!scanner.running(), 3000);
        QCOMPARE(scanner.silent(), 0);
        QCOMPARE(scanner.errors(), 1);
        QCOMPARE(scanner.data(scanner.index(0), Scanner::Status).toString(), QString("Error"));

        // Watchdog kills hung ping process and marks host as Error.
        fakePing("while :; do :; done\n");
        scanner.start("127.0.0.1", false, false, 200, 1);
        QTRY_VERIFY_WITH_TIMEOUT(!scanner.running(), 3000);
        QCOMPARE(scanner.errors(), 1);
        QCOMPARE(scanner.data(scanner.index(0), Scanner::Status).toString(), QString("Error"));
        QVERIFY(!scanner.data(scanner.index(0), Scanner::Detail).toString().isEmpty());
    }

    void filteringAndHideDead() {
        fakePing(
            "case \"$6\" in\n"
            "  127.0.0.1) echo 'time=1.0 ms'; exit 0 ;;\n"
            "  127.0.0.2) exit 1 ;;\n"
            "  127.0.0.3) echo 'err' >&2; exit 2 ;;\n"
            "esac\n");
        Scanner scanner;
        scanner.start("127.0.0.1-127.0.0.3", false, false, 200, 3);
        QTRY_VERIFY_WITH_TIMEOUT(!scanner.running(), 3000);
        QCOMPARE(scanner.alive(), 1);
        QCOMPARE(scanner.silent(), 1);
        QCOMPARE(scanner.errors(), 1);

        HostFilter filter;
        filter.setSourceModel(&scanner);
        QCOMPARE(filter.rowCount(), 3);

        filter.filter("", "", true);
        QCOMPARE(filter.rowCount(), 2);

        filter.filter("127.0.0.1", "Live", true);
        QCOMPARE(filter.rowCount(), 1);

        filter.filter("", "No reply", true);
        QCOMPARE(filter.rowCount(), 0);

        filter.filter("", "No reply", false);
        QCOMPARE(filter.rowCount(), 1);
    }

    void numericSorting() {
        fakePing(
            "case \"$6\" in\n"
            "  127.0.0.1) echo 'time=12.4 ms'; exit 0 ;;\n"
            "  127.0.0.2) echo 'time=2.1 ms'; exit 0 ;;\n"
            "  127.0.0.3) echo 'time<0.1 ms'; exit 0 ;;\n"
            "  127.0.0.4) exit 1 ;;\n"
            "esac\n");
        Scanner scanner;
        scanner.start("127.0.0.1-127.0.0.4", false, false, 200, 4);
        QTRY_VERIFY_WITH_TIMEOUT(!scanner.running(), 3000);

        HostFilter filter;
        filter.setSourceModel(&scanner);

        // Sort ascending by Ping (column 3): <0.1, 2.1, 12.4, blank last.
        filter.order(3, false);
        QCOMPARE(filter.data(filter.index(0, 0), Scanner::Ip).toString(), QString("127.0.0.3"));
        QCOMPARE(filter.data(filter.index(1, 0), Scanner::Ip).toString(), QString("127.0.0.2"));
        QCOMPARE(filter.data(filter.index(2, 0), Scanner::Ip).toString(), QString("127.0.0.1"));
        QCOMPARE(filter.data(filter.index(3, 0), Scanner::Ip).toString(), QString("127.0.0.4"));

        // Sort descending by Ping (column 3): 12.4, 2.1, <0.1, blank still last.
        filter.order(3, true);
        QCOMPARE(filter.data(filter.index(0, 0), Scanner::Ip).toString(), QString("127.0.0.1"));
        QCOMPARE(filter.data(filter.index(1, 0), Scanner::Ip).toString(), QString("127.0.0.2"));
        QCOMPARE(filter.data(filter.index(2, 0), Scanner::Ip).toString(), QString("127.0.0.3"));
        QCOMPARE(filter.data(filter.index(3, 0), Scanner::Ip).toString(), QString("127.0.0.4"));

        // Sort descending by IP (column 0).
        filter.order(0, true);
        QCOMPARE(filter.data(filter.index(0, 0), Scanner::Ip).toString(), QString("127.0.0.4"));
        QCOMPARE(filter.data(filter.index(3, 0), Scanner::Ip).toString(), QString("127.0.0.1"));
    }

    void csvExportSecurityAndErrors() {
        QCOMPARE(Scanner::sanitizeCsvCell("=cmd|' /C calc'!A0"), QString("\"'=cmd|' /C calc'!A0\""));
        QCOMPARE(Scanner::sanitizeCsvCell("+1+1"), QString("\"'+1+1\""));
        QCOMPARE(Scanner::sanitizeCsvCell("-2+3"), QString("\"'-2+3\""));
        QCOMPARE(Scanner::sanitizeCsvCell("@SUM(A1)"), QString("\"'@SUM(A1)\""));
        QCOMPARE(Scanner::sanitizeCsvCell("\tlead"), QString("\"'\tlead\""));
        QCOMPARE(Scanner::sanitizeCsvCell("hello \"world\""), QString("\"hello \"\"world\"\"\""));
        QCOMPARE(Scanner::sanitizeCsvCell("192.168.1.1"), QString("\"192.168.1.1\""));

        Scanner scanner;
        QVERIFY(!scanner.exportCsv(QUrl("https://example.com/hosts.csv")));
        QVERIFY(scanner.message().contains("local file"));

        QVERIFY(!scanner.exportCsv(QUrl::fromLocalFile("/nonexistent/dir/hosts.csv")));
        QVERIFY(scanner.message().contains("Cannot open export file"));
    }

    void themeReloadAndFallback() {
        QTemporaryDir dir;
        const QString themeFile = dir.filePath("colors.toml");

        // Missing file uses fallback palette.
        Theme theme(themeFile);
        QCOMPARE(theme.colors().value("background").toString(), QString("#121212"));
        QCOMPARE(theme.colors().value("accent").toString(), QString("#e68e0d"));

        // Creating colors.toml triggers live reload via QFileSystemWatcher.
        QSignalSpy spy(&theme, &Theme::changed);
        QFile file(themeFile);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(
            "background = \"#101112\"\n"
            "accent = '#abcdef' # trailing comment\n"
            "color0 = #223344\n");
        file.close();

        QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 2000);
        QCOMPARE(theme.colors().value("background").toString(), QString("#101112"));
        QCOMPARE(theme.colors().value("accent").toString(), QString("#abcdef"));
        QCOMPARE(theme.colors().value("color0").toString(), QString("#223344"));

        // Empty XDG_STATE_HOME must fall back to ~/.local/state.
        const QByteArray oldXdg = qgetenv("XDG_STATE_HOME");
        qputenv("XDG_STATE_HOME", "");
        Theme defaultTheme;
        QVERIFY(defaultTheme.themeFilePath().startsWith(QDir::homePath() + "/.local/state/"));
        if (oldXdg.isNull())
            qunsetenv("XDG_STATE_HOME");
        else
            qputenv("XDG_STATE_HOME", oldXdg);
    }
};

QTEST_GUILESS_MAIN(ScannerTest)
#include "scanner_test.moc"
