#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QObject>
#include <QRegularExpression>
#include <QTimer>
#include <QVariantMap>

class Theme : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap colors READ colors NOTIFY changed)

public:
    explicit Theme(const QString &themeFilePath = {}, QObject *parent = nullptr)
        : QObject(parent), m_customPath(themeFilePath) {
        m_debounce.setSingleShot(true);
        m_debounce.setInterval(50);
        connect(&m_debounce, &QTimer::timeout, this, &Theme::reload);
        connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this]() {
            watchPaths();
            m_debounce.start();
        });
        connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this]() {
            watchPaths();
            m_debounce.start();
        });
        reload();
        watchPaths();
    }

    QVariantMap colors() const { return m_colors; }

    QString themeFilePath() const {
        if (!m_customPath.isEmpty())
            return m_customPath;
        QString state = qEnvironmentVariable("XDG_STATE_HOME");
        if (state.isEmpty())
            state = QDir::homePath() + "/.local/state";
        return state + "/omarchy/current/theme/colors.toml";
    }

signals:
    void changed();

private:
    void watchPaths() {
        const QStringList oldFiles = m_watcher.files();
        if (!oldFiles.isEmpty())
            m_watcher.removePaths(oldFiles);
        const QStringList oldDirs = m_watcher.directories();
        if (!oldDirs.isEmpty())
            m_watcher.removePaths(oldDirs);

        const QString target = themeFilePath();
        QFileInfo info(target);
        if (info.exists() && info.isFile())
            m_watcher.addPath(target);

        // Watch the theme directory and existing ancestors so symlink swaps and
        // late theme creation trigger reloads without polling.
        QDir dir = info.dir();
        for (int depth = 0; depth < 4; ++depth) {
            if (dir.exists())
                m_watcher.addPath(dir.absolutePath());
            if (!dir.cdUp())
                break;
        }
    }

    void reload() {
        QFile file(themeFilePath());
        const QByteArray data = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        if (m_initialized && data == m_data)
            return;
        m_initialized = true;
        m_data = data;

        m_colors = {
            {"green", "#9ece6a"},
            {"red", "#f7768e"},
            {"yellow", "#e0af68"},
            {"background", "#121212"},
            {"lighter_background", "#1e1e1e"},
            {"foreground", "#bebebe"},
            {"accent", "#e68e0d"},
            {"selection", "#333333"},
            {"muted", "#333333"},
            {"light_foreground", "#8a8a8d"}
        };

        static const QRegularExpression pattern(
            "^\\s*([a-zA-Z0-9_]+)\\s*=\\s*[\"']?(#[0-9A-Fa-f]{6})[\"']?\\s*(?:#.*)?$");
        for (const QString &line : QString::fromUtf8(data).split('\n')) {
            const auto match = pattern.match(line);
            if (match.hasMatch())
                m_colors[match.captured(1)] = match.captured(2);
        }
        emit changed();
    }

    QString m_customPath;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    bool m_initialized = false;
    QByteArray m_data;
    QVariantMap m_colors;
};
