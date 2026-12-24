// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QDBusConnection>
#include <QDBusObjectPath>
#include <QElapsedTimer>
#include <QObject>
#include <QTimer>
#include <QVariantMap>

// Tells the desktop how a task goes, by the way of KDE's own jobs, so Plasma shows it with its copies and downloads, and
// Dynamic Island on its pill. Both can cancel it: Plasma answers through its view, and who only watches the bus through
// the object whose path is in "vitroCancel".
class Tracker : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "io.github.jvwaldrich0.Vitro.Job")

public:
    // "kind" is "extract" or "compress"
    Tracker(const QString &kind, const QString &title, const QString &from, const QString &to, QObject *parent);
    ~Tracker() override;
    void progress(qint64 done, qint64 total);
    void finish(int code, const QString &error, const QString &folder); // code 1 is cancelled

public Q_SLOTS:
    Q_SCRIPTABLE void Cancel() { Q_EMIT cancelled(); }

Q_SIGNALS:
    void cancelled();

private Q_SLOTS:
    void begin();
    void asked() { Q_EMIT cancelled(); }

private:
    void send(const QVariantMap &what);
    QString m_view, m_own;
    QVariantMap m_about, m_last;
    QElapsedTimer m_clock, m_since;
    QTimer m_wait;
    qint64 m_done = 0, m_total = 0, m_before = 0;
    double m_speed = 0;
    bool m_ended = false;
};
