// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "job.h"

#include <QAbstractListModel>
#include <QQmlEngine>
#include <QQuickItem>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QUrl>

class Tracker;

// The open archive: the list of the folder that is shown, what is picked in it, and the task that runs.
class Model : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("one for the window")
    Q_PROPERTY(QString path READ path NOTIFY opened)
    Q_PROPERTY(QString title READ title NOTIFY opened)
    Q_PROPERTY(QString kind READ kind NOTIFY opened)
    Q_PROPERTY(bool some READ some NOTIFY opened)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(qreal loaded MEMBER m_loaded NOTIFY loadingChanged)
    Q_PROPERTY(bool damaged MEMBER m_damaged NOTIFY opened)
    Q_PROPERTY(bool editable READ editable NOTIFY opened)
    Q_PROPERTY(bool encrypted READ encrypted NOTIFY opened)
    Q_PROPERTY(QString encoding READ encoding NOTIFY opened) // of old names
    Q_PROPERTY(bool oldNames READ oldNames NOTIFY opened)
    Q_PROPERTY(bool single READ single NOTIFY opened) // all of it is in one folder, or is one file
    Q_PROPERTY(int files READ files NOTIFY opened)
    Q_PROPERTY(qint64 weight READ weight NOTIFY opened)
    Q_PROPERTY(qint64 onDisk MEMBER m_onDisk NOTIFY opened)
    Q_PROPERTY(QStringList crumbs READ crumbs NOTIFY moved)
    Q_PROPERTY(int count READ count NOTIFY moved)
    Q_PROPERTY(QString sort MEMBER m_sort NOTIFY sorted)
    Q_PROPERTY(bool down MEMBER m_down NOTIFY sorted)
    Q_PROPERTY(QString wanted MEMBER m_wanted NOTIFY moved) // what is looked for
    Q_PROPERTY(int picked READ picked NOTIFY pickedChanged)
    Q_PROPERTY(qint64 pickedWeight MEMBER m_pickedWeight NOTIFY pickedChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString task MEMBER m_task NOTIFY busyChanged) // extract, open, test, create, add, remove
    Q_PROPERTY(QString about MEMBER m_about NOTIFY busyChanged) // its file
    Q_PROPERTY(qreal done MEMBER m_done NOTIFY progressed) // 0 to 1, -1 when it isn't known
    Q_PROPERTY(qreal left MEMBER m_left NOTIFY progressed) // seconds, or -1
    Q_PROPERTY(QStringList recent MEMBER m_recent NOTIFY recentChanged)
    Q_PROPERTY(bool remembers READ remembers WRITE setRemembers NOTIFY recentChanged) // the recent ones, which the search of the desktop finds too
    Q_PROPERTY(int waiting READ waiting NOTIFY busyChanged) // archives after this one

public:
    explicit Model(QObject *parent = nullptr);
    ~Model() override;

    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : int(m_rows.size()); }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString path() const { return m_path; }
    QString title() const;
    QString kind() const;
    bool some() const { return bool(m_index); }
    bool loading() const { return bool(m_lister); }
    bool editable() const { return m_index && !m_damaged && Job::writable(*m_index) != Wire::None; }
    bool encrypted() const { return m_index && m_index->encrypted; }
    QString encoding() const { return m_index ? QString::fromLatin1(m_index->encoding) : QString(); }
    bool oldNames() const { return m_oldNames; }
    bool single() const { return m_index && m_index->nodes[0].count <= 1; }
    int files() const { return m_index ? m_index->nodes[0].files : 0; }
    qint64 weight() const { return m_index ? m_index->nodes[0].size : 0; }
    QStringList crumbs() const;
    int count() const { return int(m_rows.size()); }
    int picked() const { return int(m_picked.size()); }
    bool busy() const { return bool(m_job); }
    int waiting() const { return int(m_queue.size()); }

    Q_INVOKABLE void open(const QUrl &url) { openPath(url.toLocalFile()); }
    Q_INVOKABLE void openPath(const QString &path);
    Q_INVOKABLE void closeArchive();
    Q_INVOKABLE void reload();
    Q_INVOKABLE void setEncoding(const QString &encoding);
    Q_INVOKABLE void enter(int row); // a folder
    Q_INVOKABLE void up();
    Q_INVOKABLE void goTo(int crumb); // 0 is the archive
    Q_INVOKABLE void sortBy(const QString &key);
    Q_INVOKABLE void look(const QString &text);
    Q_INVOKABLE void pick(int row, const QString &how); // only, turn, to
    Q_INVOKABLE void pickAll(bool on);
    Q_INVOKABLE bool isPicked(int row) const { return row >= 0 && row < int(m_rows.size()) && m_picked.contains(m_rows[row]); }
    Q_INVOKABLE int rowOf(const QString &start, int from) const; // for typing the start of a name
    Q_INVOKABLE void openFile(int row);
    Q_INVOKABLE void extract(const QUrl &folder, bool own, bool linksOut, bool onlyPicked);
    Q_INVOKABLE void extractHere(const QStringList &archives, const QString &folder); // one after the other; each beside itself without a folder
    Q_INVOKABLE void create(const QStringList &files, const QString &path, const QString &format, const QString &password, bool replace);
    Q_INVOKABLE void add(const QList<QUrl> &files);
    Q_INVOKABLE void remove();
    Q_INVOKABLE void test();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void answer(bool yes, int choice, bool all, const QString &password);
    Q_INVOKABLE void dragOut(QQuickItem *from);
    Q_INVOKABLE void showFolder(const QString &path) const;
    Q_INVOKABLE void openFolder(const QString &path) const;
    Q_INVOKABLE void forgetRecent();
    bool remembers() const;
    void setRemembers(bool on);
    Q_INVOKABLE QString folder() const; // where the archive is
    Q_INVOKABLE QString suggest(const QStringList &files) const; // a name for the new archive
    Q_INVOKABLE bool exists(const QString &path) const;
    Q_INVOKABLE bool canWrite(const QString &folder) const;
    Q_INVOKABLE QStringList paths(const QList<QUrl> &urls) const;
    Q_INVOKABLE QUrl url(const QString &path) const { return QUrl::fromLocalFile(path); }
    Q_INVOKABLE QString local(const QUrl &url) const { return url.toLocalFile(); }
    Q_INVOKABLE QString size(qint64 bytes) const;
    Q_INVOKABLE QString date(qint64 seconds) const;
    Q_INVOKABLE void check(); // did the file change?
    void extractPicked(const QString &folder); // what was dragged

Q_SIGNALS:
    void opened();
    void loadingChanged();
    void moved();
    void sorted();
    void pickedChanged();
    void busyChanged();
    void progressed();
    void recentChanged();
    void unopened(const QString &name, const QString &why);
    // what: password, clash, huge, keep, unread
    void asked(const QString &what, const QVariantMap &about);
    void finished(const QString &task, const QString &why, const QVariantMap &about); // why is empty when it went well
    void program(const QString &name); // it isn't opened from here
    void allDone(bool good); // of extractHere

private:
    void list(const QByteArray &encoding);
    void show(int node);
    void arrange(); // the rows, in their order
    void start(Job::Plan plan, const QString &task, const QString &about, const QString &title = {}, const QString &to = {});
    void end();
    void nextInLine();
    void remember(const QString &path);
    void readRecent();
    void keepRecent();
    QList<int> pickedNodes() const;
    void tally(); // after the choice changed
    Job::Plan planFor(Job::Kind kind) const;
    static QString nameOf(Wire::Error error);

    std::shared_ptr<const Index> m_index;
    QString m_path, m_sign, m_wanted, m_sort = QStringLiteral("name");
    qint64 m_onDisk = 0;
    bool m_down = false, m_damaged = false, m_oldNames = false;
    int m_node = 0; // the folder that is shown
    std::vector<qint32> m_rows; // nodes
    QSet<int> m_picked, m_dragged;
    int m_anchor = -1;
    qint64 m_pickedWeight = 0;
    QByteArray m_password; // of this archive, after it worked
    QStringList m_recent;
    QHash<QString, qint64> m_times; // of the recent ones
    std::unique_ptr<Job> m_lister, m_job;
    std::unique_ptr<Tracker> m_tracker;
    QString m_task, m_about;
    qreal m_loaded = 0, m_done = -1, m_left = -1;
    QElapsedTimer m_clock;
    QStringList m_queue;
    QString m_queueFolder;
    bool m_line = false, m_lineGood = true;
    QString m_stay; // the folder to show again after a change
    QString m_session; // for the copies of opened files
    std::shared_ptr<void> m_sessionLock;
    int m_copies = 0;
    QThreadPool m_threads;
    int m_turn = 0;
};
