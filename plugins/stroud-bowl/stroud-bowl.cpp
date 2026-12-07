// SPDX-License-Identifier: GPL-2.0-or-later
#include "lane-output.hpp"
#include "youtube-editor.hpp"
#include <QJsonDocument>
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <graphics/graphics.h>
#include <QTabWidget>
#include <QMessageBox>
#include <windows.h>
#include <QDir>
#include <QFile>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QScreen>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <array>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>
#include <algorithm>
#include <cmath>
#include <cstring>

OBS_DECLARE_MODULE()
OBS_MODULE_AUTHOR("StroudBowl")
MODULE_EXPORT const char *obs_module_description(void)
{
	return "StroudBowl stream dashboard";
}

namespace stroud {
static constexpr size_t DefaultStreamCount = 5;

class LanePreview : public QWidget {
	std::atomic<uint64_t> renderedFrames{0};
	obs_display_t *display = nullptr;
	obs_view_t *view = nullptr;
	OBSSource source;
	static void Draw(void *data, uint32_t width, uint32_t height)
	{
		auto &self = *static_cast<LanePreview *>(data);
		OBSSourceAutoRelease input = obs_view_get_source(self.view, 0);
		if (!input) {
			return;
		}
		const uint32_t cx = obs_source_get_width(input);
		const uint32_t cy = obs_source_get_height(input);
		if (!cx || !cy) {
			return;
		}
		const float scale = std::min(float(width) / float(cx), float(height) / float(cy));
		const int w = int(float(cx) * scale);
		const int h = int(float(cy) * scale);
		gs_viewport_push();
		gs_projection_push();
		gs_set_viewport((int(width) - w) / 2, (int(height) - h) / 2, w, h);
		gs_ortho(0.0f, float(cx), 0.0f, float(cy), -100.0f, 100.0f);
		obs_view_render(self.view);
		self.renderedFrames.fetch_add(1);
		gs_projection_pop();
		gs_viewport_pop();
	}
	void CreateDisplay()
	{
		if (display || !isVisible() || !windowHandle() || width() <= 0 || height() <= 0) {
			return;
		}
		gs_init_data info{};
		info.cx = uint32_t(width() * devicePixelRatioF());
		info.cy = uint32_t(height() * devicePixelRatioF());
		info.format = GS_BGRA;
		info.zsformat = GS_ZS_NONE;
		info.window.hwnd = reinterpret_cast<HWND>(winId());
		display = obs_display_create(&info, 0xFF17100B);
		if (display) {
			obs_display_add_draw_callback(display, Draw, this);
		}
	}

protected:
	QPaintEngine *paintEngine() const override { return nullptr; }
	void paintEvent(QPaintEvent *) override { CreateDisplay(); }
	void showEvent(QShowEvent *event) override
	{
		QWidget::showEvent(event);
		CreateDisplay();
		if (display) {
			obs_display_set_enabled(display, true);
		}
	}
	void hideEvent(QHideEvent *event) override
	{
		if (display) {
			obs_display_set_enabled(display, false);
		}
		QWidget::hideEvent(event);
	}
	void resizeEvent(QResizeEvent *event) override
	{
		QWidget::resizeEvent(event);
		if (display) {
			obs_display_resize(display, uint32_t(width() * devicePixelRatioF()),
					   uint32_t(height() * devicePixelRatioF()));
		}
	}
	bool event(QEvent *event) override
	{
		if (event->type() == QEvent::WinIdChange && display) {
			obs_display_destroy(display);
			display = nullptr;
		}
		return QWidget::event(event);
	}

public:
	void EnsureDisplay() { CreateDisplay(); }
	uint64_t FrameCount() const { return renderedFrames.load(); }
	explicit LanePreview(QWidget *parent) : QWidget(parent)
	{
		setAttribute(Qt::WA_PaintOnScreen);
		setAttribute(Qt::WA_NoSystemBackground);
		setAttribute(Qt::WA_OpaquePaintEvent);
		setAttribute(Qt::WA_DontCreateNativeAncestors);
		setAttribute(Qt::WA_NativeWindow);
		setMinimumSize(0, 0);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
		view = obs_view_create();
	}
	~LanePreview() override
	{
		if (display) {
			obs_display_destroy(display);
		}
		SetSource({});
		obs_view_destroy(view);
	}
	void SetSource(const QString &uuid)
	{
		OBSSourceAutoRelease next = obs_get_source_by_uuid(uuid.toUtf8().constData());
		if (source == next) {
			return;
		}
		if (source) {
			obs_source_dec_showing(source);
		}
		source = next;
		obs_view_set_source(view, 0, source);
		if (source) {
			obs_source_inc_showing(source);
		}
	}
};

struct LaneCard {
	QJsonObject youtubeDraft;
	QString youtubeBroadcastId;
	size_t index = 0;
	LaneSettings settings;
	LaneOutput output;
	QFrame *frame = nullptr;
	QLabel *title = nullptr;
	QLabel *status = nullptr;
	QLabel *stats = nullptr;
	QLabel *clock = nullptr;
	QLabel *audioSource = nullptr;
	QStackedWidget *picture = nullptr;
	QGridLayout *strip = nullptr;
	std::array<QWidget *, 5> sections{};
	QLabel *detail = nullptr;
	LanePreview *preview = nullptr;
	QPushButton *configure = nullptr;
	QPushButton *start = nullptr;
	QPushButton *mute = nullptr;
	QSlider *volume = nullptr;
	QProgressBar *meter = nullptr;
};

static void AddAudioSources(QComboBox *audios)
{
	audios->addItem("Silence", "silence");
	obs_enum_sources(
		[](void *param, obs_source_t *source) {
			if ((obs_source_get_output_flags(source) & OBS_SOURCE_AUDIO) &&
			    obs_source_get_type(source) != OBS_SOURCE_TYPE_SCENE) {
				static_cast<QComboBox *>(param)->addItem(
					QString::fromUtf8(obs_source_get_name(source)),
					QString::fromUtf8(obs_source_get_uuid(source)));
			}
			return true;
		},
		audios);
	for (int i = 1; i <= MAX_AUDIO_MIXES; ++i) {
		audios->addItem(QString("OBS audio mix %1").arg(i), QString("track:%1").arg(i));
	}
}
static void SelectSaved(QComboBox *combo, const QString &value)
{
	int index = combo->findData(value);
	if (index < 0) {
		combo->addItem("Unavailable — choose another", value);
		index = combo->count() - 1;
	}
	combo->setCurrentIndex(index);
}

class Dashboard : public QWidget {
	std::vector<std::unique_ptr<LaneCard>> cards;
	QTabWidget *workspace = nullptr;
	QWidget *editorBar = nullptr;
	QLabel *editorContext = nullptr;
	QPushButton *applyScene = nullptr;
	QPushButton *editorStart = nullptr;
	QPushButton *settingsButton = nullptr;
	LaneCard *editing = nullptr;
	QTimer timer;
	QLabel *summary = nullptr;
	QLabel *notice = nullptr;
	QVBoxLayout *laneList = nullptr;
	QBoxLayout *toolbar = nullptr;
	QWidget *columnHeader = nullptr;
	QGridLayout *headerGrid = nullptr;
	std::array<QWidget *, 5> captions{};
	enum class StripSize { Full, Small, Stacked };
	StripSize stripSize = StripSize::Full;
	bool shuttingDown = false;

	void ArrangeStrip(QGridLayout *layout, const std::array<QWidget *, 5> &sections)
	{
		const bool narrow = stripSize == StripSize::Stacked;
		const int pictureWidth = stripSize == StripSize::Full ? 160 : narrow ? 128 : 112;
		const int controlsWidth = stripSize == StripSize::Full ? 172 : 152;
		layout->setHorizontalSpacing(stripSize == StripSize::Full ? 18 : 10);
		for (auto *section : sections) {
			layout->removeWidget(section);
		}
		const int stretch[] = {0, 4, 3, 4, 0};
		for (int i = 0; i < 5; ++i) {
			layout->setColumnStretch(i, narrow ? (i == 1 ? 1 : 0) : stretch[i]);
		}
		layout->setColumnMinimumWidth(0, pictureWidth);
		layout->setColumnMinimumWidth(2, narrow ? 0 : 130);
		layout->setColumnMinimumWidth(4, narrow ? 0 : controlsWidth);
		sections[0]->setFixedWidth(pictureWidth);
		if (auto *picture = qobject_cast<QStackedWidget *>(sections[0])) {
			picture->setFixedHeight(pictureWidth * 9 / 16);
		}
		sections[4]->setMinimumWidth(narrow ? 0 : controlsWidth);
		sections[4]->setMaximumWidth(narrow ? QWIDGETSIZE_MAX : controlsWidth);
		if (narrow) {
			layout->addWidget(sections[0], 0, 0);
			layout->addWidget(sections[1], 0, 1);
			layout->addWidget(sections[2], 1, 0);
			layout->addWidget(sections[3], 1, 1);
			layout->addWidget(sections[4], 2, 0, 1, 2);
		} else {
			for (int i = 0; i < 5; ++i) {
				layout->addWidget(sections[i], 0, i);
			}
		}
		layout->invalidate();
		auto *strip = layout->parentWidget();
		strip->setMinimumHeight(layout->minimumSize().height());
		strip->updateGeometry();
	}
	void Reflow()
	{
		const auto size = width() < 750    ? StripSize::Stacked
				  : width() < 1000 ? StripSize::Small
						   : StripSize::Full;
		if (!headerGrid || !captions.back() || size == stripSize) {
			return;
		}
		stripSize = size;
		const bool compact = size == StripSize::Stacked;
		ArrangeStrip(headerGrid, captions);
		columnHeader->setVisible(!compact);
		toolbar->setDirection(compact ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
		for (auto &lane : cards) {
			ArrangeStrip(lane->strip, lane->sections);
		}
		laneList->invalidate();
		laneList->activate();
	}
	void RefreshCard(size_t index)
	{
		auto &lane = *cards[index];
		lane.title->setText(lane.settings.name);
		lane.preview->SetSource(lane.settings.sceneUuid);
		OBSSourceAutoRelease scene = obs_get_source_by_uuid(lane.settings.sceneUuid.toUtf8().constData());
		QString audioName = "Silence";
		if (lane.settings.audioId.startsWith("track:")) {
			audioName = "Audio mix " + lane.settings.audioId.mid(6);
		} else if (lane.settings.audioId != "silence") {
			OBSSourceAutoRelease audio = obs_get_source_by_uuid(lane.settings.audioId.toUtf8().constData());
			audioName = audio ? QString::fromUtf8(obs_source_get_name(audio)) : "Audio source missing";
		}
		const QString sceneName = scene ? QString::fromUtf8(obs_source_get_name(scene)) : "No scene selected";
		lane.picture->setCurrentIndex(scene ? 0 : 1);
		lane.title->setToolTip(lane.settings.name);
		lane.detail->setText(sceneName);
		lane.audioSource->setText(audioName);
		lane.audioSource->setToolTip(audioName);
		lane.volume->setAccessibleName(lane.settings.name + " stream volume");
		lane.detail->setToolTip(lane.detail->text());
		const QSignalBlocker volumeBlock(lane.volume);
		const QSignalBlocker muteBlock(lane.mute);
		lane.volume->setValue(lane.settings.volume);
		lane.mute->setChecked(lane.settings.muted);
		lane.mute->setText(lane.settings.muted ? "Unmute" : "Mute");
	}
	void EndEdit()
	{
		editing = nullptr;
		if (editorBar) {
			editorBar->hide();
		}
	}
	void EditLane(size_t index)
	{
		auto &lane = *cards[index];
		OBSSourceAutoRelease source = obs_get_source_by_uuid(lane.settings.sceneUuid.toUtf8().constData());
		if (!source || obs_source_removed(source)) {
			if (lane.output.Busy()) {
				return;
			}
			OBSSceneAutoRelease scene = obs_scene_create(lane.settings.name.toUtf8().constData());
			if (!scene) {
				notice->setText("Could not create a scene for " + lane.settings.name);
				return;
			}
			source = obs_source_get_ref(obs_scene_get_source(scene));
			lane.settings.sceneUuid = obs_source_get_uuid(source);
			RefreshCard(index);
			obs_frontend_save();
		}
		editing = &lane;
		workspace->setCurrentIndex(1);
		editorBar->show();
		auto *main = static_cast<QMainWindow *>(obs_frontend_get_main_window());
		for (const char *name : {"scenesDock", "sourcesDock"}) {
			if (auto *dock = main->findChild<QDockWidget *>(name)) {
				dock->show();
			}
		}
		if (obs_frontend_preview_program_mode_active()) {
			obs_frontend_set_current_preview_scene(source);
		} else {
			obs_frontend_set_current_scene(source);
		}
		Tick();
	}
	void ApplyEditorScene()
	{
		if (!editing) {
			return;
		}
		OBSSourceAutoRelease source = obs_frontend_preview_program_mode_active()
						      ? obs_frontend_get_current_preview_scene()
						      : obs_frontend_get_current_scene();
		if (!source || obs_source_removed(source) || !obs_scene_from_source(source)) {
			return;
		}
		if (editing->output.Busy()) {
			editing->output.SwitchScene(source);
		}
		editing->settings.sceneUuid = obs_source_get_uuid(source);
		RefreshCard(editing->index);
		Tick();
		obs_frontend_save();
	}
	QString SaveYoutubeLanes(const QVector<YoutubeAssignment> &changes)
	{
		QHash<int, YoutubeAssignment> byLane;
		for (const auto &dest : changes) {
			if (dest.lane < 0 || size_t(dest.lane) >= cards.size() || byLane.contains(dest.lane)) {
				return "Lane list changed. Reopen setup.";
			}
			const auto &lane = *cards[dest.lane];
			if (lane.output.Busy() &&
			    (lane.settings.key != dest.key || lane.settings.server != dest.server ||
			     (!lane.youtubeBroadcastId.isEmpty() && lane.youtubeBroadcastId != dest.broadcastId))) {
				return "Stop " + lane.settings.name + " before changing its broadcast.";
			}
			auto next = lane.settings;
			next.key = dest.key;
			next.server = dest.server;
			auto problem = ValidateDestination(next);
			if (!problem.isEmpty()) {
				return lane.settings.name + ": " + problem;
			}
			if (ProtectKey(dest.key).isEmpty()) {
				return "Windows could not protect the stream key for " + lane.settings.name + ".";
			}
			byLane.insert(dest.lane, dest);
		}
		for (const auto &dest : changes) {
			for (int i = 0; i < int(cards.size()); ++i) {
				if (i == dest.lane) {
					continue;
				}
				const auto other = byLane.constFind(i);
				const auto &otherId = other == byLane.cend() ? cards[i]->youtubeBroadcastId
									     : other->broadcastId;
				const auto &otherKey = other == byLane.cend() ? cards[i]->settings.key : other->key;
				if (dest.broadcastId == otherId || dest.key == otherKey) {
					return cards[dest.lane]->settings.name + " and " + cards[i]->settings.name +
					       " need different broadcasts and stream keys.";
				}
			}
		}
		for (const auto &dest : changes) {
			auto &lane = *cards[dest.lane];
			lane.settings.server = dest.server;
			lane.settings.key = dest.key;
			lane.youtubeBroadcastId = dest.broadcastId;
			RefreshCard(lane.index);
		}
		Tick();
		obs_frontend_save();
		return {};
	}
	QString LinkLane(LaneCard &lane, const QString &id, const QString &server, const QString &key)
	{
		return SaveYoutubeLanes({{int(lane.index), id, server, key}});
	}
	void SetupChannel()
	{
		if (cards.empty()) {
			notice->setText("Add a stream to set up YouTube.");
			return;
		}
		QVector<YoutubeLane> rows;
		for (const auto &card : cards) {
			rows.append({card->settings.name,
				     card->settings.key.isEmpty() ? QString() : card->youtubeBroadcastId, card->frame,
				     card->output.Busy(), card->settings.key});
		}
		if (SetupYoutube(this, rows, [this](const auto &changes) { return SaveYoutubeLanes(changes); })) {
			notice->clear();
		}
	}
	void Youtube(LaneCard &lane, QWidget *parent)
	{
		QPointer<QFrame> owner = lane.frame;
		EditYoutube(
			parent, lane.frame, lane.settings.name, lane.youtubeBroadcastId, lane.settings.key,
			lane.youtubeDraft,
			[owner, &lane](QJsonObject draft) {
				if (owner) {
					lane.youtubeDraft = draft;
					obs_frontend_save();
				}
			},
			[this, owner, &lane](const QString &id, const QString &server, const QString &key) -> QString {
				if (!owner) {
					return "This lane is no longer available.";
				}
				return LinkLane(lane, id, server, key);
			});
	}
	void StreamSettings()
	{
		if (cards.empty()) {
			return;
		}
		QDialog dialog(this);
		dialog.setWindowTitle("Stream settings");
		dialog.setMinimumWidth(530);
		auto *layout = new QVBoxLayout(&dialog);
		auto *picker = new QComboBox(&dialog);
		picker->setObjectName("lanePicker");
		auto *pickerForm = new QFormLayout;
		pickerForm->addRow("Stream", picker);
		layout->addLayout(pickerForm);
		std::vector<LaneSettings> drafts;
		std::vector<bool> removed(cards.size(), false), changed(cards.size(), false);
		for (const auto &card : cards) {
			connect(card->frame, &QObject::destroyed, &dialog, &QDialog::reject);
			drafts.push_back(card->settings);
			picker->addItem(card->settings.name, int(card->index));
		}
		auto *formPanel = new QWidget(&dialog);
		auto *form = new QFormLayout;
		form->setSpacing(12);
		auto *name = new QLineEdit(&dialog);
		name->setMaxLength(60);
		name->setObjectName("laneName");
		auto *audio = new QComboBox(&dialog);
		AddAudioSources(audio);
		auto *encoder = new QComboBox(&dialog);
		const char *id = nullptr;
		for (size_t i = 0; obs_enum_encoder_types(i, &id); ++i) {
			if (obs_get_encoder_type(id) != OBS_ENCODER_VIDEO) {
				continue;
			}
			const char *codec = obs_get_encoder_codec(id);
			if (codec && strcmp(codec, "h264") == 0 &&
			    !(obs_get_encoder_caps(id) & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL))) {
				encoder->addItem(QString::fromUtf8(obs_encoder_get_display_name(id)),
						 QString::fromUtf8(id));
			}
		}
		auto *resolution = new QComboBox(&dialog);
		resolution->addItem("1920 × 1080", 1080);
		resolution->addItem("1280 × 720", 720);
		auto *fps = new QComboBox(&dialog);
		fps->setObjectName("laneFps");
		obs_video_info video{};
		const bool rateKnown = obs_get_video_info(&video) && video.fps_num && video.fps_den;
		for (int divisor = 1; divisor <= MaxFpsDivisor; ++divisor) {
			QString label = divisor == 1 ? QString("Match OBS") : QString("OBS ÷ %1").arg(divisor);
			if (rateKnown) {
				const double rate = double(video.fps_num) / video.fps_den / divisor;
				label += QString(" (%1 fps)").arg(rate, 0, 'g', 6);
			}
			fps->addItem(label, divisor);
		}
		auto *bitrate = new QSpinBox(&dialog);
		bitrate->setRange(1000, 20000);
		bitrate->setSingleStep(500);
		bitrate->setSuffix(" kbps");
		auto *server = new QLineEdit(&dialog);
		auto *key = new QLineEdit(&dialog);
		key->setEchoMode(QLineEdit::Password);
		key->setMaxLength(1024);
		key->setPlaceholderText("Paste this lane's YouTube stream key");
		auto *showKey = new QCheckBox("Show stream key", &dialog);
		connect(showKey, &QCheckBox::toggled, key,
			[key](bool show) { key->setEchoMode(show ? QLineEdit::Normal : QLineEdit::Password); });
		form->addRow("Lane name", name);
		form->addRow("Audio source", audio);
		form->addRow("Video encoder", encoder);
		form->addRow("Resolution", resolution);
		form->addRow("Frame rate (FPS)", fps);
		form->addRow("Video bitrate", bitrate);
		form->addRow("Streaming server", server);
		form->addRow("Stream key", key);
		form->addRow("", showKey);
		formPanel->setLayout(form);
		layout->addWidget(formPanel);
		auto *help = new QLabel(
			"Use a different YouTube broadcast and stream key for each lane.\n"
			"For microphone + commentary, choose an OBS audio mix configured in Advanced Audio Properties.\n"
			"For 60 and 30 fps lanes, set OBS Settings → Video to 60 fps and choose the rate for each lane.",
			&dialog);
		help->setWordWrap(true);
		help->setObjectName("muted");
		layout->addWidget(help);
		auto *error = new QLabel(&dialog);
		error->setWordWrap(true);
		error->setObjectName("error");
		layout->addWidget(error);
		auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
		buttons->button(QDialogButtonBox::Save)->setText("Save changes");
		layout->addWidget(buttons);
		auto *remove = buttons->addButton("Remove stream", QDialogButtonBox::DestructiveRole);
		int current = -1;
		auto capture = [&] {
			if (current < 0 || removed[current] || !formPanel->isEnabled()) {
				return;
			}
			auto &d = drafts[current];
			d.name = name->text().trimmed();
			d.audioId = audio->currentData().toString();
			d.encoder = encoder->currentData().toString();
			d.height = resolution->currentData().toInt();
			d.width = d.height == 720 ? 1280 : 1920;
			d.bitrate = bitrate->value();
			d.fpsDivisor = fps->currentData().toInt();
			d.server = server->text().trimmed();
			d.key = key->text().trimmed();
			const auto &old = cards[current]->settings;
			changed[current] = d.name != old.name || d.audioId != old.audioId || d.encoder != old.encoder ||
					   d.height != old.height || d.bitrate != old.bitrate ||
					   d.fpsDivisor != old.fpsDivisor || d.server != old.server || d.key != old.key;
		};
		auto select = [&] {
			capture();
			current = picker->currentIndex() < 0 ? -1 : picker->currentData().toInt();
			error->clear();
			showKey->setChecked(false);
			formPanel->setVisible(current >= 0);
			remove->setEnabled(current >= 0 && !cards[current]->output.Busy());
			if (current < 0) {
				error->setText("Save changes to remove the selected streams.");
				return;
			}
			const auto &d = drafts[current];
			bool editable = !cards[current]->output.Busy();
			formPanel->setEnabled(editable);
			name->setText(d.name);
			SelectSaved(audio, d.audioId);
			SelectSaved(encoder, d.encoder);
			resolution->setCurrentIndex(d.height == 720 ? 1 : 0);
			bitrate->setValue(d.bitrate);
			fps->setCurrentIndex(fps->findData(d.fpsDivisor));
			server->setText(d.server);
			key->setText(d.key);
			if (!editable) {
				error->setText("Stop this stream to edit its settings.");
			}
		};
		connect(picker, &QComboBox::currentIndexChanged, &dialog, select);
		select();
		connect(remove, &QPushButton::clicked, &dialog, [&] {
			if (current < 0 || cards[current]->output.Busy()) {
				return;
			}
			if (QMessageBox::question(&dialog, "Remove stream",
						  "Remove " + cards[current]->settings.name + " when you save changes?",
						  QMessageBox::Yes | QMessageBox::Cancel,
						  QMessageBox::Cancel) != QMessageBox::Yes) {
				return;
			}
			removed[current] = true;
			picker->removeItem(picker->currentIndex());
		});
		connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
		connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
			capture();
			for (size_t i = 0; i < drafts.size(); ++i) {
				if (!changed[i] && !removed[i]) {
					continue;
				}
				const auto &d = drafts[i];
				QString why;
				if (cards[i]->output.Busy()) {
					why = "Stop this stream before saving changes.";
				} else if (!removed[i]) {
					if (d.name.isEmpty()) {
						why = "Give this stream a name.";
					} else if (!d.key.isEmpty()) {
						why = ValidateDestination(d);
						for (size_t j = 0; why.isEmpty() && j < drafts.size(); ++j) {
							if (j != i && !removed[j] && drafts[j].server == d.server &&
							    drafts[j].key == d.key) {
								why = "Another stream uses this destination and key.";
							}
						}
						if (why.isEmpty() && ProtectKey(d.key).isEmpty()) {
							why = "Windows could not protect the stream key.";
						}
					}
				}
				if (!why.isEmpty()) {
					int row = picker->findData(int(i));
					if (row >= 0) {
						picker->setCurrentIndex(row);
					}
					error->setText(cards[i]->settings.name + ": " + why);
					return;
				}
			}
			dialog.accept();
		});
		if (dialog.exec() != QDialog::Accepted) {
			return;
		}
		for (size_t i = cards.size(); i-- > 0;) {
			if (removed[i]) {
				RemoveCard(i);
				continue;
			}
			if (!changed[i]) {
				continue;
			}
			auto &lane = *cards[i];
			auto &d = drafts[i];
			if (lane.settings.key != d.key || lane.settings.server != d.server) {
				lane.youtubeBroadcastId.clear();
			}
			d.muted = lane.settings.muted;
			d.volume = lane.settings.volume;
			d.sceneUuid = lane.settings.sceneUuid;
			lane.settings = d;
			RefreshCard(i);
		}
		Tick();
		obs_frontend_save();
	}
	void RemoveCard(size_t index)
	{
		if (editing == cards[index].get()) {
			EndEdit();
			workspace->setCurrentIndex(0);
		}
		delete cards[index]->frame;
		cards.erase(cards.begin() + index);
		for (size_t i = index; i < cards.size(); ++i) {
			cards[i]->index = i;
		}
	}
	void ToggleStream(size_t index)
	{
		notice->clear();
		if (cards[index]->output.Busy()) {
			cards[index]->output.Stop();
			RefreshCard(index);
		} else {
			RefreshCard(index);
			StartLane(index);
		}
		Tick();
	}
	void StartLane(size_t index)
	{
		auto &lane = *cards[index];
		for (size_t other = 0; other < cards.size(); ++other) {
			if (other != index && cards[other]->output.Busy() &&
			    cards[other]->settings.key == lane.settings.key &&
			    cards[other]->settings.server == lane.settings.server) {
				notice->setText(lane.settings.name + ": another running lane uses this key.");
				return;
			}
		}
		if (!lane.output.Start(lane.settings)) {
			notice->setText(lane.settings.name + ": " + lane.output.Error());
		}
	}
	void StartAll()
	{
		QStringList problems;
		for (size_t i = 0; i < cards.size(); ++i) {
			const auto &lane = *cards[i];
			if (lane.output.Busy()) {
				continue;
			}
			OBSSourceAutoRelease scene =
				obs_get_source_by_uuid(lane.settings.sceneUuid.toUtf8().constData());
			const auto error = ValidateDestination(lane.settings);
			if (!scene || !error.isEmpty()) {
				problems << lane.settings.name + ": " + (!scene ? "choose a scene." : error);
			}
			for (size_t j = 0; j < i; ++j) {
				if (!lane.settings.key.isEmpty() && lane.settings.key == cards[j]->settings.key &&
				    lane.settings.server == cards[j]->settings.server) {
					problems << lane.settings.name + ": duplicate stream key.";
				}
			}
		}
		if (!problems.isEmpty()) {
			notice->setText("Nothing started. " + problems.join("  "));
			return;
		}
		notice->clear();
		for (size_t i = 0; i < cards.size(); ++i) {
			if (!cards[i]->output.Busy()) {
				StartLane(i);
			}
		}
	}
	void Tick()
	{
		settingsButton->setEnabled(!cards.empty());
		int live = 0;
		int reconnecting = 0;
		double total = 0;
		for (auto &entry : cards) {
			auto &lane = *entry;
			lane.preview->EnsureDisplay();
			lane.output.Tick();
			const auto state = lane.output.State();
			QString label, color = "#c5c6c3";
			switch (state) {
			case LaneState::Idle:
				label = lane.settings.sceneUuid.isEmpty() ? "Needs scene"
					: lane.settings.key.isEmpty()     ? "Needs key"
									  : "Ready";
				break;
			case LaneState::Connecting:
				label = "Connecting";
				color = "#f2c87d";
				break;
			case LaneState::Live:
				label = "Sending";
				color = "#95d6a5";
				++live;
				break;
			case LaneState::Reconnecting:
				label = "Reconnecting";
				color = "#f2c87d";
				++reconnecting;
				break;
			case LaneState::Stopping:
				label = "Stopping";
				break;
			case LaneState::Error:
				label = "Output error";
				color = "#ffa79b";
				break;
			}
			if (state == LaneState::Idle &&
			    (lane.settings.sceneUuid.isEmpty() || lane.settings.key.isEmpty())) {
				color = "#e1c186";
			}
			if (lane.status->text() != QStringLiteral("●  ") + label) {
				lane.status->setText(QStringLiteral("●  ") + label);
				lane.status->setStyleSheet("color:" + color);
			}
			lane.start->setText(lane.output.Busy() ? "Stop stream" : "Start stream");
			const int seconds = lane.output.elapsed;
			lane.clock->setText(QString("%1:%2:%3")
						    .arg(seconds / 3600, 2, 10, QChar('0'))
						    .arg((seconds / 60) % 60, 2, 10, QChar('0'))
						    .arg(seconds % 60, 2, 10, QChar('0')));
			lane.stats->setText(QString("%1 Mbps  ·  %2 dropped")
						    .arg(lane.output.kbps / 1000.0, 0, 'f', 1)
						    .arg(lane.output.dropped));
			if (state == LaneState::Error) {
				lane.detail->setText(lane.output.Error());
				lane.detail->setToolTip(lane.output.Error());
			}
			const float peak = lane.output.Peak();
			const int level = peak > 0.0001f ? int((20.0f * std::log10(peak) + 60.0f) * 100.0f / 60.0f) : 0;
			lane.meter->setValue(std::clamp(level, 0, 100));
			total += lane.output.kbps;
		}
		if (editing) {
			OBSSourceAutoRelease assigned =
				obs_get_source_by_uuid(editing->settings.sceneUuid.toUtf8().constData());
			const QString scene = assigned ? QString::fromUtf8(obs_source_get_name(assigned)) : "No scene";
			QString context = editing->settings.name + "  /  " + scene;
			if (editing->output.State() == LaneState::Error) {
				context += "\n" + editing->output.Error();
			}
			editorContext->setText(context);
			editorStart->setText((editing->output.Busy() ? QString("Stop %1") : QString("Start %1"))
						     .arg(editing->settings.name));

			applyScene->setText(editing->output.Busy() ? "Switch live scene" : "Use selected scene");
		}
		auto totals = QString("%1 of %2 sending   ·   %3 Mbps upload")
				      .arg(live)
				      .arg(cards.size())
				      .arg(total / 1000.0, 0, 'f', 1);
		if (reconnecting) {
			totals += QString("   ·   %1 reconnecting").arg(reconnecting);
		}
		summary->setText(totals);
	}
	void AddCard()
	{
		const size_t index = cards.size();
		auto &lane = *cards.emplace_back(std::make_unique<LaneCard>());
		lane.index = index;
		lane.settings.name = QString("Lane %1").arg(index + 1);
		for (size_t n = index + 2;
		     std::any_of(cards.begin(), cards.end() - 1,
				 [&](const auto &other) { return other->settings.name == lane.settings.name; });
		     ++n) {
			lane.settings.name = QString("Lane %1").arg(n);
		}
		lane.settings.encoder = DefaultEncoder();
		lane.frame = new QFrame(this);
		auto *frame = lane.frame;
		frame->setObjectName("laneStrip");
		frame->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
		lane.strip = new QGridLayout(frame);
		lane.strip->setContentsMargins(12, 9, 12, 9);
		lane.strip->setVerticalSpacing(8);
		lane.picture = new QStackedWidget(frame);
		lane.picture->setObjectName("lanePicture");
		lane.preview = new LanePreview(lane.picture);
		auto *empty = new QLabel("No preview", lane.picture);
		empty->setObjectName("emptyPicture");
		empty->setAlignment(Qt::AlignCenter);
		lane.picture->addWidget(lane.preview);
		lane.picture->addWidget(empty);
		lane.picture->setCurrentIndex(1);
		lane.sections[0] = lane.picture;

		auto section = [&](int column) {
			auto *group = new QWidget(frame);
			group->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
			lane.sections[column] = group;
			auto *stack = new QVBoxLayout(group);
			stack->setContentsMargins(0, 0, 0, 0);
			stack->setSpacing(4);
			stack->setAlignment(Qt::AlignVCenter);
			return stack;
		};
		auto label = [&](QVBoxLayout *stack, const char *style) {
			auto *text = new QLabel(frame);
			text->setTextFormat(Qt::PlainText);
			text->setObjectName(style);
			stack->addWidget(text);
			return text;
		};
		auto *identity = section(1);
		lane.title = label(identity, "laneTitle");
		lane.title->setWordWrap(true);
		lane.title->setText(lane.settings.name);
		lane.detail = label(identity, "sourceName");
		lane.detail->setWordWrap(true);
		lane.detail->setText("No scene selected");
		auto *output = section(2);
		lane.status = label(output, "laneState");
		lane.clock = label(output, "laneClock");
		lane.stats = label(output, "laneStats");
		auto *audio = section(3);
		lane.audioSource = label(audio, "audioSource");
		lane.audioSource->setText("Silence");
		lane.meter = new QProgressBar(frame);
		lane.meter->setObjectName("levelMeter");
		lane.meter->setRange(0, 100);
		lane.meter->setValue(0);
		lane.meter->setTextVisible(false);
		lane.meter->setFixedHeight(6);
		lane.meter->setToolTip("Audio level sent to this lane while streaming");
		audio->addWidget(lane.meter);
		auto *fader = new QHBoxLayout;
		lane.volume = new QSlider(Qt::Horizontal, frame);
		lane.volume->setObjectName("laneFader");
		lane.volume->setRange(0, 150);
		lane.volume->setValue(100);
		lane.volume->setAccessibleName(lane.settings.name + " stream volume");
		fader->addWidget(lane.volume, 1);
		lane.mute = new QPushButton("Mute", frame);
		lane.mute->setCheckable(true);
		lane.mute->setObjectName("laneMute");
		fader->addWidget(lane.mute);
		audio->addLayout(fader);
		auto *controls = section(4);
		lane.start = new QPushButton("Start stream", frame);
		lane.start->setObjectName("laneTransport");
		controls->addWidget(lane.start);
		auto *edit = new QHBoxLayout;
		edit->setSpacing(4);
		lane.configure = new QPushButton("Configure", frame);
		auto *youtube = new QPushButton("YouTube", frame);
		lane.configure->setObjectName("stripButton");
		youtube->setObjectName("stripButton");
		edit->addWidget(lane.configure, 1);
		edit->addWidget(youtube, 1);
		controls->addLayout(edit);
		ArrangeStrip(lane.strip, lane.sections);
		connect(youtube, &QPushButton::clicked, this, [this, &lane] { Youtube(lane, this); });
		connect(lane.configure, &QPushButton::clicked, this, [this, &lane] { EditLane(lane.index); });
		connect(lane.start, &QPushButton::clicked, this, [this, &lane] { ToggleStream(lane.index); });
		connect(lane.volume, &QSlider::valueChanged, this, [&lane](int value) {
			auto &card = lane;
			card.settings.volume = value;
			card.volume->setToolTip(QString("%1%").arg(value));
			card.output.SetVolume(value, card.settings.muted);
		});
		connect(lane.volume, &QSlider::sliderReleased, this, [] { obs_frontend_save(); });
		connect(lane.mute, &QPushButton::toggled, this, [&lane](bool mute) {
			auto &card = lane;
			card.settings.muted = mute;
			card.mute->setText(mute ? "Unmute" : "Mute");
			card.output.SetVolume(card.settings.volume, mute);
			obs_frontend_save();
		});
		laneList->addWidget(frame);
	}
	static void SaveCallback(obs_data_t *data, bool saving, void *param)
	{
		auto &self = *static_cast<Dashboard *>(param);
		if (saving) {
			OBSDataArrayAutoRelease lanes = obs_data_array_create();
			for (const auto &card : self.cards) {
				const auto &s = card->settings;
				OBSDataAutoRelease lane = obs_data_create();
				obs_data_set_string(lane, "name", s.name.toUtf8().constData());
				obs_data_set_string(lane, "scene_uuid", s.sceneUuid.toUtf8().constData());
				obs_data_set_string(lane, "audio_id", s.audioId.toUtf8().constData());
				obs_data_set_string(lane, "encoder", s.encoder.toUtf8().constData());
				obs_data_set_string(lane, "server", s.server.toUtf8().constData());
				obs_data_set_string(lane, "protected_key", ProtectKey(s.key).toUtf8().constData());
				obs_data_set_int(lane, "height", s.height);
				obs_data_set_int(lane, "bitrate", s.bitrate);
				obs_data_set_int(lane, "fps_divisor", s.fpsDivisor);
				obs_data_set_int(lane, "volume", s.volume);
				obs_data_set_bool(lane, "muted", s.muted);
				obs_data_set_string(lane, "youtube_broadcast_id",
						    card->youtubeBroadcastId.toUtf8().constData());
				if (!card->youtubeDraft.isEmpty()) {
					OBSDataAutoRelease draft =
						obs_data_create_from_json(QJsonDocument(card->youtubeDraft)
										  .toJson(QJsonDocument::Compact)
										  .constData());
					obs_data_set_obj(lane, "youtube_draft", draft);
				}
				obs_data_array_push_back(lanes, lane);
			}
			obs_data_set_array(data, "stroudbowl_lanes_v1", lanes);
		} else {
			self.EndEdit();
			self.StopAll();
			self.notice->clear();
			OBSDataArrayAutoRelease lanes = obs_data_get_array(data, "stroudbowl_lanes_v1");
			const size_t count = lanes ? obs_data_array_count(lanes) : DefaultStreamCount;
			while (!self.cards.empty()) {
				delete self.cards.back()->frame;
				self.cards.pop_back();
			}
			for (size_t i = 0; i < count; ++i) {
				self.AddCard();
				if (!lanes) {
					continue;
				}
				OBSDataAutoRelease lane = obs_data_array_item(lanes, i);
				auto &s = self.cards[i]->settings;
				OBSDataAutoRelease draft = obs_data_get_obj(lane, "youtube_draft");
				if (draft) {
					self.cards[i]->youtubeDraft =
						QJsonDocument::fromJson(obs_data_get_json(draft)).object();
				}
				auto read = [&](const char *key) {
					return QString::fromUtf8(obs_data_get_string(lane, key));
				};
				self.cards[i]->youtubeBroadcastId = read("youtube_broadcast_id");
				s.name = read("name");
				if (s.name.isEmpty()) {
					s.name = QString("Lane %1").arg(i + 1);
				}
				s.sceneUuid = read("scene_uuid");
				s.audioId = read("audio_id");
				s.encoder = read("encoder");
				s.server = read("server");
				s.key = UnprotectKey(read("protected_key"));
				const auto divisor = obs_data_get_int(lane, "fps_divisor");
				s.fpsDivisor = divisor >= 1 && divisor <= MaxFpsDivisor ? int(divisor) : 1;
				s.height = obs_data_get_int(lane, "height") == 720 ? 720 : 1080;
				s.width = s.height == 720 ? 1280 : 1920;
				s.bitrate = std::clamp(int(obs_data_get_int(lane, "bitrate")), 1000, 20000);
				s.volume = std::clamp(int(obs_data_get_int(lane, "volume")), 0, 150);
				s.muted = obs_data_get_bool(lane, "muted");
				if (s.key.isEmpty() && !read("protected_key").isEmpty()) {
					self.notice->setText(
						"Some stream keys could not be unlocked. Re-enter them on this Windows account.");
				}
			}
			for (size_t i = 0; i < self.cards.size(); ++i) {
				self.RefreshCard(i);
			}
			self.Tick();
		}
	}
	static void FrontendEvent(obs_frontend_event event, void *param)
	{
		auto &self = *static_cast<Dashboard *>(param);
		switch (event) {
		case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
		case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		case OBS_FRONTEND_EVENT_PROFILE_CHANGING:
			self.StopAll();
			for (auto &card : self.cards) {
				card->preview->SetSource({});
			}
			break;
		case OBS_FRONTEND_EVENT_FINISHED_LOADING:
			self.OpenWorkspace();
			[[fallthrough]];
		case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		case OBS_FRONTEND_EVENT_PROFILE_CHANGED:
		case OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED:
			for (size_t i = 0; i < self.cards.size(); ++i) {
				self.RefreshCard(i);
			}
			self.Tick();
#ifdef STROUDBOWL_UI_TESTS
			if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
				QTimer::singleShot(500, &self, [&self] { self.RunUiTest(); });
			}
#endif
			break;
		case OBS_FRONTEND_EVENT_EXIT:
			self.shuttingDown = true;
			self.timer.stop();
			self.StopAll();
			for (auto &card : self.cards) {
				card->preview->SetSource({});
			}
			break;
		default:
			break;
		}
	}

protected:
	void resizeEvent(QResizeEvent *event) override
	{
		QWidget::resizeEvent(event);
		Reflow();
	}

public:
#ifdef STROUDBOWL_UI_TESTS
	void RunUiTest()
	{
		const QString directory = qEnvironmentVariable("STROUDBOWL_UI_TEST_DIR");
		if (directory.isEmpty()) {
			return;
		}
		QDir().mkpath(directory);
		auto *main = static_cast<QMainWindow *>(obs_frontend_get_main_window());
		auto *tabs = qobject_cast<QTabWidget *>(main->centralWidget());
		QStringList failures;
		const auto youtubeFailure = TestYoutubeEditor(this);
		if (!youtubeFailure.isEmpty()) {
			failures << youtubeFailure;
		}
		auto check = [&failures](bool ok, const QString &what) {
			if (!ok) {
				failures << what;
			}
		};
		check(tabs && tabs->currentWidget() == this, "Streams is the startup page");
		main->showNormal();
		main->resize(1380, 940);
		if (!tabs) {
			return;
		}
		tabs->setCurrentIndex(1);
		check(tabs->currentWidget()->objectName() == "centralwidget", "Native editor page");
		auto *sourcesDock = main->findChild<QDockWidget *>("sourcesDock");
		if (sourcesDock) {
			sourcesDock->show();
		}
		tabs->setCurrentIndex(0);
		check(sourcesDock && sourcesDock->isHidden(), "Editor docks hidden on Streams");
		tabs->setCurrentIndex(1);
		check(sourcesDock && !sourcesDock->isHidden(), "Sources dock restored in editor");
		tabs->setCurrentIndex(0);
		while (cards.size() > DefaultStreamCount) {
			RemoveCard(cards.size() - 1);
		}
		while (cards.size() < DefaultStreamCount) {
			AddCard();
		}
		findChild<QPushButton *>("addStream")->click();
		findChild<QPushButton *>("addStream")->click();
		RemoveCard(1);
		check(cards.size() == 6 && cards.back()->index == 5, "cards.size() == 6 && cards.back()->index == 5");
		cards.back()->mute->click();
		check(cards.back()->settings.muted, "cards.back()->settings.muted");
		cards.back()->mute->click();
		for (size_t i = 0; i < cards.size(); ++i) {
			cards[i]->settings.name = QString("Lane %1").arg(i + 1);
			cards[i]->settings.volume = 100;
			cards[i]->settings.muted = false;
			const QByteArray name = QString("Demo lane %1").arg(i + 1).toUtf8();
			OBSSceneAutoRelease scene = obs_scene_create(name.constData());
			OBSDataAutoRelease color = obs_data_create();
			const uint32_t colors[] = {0xff745c33, 0xff706f38, 0xff846b51, 0xff847647, 0xff685245};
			obs_data_set_int(color, "color", colors[i % std::size(colors)]);
			obs_data_set_int(color, "width", 1920);
			obs_data_set_int(color, "height", 1080);
			OBSSourceAutoRelease source =
				obs_source_create("color_source_v3", name.constData(), color, nullptr);
			obs_scene_add(scene, source);
			cards[i]->settings.sceneUuid = obs_source_get_uuid(obs_scene_get_source(scene));
			cards[i]->settings.audioId = "silence";
			cards[i]->settings.key = QString("synthetic-ui-key-%1").arg(i);
			cards[i]->settings.server = "rtmp://127.0.0.1:19999/live";
			RefreshCard(i);
		}
		cards[0]->configure->click();
		OBSSourceAutoRelease selected = obs_frontend_get_current_scene();
		check(tabs->currentWidget()->objectName() == "centralwidget" && editing == cards[0].get() && selected &&
			      cards[0]->settings.sceneUuid == obs_source_get_uuid(selected),
		      "Configure selects the assigned scene");
		QString otherUuid = cards[1]->settings.sceneUuid;
		cards.back()->settings.sceneUuid.clear();
		tabs->setCurrentIndex(0);
		cards.back()->configure->click();
		selected = obs_frontend_get_current_scene();
		check(selected && !cards.back()->settings.sceneUuid.isEmpty() &&
			      cards.back()->settings.sceneUuid == obs_source_get_uuid(selected),
		      "Configure creates and selects a new stream scene");
		OBSSourceAutoRelease other = obs_get_source_by_uuid(otherUuid.toUtf8().constData());
		obs_frontend_set_current_scene(other);
		check(cards.back()->settings.sceneUuid != otherUuid, "Browsing does not change the stream");
		applyScene->click();
		check(cards.back()->settings.sceneUuid == otherUuid && cards[1]->settings.sceneUuid == otherUuid,
		      "Assign selected scene to edited stream");
		tabs->setCurrentIndex(0);
		obs_frontend_set_preview_program_mode(true);
		OBSSourceAutoRelease program = obs_frontend_get_current_scene();
		cards[0]->configure->click();
		selected = obs_frontend_get_current_preview_scene();
		OBSSourceAutoRelease stillOnAir = obs_frontend_get_current_scene();
		check(selected && cards[0]->settings.sceneUuid == obs_source_get_uuid(selected) &&
			      program.Get() == stillOnAir.Get(),
		      "Studio Mode selects preview without a program transition");
		check(editorStart->text().contains(cards[0]->settings.name),
		      "Editor controls target the selected lane");
		obs_frontend_set_preview_program_mode(false);
		tabs->setCurrentIndex(0);
		const QString endpoint = "rtmps://a.rtmps.youtube.com/live2";
		const auto key = cards.back()->settings.key;
		check(LinkLane(*cards.back(), "event-six", endpoint, key).isEmpty(), "Imported lane destination");
		const auto previous = cards.front()->settings.key;
		check(!LinkLane(*cards.front(), "event-six", endpoint, key).isEmpty() &&
			      cards.front()->settings.key == previous,
		      "Duplicate assignment preserves existing lane key");
		cards.back()->youtubeDraft = {{"title", "Saved lane draft"}};
		cards.back()->settings.fpsDivisor = 3;
		OBSDataAutoRelease saved = obs_data_create();
		SaveCallback(saved, true, this);
		check(!QString::fromUtf8(obs_data_get_json(saved)).contains("synthetic-ui-key"),
		      "!QString::fromUtf8(obs_data_get_json(saved)).contains(\"synthetic-ui-key\")");
		RemoveCard(cards.size() - 1);
		SaveCallback(saved, false, this);
		check(cards.back()->settings.fpsDivisor == 3, "Per-lane frame rate persisted");
		check(cards.back()->youtubeBroadcastId == "event-six", "Linked broadcast persisted");
		check(cards.back()->youtubeDraft.value("title") == "Saved lane draft",
		      "Per-lane YouTube draft persisted");
		check(cards.size() == 6, "cards.size() == 6");
		for (size_t i = 0; i < cards.size(); ++i) {
			check(cards[i]->settings.key == QString("synthetic-ui-key-%1").arg(i),
			      "cards[i]->settings.key == QString(\"synthetic-ui-key-%1\").arg(i)");
			cards[i]->settings.key.clear();
			RefreshCard(i);
		}
		StartAll();
		check(!notice->text().isEmpty(), "!notice->text().isEmpty()");
		for (auto &card : cards) {
			check(!card->output.Busy(), "!card->output.Busy()");
		}
		cards[0]->mute->click();
		check(cards[0]->settings.muted && !cards[1]->settings.muted,
		      "cards[0]->settings.muted && !cards[1]->settings.muted");
		cards[0]->mute->click();
		cards[1]->volume->setValue(70);
		check(cards[1]->settings.volume == 70 && cards[2]->settings.volume == 100,
		      "cards[1]->settings.volume == 70 && cards[2]->settings.volume == 100");
		notice->setText(
			"DEMO PREVIEW — synthetic scenes. Configure your cameras and YouTube stream keys before broadcasting.");
		Tick();
		auto *window = main;
		QTimer::singleShot(1500, this, [this, directory, failures, window]() mutable {
			for (const auto &card : cards) {
				if (card->preview->FrameCount() <= 10) {
					failures << card->settings.name + QString(" preview frames=%1 visible=%2")
										  .arg(card->preview->FrameCount())
										  .arg(card->preview->isVisible());
				}
			}
			if (window) {
				auto checkBounds = [&](bool narrow) {
					if ((stripSize == StripSize::Stacked) != narrow) {
						failures << "Dashboard did not switch layout";
						return;
					}
					for (const auto &lane : cards) {
						if (narrow &&
						    (lane->sections[0]->geometry().bottom() >= lane->sections[2]->y() ||
						     lane->sections[3]->geometry().bottom() >= lane->sections[4]->y() ||
						     lane->sections[4]->height() <
							     lane->sections[4]->minimumSizeHint().height())) {
							failures << "Stacked controls overlap";
							return;
						}
						for (const auto *part : lane->sections) {
							if (!lane->frame->rect().contains(part->geometry())) {
								failures << "Lane controls extend outside their row";
								return;
							}
						}
					}
				};
				checkBounds(false);
				window->grab().save(directory + "/dashboard.png");
				const auto original = window->size();
				window->resize(820, 760);
				QApplication::processEvents();
				checkBounds(false);
				window->grab().save(directory + "/dashboard-small.png");
				window->resize(620, 760);
				QApplication::processEvents();
				checkBounds(true);
				window->grab().save(directory + "/dashboard-compact.png");
				window->resize(original);
				QApplication::processEvents();
			}
			bool onDashboard = false;
			QTimer::singleShot(200, this, [&, directory] {
				auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
				if (!dialog) {
					return;
				}
				onDashboard = workspace->currentWidget() == this;
				auto *picker = dialog->findChild<QComboBox *>("lanePicker");
				auto *field = dialog->findChild<QLineEdit *>("laneName");
				auto *fps = dialog->findChild<QComboBox *>("laneFps");
				if (!picker || !field || !fps || picker->count() != int(cards.size())) {
					dialog->reject();
					return;
				}
				dialog->grab().save(directory + "/lane-settings.png");
				fps->setCurrentIndex(fps->findData(2));
				field->setText("First lane settings test");
				picker->setCurrentIndex(1);
				fps->setCurrentIndex(fps->findData(1));
				field->setText("Second lane settings test");
				picker->setCurrentIndex(0);
				dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
			});
			settingsButton->click();
			if (!onDashboard || cards[0]->settings.name != "First lane settings test" ||
			    cards[1]->settings.name != "Second lane settings test" ||
			    cards[0]->settings.fpsDivisor != 2 || cards[1]->settings.fpsDivisor != 1) {
				failures << "Dashboard multi-stream settings save";
			}
			QFile report(directory + "/result.txt");
			if (report.open(QIODevice::WriteOnly)) {
				report.write(
					failures.isEmpty()
						? "PASS: five-lane YouTube creation and bind retry, bulk YouTube setup, draft, broadcast filtering, metadata, schedule, thumbnail and conflict checks; per-stream native editor, scene creation and assignment, dashboard/editor navigation, adding and reloading six streams, removal, encrypted settings, controls and live previews.\n"
						: failures.join("\n").toUtf8().constData());
			}
			QTimer::singleShot(250, this,
					   [] { static_cast<QMainWindow *>(obs_frontend_get_main_window())->close(); });
		});
	}
#endif

	void OpenWorkspace()
	{
		auto *main = static_cast<QMainWindow *>(obs_frontend_get_main_window());
		auto *editor = main->takeCentralWidget();
		auto *tabs = new QTabWidget(main);
		workspace = tabs;
		editorBar = new QWidget(editor);
		auto *row = new QHBoxLayout(editorBar);
		editorContext = new QLabel(editorBar);
		editorContext->setTextFormat(Qt::PlainText);
		applyScene = new QPushButton("Use selected scene", editorBar);
		auto *done = new QPushButton("Done", editorBar);
		row->addWidget(editorContext, 1);
		row->addWidget(applyScene);
		auto *youtube = new QPushButton("YouTube", editorBar);
		row->addWidget(youtube);
		connect(youtube, &QPushButton::clicked, this, [this] {
			if (editing) {
				Youtube(*editing, editorBar);
			}
		});
		editorStart = new QPushButton(editorBar);
		row->addWidget(editorStart);
		connect(editorStart, &QPushButton::clicked, this, [this] {
			if (!editing) {
				return;
			}
			ToggleStream(editing->index);
			if (!notice->text().isEmpty() && !editing->output.Busy()) {
				QMessageBox::information(editorBar, editing->settings.name, notice->text());
			}
		});
		row->addWidget(done);
		static_cast<QBoxLayout *>(editor->layout())->insertWidget(0, editorBar);
		editorBar->hide();
		connect(applyScene, &QPushButton::clicked, this, [this] { ApplyEditorScene(); });
		connect(done, &QPushButton::clicked, this, [tabs] { tabs->setCurrentIndex(0); });
		tabs->setDocumentMode(true);
		tabs->addTab(this, "Streams");
		tabs->addTab(editor, "Scene editor");
		main->setCentralWidget(tabs);
		auto switchPage = [main, this, tabs] {
			const char *property = "stroudBowlEditorLayout";
			if (tabs->currentWidget() == this) {
				EndEdit();
				main->setProperty(property, main->saveState());
				for (auto *dock :
				     main->findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
					dock->hide();
				}
			} else {
				const auto layout = main->property(property).toByteArray();
				if (!layout.isEmpty()) {
					main->restoreState(layout);
				}
				main->setProperty(property, QVariant());
			}
		};
		switchPage();
		connect(tabs, &QTabWidget::currentChanged, this, switchPage);
	}
	explicit Dashboard(QWidget *parent) : QWidget(parent)
	{
		setObjectName("stroudDashboard");
		setMinimumWidth(420);
		setAttribute(Qt::WA_StyledBackground);
		setStyleSheet(R"(
			#stroudDashboard, #laneList { background: #202223; }
			#consoleTitle { color: #f0efea; font-size: 24px; font-weight: 600; }
			#totals { color: #c4c6c4; font-size: 13px; }
			#columnHeader { background: #343738; border-bottom: 1px solid #555857; }
			#columnName { color: #d8d8d3; font-size: 12px; font-weight: 600; background: transparent; }
			#laneStrip { background: #282a2b; border-bottom: 1px solid #474949; }
			#laneTitle { color: #f3f0e8; font-size: 18px; font-weight: 600; }
			#sourceName, #laneStats { color: #c1c3c0; font-size: 12px; }
			#laneClock { color: #efeee7; font: 17px Consolas, monospace; }
			#laneState, #audioSource { color: #dededa; font-size: 13px; }
			#lanePicture, #emptyPicture { background: #181a1a; color: #a6aaa5; border: none; }
			#levelMeter { background: #121514; border: none; }
			#levelMeter::chunk { background: #92c397; }
			#laneFader::groove:horizontal { background: #151717; height: 4px; }
			#laneFader::sub-page:horizontal { background: #90948f; }
			#laneFader::handle:horizontal { width: 8px; margin: -5px 0; background: #dadbd4; border-radius: 1px; }
			#stripButton, #laneMute, #laneTransport, #deskButton, #addStream, #startAll {
				background: #353839; color: #ecece7; border: 1px solid #555858; border-radius: 3px;
				padding: 4px 8px; min-height: 18px; }
			#laneTransport { background: #45494a; border-color: #646767; font-weight: 600; }
			#startAll { background: #e1d5b5; border-color: #e1d5b5; color: #23231e; font-weight: 600; }
			#stripButton:hover, #laneTransport:hover, #laneMute:hover, #deskButton:hover, #addStream:hover { background: #4b4e4f; }
			#startAll:hover { background: #f2e6c7; }
			#laneMute:checked { background: #78483e; color: white; }
			#deskButton:disabled { color: #999d9c; }
			#stripButton:focus, #laneTransport:focus, #laneMute:focus, #deskButton:focus, #addStream:focus, #startAll:focus { border-color: #e4c98f; }
			#laneScroll { background: #202223; border: 0; }
			#error { color: #ffa79b; }
		)");
		auto *layout = new QVBoxLayout(this);
		layout->setContentsMargins(12, 10, 12, 6);
		layout->setSpacing(8);
		auto *heading = new QHBoxLayout;
		auto *brand = new QLabel("StroudBowl", this);
		brand->setObjectName("consoleTitle");
		heading->addWidget(brand);
		summary = new QLabel(this);
		summary->setWordWrap(true);
		summary->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
		summary->setObjectName("totals");
		heading->addWidget(summary, 1);
		layout->addLayout(heading);

		toolbar = new QBoxLayout(QBoxLayout::LeftToRight);
		auto *tools = new QHBoxLayout;
		auto *transport = new QHBoxLayout;
		auto button = [this](const char *caption, const char *style, QHBoxLayout *group) {
			auto *action = new QPushButton(caption, this);
			action->setObjectName(style);
			group->addWidget(action);
			return action;
		};
		auto *add = button("Add stream", "addStream", tools);
		settingsButton = button("Stream settings", "deskButton", tools);
		auto *setup = button("Set up YouTube", "deskButton", tools);
		tools->addStretch();
		auto *startAll = button("Start all", "startAll", transport);
		auto *stopAll = button("Stop all", "deskButton", transport);
		connect(settingsButton, &QPushButton::clicked, this, [this] { StreamSettings(); });
		connect(setup, &QPushButton::clicked, this, [this] { SetupChannel(); });
		toolbar->addLayout(tools, 1);
		toolbar->addLayout(transport);
		layout->addLayout(toolbar);

		auto *scroll = new QScrollArea(this);
		scroll->setObjectName("laneScroll");
		scroll->setWidgetResizable(true);
		auto *content = new QWidget(scroll);
		content->setObjectName("laneList");
		laneList = new QVBoxLayout(content);
		laneList->setContentsMargins(0, 0, 0, 0);
		laneList->setSpacing(0);
		laneList->setAlignment(Qt::AlignTop);
		columnHeader = new QFrame(content);
		columnHeader->setObjectName("columnHeader");
		headerGrid = new QGridLayout(columnHeader);
		headerGrid->setContentsMargins(12, 5, 12, 5);
		const char *names[] = {"Preview", "Lane / scene", "Transmission", "Audio", "Stream controls"};
		for (size_t i = 0; i < captions.size(); ++i) {
			auto *caption = new QLabel(names[i], columnHeader);
			caption->setObjectName("columnName");
			caption->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
			captions[i] = caption;
		}
		ArrangeStrip(headerGrid, captions);
		laneList->addWidget(columnHeader);
		for (size_t i = 0; i < DefaultStreamCount; ++i) {
			AddCard();
		}
		scroll->setWidget(content);
		layout->addWidget(scroll, 1);
		notice = new QLabel(this);
		notice->setObjectName("error");
		notice->setWordWrap(true);
		notice->setTextFormat(Qt::PlainText);
		layout->addWidget(notice);
		connect(add, &QPushButton::clicked, this, [this, scroll] {
			AddCard();
			auto *frame = cards.back()->frame;
			Tick();
			obs_frontend_save();
			QTimer::singleShot(0, frame, [scroll, frame] { scroll->ensureWidgetVisible(frame); });
		});
		connect(startAll, &QPushButton::clicked, this, [this] {
			StartAll();
			Tick();
		});
		connect(stopAll, &QPushButton::clicked, this, [this] {
			StopAll();
			Tick();
		});
		connect(&timer, &QTimer::timeout, this, [this] { Tick(); });
		timer.start(500);
		obs_frontend_add_save_callback(SaveCallback, this);
		obs_frontend_add_event_callback(FrontendEvent, this);
		Reflow();
	}
	~Dashboard() override
	{
		if (!shuttingDown) {
			obs_frontend_remove_save_callback(SaveCallback, this);
			obs_frontend_remove_event_callback(FrontendEvent, this);
		}
		timer.stop();
		StopAll();
		for (auto &card : cards) {
			delete card->preview;
			card->preview = nullptr;
		}
	}
	void StopAll()
	{
		for (auto &card : cards) {
			card->output.Stop();
		}
	}
};

static QPointer<Dashboard> dashboard;
static void Shutdown(obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_EXIT && dashboard) {
		delete dashboard;
		dashboard = nullptr;
	}
}
} // namespace stroud

bool obs_module_load(void)
{
	return true;
}
void obs_module_post_load(void)
{
	using namespace stroud;
	auto *main = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	dashboard = new Dashboard(main);
	dashboard->hide();
	obs_frontend_add_event_callback(Shutdown, nullptr);
}
void obs_module_unload(void)
{
	if (stroud::dashboard) {
		delete stroud::dashboard;
	}
}
