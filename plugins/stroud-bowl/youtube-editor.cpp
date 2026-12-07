// SPDX-License-Identifier: GPL-2.0-or-later
#include "youtube-editor.hpp"
#include "youtube-client.hpp"
#include <QComboBox>
#include <QDialogButtonBox>
#include <QMessageBox>
#include <QScrollArea>
#include <QSet>
#include <QTimer>
#include <QSignalBlocker>
#include <memory>
#include <QCheckBox>
#include <QDateTimeEdit>
#include <QBuffer>
#include <QDialog>
#include <QFileDialog>
#include <QFormLayout>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <QSslSocket>

namespace stroud {
static const QString api = "/youtube/v3/";
using Call =
	std::function<void(QByteArray, QString, QUrlQuery, QByteArray, QByteArray, YoutubeClient::Reply, QByteArray)>;
static QJsonObject Fields(QJsonObject broadcast)
{
	const auto s = broadcast.value("snippet").toObject();
	return {{"title", s.value("title")},
		{"description", s.value("description").toString()},
		{"scheduled", s.value("scheduledStartTime")},
		{"privacy", broadcast.value("status").toObject().value("privacyStatus")}};
}
static QString Bound(QJsonObject broadcast)
{
	return broadcast.value("contentDetails").toObject().value("boundStreamId").toString();
}
static const QString parts = "id,snippet,status,contentDetails";
static void ListBroadcasts(Call request, QString token, std::function<void(QJsonObject)> add,
			   std::function<void()> done)
{
	QUrlQuery q{{"part", parts}, {"mine", "true"}, {"maxResults", "50"}, {"broadcastType", "all"}};
	if (!token.isEmpty()) {
		q.addQueryItem("pageToken", token);
	}
	request("GET", api + "liveBroadcasts", q, {}, {},
		[=](QJsonObject r) {
			for (const auto item : r.value("items").toArray()) {
				const auto obj = item.toObject();
				const auto state = obj.value("status").toObject().value("lifeCycleStatus").toString();
				if (state != "complete" && state != "revoked") {
					add(obj);
				}
			}
			auto next = r.value("nextPageToken").toString();
			if (next.isEmpty()) {
				done();
			} else {
				ListBroadcasts(request, next, add, done);
			}
		},
		{});
}
static QString BroadcastLabel(const QJsonObject &b)
{
	auto snippet = b.value("snippet").toObject();
	auto time = QDateTime::fromString(snippet.value("scheduledStartTime").toString(), Qt::ISODate);
	const auto status = b.value("status").toObject();
	const auto state = status.value("lifeCycleStatus").toString();
	QStringList fields{snippet.value("title").toString()};
	if (time.isValid()) {
		fields << time.toLocalTime().toString("dd MMM HH:mm");
	}
	if (!state.isEmpty()) {
		fields << (state == "live" ? QString("Live on YouTube") : state);
	}
	const auto privacy = status.value("privacyStatus").toString();
	if (!privacy.isEmpty()) {
		fields << privacy;
	}
	const auto autoStart = b.value("contentDetails").toObject().value("enableAutoStart");
	if (state != "live" && autoStart.isBool()) {
		fields << (autoStart.toBool() ? "auto-start on" : "manual Go live");
	}
	return fields.join(" · ");
}
static void ResolveBroadcast(Call request, QJsonObject event, std::function<void(QString, QString)> done,
			     std::function<void(QString)> fail)
{
	auto id = event.value("id").toString();
	auto expected = Bound(event);
	request("GET", api + "liveBroadcasts", {{"part", parts}, {"id", id}}, {}, {},
		[=](QJsonObject r) {
			auto b = r.value("items").toArray().at(0).toObject();
			auto bound = Bound(b), state = b.value("status").toObject().value("lifeCycleStatus").toString();
			if (b.value("id").toString() != id || bound.isEmpty() || bound != expected ||
			    state == "complete" || state == "revoked") {
				fail("The broadcast or its encoder assignment changed. Refresh the broadcast list.");
				return;
			}
			request("GET", api + "liveStreams", {{"part", "id,cdn"}, {"id", bound}}, {}, {},
				[=](QJsonObject r) {
					auto stream = r.value("items").toArray().at(0).toObject();
					auto cdn = stream.value("cdn").toObject();
					auto ingest = cdn.value("ingestionInfo").toObject();
					auto key = ingest.value("streamName").toString();
					QUrl endpoint(ingest.value("rtmpsIngestionAddress").toString());
					if (stream.value("id").toString() != bound ||
					    cdn.value("ingestionType").toString() != "rtmp" || key.isEmpty() ||
					    endpoint.scheme() != "rtmps" || !endpoint.host().endsWith(".youtube.com")) {
						fail("Choose a YouTube encoder broadcast with an RTMP stream assigned.");
						return;
					}
					done(endpoint.toString(), key);
				},
				{});
		},
		{});
}

class Editor : public QDialog {
	YoutubeClient client{this};
	QString laneName, linkedId, streamId, imagePath, partial;
	LinkBroadcast link;
	QJsonObject draft, selected;
	std::function<void(QJsonObject)> storeDraft;
	std::function<void(std::function<void()>)> authorize;
	Call request;
	QComboBox *events, *privacy;
	QLineEdit *title;
	QCheckBox *reschedule;
	QDateTimeEdit *startTime;
	QPlainTextEdit *description;
	QLabel *message, *preview;
	QWidget *fields;
	QPushButton *find, *forget, *publish, *save, *restore, *use;
	bool busy = false;

public:
	Editor(QWidget *parent, QString lane, QString linked, QJsonObject d, std::function<void(QJsonObject)> persist,
	       LinkBroadcast linkLane)
		: QDialog(parent),
		  laneName(lane),
		  linkedId(linked),
		  link(linkLane),
		  draft(d),
		  storeDraft(persist)
	{
		setWindowTitle(laneName + " · YouTube broadcast");
		resize(610, 530);
		auto *layout = new QVBoxLayout(this);
		auto *account = new QHBoxLayout;
		find = new QPushButton(this);
		forget = new QPushButton("Forget sign-in", this);
		account->addWidget(find);
		account->addWidget(forget);
		account->addStretch();
		layout->addLayout(account);
		events = new QComboBox(this);
		events->addItem("Select a channel broadcast");
		auto *eventRow = new QHBoxLayout;
		eventRow->addWidget(events, 1);
		use = new QPushButton("Use for this lane", this);
		eventRow->addWidget(use);
		layout->addLayout(eventRow);
		connect(use, &QPushButton::clicked, this, [this] { LinkSelected(); });
		fields = new QWidget(this);
		auto *form = new QFormLayout(fields);
		title = new QLineEdit(fields);
		title->setMaxLength(100);
		description = new QPlainTextEdit(fields);
		description->setMaximumHeight(96);
		privacy = new QComboBox(fields);
		for (const auto &v : QStringList{"Private", "Unlisted", "Public"}) {
			privacy->addItem(v, v.toLower());
		}
		form->addRow("Broadcast title", title);
		form->addRow("Description", description);
		form->addRow("Privacy", privacy);
		auto *timeRow = new QHBoxLayout;
		reschedule = new QCheckBox("Change start", fields);
		startTime = new QDateTimeEdit(fields);
		startTime->setCalendarPopup(true);
		startTime->setDisplayFormat("dd MMM yyyy  HH:mm");
		timeRow->addWidget(reschedule);
		timeRow->addWidget(startTime);
		form->addRow("Local time", timeRow);
		connect(reschedule, &QCheckBox::toggled, startTime, &QDateTimeEdit::setEnabled);
		auto *images = new QHBoxLayout;
		preview = new QLabel(fields);
		preview->setTextFormat(Qt::PlainText);
		preview->setMinimumHeight(64);
		auto *choose = new QPushButton("Choose image…", fields);
		auto *clear = new QPushButton("Clear selection", fields);
		images->addWidget(choose);
		images->addWidget(clear);
		images->addStretch();
		form->addRow("Thumbnail", preview);
		form->addRow("", images);
		layout->addWidget(fields);
		message = new QLabel(this);
		message->setTextFormat(Qt::PlainText);
		message->setWordWrap(true);
		layout->addWidget(message);
		layout->addStretch();
		auto *buttons = new QHBoxLayout;
		restore = new QPushButton("Use saved draft", this);
		save = new QPushButton("Save draft", this);
		publish = new QPushButton("Update YouTube", this);
		auto *close = new QPushButton("Close", this);
		buttons->addWidget(restore);
		buttons->addWidget(save);
		buttons->addStretch();
		buttons->addWidget(publish);
		buttons->addWidget(close);
		layout->addLayout(buttons);
		ShowFields(draft);
		SetBusy(false);
		message->setText(
			"First connection: choose a Google Desktop OAuth client JSON with YouTube Data API v3 enabled, then sign in. Choose a broadcast and click Use for this lane to retrieve its key.");
		client.error = [this](QString reason) {
			Finish(partial + reason);
		};
		client.status = [this](QString s) {
			message->setText(s);
		};
		authorize = [this](auto ready) {
			client.Authorize(ready);
		};
		request = [this](auto method, auto path, auto q, auto body, auto type, auto done, auto etag) {
			client.Api(method, path, q, body, type, done, etag);
		};
		connect(close, &QPushButton::clicked, this, &QDialog::reject);
		connect(find, &QPushButton::clicked, this, [this] { Discover(); });
		connect(forget, &QPushButton::clicked, this, [this] {
			client.Forget();
			ResetEvents();
			Finish("Saved Google sign-in removed from this PC.");
		});
		connect(events, &QComboBox::currentIndexChanged, this, [this](int index) {
			selected = events->itemData(index).toJsonObject();
			streamId.clear();
			if (!selected.isEmpty()) {
				ShowFields(Fields(selected));
				message->setText(
					Bound(selected).isEmpty()
						? "Assign an encoder stream to this broadcast in YouTube Studio, then refresh."
						: "Click Use for this lane to retrieve and save its streaming destination.");
			}
			SetBusy(false);
		});
		connect(restore, &QPushButton::clicked, this, [this] {
			ShowFields(draft);
			message->setText("Draft loaded. Review it before updating YouTube.");
		});
		connect(save, &QPushButton::clicked, this, [this] {
			draft = Values();
			storeDraft(draft);
			Finish("Draft saved for " + laneName + ".");
		});
		connect(publish, &QPushButton::clicked, this, [this] { Publish(); });
		connect(choose, &QPushButton::clicked, this, [this] {
			auto path = QFileDialog::getOpenFileName(this, "Select YouTube thumbnail", {},
								 "JPEG or PNG (*.jpg *.jpeg *.png)");
			if (path.isEmpty()) {
				return;
			}
			QString issue = SetImage(path);
			if (!issue.isEmpty()) {
				message->setText(issue);
			}
		});
		connect(clear, &QPushButton::clicked, this, [this] { SetImage({}); });
	}

	void OpenSavedBroadcast(QString key)
	{
		if (linkedId.isEmpty() || key.isEmpty() || !client.HasSession()) {
			return;
		}
		SetBusy(true);
		QTimer::singleShot(0, this, [this, key] { LoadLinked(key); });
	}

private:
	void LoadLinked(QString key)
	{
		SetBusy(true);
		message->setText("Loading this lane’s broadcast…");
		authorize([this, key] {
			request("GET", api + "liveBroadcasts", {{"part", parts}, {"id", linkedId}}, {}, {},
				[this, key](QJsonObject r) {
					const auto b = r.value("items").toArray().at(0).toObject();
					if (b.value("id").toString() != linkedId || Bound(b).isEmpty()) {
						Finish("The saved broadcast is unavailable. Use Set up YouTube to choose another.");
						return;
					}
					ResolveBroadcast(
						request, b,
						[this, b, key](QString, QString currentKey) {
							if (currentKey != key) {
								Finish("The broadcast’s stream key changed. Open Set up YouTube to choose its replacement, or use Find broadcasts to relink it.");
								return;
							}
							ResetEvents();
							events->addItem(BroadcastLabel(b), b);
							events->setCurrentIndex(1);
							streamId = Bound(b);
							Finish("Editing " + laneName + "’s linked broadcast.");
						},
						[this](QString why) { Finish(why); });
				},
				{});
		});
	}

	QJsonObject Values() const
	{
		return {{"title", title->text().trimmed()},
			{"description", description->toPlainText()},
			{"privacy", privacy->currentData().toString()},
			{"thumbnail", imagePath},
			{"newStart", reschedule->isEnabled() && reschedule->isChecked()
					     ? startTime->dateTime().toUTC().toString(Qt::ISODate)
					     : QString()}};
	}
	void ShowFields(QJsonObject data)
	{
		title->setText(data.value("title").toString(laneName));
		description->setPlainText(data.value("description").toString());
		privacy->setCurrentIndex(std::max(0, privacy->findData(data.value("privacy").toString("private"))));
		const QString state = selected.value("status").toObject().value("lifeCycleStatus").toString();
		reschedule->setEnabled(selected.isEmpty() || state == "ready" || state == "created");
		const auto savedStart = data.value("newStart").toString();
		auto time = QDateTime::fromString(
			savedStart.isEmpty() ? data.value("scheduled").toString() : savedStart, Qt::ISODate);
		startTime->setDateTime(time.isValid() ? time.toLocalTime()
						      : QDateTime::currentDateTime().addSecs(3600));
		reschedule->setChecked(reschedule->isEnabled() && !savedStart.isEmpty());
		startTime->setEnabled(reschedule->isChecked());
		SetImage({});
		const auto path = data.value("thumbnail").toString();
		if (!path.isEmpty()) {
			auto issue = SetImage(path);
			if (!issue.isEmpty()) {
				imagePath = path;
				preview->setText(issue);
			}
		}
	}
	static QString ReadImage(const QString &path, QByteArray &bytes, QByteArray &mime, QImage *small = nullptr)
	{
		QFile file(path);
		if (!file.open(QIODevice::ReadOnly) || file.size() < 1 || file.size() > 2 * 1024 * 1024) {
			return "Choose a readable JPEG or PNG up to 2 MB.";
		}
		bytes = file.read(2 * 1024 * 1024 + 1);
		if (bytes.size() > 2 * 1024 * 1024) {
			return "Thumbnail exceeds 2 MB.";
		}
		QBuffer buffer(&bytes);
		buffer.open(QIODevice::ReadOnly);
		QImageReader reader(&buffer);
		const auto format = reader.format();
		const auto size = reader.size();
		if ((format != "jpeg" && format != "png") || !size.isValid() ||
		    qint64(size.width()) * size.height() > 32000000) {
			return "Invalid thumbnail. Choose a JPEG or PNG under 32 megapixels.";
		}
		mime = format == "jpeg" ? "image/jpeg" : "image/png";
		reader.setScaledSize(size.scaled(160, 90, Qt::KeepAspectRatio));
		const auto img = reader.read();
		if (img.isNull()) {
			return "Could not decode this image.";
		}
		if (small) {
			*small = img;
		}
		return {};
	}
	QString SetImage(const QString &path)
	{
		if (path.isEmpty()) {
			imagePath.clear();
			preview->setText("Keep current YouTube thumbnail");
			return {};
		}
		QByteArray data, mime;
		QImage image;
		auto error = ReadImage(path, data, mime, &image);
		if (!error.isEmpty()) {
			return error;
		}
		imagePath = path;
		preview->setPixmap(QPixmap::fromImage(image));
		return {};
	}
	void SetBusy(bool active)
	{
		busy = active;
		find->setText(client.HasSession() ? "Find broadcasts" : "Connect YouTube");
		find->setEnabled(!busy);
		forget->setEnabled(!busy && client.HasSession());
		events->setEnabled(!busy && events->count() > 1);
		fields->setEnabled(!busy);
		use->setVisible(streamId.isEmpty());
		use->setEnabled(!busy && !Bound(selected).isEmpty());
		publish->setEnabled(!busy && !streamId.isEmpty());
		save->setEnabled(!busy);
		restore->setEnabled(!busy && !draft.isEmpty());
	}
	void Finish(QString info)
	{
		partial.clear();
		SetBusy(false);
		message->setText(info);
	}
	void ResetEvents()
	{
		events->setCurrentIndex(0);
		while (events->count() > 1) {
			events->removeItem(events->count() - 1);
		}
		selected = {};
		streamId.clear();
	}
	void Discover()
	{
		ResetEvents();
		SetBusy(true);
		message->setText("Connecting to YouTube…");
		authorize([this] { Page({}); });
	}
	void Page(QString page)
	{
		ListBroadcasts(
			request, page, [this](QJsonObject b) { events->addItem(BroadcastLabel(b), b); },
			[this] {
				for (int i = 1; i < events->count(); ++i) {
					if (events->itemData(i).toJsonObject().value("id").toString() == linkedId) {
						events->setCurrentIndex(i);
						break;
					}
				}
				Finish(events->count() > 1
					       ? "Select the lane’s broadcast."
					       : "Use Create broadcasts in Set up YouTube on the Streams dashboard.");
			});
	}
	void LinkSelected()
	{
		if (busy || Bound(selected).isEmpty()) {
			return;
		}
		SetBusy(true);
		streamId.clear();
		message->setText("Retrieving the selected broadcast’s encoder destination…");
		authorize([this] {
			ResolveBroadcast(
				request, selected,
				[this](QString server, QString key) {
					auto id = selected.value("id").toString();
					auto problem = link(id, server, key);
					if (!problem.isEmpty()) {
						Finish(problem);
						return;
					}
					linkedId = id;
					streamId = Bound(selected);
					Finish("Broadcast linked to " + laneName + ".");
				},
				[this](QString problem) { Finish(problem); });
		});
	}
	void Publish()
	{
		if (busy || selected.isEmpty()) {
			return;
		}
		auto data = Values();
		const QString name = data.value("title").toString(), desc = data.value("description").toString();
		if (name.isEmpty() || name.contains('<') || name.contains('>') || desc.contains('<') ||
		    desc.contains('>') || desc.toUtf8().size() > 5000) {
			Finish("Enter a title and a description under 5,001 bytes. Remove angle brackets.");
			return;
		}
		QByteArray bytes, mime;
		if (!imagePath.isEmpty()) {
			auto issue = ReadImage(imagePath, bytes, mime);
			if (!issue.isEmpty()) {
				Finish(issue);
				return;
			}
		}
		SetBusy(true);
		message->setText("Checking the broadcast before saving…");
		const QString id = selected.value("id").toString();
		authorize([=] {
			request("GET", api + "liveBroadcasts", {{"part", parts}, {"id", id}}, {}, {},
				[=](QJsonObject r) {
					const auto list = r.value("items").toArray();
					const auto fresh = list.isEmpty() ? QJsonObject() : list.first().toObject();
					if (fresh.value("id").toString() != id || Bound(fresh) != streamId ||
					    Fields(fresh) != Fields(selected)) {
						Finish("This broadcast changed on YouTube. Save a draft, then find and reload the broadcast.");
						return;
					}
					const auto before = Fields(fresh);
					const QString newStart = data.value("newStart").toString();
					bool changeTime =
						!newStart.isEmpty() &&
						QDateTime::fromString(newStart, Qt::ISODate) !=
							QDateTime::fromString(before.value("scheduled").toString(),
									      Qt::ISODate);
					if (changeTime) {
						const auto time = QDateTime::fromString(newStart, Qt::ISODate);
						const auto end =
							QDateTime::fromString(fresh.value("snippet")
										      .toObject()
										      .value("scheduledEndTime")
										      .toString(),
									      Qt::ISODate);
						const auto state = fresh.value("status")
									   .toObject()
									   .value("lifeCycleStatus")
									   .toString();
						if ((state != "ready" && state != "created") ||
						    time <= QDateTime::currentDateTimeUtc() ||
						    (end.isValid() && time >= end)) {
							Finish("Choose a future start before the scheduled end of an upcoming broadcast.");
							return;
						}
					}
					QJsonObject body{{"id", id}};
					QStringList changed;
					if (before.value("title") != name || before.value("description") != desc ||
					    changeTime) {
						const auto snippet = fresh.value("snippet").toObject();
						QJsonObject update{{"title", name},
								   {"description", desc},
								   {"scheduledStartTime",
								    snippet.value("scheduledStartTime")}};
						if (changeTime) {
							update.insert("scheduledStartTime", newStart);
						}
						if (snippet.contains("scheduledEndTime")) {
							update.insert("scheduledEndTime",
								      snippet.value("scheduledEndTime"));
						}
						body.insert("snippet", update);
						changed << "snippet";
					}
					if (before.value("privacy") != data.value("privacy")) {
						body.insert("status",
							    QJsonObject{{"privacyStatus", data.value("privacy")}});
						changed << "status";
					}
					auto upload = [=] {
						if (bytes.isEmpty()) {
							Finish(changed.isEmpty() ? "No changes to send."
										 : "YouTube broadcast updated.");
							return;
						}
						if (!changed.isEmpty()) {
							partial = "Broadcast details saved. Thumbnail upload failed. ";
						}
						request("POST", "/upload/youtube/v3/thumbnails/set",
							{{"videoId", id}, {"uploadType", "media"}}, bytes, mime,
							[this](QJsonObject) {
								SetImage({});
								Finish("YouTube thumbnail and broadcast details are up to date.");
							},
							{});
					};
					if (changed.isEmpty()) {
						upload();
						return;
					}
					request(
						"PUT", api + "liveBroadcasts", {{"part", changed.join(',')}},
						QJsonDocument(body).toJson(QJsonDocument::Compact), "application/json",
						[=](QJsonObject updated) {
							for (const auto &part : changed) {
								selected.insert(part, updated.value(part));
							}
							events->setItemData(events->currentIndex(), selected);
							events->setItemText(events->currentIndex(),
									    BroadcastLabel(selected));
							upload();
						},
						fresh.value("etag").toString().toUtf8());
				},
				{});
		});
	}
#ifdef STROUDBOWL_UI_TESTS
	friend QString TestYoutubeEditor(QWidget *);
#endif
};
static QJsonObject Ingestion(QJsonObject stream)
{
	return stream.value("cdn").toObject().value("ingestionInfo").toObject();
}
static void ListReusableStreams(Call request, QString page, std::function<void(QJsonObject)> add,
				std::function<void()> done)
{
	QUrlQuery query{{"part", "id,snippet,cdn,status"}, {"mine", "true"}, {"maxResults", "50"}};
	if (!page.isEmpty()) {
		query.addQueryItem("pageToken", page);
	}
	request("GET", api + "liveStreams", query, {}, {},
		[=](QJsonObject response) {
			for (const auto &item : response.value("items").toArray()) {
				add(item.toObject());
			}
			auto next = response.value("nextPageToken").toString();
			if (next.isEmpty()) {
				done();
			} else {
				ListReusableStreams(request, next, add, done);
			}
		},
		{});
}
struct PlannedBroadcast {
	int lane;
	QString title;
};
class SetupDialog : public QDialog {
	QVector<YoutubeLane> lanes;
	SaveAssignments commit;
	YoutubeClient client{this};
	Call request;
	std::function<void(std::function<void()>)> authorize;
	QPushButton *connectButton, *saveButton, *createButton, *closeButton;
	QVector<QJsonObject> broadcasts, streams;
	QVector<PlannedBroadcast> plan;
	int position = 0;
	QDateTime scheduled;
	QString visibility;
	bool autoStart = true, forKids = false;
	bool creating = false;
	std::function<bool(QJsonObject)> confirmResume;
	void Inventory(std::function<void()> done)
	{
		broadcasts.clear();
		streams.clear();
		ListBroadcasts(
			request, {}, [this](QJsonObject b) { broadcasts.append(b); },
			[this, done] {
				ListReusableStreams(request, {}, [this](QJsonObject s) { streams.append(s); }, done);
			});
	}
	QString StreamKey(const QJsonObject &s) const { return Ingestion(s).value("streamName").toString(); }
	QJsonObject StreamForKey(const QString &key) const
	{
		if (!key.isEmpty()) {
			for (const auto &s : streams) {
				if (StreamKey(s) == key) {
					return s;
				}
			}
		}
		return {};
	}
	bool HasCurrentEvent(int i) const
	{
		for (const auto &b : broadcasts) {
			if (b.value("id").toString() == lanes[i].broadcastId) {
				return true;
			}
		}
		return false;
	}
	void ChooseNew()
	{
		QDialog d(this);
		connect(this, &QDialog::finished, &d, &QDialog::reject);
		d.setWindowTitle("Create lane broadcasts");
		auto *layout = new QVBoxLayout(&d);
		auto *hint = new QLabel(
			"Select lanes and enter their YouTube titles. A lane with an existing broadcast on its key will link to that broadcast.",
			&d);
		hint->setWordWrap(true);
		layout->addWidget(hint);
		auto *scroll = new QScrollArea(&d);
		scroll->setWidgetResizable(true);
		auto *rows = new QWidget(scroll);
		auto *form = new QFormLayout(rows);
		QVector<QCheckBox *> checks;
		QVector<QLineEdit *> titles;
		for (int i = 0; i < lanes.size(); ++i) {
			const auto &lane = lanes[i];
			bool eligible = !lane.running && !HasCurrentEvent(i);
			auto *check = new QCheckBox(lane.name, rows);
			auto *title = new QLineEdit(lane.name, rows);
			title->setMaxLength(100);
			const auto streamId = StreamForKey(lane.key).value("id").toString();
			if (eligible && !streamId.isEmpty()) {
				for (const auto &event : broadcasts) {
					if (Bound(event) == streamId) {
						title->setText(
							event.value("snippet").toObject().value("title").toString());
						title->setReadOnly(true);
						title->setToolTip(
							"Existing broadcast on this lane's key. Its YouTube settings will be kept.");
						break;
					}
				}
			}
			if (!eligible) {
				title->setText(lane.running ? "Streaming" : "Already linked");
			}
			check->setChecked(eligible);
			check->setEnabled(eligible);
			title->setEnabled(eligible);
			connect(check, &QCheckBox::toggled, title, &QWidget::setEnabled);
			form->addRow(check, title);
			checks.append(check);
			titles.append(title);
		}
		scroll->setWidget(rows);
		layout->addWidget(scroll);
		auto *options = new QFormLayout;
		auto *privacy = new QComboBox(&d);
		privacy->addItems({"private", "unlisted", "public"});
		auto *audience = new QComboBox(&d);
		audience->addItems({"Choose audience", "Not made for kids", "Made for kids"});
		auto *start = new QDateTimeEdit(QDateTime::currentDateTime().addSecs(600), &d);
		start->setCalendarPopup(true);
		start->setDisplayFormat("dd MMM yyyy HH:mm");
		auto *automatic = new QCheckBox("Go live when the lane starts sending video", &d);
		automatic->setChecked(true);
		options->addRow("New broadcast privacy", privacy);
		options->addRow("Audience", audience);
		options->addRow("Scheduled start (local)", start);
		options->addRow(automatic);
		layout->addLayout(options);
		auto *feedback = new QLabel(&d);
		feedback->setWordWrap(true);
		layout->addWidget(feedback);
		auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &d);
		auto *go = buttons->addButton("Create and link", QDialogButtonBox::AcceptRole);
		layout->addWidget(buttons);
		connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
		connect(go, &QPushButton::clicked, &d, [&] {
			plan.clear();
			QSet<QString> names;
			for (int i = 0; i < lanes.size(); ++i) {
				if (!checks[i]->isChecked()) {
					continue;
				}
				auto title = titles[i]->text().trimmed();
				if (title.isEmpty() || names.contains(title.toCaseFolded())) {
					feedback->setText("Give each selected lane a different, non-empty title.");
					return;
				}
				names.insert(title.toCaseFolded());
				plan.append({i, title});
			}
			if (plan.isEmpty() || !audience->currentIndex() ||
			    start->dateTime() <= QDateTime::currentDateTime()) {
				feedback->setText(
					"Select at least one lane, choose its audience, and set a future start time.");
				return;
			}
			scheduled = start->dateTime().toUTC();
			visibility = privacy->currentText();
			autoStart = automatic->isChecked();
			forKids = audience->currentIndex() == 2;
			d.accept();
		});
		d.resize(540, 460);
		if (d.exec() != QDialog::Accepted) {
			plan.clear();
			State(false);
			status->setText("Broadcast setup ready.");
			return;
		}
		position = 0;
		creating = true;
		State(true);
		NextCreation();
	}
	void SaveCreated(QJsonObject event, QJsonObject stream)
	{
		auto row = plan[position].lane;
		auto id = event.value("id").toString(), key = StreamKey(stream);
		QUrl server(Ingestion(stream).value("rtmpsIngestionAddress").toString());
		if (id.isEmpty() || Bound(event) != stream.value("id").toString() || key.isEmpty() ||
		    stream.value("cdn").toObject().value("ingestionType").toString() != "rtmp" ||
		    server.scheme() != "rtmps" || !server.host().endsWith(".youtube.com")) {
			Fail("YouTube did not confirm the encoder assignment.");
			return;
		}
		auto problem = commit({{row, id, server.toString(), key}});
		if (!problem.isEmpty()) {
			Fail(problem);
			return;
		}
		lanes[row].broadcastId = id;
		lanes[row].key = key;
		++position;
		NextCreation();
	}
	void BindCreated(QJsonObject event, QJsonObject stream)
	{
		auto id = event.value("id").toString(), streamId = stream.value("id").toString();
		auto cdn = stream.value("cdn").toObject();
		QUrl endpoint(Ingestion(stream).value("rtmpsIngestionAddress").toString());
		if (id.isEmpty() || streamId.isEmpty() || StreamKey(stream).isEmpty() ||
		    cdn.value("ingestionType") != "rtmp" || endpoint.scheme() != "rtmps" ||
		    !endpoint.host().endsWith(".youtube.com")) {
			Fail("YouTube returned incomplete event or stream details.");
			return;
		}
		request("GET", api + "liveBroadcasts", {{"id", id}, {"part", parts}}, {}, {},
			[=](QJsonObject response) {
				auto fresh = response.value("items").toArray().at(0).toObject();
				if (fresh.value("id").toString() != id) {
					Fail("The broadcast is no longer available.");
					return;
				}
				auto state = fresh.value("status").toObject().value("lifeCycleStatus").toString();
				if (state == "complete" || state == "revoked") {
					Fail("This broadcast has ended.");
					return;
				}
				if (Bound(fresh) == streamId) {
					SaveCreated(fresh, stream);
					return;
				}
				if (!Bound(fresh).isEmpty() ||
				    fresh.value("status").toObject().value("lifeCycleStatus") != "created") {
					Fail("The broadcast changed. Refresh before trying again.");
					return;
				}
				request("POST", api + "liveBroadcasts/bind",
					{{"id", id}, {"streamId", streamId}, {"part", parts}}, {}, {},
					[=](QJsonObject bound) {
						if (bound.value("id").toString() != id) {
							Fail("YouTube did not confirm the broadcast ID.");
							return;
						}
						broadcasts.append(bound);
						SaveCreated(bound, stream);
					},
					{});
			},
			{});
	}
	void EnsureStream(QJsonObject event, QJsonObject stream)
	{
		if (!stream.isEmpty()) {
			BindCreated(event, stream);
			return;
		}
		// A broadcast ID is stable across retries, including after a lost insert response.
		QString title = "StroudBowl - " + event.value("id").toString();
		for (const auto &s : streams) {
			if (s.value("snippet").toObject().value("title") == title) {
				BindCreated(event, s);
				return;
			}
		}
		QJsonObject body{
			{"snippet", QJsonObject{{"title", title}}},
			{"cdn",
			 QJsonObject{{"ingestionType", "rtmp"}, {"resolution", "variable"}, {"frameRate", "variable"}}},
			{"contentDetails", QJsonObject{{"isReusable", true}}}};
		request("POST", api + "liveStreams", {{"part", "id,snippet,cdn,contentDetails"}},
			QJsonDocument(body).toJson(), "application/json",
			[=](QJsonObject s) {
				streams.append(s);
				BindCreated(event, s);
			},
			{});
	}
	void NextCreation()
	{
		if (position == plan.size()) {
			const auto count = position;
			creating = false;
			Load(QString("%1 lane broadcast(s) linked. ").arg(count));
			return;
		}
		const auto entry = plan[position];
		const auto &lane = lanes[entry.lane];
		status->setText("Setting up " + lane.name + "…");
		auto stream = StreamForKey(lane.key);
		if (!lane.key.isEmpty() && stream.isEmpty()) {
			Fail("The saved key was not found among this channel's reusable stream keys. Check the signed-in channel and lane key.");
			return;
		}
		for (int i = 0; i < lanes.size(); ++i) {
			if (i != entry.lane && !lane.key.isEmpty() && lane.key == lanes[i].key) {
				Fail("This key is also assigned to " + lanes[i].name + ". Give each lane its own key.");
				return;
			}
		}
		auto streamId = stream.value("id").toString();
		QVector<QJsonObject> bound, matching;
		for (const auto &b : broadcasts) {
			if (!streamId.isEmpty() && Bound(b) == streamId) {
				bound.append(b);
			} else if (b.value("snippet").toObject().value("title").toString().compare(
					   entry.title, Qt::CaseInsensitive) == 0) {
				matching.append(b);
			}
		}
		if (bound.size() > 1) {
			Fail("Several broadcasts use this key. Select the intended event in Set up YouTube.");
			return;
		}
		if (bound.size() == 1) {
			BindCreated(bound.first(), stream);
			return;
		}
		if (stream.value("status").toObject().value("streamStatus") == "active") {
			Fail("This key is receiving video. Stop its encoder before creating a broadcast.");
			return;
		}
		if (!matching.isEmpty()) {
			if (matching.size() != 1 || !Bound(matching.first()).isEmpty() ||
			    matching.first().value("status").toObject().value("lifeCycleStatus") != "created") {
				Fail("Another broadcast uses that title. Choose a distinct title or select the existing broadcast in setup.");
				return;
			}
			if (!confirmResume(matching.first())) {
				Fail("Existing broadcast was left as scheduled.");
				return;
			}
			EnsureStream(matching.first(), stream);
			return;
		}
		QJsonObject body{
			{"snippet",
			 QJsonObject{{"title", entry.title}, {"scheduledStartTime", scheduled.toString(Qt::ISODate)}}},
			{"status", QJsonObject{{"privacyStatus", visibility}, {"selfDeclaredMadeForKids", forKids}}},
			{"contentDetails",
			 QJsonObject{{"enableAutoStart", autoStart},
				     {"monitorStream", QJsonObject{{"enableMonitorStream", false}}}}}};
		request("POST", api + "liveBroadcasts", {{"part", parts}}, QJsonDocument(body).toJson(),
			"application/json",
			[=](QJsonObject event) {
				if (event.value("id").toString().isEmpty()) {
					Fail("YouTube did not return a broadcast ID. Refresh before retrying.");
					return;
				}
				EnsureStream(event, stream);
			},
			{});
	}
	QLabel *status;
	QVector<QComboBox *> pickers;
	QVector<YoutubeAssignment> pending;
	bool busy = false;
	void State(bool working)
	{
		busy = working;
		connectButton->setEnabled(!busy);
		createButton->setEnabled(!busy);
		closeButton->setEnabled(!creating);
		bool changed = false;
		for (int i = 0; i < pickers.size(); ++i) {
			auto *box = pickers[i];
			box->setEnabled(!busy && !lanes[i].running && box->count() > 1);
			changed |= !lanes[i].running && box->currentIndex() > 0 &&
				   box->currentData().toJsonObject().value("id").toString() != lanes[i].broadcastId;
		}
		saveButton->setEnabled(!busy && changed);
	}
	void Fail(QString why)
	{
		pending.clear();
		if (creating) {
			why = QString("%1 lane(s) linked. %2: %3")
				      .arg(position)
				      .arg(lanes[plan[position].lane].name, why);
			creating = false;
			for (auto *box : pickers) {
				QSignalBlocker block(box);
				box->setCurrentIndex(0);
			}
		}
		status->setText(why);
		State(false);
	}
	void Load(QString prefix = {})
	{
		State(true);
		status->setText("Connecting to YouTube…");
		authorize([this, prefix] {
			auto items = std::make_shared<QVector<QJsonObject>>();
			ListBroadcasts(
				request, {},
				[items](QJsonObject b) {
					if (!Bound(b).isEmpty()) {
						items->append(b);
					}
				},
				[this, items, prefix] {
					for (int i = 0; i < lanes.size(); ++i) {
						auto *box = pickers[i];
						QSignalBlocker block(box);
						box->clear();
						box->addItem(lanes[i].broadcastId.isEmpty() ? "Skip this lane"
											    : "Keep current broadcast");
						int saved = 0, match = 0, matches = 0;
						for (const auto &b : *items) {
							box->addItem(BroadcastLabel(b), b);
							if (b.value("id").toString() == lanes[i].broadcastId) {
								saved = box->count() - 1;
							}
							if (b.value("snippet")
								    .toObject()
								    .value("title")
								    .toString()
								    .compare(lanes[i].name, Qt::CaseInsensitive) == 0) {
								++matches;
								match = box->count() - 1;
							}
						}
						box->setCurrentIndex(saved ? saved
									   : (lanes[i].broadcastId.isEmpty() &&
											      matches == 1 &&
											      !lanes[i].running
										      ? match
										      : 0));
					}
					QSet<QString> destinations;
					for (const auto &event : *items) {
						destinations.insert(Bound(event));
					}
					QString info =
						QString("%1 encoder broadcast(s), %2 distinct stream key(s), %3 lane(s).")
							.arg(items->size())
							.arg(destinations.size())
							.arg(lanes.size());
					if (destinations.size() < lanes.size()) {
						info += " Use Create broadcasts to set up the missing lanes.";
					} else {
						info += " Review the lane assignments, then save.";
					}
					status->setText(prefix + info);
					connectButton->setText("Refresh broadcasts");
					State(false);
				});
		});
	}
	void ResolveNext(int i)
	{
		while (i < lanes.size()) {
			auto chosen = pickers[i]->currentData().toJsonObject();
			auto id = chosen.value("id").toString();
			if (!lanes[i].running && !id.isEmpty() && id != lanes[i].broadcastId) {
				status->setText("Checking " + lanes[i].name + "…");
				ResolveBroadcast(
					request, chosen,
					[this, i, id](QString server, QString key) {
						pending.append({i, id, server, key});
						ResolveNext(i + 1);
					},
					[this, i](QString why) { Fail(lanes[i].name + ": " + why); });
				return;
			}
			++i;
		}
		auto problem = commit(pending);
		pending.clear();
		if (!problem.isEmpty()) {
			Fail(problem);
			return;
		}
		accept();
	}
	void Save()
	{
		QSet<QString> ids;
		for (int i = 0; i < lanes.size(); ++i) {
			auto id = pickers[i]->currentData().toJsonObject().value("id").toString(lanes[i].broadcastId);
			if (id.isEmpty()) {
				continue;
			}
			if (ids.contains(id)) {
				Fail("Choose a different broadcast for " + lanes[i].name + ".");
				return;
			}
			ids.insert(id);
		}
		pending.clear();
		State(true);
		authorize([this] { ResolveNext(0); });
	}

public:
	void reject() override
	{
		if (!creating) {
			QDialog::reject();
		}
	}
	SetupDialog(QWidget *parent, QVector<YoutubeLane> rows, SaveAssignments save)
		: QDialog(parent),
		  lanes(rows),
		  commit(save)
	{
		setWindowTitle("Set up YouTube");
		resize(570, 390);
		auto *layout = new QVBoxLayout(this);
		status = new QLabel(this);
		status->setTextFormat(Qt::PlainText);
		status->setWordWrap(true);
		status->setText("Connect your channel to choose a broadcast for each lane.");
		layout->addWidget(status);
		connectButton =
			new QPushButton(client.HasSession() ? "Refresh broadcasts" : "Sign in to YouTube", this);
		auto *tools = new QHBoxLayout;
		createButton = new QPushButton("Create broadcasts…", this);
		tools->addWidget(connectButton);
		tools->addWidget(createButton);
		tools->addStretch();
		layout->addLayout(tools);
		confirmResume = [this](const QJsonObject &b) {
			return QMessageBox::question(
				       this, "Link existing broadcast",
				       "An unassigned broadcast already has this title:\n" + BroadcastLabel(b) +
					       "\nLink it using its existing privacy and start settings?",
				       QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
		};
		connect(createButton, &QPushButton::clicked, this, [this] {
			State(true);
			status->setText("Checking this channel's broadcasts and stream keys…");
			authorize([this] { Inventory([this] { ChooseNew(); }); });
		});
		auto *scroll = new QScrollArea(this);
		scroll->setWidgetResizable(true);
		auto *rowsWidget = new QWidget(scroll);
		auto *form = new QFormLayout(rowsWidget);
		for (const auto &lane : lanes) {
			auto *box = new QComboBox(rowsWidget);
			box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
			box->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
			box->addItem(lane.running                 ? "Streaming"
				     : lane.broadcastId.isEmpty() ? "Choose a broadcast"
								  : "Keep current broadcast");
			auto *label = new QLabel(lane.name + (lane.running ? " (streaming)" : ""), rowsWidget);
			label->setTextFormat(Qt::PlainText);
			form->addRow(label, box);
			pickers.append(box);
			connect(box, &QComboBox::currentIndexChanged, this, [this] {
				if (!busy) {
					State(false);
				}
			});
			if (lane.owner) {
				connect(lane.owner, &QObject::destroyed, this, [this] { done(QDialog::Rejected); });
			}
		}
		scroll->setWidget(rowsWidget);
		layout->addWidget(scroll, 1);
		auto *actions = new QHBoxLayout;
		actions->addStretch();
		closeButton = new QPushButton("Close", this);
		saveButton = new QPushButton("Save lanes", this);
		saveButton->setObjectName("primary");
		actions->addWidget(closeButton);
		actions->addWidget(saveButton);
		layout->addLayout(actions);
		client.status = [this](QString s) {
			status->setText(s);
		};
		client.error = [this](QString s) {
			Fail(s);
		};
		request = [this](auto method, auto path, auto q, auto body, auto type, auto done, auto etag) {
			client.Api(method, path, q, body, type, done, etag);
		};
		authorize = [this](auto done) {
			client.Authorize(done);
		};
		connect(connectButton, &QPushButton::clicked, this, [this] { Load(); });
		connect(saveButton, &QPushButton::clicked, this, [this] { Save(); });
		connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);
		State(false);
	}
	void LoadSavedSession()
	{
		if (client.HasSession()) {
			QTimer::singleShot(0, this, [this] { Load(); });
		}
	}
#ifdef STROUDBOWL_UI_TESTS
	friend QString TestYoutubeEditor(QWidget *);
#endif
};
bool SetupYoutube(QWidget *parent, const QVector<YoutubeLane> &lanes, SaveAssignments save)
{
	SetupDialog dialog(parent, lanes, save);
	dialog.LoadSavedSession();
	return dialog.exec() == QDialog::Accepted;
}
void EditYoutube(QWidget *parent, QWidget *laneOwner, const QString &name, const QString &linkedId, const QString &key,
		 QJsonObject draft, std::function<void(QJsonObject)> save, LinkBroadcast link)
{
	Editor editor(parent, name, linkedId, draft, save, link);
	QObject::connect(laneOwner, &QObject::destroyed, &editor, &QDialog::reject);
	editor.OpenSavedBroadcast(key);
	editor.exec();
}
#ifdef STROUDBOWL_UI_TESTS
QString TestYoutubeEditor(QWidget *parent)
{
	QJsonObject saved;
	bool linked = false;
	Editor e(
		parent, "Lane test", {}, {}, [&](QJsonObject d) { saved = d; },
		[&](const QString &id, const QString &url, const QString &secret) {
			linked = id == "event1" && url == "rtmps://a.rtmps.youtube.com/live2" && secret == "local-key";
			return QString{};
		});
	if (!QSslSocket::supportsSsl()) {
		return "Qt TLS backend unavailable";
	}
	e.title->setText("Local draft");
	e.save->click();
	if (saved.value("title") != "Local draft") {
		return "Local draft save failed";
	}
	e.authorize = [](auto ready) {
		ready();
	};
	QJsonObject b{{"id", "event1"},
		      {"contentDetails", QJsonObject{{"boundStreamId", "stream1"}}},
		      {"status", QJsonObject{{"privacyStatus", "private"}, {"lifeCycleStatus", "ready"}}},
		      {"snippet", QJsonObject{{"title", "Before"}, {"scheduledStartTime", "2030-05-14T19:00:00Z"}}}};
	const auto planned = QDateTime::currentDateTimeUtc().addDays(2);
	int writes = 0, uploads = 0;
	bool conflict = false;
	e.request = [&](QByteArray method, QString path, QUrlQuery q, QByteArray body, QByteArray type,
			YoutubeClient::Reply done, QByteArray) {
		if (path.endsWith("liveStreams")) {
			QJsonObject ingest{{"streamName", "local-key"},
					   {"rtmpsIngestionAddress", "rtmps://a.rtmps.youtube.com/live2"}};
			QJsonObject stream{{"id", q.queryItemValue("id")},
					   {"cdn", QJsonObject{{"ingestionInfo", ingest}, {"ingestionType", "rtmp"}}}};
			done({{"items", QJsonArray{stream}}});
			return;
		}
		if (method == "GET") {
			auto other = b;
			other.insert("contentDetails", QJsonObject{{"boundStreamId", "different"}});
			if (conflict) {
				b.insert("contentDetails", other.value("contentDetails"));
			}
			done({{"items", q.hasQueryItem("id") ? QJsonArray{b} : QJsonArray{other, b}}});
			return;
		}
		if (method == "PUT") {
			auto metadata = QJsonDocument::fromJson(body).object();
			if (metadata.value("id") == "event1" &&
			    metadata.value("snippet").toObject().value("scheduledStartTime") ==
				    planned.toString(Qt::ISODate) &&
			    metadata.value("snippet").toObject().value("title") == "After" &&
			    metadata.value("status").toObject().value("privacyStatus") == "unlisted") {
				++writes;
			}
			b.insert("snippet", metadata.value("snippet"));
			b.insert("status", metadata.value("status"));
			done(b);
			return;
		}
		if (type == "image/png" && path.endsWith("thumbnails/set") && q.queryItemValue("videoId") == "event1" &&
		    body.startsWith("\x89PNG")) {
			++uploads;
		}
		done({});
	};
	e.find->click();
	if (e.events->count() != 3) {
		return "Broadcast key filtering failed";
	}
	e.events->setCurrentIndex(2);
	if (linked || e.publish->isEnabled()) {
		return "Browsing changed destination";
	}
	e.use->click();
	if (!linked || !e.publish->isEnabled()) {
		return "Could not link an initially keyless lane";
	}
	e.title->setText("After");
	e.privacy->setCurrentIndex(1);
	e.reschedule->setChecked(true);
	e.startTime->setDateTime(planned.toLocalTime());
	QTemporaryDir temp;
	QImage img(64, 36, QImage::Format_RGB32);
	img.fill(Qt::blue);
	auto path = temp.filePath("thumb.png");
	if (!img.save(path) || !e.SetImage(path).isEmpty()) {
		return "Thumbnail selection failed";
	}
	e.publish->click();
	if (writes != 1 || uploads != 1) {
		return "Broadcast update or thumbnail upload failed";
	}
	conflict = true;
	e.title->setText("Conflicting change");
	e.publish->click();
	if (writes != 1 || uploads != 1 || !e.message->text().contains("changed")) {
		return "Rebound event protection failed";
	}
	conflict = false;
	b.insert("contentDetails", QJsonObject{{"boundStreamId", "stream1"}});
	e.LoadLinked("local-key");
	if (!e.publish->isEnabled() || !e.use->isHidden()) {
		return "Linked broadcast did not open for editing";
	}
	int commits = 0;
	SetupDialog setup(parent, {{"Lane A", {}, nullptr, false}, {"Lane B", {}, nullptr, false}},
			  [&](const QVector<YoutubeAssignment> &batch) {
				  if (batch.size() != 2 || batch[0].key != "key-A" || batch[1].key != "key-B") {
					  return QString("Wrong destinations");
				  }
				  ++commits;
				  return QString{};
			  });
	setup.authorize = [](auto done) {
		done();
	};
	bool breakSecond = true;
	setup.request = [&](QByteArray, QString path, QUrlQuery q, QByteArray, QByteArray, YoutubeClient::Reply done,
			    QByteArray) {
		QJsonArray items;
		for (const QString letter : QStringList{"A", "B"}) {
			const bool streams = path.endsWith("liveStreams");
			auto id = (streams ? "stream-" : "event-") + letter;
			if (q.hasQueryItem("id") && q.queryItemValue("id") != id) {
				continue;
			}
			if (streams && letter == "B" && breakSecond) {
				continue;
			}
			if (streams) {
				items.append(QJsonObject{
					{"id", id},
					{"cdn", QJsonObject{{"ingestionType", "rtmp"},
							    {"ingestionInfo",
							     QJsonObject{{"rtmpsIngestionAddress",
									  "rtmps://a.rtmps.youtube.com/live2"},
									 {"streamName", "key-" + letter}}}}}});
			} else {
				items.append(QJsonObject{{"id", id},
							 {"snippet", QJsonObject{{"title", "Lane " + letter}}},
							 {"contentDetails",
							  QJsonObject{{"boundStreamId", "stream-" + letter}}}});
			}
		}
		done({{"items", items}});
	};
	setup.connectButton->click();
	if (!setup.saveButton->isEnabled() || setup.pickers[0]->currentIndex() != 1 ||
	    setup.pickers[1]->currentIndex() != 2) {
		return "Setup lane suggestions failed";
	}
	setup.pickers[1]->setCurrentIndex(1);
	setup.saveButton->click();
	if (commits || !setup.status->text().contains("different")) {
		return "Setup duplicate check failed";
	}
	setup.pickers[1]->setCurrentIndex(2);
	setup.saveButton->click();
	if (commits || !setup.status->text().contains("Lane B")) {
		return "Setup failure isolation failed";
	}
	breakSecond = false;
	setup.saveButton->click();
	if (commits != 1 || setup.result() != QDialog::Accepted) {
		return "Setup batch save failed";
	}
	// Exercise creation, an existing binding, a missing key, and a retry following a failed bind.
	QVector<YoutubeLane> rows;
	QVector<QJsonObject> channelEvents, channelStreams;
	QVector<YoutubeAssignment> savedLanes;
	QSet<QString> savedIds, savedKeys;
	auto fakeStream = [](QString id, QString key, QString title) {
		return QJsonObject{
			{"id", id},
			{"snippet", QJsonObject{{"title", title}}},
			{"cdn", QJsonObject{{"ingestionType", "rtmp"},
					    {"ingestionInfo", QJsonObject{{"streamName", key},
									  {"rtmpsIngestionAddress",
									   "rtmps://a.rtmps.youtube.com/live2"}}}}}};
	};
	for (int i = 0; i < 5; ++i) {
		QString number = QString::number(i + 1);
		QString key = i == 4 ? QString{} : "key-" + number;
		rows.append({"Lane " + number, {}, nullptr, false, key});
		if (!key.isEmpty()) {
			channelStreams.append(fakeStream("s" + number, key, "Lane " + number));
		}
	}
	channelEvents.append({{"id", "existing"},
			      {"snippet", QJsonObject{{"title", "League night"}}},
			      {"status", QJsonObject{{"lifeCycleStatus", "ready"}}},
			      {"contentDetails", QJsonObject{{"boundStreamId", "s1"}}}});
	SetupDialog create(parent, rows, [&](const QVector<YoutubeAssignment> &assignments) {
		const auto &a = assignments.first();
		if (savedIds.contains(a.broadcastId) || savedKeys.contains(a.key)) {
			return QString("Duplicate destination");
		}
		savedIds.insert(a.broadcastId);
		savedKeys.insert(a.key);
		savedLanes.append(a);
		return QString{};
	});
	int eventPosts = 0, streamPosts = 0, binds = 0;
	bool dropBind = true, payloadOK = true;
	create.authorize = [](auto ready) {
		ready();
	};
	create.confirmResume = [](QJsonObject) {
		return true;
	};

	create.request = [&](QByteArray method, QString path, QUrlQuery q, QByteArray payload, QByteArray,
			     YoutubeClient::Reply done, QByteArray) {
		auto body = QJsonDocument::fromJson(payload).object();
		if (method == "GET") {
			QJsonArray items;
			auto source = path.endsWith("liveStreams") ? channelStreams : channelEvents;
			for (const auto &obj : source) {
				if (!q.hasQueryItem("id") || obj.value("id") == q.queryItemValue("id")) {
					items.append(obj);
				}
			}
			done({{"items", items}});
		} else if (path.endsWith("/bind")) {
			if (dropBind && q.queryItemValue("streamId") == "s3") {
				dropBind = false;
				create.Fail("mock bind failure");
				return;
			}
			for (auto &b : channelEvents) {
				if (b.value("id") != q.queryItemValue("id")) {
					continue;
				}
				b.insert("contentDetails",
					 QJsonObject{{"boundStreamId", q.queryItemValue("streamId")}});
				b.insert("status", QJsonObject{{"lifeCycleStatus", "ready"}});
				++binds;
				done(b);
				return;
			}
			create.Fail("Unknown mock event");
		} else if (path.endsWith("liveBroadcasts")) {
			++eventPosts;
			payloadOK &= body.value("status").toObject().value("selfDeclaredMadeForKids").toBool() &&
				     body.value("status").toObject().value("privacyStatus") == "unlisted" &&
				     body.value("snippet").toObject().value("scheduledStartTime") ==
					     planned.toString(Qt::ISODate) &&
				     body.value("contentDetails").toObject().value("enableAutoStart").toBool();
			body.insert("id", "new" + QString::number(eventPosts));
			body.insert("status", QJsonObject{{"lifeCycleStatus", "created"}});
			channelEvents.append(body);
			done(body);
		} else if (path.endsWith("liveStreams")) {
			++streamPosts;
			auto s = fakeStream("generated", "generated-key",
					    body.value("snippet").toObject().value("title").toString());
			channelStreams.append(s);
			done(s);
		} else {
			create.Fail("Unknown mock request");
		}
	};
	auto runMissing = [&] {
		QTimer::singleShot(0, &create, [&] {
			auto *dialog = create.findChild<QDialog *>();
			if (!dialog) {
				return;
			}
			auto *buttons = dialog->findChild<QDialogButtonBox *>();
			for (auto *box : dialog->findChildren<QComboBox *>()) {
				if (box->findText("unlisted") >= 0) {
					payloadOK &= box->currentText() == "private";
					box->setCurrentText("unlisted");
				} else if (box->findText("Made for kids") >= 0) {
					box->setCurrentText("Made for kids");
				}
			}
			dialog->findChild<QDateTimeEdit *>()->setDateTime(planned.toLocalTime());
			for (auto *button : buttons->buttons()) {
				if (buttons->buttonRole(button) == QDialogButtonBox::AcceptRole) {
					button->click();
					break;
				}
			}
			if (dialog->isVisible()) {
				dialog->reject();
			}
		});
		create.createButton->click();
	};
	runMissing();
	if (eventPosts != 2 || savedLanes.size() != 2 || !create.status->text().contains("mock bind failure")) {
		return "Creation did not preserve completed lanes after a failed binding";
	}
	runMissing();
	if (!payloadOK || eventPosts != 4 || binds != 4 || streamPosts != 1 || savedLanes.size() != 5 ||
	    channelEvents.size() != 5 || savedLanes.first().broadcastId != "existing" ||
	    savedLanes.last().key != "generated-key") {
		return "Creation did not produce five distinct linked broadcasts after retry";
	}
	return {};
}
#endif
} // namespace stroud
