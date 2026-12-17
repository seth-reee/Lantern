#pragma once

#include <QAbstractListModel>
#include <QElapsedTimer>
#include <QHash>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQueue>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QTimer>
#include <QUrl>
#include <functional>

struct Host {
    QString ip;
    QString status = "Queued";
    QString hostname;
    QString latency;
    double latencyMs = -1.0;
    QString ports;
    QList<int> openPorts;
    QString detail;
    QString mac;
    quint32 address = 0;
};

class Scanner : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(bool running READ running NOTIFY changed)
    Q_PROPERTY(int completed READ completed NOTIFY changed)
    Q_PROPERTY(int total READ total NOTIFY changed)
    Q_PROPERTY(int alive READ alive NOTIFY changed)
    Q_PROPERTY(int silent READ silent NOTIFY changed)
    Q_PROPERTY(int errors READ errors NOTIFY changed)
    Q_PROPERTY(qint64 elapsedMs READ elapsedMs NOTIFY elapsedChanged)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(QString localRange READ localRange NOTIFY localRangeChanged)

public:
    static constexpr int MaxTargets = 65536;
    static constexpr int MaxConcurrentSockets = 256;

    enum Roles {
        Ip = Qt::UserRole + 1,
        Status,
        Hostname,
        Latency,
        Ports,
        Detail,
        Address,
        Mac,
        LatencyMs,
        OpenPorts
    };

    explicit Scanner(QObject *parent = nullptr);
    ~Scanner() override;

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : m_hosts.size();
    }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool running() const { return m_running; }
    int completed() const { return m_completed; }
    int total() const { return m_hosts.size(); }
    int alive() const { return m_alive; }
    int silent() const { return m_silent; }
    int errors() const { return m_errors; }
    qint64 elapsedMs() const { return m_running ? m_clock.elapsed() : m_elapsedMs; }
    QString message() const { return m_message; }
    QString localRange() const;

    static QString macFromArp(const QString &table, const QString &ip);
    static QHash<QString, QString> parseArpTable(const QString &table);
    static QList<quint32> parseRange(const QString &input, QString &error);
    static QString sanitizeCsvCell(const QString &value);

    Q_INVOKABLE QString refreshLocalRange();
    Q_INVOKABLE QString hostDetails(const QString &ip) const;
    Q_INVOKABLE void start(const QString &range, bool dns = true, bool ports = true,
                           int timeout = 800, int concurrency = 32);
    Q_INVOKABLE void stop();
    Q_INVOKABLE bool exportCsv(const QUrl &url);
    Q_INVOKABLE bool addToPortalview(const QString &ip, const QString &hostname);
    Q_INVOKABLE void copy(const QString &text);

signals:
    void changed();
    void elapsedChanged();
    void localRangeChanged();

private:
    struct PendingPortProbe {
        QPointer<QObject> job;
        QString ip;
        int port = 0;
        std::function<void(bool)> onDone;
    };

    void pump();
    void pumpSockets();
    void probe(int row);
    void finish(int row);
    void update(int row, const QList<int> &roles = {});
    void refreshArpCache(bool force = false);
    void backfillMacs();

    QElapsedTimer m_clock;
    QElapsedTimer m_arpTimer;
    QTimer m_tick;
    qint64 m_elapsedMs = 0;

    QList<Host> m_hosts;
    QSet<QObject *> m_jobs;
    QSet<int> m_dnsLookups;
    QSet<QProcess *> m_dyingProcesses;
    QQueue<PendingPortProbe> m_portQueue;

    QString m_pingPath;
    QProcessEnvironment m_pingEnv;
    QHash<QString, QString> m_localMacs;
    QHash<QString, QString> m_arpCache;

    int m_next = 0;
    int m_completed = 0;
    int m_alive = 0;
    int m_silent = 0;
    int m_errors = 0;
    int m_active = 0;
    int m_activeSockets = 0;
    int m_limit = 32;
    int m_timeout = 800;
    bool m_running = false;
    bool m_dns = true;
    bool m_ports = true;
    QString m_message;
};

class HostFilter : public QSortFilterProxyModel {
    Q_OBJECT

public:
    explicit HostFilter(QObject *parent = nullptr) : QSortFilterProxyModel(parent) {
        setDynamicSortFilter(true);
        setSortRole(Scanner::Address);
        sort(0);
    }

    Q_INVOKABLE void filter(const QString &text, const QString &status, bool hideDead = false) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        beginFilterChange();
        m_text = text;
        m_status = status;
        m_hideDead = hideDead;
        endFilterChange(Direction::Rows);
#else
        m_text = text;
        m_status = status;
        m_hideDead = hideDead;
        invalidateFilter();
#endif
    }

    Q_INVOKABLE void order(int column, bool descending) {
        const int roles[] = {
            Scanner::Address,
            Scanner::Status,
            Scanner::Hostname,
            Scanner::LatencyMs,
            Scanner::OpenPorts,
            Scanner::Mac
        };
        setSortRole(roles[qBound(0, column, 5)]);
        sort(0, descending ? Qt::DescendingOrder : Qt::AscendingOrder);
    }

protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private:
    QString m_text;
    QString m_status;
    bool m_hideDead = false;
};
