#include "scanner.h"

#include <QClipboard>
#include <QFile>
#include <QGuiApplication>
#include <QHostAddress>
#include <QHostInfo>
#include <QNetworkInterface>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTextStream>
#include <QTimer>
#include <algorithm>
#include <memory>

namespace {

bool isVirtualInterface(const QString &name) {
    static const QStringList prefixes = {
        "docker", "virbr", "veth", "br-", "podman", "cni", "flannel", "kube", "tun", "tap"
    };
    for (const QString &prefix : prefixes) {
        if (name.startsWith(prefix))
            return true;
    }
    return false;
}

bool isLinkLocalIpv4(quint32 address) {
    return (address & 0xffff0000u) == 0xa9fe0000u;
}

QString formatHostDetails(const Host &h) {
    const QStringList fields = {h.ip, h.status, h.hostname, h.mac, h.latency, h.ports, h.detail};
    QStringList nonEmpty;
    nonEmpty.reserve(fields.size());
    for (const QString &field : fields) {
        if (!field.isEmpty())
            nonEmpty.append(field);
    }
    return nonEmpty.join(QStringLiteral(" · "));
}

} // namespace

Scanner::Scanner(QObject *parent) : QAbstractListModel(parent) {
    m_tick.setInterval(100);
    connect(&m_tick, &QTimer::timeout, this, &Scanner::elapsedChanged);
}

Scanner::~Scanner() {
    stop();
    // Wait briefly for any killed processes during application shutdown.
    const auto remaining = m_dyingProcesses;
    m_dyingProcesses.clear();
    for (QProcess *process : remaining) {
        process->disconnect();
        if (process->state() != QProcess::NotRunning) {
            process->kill();
            process->waitForFinished(50);
        }
        delete process;
    }
}

QHash<int, QByteArray> Scanner::roleNames() const {
    return {
        {Ip, "ip"},
        {Status, "status"},
        {Hostname, "hostname"},
        {Latency, "latency"},
        {Ports, "ports"},
        {Detail, "detail"},
        {Address, "address"},
        {Mac, "mac"},
        {LatencyMs, "latencyMs"},
        {OpenPorts, "openPorts"}
    };
}

QVariant Scanner::data(const QModelIndex &idx, int role) const {
    if (!idx.isValid() || idx.row() < 0 || idx.row() >= m_hosts.size())
        return {};
    const auto &h = m_hosts[idx.row()];
    switch (role) {
    case Ip: return h.ip;
    case Status: return h.status;
    case Hostname: return h.hostname;
    case Latency: return h.latency;
    case Ports: return h.ports;
    case Detail: return h.detail;
    case Address: return h.address;
    case Mac: return h.mac;
    case LatencyMs: return h.latencyMs;
    case OpenPorts: return QVariant::fromValue(h.openPorts);
    }
    return {};
}

QHash<QString, QString> Scanner::parseArpTable(const QString &table) {
    static const QRegularExpression macPattern("^([0-9A-F]{2}:){5}[0-9A-F]{2}$");
    QHash<QString, QString> entries;
    for (const QString &line : table.split('\n')) {
        const QStringList fields = line.simplified().split(' ');
        if (fields.size() < 6)
            continue;
        bool ok = false;
        const int flags = fields[2].toInt(&ok, 16);
        const QString mac = fields[3].toUpper();
        if (ok && (flags & 2) && mac != "00:00:00:00:00:00" && macPattern.match(mac).hasMatch())
            entries.insert(fields[0], mac);
    }
    return entries;
}

QString Scanner::macFromArp(const QString &table, const QString &ip) {
    return parseArpTable(table).value(ip);
}

QString Scanner::localRange() const {
    QString fallback;
    for (const auto &iface : QNetworkInterface::allInterfaces()) {
        const auto flags = iface.flags();
        if (!(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning) ||
            (flags & QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const auto &entry : iface.addressEntries()) {
            if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol)
                continue;
            const quint32 ipv4 = entry.ip().toIPv4Address();
            if (isLinkLocalIpv4(ipv4))
                continue;
            // Default to a manageable /24 even on larger routed networks.
            const QString candidate = QHostAddress(ipv4 & 0xffffff00u).toString() + "/24";
            if (!isVirtualInterface(iface.name()))
                return candidate;
            if (fallback.isEmpty())
                fallback = candidate;
        }
    }
    return fallback.isEmpty() ? QStringLiteral("192.168.1.0/24") : fallback;
}

QString Scanner::refreshLocalRange() {
    emit localRangeChanged();
    return localRange();
}

QString Scanner::hostDetails(const QString &ip) const {
    if (ip.isEmpty() || m_hosts.isEmpty())
        return {};
    QHostAddress addr;
    if (addr.setAddress(ip) && addr.protocol() == QAbstractSocket::IPv4Protocol) {
        const quint32 target = addr.toIPv4Address();
        const quint32 first = m_hosts.first().address;
        const quint32 last = m_hosts.last().address;
        if (target >= first && target <= last) {
            const qsizetype row = qsizetype(target - first);
            if (row < m_hosts.size() && m_hosts[row].address == target)
                return formatHostDetails(m_hosts[row]);
        }
    }
    for (const auto &h : m_hosts) {
        if (h.ip == ip)
            return formatHostDetails(h);
    }
    return {};
}

QList<quint32> Scanner::parseRange(const QString &input, QString &error) {
    error.clear();
    const QString s = input.trimmed();
    quint32 first = 0;
    quint32 last = 0;

    auto parse = [](const QString &text, quint32 &out) {
        QHostAddress a;
        if (!a.setAddress(text.trimmed()) || a.protocol() != QAbstractSocket::IPv4Protocol)
            return false;
        out = a.toIPv4Address();
        return true;
    };

    if (s.contains('/')) {
        const QStringList parts = s.split('/');
        bool ok = false;
        const int prefix = parts.size() == 2 ? parts[1].toInt(&ok) : -1;
        if (parts.size() != 2 || !ok || prefix < 0 || prefix > 32 || !parse(parts[0], first)) {
            error = "Enter a valid IPv4 CIDR, for example 192.168.1.0/24.";
        } else {
            const quint32 mask = prefix == 0 ? 0u : (0xffffffffu << (32 - prefix));
            first &= mask;
            last = first | ~mask;
            if (prefix < 31) {
                ++first;
                --last;
            }
        }
    } else if (s.contains('-')) {
        const QStringList parts = s.split('-');
        if (parts.size() != 2 || !parse(parts[0], first) || !parse(parts[1], last) || first > last)
            error = "Enter an ascending range: 192.168.1.1-192.168.1.254.";
    } else if (!parse(s, first)) {
        error = "Enter an IPv4 address, range, or CIDR.";
    } else {
        last = first;
    }

    if (!error.isEmpty())
        return {};
    if (quint64(last) - first + 1 > MaxTargets) {
        error = "Choose a range of at most 65,536 addresses (a /16 subnet or smaller).";
        return {};
    }

    QList<quint32> result;
    result.reserve(qsizetype(quint64(last) - first + 1));
    for (quint64 n = first; n <= last; ++n)
        result.append(quint32(n));
    return result;
}

void Scanner::update(int row, const QList<int> &roles) {
    emit dataChanged(index(row), index(row), roles);
}

void Scanner::refreshArpCache(bool force) {
    if (!force && m_arpTimer.isValid() && m_arpTimer.elapsed() < 250)
        return;
    QFile arp("/proc/net/arp");
    if (arp.open(QIODevice::ReadOnly))
        m_arpCache = parseArpTable(QString::fromUtf8(arp.readAll()));
    m_arpTimer.restart();
}

void Scanner::backfillMacs() {
    refreshArpCache(true);
    int firstChanged = -1;
    int lastChanged = -1;
    for (int i = 0; i < m_hosts.size(); ++i) {
        if (!m_hosts[i].mac.isEmpty())
            continue;
        const QString mac = m_arpCache.value(m_hosts[i].ip);
        if (!mac.isEmpty()) {
            m_hosts[i].mac = mac;
            if (firstChanged < 0)
                firstChanged = i;
            lastChanged = i;
        }
    }
    if (firstChanged >= 0)
        emit dataChanged(index(firstChanged), index(lastChanged), {Mac});
}

void Scanner::start(const QString &range, bool dns, bool ports, int timeout, int concurrency) {
    if (m_running)
        return;

    QString error;
    const auto addresses = parseRange(range, error);
    if (!error.isEmpty()) {
        m_message = error;
        emit changed();
        return;
    }

    m_pingPath = QStandardPaths::findExecutable("ping");
    if (m_pingPath.isEmpty()) {
        m_message = "Install iputils: the ping executable is required.";
        emit changed();
        return;
    }

    m_pingEnv = QProcessEnvironment::systemEnvironment();
    m_pingEnv.insert("LC_ALL", "C");

    // Snapshot local interface MAC addresses once per scan.
    m_localMacs.clear();
    for (const auto &iface : QNetworkInterface::allInterfaces()) {
        if (iface.flags() & QNetworkInterface::IsLoopBack)
            continue;
        const QString mac = iface.hardwareAddress().toUpper();
        if (mac.isEmpty())
            continue;
        for (const auto &entry : iface.addressEntries()) {
            if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol)
                m_localMacs.insert(entry.ip().toString(), mac);
        }
    }
    m_arpCache.clear();
    m_arpTimer.invalidate();

    beginResetModel();
    m_hosts.clear();
    m_hosts.reserve(addresses.size());
    for (quint32 a : addresses) {
        Host h;
        h.address = a;
        h.ip = QHostAddress(a).toString();
        m_hosts.append(h);
    }
    endResetModel();

    m_dns = dns;
    m_ports = ports;
    m_timeout = qBound(200, timeout, 5000);
    m_limit = qBound(1, concurrency, 64);
    m_next = 0;
    m_completed = 0;
    m_alive = 0;
    m_silent = 0;
    m_errors = 0;
    m_active = 0;
    m_activeSockets = 0;
    m_portQueue.clear();
    m_clock.start();
    m_elapsedMs = 0;
    m_running = true;
    m_tick.start();
    m_message = "Scanning…";
    emit elapsedChanged();
    emit changed();
    pump();
}

void Scanner::pump() {
    while (m_running && m_active < m_limit && m_next < m_hosts.size()) {
        ++m_active;
        probe(m_next++);
    }
    if (m_running && m_completed == m_hosts.size()) {
        backfillMacs();
        m_elapsedMs = m_clock.elapsed();
        m_running = false;
        m_tick.stop();
        m_message = "Scan complete";
        emit elapsedChanged();
        emit changed();
    }
}

void Scanner::pumpSockets() {
    while (m_running && m_activeSockets < MaxConcurrentSockets && !m_portQueue.isEmpty()) {
        PendingPortProbe req = m_portQueue.dequeue();
        if (!req.job)
            continue;

        ++m_activeSockets;
        auto *socket = new QTcpSocket(req.job);
        auto *timer = new QTimer(socket);
        timer->setSingleShot(true);
        auto ended = std::make_shared<bool>(false);
        auto onDone = std::move(req.onDone);

        auto finishSocket = [this, socket, timer, ended, onDone](bool open) {
            if (*ended)
                return;
            *ended = true;
            timer->stop();
            socket->abort();
            socket->deleteLater();
            if (m_activeSockets > 0)
                --m_activeSockets;
            onDone(open);
            pumpSockets();
        };

        connect(socket, &QTcpSocket::connected, req.job, [finishSocket]() {
            finishSocket(true);
        });
        connect(socket, &QTcpSocket::errorOccurred, req.job,
                [finishSocket](QAbstractSocket::SocketError) {
                    finishSocket(false);
                });
        connect(timer, &QTimer::timeout, req.job, [finishSocket]() {
            finishSocket(false);
        });
        timer->start(m_timeout);
        socket->connectToHost(req.ip, req.port);
    }
}

void Scanner::probe(int row) {
    auto *job = new QObject(this);
    m_jobs.insert(job);
    auto &host = m_hosts[row];
    host.status = "Scanning";
    update(row, {Status});

    struct State {
        int pending = 1;
        bool live = false;
        QList<int> open;
    };
    auto state = std::make_shared<State>();

    auto complete = [this, row, job, state]() {
        if (--state->pending)
            return;

        auto &h = m_hosts[row];
        h.status = state->live ? "Live" : "No reply";
        std::sort(state->open.begin(), state->open.end());
        h.openPorts = state->open;
        QStringList portStrings;
        portStrings.reserve(state->open.size());
        for (int port : state->open)
            portStrings.append(QString::number(port));
        h.ports = portStrings.join(", ");
        if (h.ports.isEmpty())
            h.ports = m_ports ? "None detected" : "Not checked";

        auto done = [this, row, job]() {
            m_jobs.remove(job);
            job->deleteLater();
            finish(row);
        };

        if (m_dns && state->live) {
            auto *timer = new QTimer(job);
            timer->setSingleShot(true);
            auto lookupId = std::make_shared<int>(-1);
            const int lookup = QHostInfo::lookupHost(
                h.ip, job, [this, row, timer, lookupId, done](const QHostInfo &info) {
                    if (*lookupId >= 0)
                        m_dnsLookups.remove(*lookupId);
                    if (!timer->isActive())
                        return;
                    timer->stop();
                    if (info.error() == QHostInfo::NoError &&
                        info.hostName() != m_hosts[row].ip) {
                        m_hosts[row].hostname = info.hostName();
                    }
                    done();
                });
            *lookupId = lookup;
            m_dnsLookups.insert(lookup);
            connect(timer, &QTimer::timeout, job, [this, lookup, done]() {
                m_dnsLookups.remove(lookup);
                QHostInfo::abortHostLookup(lookup);
                done();
            });
            timer->start(2000);
        } else {
            done();
        }
    };

    auto *process = new QProcess(job);
    process->setProcessEnvironment(m_pingEnv);
    auto *watchdog = new QTimer(process);
    watchdog->setSingleShot(true);
    connect(watchdog, &QTimer::timeout, process, [process]() {
        process->kill();
    });
    connect(process, &QProcess::errorOccurred, job,
            [this, row, process, watchdog, complete](QProcess::ProcessError e) {
                if (e == QProcess::FailedToStart) {
                    watchdog->stop();
                    m_hosts[row].detail = process->errorString();
                    complete();
                }
            });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), job,
            [this, row, process, watchdog, state, complete](int code, QProcess::ExitStatus status) {
                watchdog->stop();
                const QString out = QString::fromUtf8(process->readAllStandardOutput());
                const QString err = QString::fromUtf8(process->readAllStandardError()).trimmed();
                if (code == 0 && status == QProcess::NormalExit) {
                    state->live = true;
                    static const QRegularExpression latencyPattern("time([=<])([0-9.]+)");
                    const auto m = latencyPattern.match(out);
                    if (m.hasMatch()) {
                        const bool lessThan = m.captured(1) == "<";
                        m_hosts[row].latency = (lessThan ? "<" : "") + m.captured(2) + " ms";
                        bool ok = false;
                        const double value = m.captured(2).toDouble(&ok);
                        if (ok)
                            m_hosts[row].latencyMs = lessThan ? std::max(0.0, value - 0.0001) : value;
                    }
                } else if (status != QProcess::NormalExit || code != 1) {
                    m_hosts[row].detail = err.isEmpty()
                                              ? "Ping failed or exceeded its deadline"
                                              : err;
                }
                complete();
            });

    process->start(m_pingPath,
                   {"-n", "-c", "1", "-W", QString::number(m_timeout / 1000.0, 'f', 3), host.ip});
    watchdog->start(m_timeout + 500);

    if (m_ports) {
        static const QList<int> ports = {
            21,   22,   23,   25,   53,   80,   110,  139,  143,  443,  445, 587,
            631,  993,  995,  1433, 3306, 3389, 5432, 5900, 8000, 8080, 8443
        };
        state->pending += ports.size();
        for (int port : ports) {
            m_portQueue.enqueue(PendingPortProbe{
                job,
                host.ip,
                port,
                [state, port, complete](bool open) {
                    if (open) {
                        state->live = true;
                        state->open.append(port);
                    }
                    complete();
                }
            });
        }
        pumpSockets();
    }
}

void Scanner::finish(int row) {
    auto &host = m_hosts[row];
    const QString localMac = m_localMacs.value(host.ip);
    if (!localMac.isEmpty()) {
        host.mac = localMac;
    } else {
        refreshArpCache();
        host.mac = m_arpCache.value(host.ip);
    }

    --m_active;
    ++m_completed;
    if (host.status == "Live") {
        ++m_alive;
    } else if (!host.detail.isEmpty()) {
        host.status = "Error";
        ++m_errors;
    } else {
        ++m_silent;
    }

    update(row, {Status, Hostname, Latency, LatencyMs, Ports, OpenPorts, Detail, Mac});
    emit changed();
    pump();
}

void Scanner::stop() {
    if (!m_running)
        return;

    m_elapsedMs = m_clock.elapsed();
    m_tick.stop();
    m_running = false;
    m_portQueue.clear();
    m_activeSockets = 0;

    for (int lookup : std::as_const(m_dnsLookups))
        QHostInfo::abortHostLookup(lookup);
    m_dnsLookups.clear();

    for (QObject *job : std::as_const(m_jobs)) {
        // Disconnect callbacks before killing probes; preserve completed results.
        for (QObject *child : job->findChildren<QObject *>())
            child->disconnect();
        job->disconnect();
        for (QProcess *process : job->findChildren<QProcess *>()) {
            if (process->state() != QProcess::NotRunning) {
                // Detach running processes so stop() never blocks the GUI thread.
                process->setParent(nullptr);
                m_dyingProcesses.insert(process);
                connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
                        [this, process]() {
                            m_dyingProcesses.remove(process);
                            process->deleteLater();
                        });
                process->kill();
            }
        }
        delete job;
    }
    m_jobs.clear();
    m_active = 0;

    int firstCancelled = -1;
    int lastCancelled = -1;
    for (int i = 0; i < m_hosts.size(); ++i) {
        if (m_hosts[i].status == "Queued" || m_hosts[i].status == "Scanning") {
            m_hosts[i].status = "Cancelled";
            if (firstCancelled < 0)
                firstCancelled = i;
            lastCancelled = i;
        }
    }
    // One notification keeps cancellation responsive with tens of thousands of rows.
    if (firstCancelled >= 0)
        emit dataChanged(index(firstCancelled), index(lastCancelled), {Status});

    m_message = "Scan stopped · partial results retained";
    emit elapsedChanged();
    emit changed();
}

QString Scanner::sanitizeCsvCell(const QString &value) {
    QString s = value;
    if (!s.isEmpty()) {
        const QChar first = s.at(0);
        if (first == '=' || first == '+' || first == '-' || first == '@' ||
            first == '\t' || first == '\r') {
            s.prepend('\'');
        }
    }
    s.replace('"', "\"\"");
    return '"' + s + '"';
}

bool Scanner::exportCsv(const QUrl &url) {
    if (!url.isLocalFile()) {
        m_message = "Cannot open export file: path must be a local file.";
        emit changed();
        return false;
    }

    QSaveFile file(url.toLocalFile());
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        m_message = "Cannot open export file: " + file.errorString();
        emit changed();
        return false;
    }

    QTextStream out(&file);
    out << "IP,Status,Hostname,Latency,Open ports,MAC address,Detail\n";
    for (const auto &h : m_hosts) {
        out << sanitizeCsvCell(h.ip) << ','
            << sanitizeCsvCell(h.status) << ','
            << sanitizeCsvCell(h.hostname) << ','
            << sanitizeCsvCell(h.latency) << ','
            << sanitizeCsvCell(h.ports) << ','
            << sanitizeCsvCell(h.mac) << ','
            << sanitizeCsvCell(h.detail) << '\n';
    }
    out.flush();
    if (out.status() != QTextStream::Ok) {
        file.cancelWriting();
        m_message = "Export failed: error writing CSV data.";
        emit changed();
        return false;
    }

    const bool ok = file.commit();
    m_message = ok ? "CSV exported" : "Export failed: " + file.errorString();
    emit changed();
    return ok;
}

bool HostFilter::filterAcceptsRow(int row, const QModelIndex &parent) const {
    const QModelIndex i = sourceModel()->index(row, 0, parent);
    const QString status = sourceModel()->data(i, Scanner::Status).toString();
    if (m_hideDead && status == "No reply")
        return false;
    if (!m_status.isEmpty() && status != m_status)
        return false;
    if (m_text.isEmpty())
        return true;
    for (int role : {Scanner::Ip, Scanner::Hostname, Scanner::Ports, Scanner::Status, Scanner::Mac}) {
        if (sourceModel()->data(i, role).toString().contains(m_text, Qt::CaseInsensitive))
            return true;
    }
    return false;
}

bool HostFilter::lessThan(const QModelIndex &left, const QModelIndex &right) const {
    const int role = sortRole();
    const bool descending = sortOrder() == Qt::DescendingOrder;
    const quint32 leftAddr = sourceModel()->data(left, Scanner::Address).toUInt();
    const quint32 rightAddr = sourceModel()->data(right, Scanner::Address).toUInt();

    auto tieBreak = [&]() {
        return descending ? (leftAddr > rightAddr) : (leftAddr < rightAddr);
    };

    if (role == Scanner::Address)
        return leftAddr < rightAddr;

    if (role == Scanner::LatencyMs) {
        const double l = sourceModel()->data(left, Scanner::LatencyMs).toDouble();
        const double r = sourceModel()->data(right, Scanner::LatencyMs).toDouble();
        const bool lHas = l >= 0.0;
        const bool rHas = r >= 0.0;
        if (lHas != rHas)
            return descending ? !lHas : lHas;
        if (lHas && l != r)
            return l < r;
        return tieBreak();
    }

    if (role == Scanner::OpenPorts) {
        const auto l = sourceModel()->data(left, Scanner::OpenPorts).value<QList<int>>();
        const auto r = sourceModel()->data(right, Scanner::OpenPorts).value<QList<int>>();
        const bool lHas = !l.isEmpty();
        const bool rHas = !r.isEmpty();
        if (lHas != rHas)
            return descending ? !lHas : lHas;
        if (lHas && l != r)
            return std::lexicographical_compare(l.begin(), l.end(), r.begin(), r.end());
        return tieBreak();
    }

    if (role == Scanner::Hostname || role == Scanner::Mac) {
        const QString l = sourceModel()->data(left, role).toString();
        const QString r = sourceModel()->data(right, role).toString();
        const bool lHas = !l.isEmpty();
        const bool rHas = !r.isEmpty();
        if (lHas != rHas)
            return descending ? !lHas : lHas;
        const int cmp = QString::compare(l, r, Qt::CaseInsensitive);
        if (cmp != 0)
            return cmp < 0;
        return tieBreak();
    }

    const QString l = sourceModel()->data(left, role).toString();
    const QString r = sourceModel()->data(right, role).toString();
    const int cmp = QString::compare(l, r, Qt::CaseInsensitive);
    if (cmp != 0)
        return cmp < 0;
    return tieBreak();
}

void Scanner::copy(const QString &text) {
    if (auto *clipboard = QGuiApplication::clipboard())
        clipboard->setText(text);
}

bool Scanner::addToPortalview(const QString &ip, const QString &hostname) {
    QHostAddress address;
    if (!address.setAddress(ip) || address.protocol() != QAbstractSocket::IPv4Protocol) {
        m_message = "Select a valid IPv4 host to add to Portalview.";
        emit changed();
        return false;
    }

    const QString executable = QStandardPaths::findExecutable("portalview");
    if (executable.isEmpty()) {
        m_message = "Install Portalview to add an RDP connection.";
        emit changed();
        return false;
    }

    const QString canonicalIp = address.toString();
    const QString name = hostname.trimmed().isEmpty() ? canonicalIp : hostname.trimmed();
    if (name.startsWith('-')) {
        m_message = "The host name cannot start with a hyphen.";
        emit changed();
        return false;
    }
    for (QChar ch : name) {
        if (ch.unicode() < 0x20 || ch.unicode() == 0x7f) {
            m_message = "The host name must contain a single line of printable characters.";
            emit changed();
            return false;
        }
    }

    const bool opened = QProcess::startDetached(executable, {"--add-host", canonicalIp, "--name", name});
    m_message = opened
                    ? "Opening Portalview — enter a username and save the connection."
                    : "Could not start Portalview.";
    emit changed();
    return opened;
}
