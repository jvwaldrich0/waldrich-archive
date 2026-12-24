// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "wire.h"

#include <QDataStream>

namespace Wire
{
inline QByteArray pack(const Request &r)
{
    QByteArray bytes;
    QDataStream out(&bytes, QDataStream::WriteOnly);
    out << int(r.op) << r.password << r.all << r.wanted << r.most << int(r.format) << r.skip << r.drop << r.names << r.apart << qint32(r.sources.size());
    for (const Source &source : r.sources)
        out << source.path << source.name;
    return bytes;
}
inline Request unpack(const QByteArray &bytes)
{
    Request r;
    QDataStream in(bytes);
    int op = 0, format = 0;
    qint32 count = 0;
    in >> op >> r.password >> r.all >> r.wanted >> r.most >> format >> r.skip >> r.drop >> r.names >> r.apart >> count;
    r.op = Op(op);
    r.format = Format(format);
    for (qint32 i = 0; i < count && in.status() == QDataStream::Ok; ++i) {
        Source source;
        in >> source.path >> source.name;
        r.sources.append(source);
    }
    return r;
}
}
