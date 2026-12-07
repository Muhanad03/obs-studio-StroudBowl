// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QUrlQuery>
#include <functional>

namespace stroud {
class YoutubeClient : public QObject {
public:
	using Reply = std::function<void(QJsonObject)>;
	explicit YoutubeClient(QObject *parent);
	std::function<void(QString)> error;
	std::function<void(QString)> status;
	void Authorize(std::function<void()> ready);
	void Forget();
	bool HasSession() const;
	void Api(const QByteArray &method, const QString &path, const QUrlQuery &query, const QByteArray &body,
		 const QByteArray &type, Reply done, const QByteArray &etag = {});

private:
	QNetworkAccessManager net;
	QString token, refresh, clientId, clientSecret;
	qint64 expires = 0;
	void Request(const QByteArray &, QNetworkRequest, const QByteArray &, Reply);
	void Exchange(QUrlQuery, std::function<void()>);
	void Login(std::function<void()>);
	void Store();
};
} // namespace stroud
