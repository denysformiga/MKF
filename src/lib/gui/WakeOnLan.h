/*
 * MKF -- Mouse, Keyboard & Files
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QNetworkInterface>
#include <QString>
#include <QUdpSocket>

//! MKF: wakes the other computer with a "magic packet"
namespace mkf::wake {

//! The packet for a MAC address like "AA:BB:CC:DD:EE:FF", empty if it is not one
inline QByteArray packet(const QString &mac)
{
  QString hex = mac;
  hex.remove(QLatin1Char(':')).remove(QLatin1Char('-'));
  const QByteArray address = QByteArray::fromHex(hex.toLatin1());
  if (hex.size() != 12 || address.size() != 6)
    return {};
  return QByteArray(6, '\xff') + address.repeated(16);
}

//! Sends it to every local network and to the address the computer last had.
//! Returns false if nothing could be sent.
inline bool send(const QString &mac, const QString &lastAddress)
{
  const QByteArray data = packet(mac);
  if (data.isEmpty())
    return false;

  QList<QHostAddress> targets{QHostAddress(QHostAddress::Broadcast)};
  for (const auto &interface : QNetworkInterface::allInterfaces()) {
    if (!interface.flags().testFlag(QNetworkInterface::IsUp))
      continue;
    for (const auto &entry : interface.addressEntries()) {
      if (!entry.broadcast().isNull())
        targets.append(entry.broadcast());
    }
  }
  if (const QHostAddress last(lastAddress); !last.isNull())
    targets.append(last);

  QUdpSocket socket;
  bool sent = false;
  for (int round = 0; round < 3; ++round) {
    for (const auto &target : targets) {
      for (const quint16 port : {quint16(9), quint16(7)})
        sent = socket.writeDatagram(data, target, port) == data.size() || sent;
    }
  }
  return sent;
}

} // namespace mkf::wake
