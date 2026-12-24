// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "place.h"

#include <QElapsedTimer>
#include <QSemaphore>
#include <QThread>
#include <atomic>
#include <memory>

// One task with an archive, from start to end, in a thread of its own: it starts the helper process, checks what that
// says, asks the person through signals, and puts the files in their place.
class Job : public QThread
{
    Q_OBJECT

public:
    enum Kind { List, Extract, Test, Create, Edit };
    struct Plan {
        Kind kind = List;
        QString archive;
        QByteArray password, encoding;
        // Extract
        std::shared_ptr<const Index> index; // null when it wasn't listed before
        QList<int> nodes; // empty is everything
        QString folder;
        enum Own { Auto, Always, Never } own = Auto; // a new folder with the name of the archive around the files
        bool linksOut = false;
        bool readOnly = false;
        int always = -1; // Placer::Choice
        // Create, Edit
        Wire::Format format = Wire::None;
        QStringList files;
        QString into; // the folder in the archive
        QList<int> drop;
        bool replace = false; // the file that has this name
    };
    struct Question {
        enum Kind { Password, Clash, Huge, Keep, Unread } kind = Password;
        bool again = false; // the password was wrong
        QString name;
        qint64 size = 0, time = 0, oldSize = 0, oldTime = 0;
        bool link = false; // Clash: in the archive
    };
    struct Answer {
        bool yes = false;
        int choice = Placer::Cancel;
        bool all = false;
        QByteArray password;
    };
    struct Result {
        Wire::Error error = Wire::Fine;
        QString name; // of the file with the problem
        qint64 need = 0, have = 0; // NoSpace
        std::shared_ptr<Index> index; // List
        QByteArray password; // the one that worked
        QString path; // what was made
        Placer::Report report;
        int entries = 0, left = 0;
        qint64 bytes = 0;
    };

    explicit Job(Plan plan, QObject *parent = nullptr);
    ~Job() override;
    void cancel();
    void answer(const Answer &answer); // to the last question
    bool isCancelled() const { return m_cancelled; }
    const Plan plan;
    Result result; // after it is finished

    static Wire::Format writable(const Index &index); // None when it can only be read
    static QString summary(const QString &path); // to see that a file changed
    static inline qint64 huge = 8ll << 30; // more than this, and much more than the archive, is asked about
    static inline int most = 100; // times

Q_SIGNALS:
    void progress(qint64 done, qint64 total); // total 0 when it isn't known
    void asked(const Job::Question &question);

private:
    struct Told { // by the helper
        Wire::Error error = Wire::Stopped;
        QByteArray name;
        int entries = 0, left = 0;
        qint64 bytes = 0;
        QStringList lost;
    };
    void run() override;
    Told talk(const Wire::Request &request, int archive, int out, int folder, Index *index, qint64 total);
    Answer ask(const Question &question);
    bool askPassword(const Told &told); // true to try again
    void list();
    void extract();
    void test();
    void write();
    Fd openArchive();
    void fail(int number, const QString &name = {});

    std::atomic_bool m_cancelled = false;
    int m_wake = -1; // an eventfd, to stop waiting
    std::atomic_bool m_waiting = false;
    QSemaphore m_answered;
    Answer m_answer;
    QByteArray m_password;
    qint64 m_size = 0; // of the archive
};
