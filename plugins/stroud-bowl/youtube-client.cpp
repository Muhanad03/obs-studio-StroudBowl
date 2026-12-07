// SPDX-License-Identifier: GPL-2.0-or-later
#include "youtube-client.hpp"
#include "lane-output.hpp"
#include <obs-frontend-api.h>
#include <util/config-file.h>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QFileDialog>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QWidget>

namespace stroud {
static constexpr auto section = "StroudBowlYouTube";
static QString RandomValue()
{
	QByteArray bytes;
	for (int i = 0; i < 8; ++i) {
		quint32 n = QRandomGenerator::system()->generate();
		bytes.append(reinterpret_cast<const char *>(&n), sizeof(n));
	}
	return QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}
YoutubeClient::YoutubeClient(QObject *parent) : QObject(parent)
{
	const auto encrypted = config_get_string(obs_frontend_get_user_config(), section, "DesktopSession");
	const auto stored = QJsonDocument::fromJson(UnprotectKey(QString::fromUtf8(encrypted)).toUtf8()).object();
	clientId = stored.value("client").toString();
	clientSecret = stored.value("secret").toString();
	refresh = stored.value("refresh").toString();
}
bool YoutubeClient::HasSession() const
{
	return !refresh.isEmpty();
}
void YoutubeClient::Store()
{
	auto *cfg = obs_frontend_get_user_config();
	if (refresh.isEmpty()) {
		config_remove_value(cfg, section, "DesktopSession");
	} else {
		QJsonObject credentials{{"client", clientId}, {"secret", clientSecret}, {"refresh", refresh}};
		auto cipher = ProtectKey(QString::fromUtf8(QJsonDocument(credentials).toJson(QJsonDocument::Compact)));
		if (cipher.isEmpty()) {
			status("Signed in for this session. Windows could not save the sign-in.");
			return;
		}
		config_set_string(cfg, section, "DesktopSession", cipher.toUtf8().constData());
	}
	config_save_safe(cfg, "tmp", nullptr);
}
void YoutubeClient::Forget()
{
	token.clear();
	refresh.clear();
	clientId.clear();
	clientSecret.clear();
	expires = 0;
	Store();
}
void YoutubeClient::Request(const QByteArray &method, QNetworkRequest req, const QByteArray &body, Reply done)
{
	req.setTransferTimeout(30000);
	req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
	auto *reply = net.sendCustomRequest(req, method, body);
	connect(reply, &QNetworkReply::finished, this, [this, reply, done] {
		const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto json = QJsonDocument::fromJson(reply->readAll()).object();
		reply->deleteLater();
		if (reply->error() != QNetworkReply::NoError || code < 200 || code >= 300) {
			if (code == 401) {
				token.clear();
				expires = 0;
			}
			const auto failure = json.value("error");
			if (failure.toString() == "invalid_grant") {
				Forget();
				error("Google sign-in expired. Connect again.");
				return;
			}
			QString reason = failure.toObject().value("message").toString();
			if (reason.isEmpty()) {
				reason = json.value("error_description").toString();
			}
			if (reason.isEmpty()) {
				reason = reply->errorString();
			}
			error(QString("Google request failed (%1). %2").arg(code).arg(reason));
			return;
		}
		done(json);
	});
}
void YoutubeClient::Api(const QByteArray &method, const QString &path, const QUrlQuery &query, const QByteArray &body,
			const QByteArray &type, Reply done, const QByteArray &etag)
{
	QUrl url("https://www.googleapis.com" + path);
	url.setQuery(query);
	QNetworkRequest req(url);
	req.setRawHeader("Authorization", "Bearer " + token.toUtf8());
	if (!type.isEmpty()) {
		req.setRawHeader("Content-Type", type);
	}
	if (!etag.isEmpty()) {
		req.setRawHeader("If-Match", etag.startsWith('"') ? etag : '"' + etag + '"');
	}
	Request(method, req, body, done);
}
static QByteArray Form(const QUrlQuery &values)
{
	QByteArray result;
	for (const auto &v : values.queryItems()) {
		if (!result.isEmpty()) {
			result += '&';
		}
		result += QUrl::toPercentEncoding(v.first) + '=' + QUrl::toPercentEncoding(v.second);
	}
	return result;
}
void YoutubeClient::Exchange(QUrlQuery form, std::function<void()> ready)
{
	form.addQueryItem("client_id", clientId);
	form.addQueryItem("client_secret", clientSecret);
	QNetworkRequest req(QUrl("https://oauth2.googleapis.com/token"));
	req.setRawHeader("Content-Type", "application/x-www-form-urlencoded");
	Request("POST", req, Form(form), [this, ready](QJsonObject r) {
		token = r.value("access_token").toString();
		if (token.isEmpty()) {
			error("Google returned no access token.");
			return;
		}
		expires = QDateTime::currentSecsSinceEpoch() + r.value("expires_in").toInt(3600) - 60;
		if (!r.value("refresh_token").toString().isEmpty()) {
			refresh = r.value("refresh_token").toString();
			Store();
		}
		ready();
	});
}
void YoutubeClient::Authorize(std::function<void()> ready)
{
	if (!token.isEmpty() && expires > QDateTime::currentSecsSinceEpoch()) {
		ready();
		return;
	}
	if (!refresh.isEmpty()) {
		Exchange({{"grant_type", "refresh_token"}, {"refresh_token", refresh}}, ready);
		return;
	}
	Login(ready);
}
void YoutubeClient::Login(std::function<void()> ready)
{
	if (clientId.isEmpty()) {
		const QString path = QFileDialog::getOpenFileName(qobject_cast<QWidget *>(parent()),
								  "Choose Google Desktop OAuth client JSON", {},
								  "OAuth client (*.json)");
		QFile file(path);
		if (path.isEmpty()) {
			error("Sign-in cancelled. Your local draft is available.");
			return;
		}
		if (!file.open(QIODevice::ReadOnly) || file.size() > 65536) {
			error("Could not read the desktop OAuth client JSON.");
			return;
		}
		const auto desktop = QJsonDocument::fromJson(file.readAll()).object().value("installed").toObject();
		clientId = desktop.value("client_id").toString();
		clientSecret = desktop.value("client_secret").toString();
		if (!clientId.endsWith(".apps.googleusercontent.com") || clientSecret.isEmpty()) {
			clientId.clear();
			error("Choose a Desktop app OAuth client downloaded from Google Cloud.");
			return;
		}
	}
	auto *listener = new QTcpServer(this);
	if (!listener->listen(QHostAddress::LocalHost, 0)) {
		listener->deleteLater();
		error("Could not open the local Google sign-in callback.");
		return;
	}
	const QString redirect = QString("http://127.0.0.1:%1/oauth2callback").arg(listener->serverPort());
	const QString state = RandomValue(), verifier = RandomValue();
	const auto challenge = QCryptographicHash::hash(verifier.toUtf8(), QCryptographicHash::Sha256)
				       .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
	QUrl auth("https://accounts.google.com/o/oauth2/v2/auth");
	auth.setQuery(QUrlQuery{{"response_type", "code"},
				{"client_id", clientId},
				{"redirect_uri", redirect},
				{"state", state},
				{"scope", "https://www.googleapis.com/auth/youtube.force-ssl"},
				{"access_type", "offline"},
				{"prompt", "consent select_account"},
				{"code_challenge", QString::fromLatin1(challenge)},
				{"code_challenge_method", "S256"}});
	connect(listener, &QTcpServer::newConnection, listener, [=] {
		auto *socket = listener->nextPendingConnection();
		if (!socket) {
			return;
		}
		socket->setReadBufferSize(8193);
		connect(socket, &QTcpSocket::readyRead, socket, [=] {
			if (!listener->isListening()) {
				return;
			}
			if (!socket->canReadLine()) {
				if (socket->bytesAvailable() > 8192) {
					socket->abort();
				}
				return;
			}
			const auto line = socket->readLine(8193).trimmed().split(' ');
			QUrl url = line.size() == 3 ? QUrl::fromEncoded(line[1]) : QUrl();
			QUrlQuery params(url);
			if (line.value(0) != "GET" || url.path() != "/oauth2callback" ||
			    params.queryItemValue("state") != state) {
				socket->disconnectFromHost();
				return;
			}
			listener->close();
			socket->write(
				"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\nReturn to StroudBowl to finish connecting.");
			socket->disconnectFromHost();
			listener->deleteLater();
			const auto code = params.queryItemValue("code", QUrl::FullyDecoded);
			if (code.isEmpty()) {
				error("Google sign-in was cancelled or denied.");
				return;
			}
			Exchange({{"code", code},
				  {"code_verifier", verifier},
				  {"grant_type", "authorization_code"},
				  {"redirect_uri", redirect}},
				 ready);
		});
	});
	QTimer::singleShot(180000, listener, [this, listener] {
		listener->close();
		listener->deleteLater();
		error("Google sign-in timed out. Try again.");
	});
	if (!QDesktopServices::openUrl(auth)) {
		listener->close();
		listener->deleteLater();
		error("Could not open the browser for Google sign-in.");
		return;
	}
	status("Finish signing in to the bowling alley’s YouTube channel in your browser.");
}
} // namespace stroud
