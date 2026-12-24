// SPDX-License-Identifier: GPL-3.0-or-later
#include "names.h"

#include <algorithm>
#include <cerrno>
#include <iconv.h>

using namespace Qt::StringLiterals;

namespace Names
{
QByteArray toUtf8(const QByteArray &raw, const QByteArray &encoding)
{
    const iconv_t with = iconv_open("UTF-8", encoding.constData());
    if (with == iconv_t(-1))
        return {};
    QByteArray out(raw.size() * 4 + 8, Qt::Uninitialized);
    char *from = const_cast<char *>(raw.constData()), *to = out.data();
    size_t left = size_t(raw.size()), room = size_t(out.size());
    const bool good = iconv(with, &from, &left, &to, &room) != size_t(-1) && !left;
    iconv_close(with);
    if (!good)
        return {};
    out.truncate(to - out.constData());
    return out;
}

// How much a text looks like the names that people give to files
static double score(const QString &text)
{
    static const QString latin = u"áàâãäåæçéèêëíìîïñóòôõöøœúùûüÿßÁÀÂÃÄÅÆÇÉÈÊËÍÌÎÏÑÓÒÔÕÖØŒÚÙÛÜ"_s, signs = u"ªº°«»“”‘’–—©®€£§·¿¡"_s;
    double sum = 0;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text[i], before = i ? text[i - 1] : QChar(), after = i + 1 < text.size() ? text[i + 1] : QChar();
        const ushort u = c.unicode();
        const auto small = [](QChar x) { return x.isLower() && x.isLetter(); };
        const auto ascii = [](QChar x) { return x.unicode() < 128 && x.isLetter(); };
        const bool odd = c.isUpper() && small(before), beside = ascii(before) || ascii(after);
        if (u < 128)
            continue;
        if (u < 160)
            sum -= 10;
        else if (latin.contains(c))
            sum += odd ? -2 : 2;
        else if (signs.contains(c))
            sum += 0.4;
        else if (u >= 0x3041 && u <= 0x30ff)
            sum += beside ? 1 : 4;
        else if (u >= 0x4e00 && u <= 0x9fff)
            sum += beside ? -3 : 3;
        else if (u >= 0x3000 && u <= 0x303f)
            sum += 1;
        else if (u >= 0x410 && u <= 0x44f)
            sum += odd || beside ? -3 : 1.5;
        else
            sum -= 3;
    }
    return sum;
}

QByteArray guess(const QList<QByteArray> &samples, bool dos)
{
    QByteArray best = dos ? "CP437" : "CP1252";
    double most = -1e18;
    for (const char *one : dos ? std::initializer_list<const char *>{"CP437", "CP850", "CP1252", "CP932", "CP866"} : std::initializer_list<const char *>{"CP1252", "CP850", "CP932", "CP1251"}) {
        double sum = 0;
        bool good = true;
        for (const QByteArray &sample : samples) {
            const QByteArray text = toUtf8(sample, one);
            if (text.isNull()) {
                good = false;
                break;
            }
            sum += score(QString::fromUtf8(text));
        }
        if (good && sum > most) {
            most = sum;
            best = one;
        }
    }
    return best;
}

QString shown(QByteArrayView name)
{
    QString text = name.isValidUtf8() ? QString::fromUtf8(name) : QString();
    if (text.isEmpty() && !name.isEmpty()) { // the bytes that aren't text, as they are
        for (qsizetype i = 0; i < name.size();) {
            qsizetype n = 1;
            while (n < 4 && i + n <= name.size() && !name.sliced(i, n).isValidUtf8())
                ++n;
            if (i + n <= name.size() && name.sliced(i, n).isValidUtf8()) {
                text += QString::fromUtf8(name.sliced(i, n));
                i += n;
            } else {
                text += u"\\x%1"_s.arg(uchar(name[i]), 2, 16, u'0');
                ++i;
            }
        }
    }
    for (QChar &c : text) {
        const ushort u = c.unicode();
        if (u < 32)
            c = QChar(0x2400 + u); // the pictures of the controls
        else if (u == 127 || (u >= 0x80 && u < 0xa0) || u == 0x200b || u == 0x200e || u == 0x200f || (u >= 0x2028 && u <= 0x202e) || (u >= 0x2066 && u <= 0x2069) || u == 0xfeff)
            c = u'\u2423'; // with these a name can pass for another
    }
    return text;
}

static qsizetype dot(const QByteArray &name) // where its extension starts
{
    const qsizetype at = name.lastIndexOf('.');
    if (at <= 0 || name.size() - at > 12)
        return name.size();
    const qsizetype tar = name.left(at).toLower().endsWith(".tar") ? at - 4 : at;
    return tar > 0 ? tar : at;
}

QByteArray next(const QByteArray &name, int number)
{
    const QByteArray sign = " (" + QByteArray::number(number) + ')', end = name.sliced(dot(name));
    QByteArray start = name.first(dot(name));
    if (start.size() + sign.size() + end.size() > 255) { // the most that a file system takes
        const bool text = start.isValidUtf8();
        start.truncate(255 - sign.size() - end.size());
        while (text && !start.isEmpty() && !start.isValidUtf8())
            start.chop(1);
    }
    return start + sign + end;
}

bool apart(QByteArrayView name)
{
    return std::ranges::any_of(name, [](char c) { return c < 0; }) && name.isValidUtf8() && QString::fromUtf8(name).normalized(QString::NormalizationForm_C).toUtf8() != name;
}

QByteArray stem(const QByteArray &file)
{
    const QByteArray name = file.first(dot(file));
    return name.isEmpty() ? file : name;
}
}
