// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

// The names of files in archives are only bytes, and old programs wrote them in the letters of their own country.
namespace Names
{
QByteArray toUtf8(const QByteArray &raw, const QByteArray &encoding); // null when it isn't in this encoding
QByteArray guess(const QList<QByteArray> &samples, bool dos); // that aren't UTF-8; "dos" for zip, rar, cab and lha
QString shown(QByteArrayView name); // for a person to read: one line, without anything invisible
QByteArray next(const QByteArray &name, int number); // "a (2).txt"
bool apart(QByteArrayView name); // a letter and its accent are two characters, as on a Mac
QByteArray stem(const QByteArray &file); // "photos" of "photos.tar.gz"
}
