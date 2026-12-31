// SPDX-License-Identifier: GPL-3.0-or-later
#include "model.h"
#include "engine.h"
#include "recent.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QStandardPaths>
#include <QTranslator>
#include <QtConcurrentRun>

using namespace Qt::StringLiterals;

// waldrich-archive --service: answers the search of the desktop, without a window. The bus starts it.
static int serve(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    app.setOrganizationName(u"waldrich-archive"_s);
    app.setApplicationName(u"waldrich-archive"_s);
    RecentFiles files;
    return Answers(&files, QStringLiteral(APP_ID)).serve(QStringLiteral(APP_ID ".Search"));
}

int main(int argc, char *argv[])
{
    if (argc == 2 && !qstrcmp(argv[1], "--engine"))
        return Engine::run();
    if (argc == 2 && !qstrcmp(argv[1], "--service"))
        return serve(argc, argv);

    QApplication app(argc, argv); // the file dialog of KDE is only for programs with widgets
    app.setOrganizationName(u"waldrich-archive"_s);
    app.setApplicationName(u"waldrich-archive"_s);
    app.setApplicationVersion(QStringLiteral(APP_VERSION));
    app.setDesktopFileName(QStringLiteral(APP_ID));
    app.setApplicationDisplayName(u"Archive"_s);
    app.setWindowIcon(QIcon::fromTheme(QStringLiteral(APP_ID), QIcon(u":/icon.svg"_s)));

    QTranslator plurals, translator;
    if (plurals.load(u":/i18n/waldrich-archive_en.qm"_s)) // "1 file", "2 files"
        app.installTranslator(&plurals);
    if (translator.load(QLocale(), u"waldrich-archive"_s, u"_"_s, u":/i18n"_s))
        app.installTranslator(&translator);

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption here(u"extract-here"_s, QCoreApplication::translate("main", "Extract the archives, each beside itself, and close.")), to(u"extract-to"_s, QCoreApplication::translate("main", "Extract the archives into this folder, and close."), u"folder"_s),
        compress(u"compress"_s, QCoreApplication::translate("main", "Make a new archive with these files."));
    parser.addOptions({here, to, compress});
    parser.addPositionalArgument(u"files"_s, QCoreApplication::translate("main", "The archive to open, or the files for the options."), u"[files...]"_s);
    parser.process(app);

    QStringList files;
    for (const QString &given : parser.positionalArguments()) {
        const QUrl url = given.startsWith("file:"_L1) ? QUrl(given) : QUrl();
        files.append(QDir::cleanPath(QDir::current().absoluteFilePath(url.isLocalFile() ? url.toLocalFile() : given)));
    }
    Stage::ledger = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation) + u"/waldrich-archive/unfinished"_s;
    const QFuture<void> sweep = QtConcurrent::run(&Stage::sweep);

    Model archive;
    const bool quick = (parser.isSet(here) || parser.isSet(to)) && !files.isEmpty(), making = parser.isSet(compress) && !files.isEmpty();
    if (quick)
        archive.extractHere(files, parser.isSet(to) ? QDir::current().absoluteFilePath(parser.value(to)) : QString());
    else if (!making && !files.isEmpty())
        archive.openPath(files[0]); // it is read while the window is made
    QObject::connect(&app, &QGuiApplication::applicationStateChanged, &archive, [&archive](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive)
            archive.check();
    });

    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.setInitialProperties({{u"archive"_s, QVariant::fromValue(&archive)}, {u"mode"_s, quick ? u"extract"_s : making ? u"compress"_s : QString()}, {u"files"_s, making ? files : QStringList()}});
    engine.loadFromModule("WaldrichArchive", "Main");
    return engine.rootObjects().isEmpty() ? 1 : app.exec();
}
