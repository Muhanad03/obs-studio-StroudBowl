// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QJsonObject>
#include <QString>
#include <functional>
#include <QVector>
class QWidget;
namespace stroud {
struct YoutubeLane {
	QString name, broadcastId;
	QWidget *owner;
	bool running;
	QString key;
};
struct YoutubeAssignment {
	int lane;
	QString broadcastId, server, key;
};
using SaveAssignments = std::function<QString(const QVector<YoutubeAssignment> &)>;
bool SetupYoutube(QWidget *parent, const QVector<YoutubeLane> &lanes, SaveAssignments save);
using LinkBroadcast = std::function<QString(const QString &eventId, const QString &server, const QString &key)>;
void EditYoutube(QWidget *parent, QWidget *laneOwner, const QString &laneName, const QString &linkedId,
		 const QString &key, QJsonObject draft, std::function<void(QJsonObject)> save, LinkBroadcast link);
#ifdef STROUDBOWL_UI_TESTS
QString TestYoutubeEditor(QWidget *parent);
#endif
} // namespace stroud
