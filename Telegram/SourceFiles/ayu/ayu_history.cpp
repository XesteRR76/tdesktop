/*
This file is part of VlessGram Desktop.
*/
#include "ayu/ayu_history.h"

#include "ayu/ayu_settings.h"
#include "base/flat_map.h"
#include "base/flat_set.h"
#include "base/timer.h"
#include "base/unixtime.h"
#include "data/data_document.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "storage/storage_account.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"

#include <QtCore/QDataStream>
#include <QtCore/QIODevice>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>

#include <algorithm>
#include <memory>

namespace Ayu::History {
namespace {

constexpr auto kStorageKey = "ayu:history_v1";
constexpr auto kFormatMagic = quint32(0x41595531);
constexpr auto kFormatVersion = quint32(1);
constexpr auto kMaxDeletedEntries = 2000;
constexpr auto kMaxEditedItems = 500;
constexpr auto kMaxRevisionsPerItem = 30;
constexpr auto kSaveDelayMs = 800;

struct SessionStore {
	bool loaded = false;
	bool dirty = false;
	std::unique_ptr<base::Timer> saveTimer;
	base::flat_map<FullMsgId, DeletedEntry> deleted;
	base::flat_map<FullMsgId, std::vector<EditRevision>> edits;
};

base::flat_map<not_null<Main::Session*>, std::unique_ptr<SessionStore>> &Stores() {
	static auto map = base::flat_map<
		not_null<Main::Session*>,
		std::unique_ptr<SessionStore>>();
	return map;
}

[[nodiscard]] QString SummarizeMedia(not_null<const HistoryItem*> item) {
	const auto media = item->media();
	if (!media) {
		return QString();
	}
	if (media->photo()) {
		return Ayu::Tr("Photo", "Фото");
	}
	if (const auto doc = media->document()) {
		if (doc->isVoiceMessage()) {
			return Ayu::Tr("Voice message", "Голосовое сообщение");
		}
		if (doc->isVideoMessage()) {
			return Ayu::Tr("Video message", "Видеосообщение");
		}
		if (doc->sticker()) {
			return Ayu::Tr("Sticker", "Стикер");
		}
		if (doc->isAnimation() || doc->isGifv()) {
			return QStringLiteral("GIF");
		}
		if (doc->isVideoFile()) {
			return Ayu::Tr("Video", "Видео");
		}
		if (doc->isSong() || doc->isAudioFile()) {
			return Ayu::Tr("Audio", "Аудио");
		}
		const auto name = doc->filename();
		return name.isEmpty()
			? Ayu::Tr("Document", "Файл")
			: (Ayu::Tr("File: ", "Файл: ") + name);
	}
	if (media->webpage()) {
		return Ayu::Tr("Link preview", "Предпросмотр ссылки");
	}
	if (media->location()) {
		return Ayu::Tr("Location", "Геолокация");
	}
	if (media->poll()) {
		return Ayu::Tr("Poll", "Опрос");
	}
	if (media->invoice()) {
		return Ayu::Tr("Invoice", "Счёт");
	}
	if (media->game()) {
		return Ayu::Tr("Game", "Игра");
	}
	if (media->call()) {
		return Ayu::Tr("Call", "Звонок");
	}
	return Ayu::Tr("Media", "Медиа");
}

void WriteToDisk(not_null<Main::Session*> session, SessionStore &store) {
	if (!store.dirty) {
		return;
	}
	QByteArray payload;
	QDataStream out(&payload, QIODevice::WriteOnly);
	out.setVersion(QDataStream::Qt_5_15);
	out << kFormatMagic << kFormatVersion;

	out << quint32(store.deleted.size());
	for (const auto &[id, entry] : store.deleted) {
		out << SerializePeerId(id.peer)
			<< qint64(id.msg.bare)
			<< quint64(entry.fromId.bare)
			<< entry.peerTitle
			<< entry.senderName
			<< entry.text
			<< entry.mediaSummary
			<< qint64(entry.date)
			<< qint64(entry.deletedAt);
	}

	out << quint32(store.edits.size());
	for (const auto &[id, list] : store.edits) {
		out << SerializePeerId(id.peer)
			<< qint64(id.msg.bare)
			<< quint32(list.size());
		for (const auto &rev : list) {
			out << rev.text
				<< rev.mediaSummary
				<< qint64(rev.editedAt);
		}
	}

	if (session->local().writeWalletEngineValue(
			QString::fromLatin1(kStorageKey),
			payload)) {
		store.dirty = false;
	}
}

void LoadFromDisk(not_null<Main::Session*> session, SessionStore &store) {
	if (store.loaded) {
		return;
	}
	store.loaded = true;
	const auto raw = session->local().readWalletEngineValue(
		QString::fromLatin1(kStorageKey));
	if (raw.state != Storage::WalletEngineValue::State::Read
		|| raw.bytes.isEmpty()) {
		return;
	}
	QDataStream in(raw.bytes);
	in.setVersion(QDataStream::Qt_5_15);
	quint32 magic = 0;
	quint32 version = 0;
	in >> magic >> version;
	if (in.status() != QDataStream::Ok
		|| magic != kFormatMagic
		|| version != kFormatVersion) {
		return;
	}

	quint32 deletedCount = 0;
	in >> deletedCount;
	if (in.status() != QDataStream::Ok || deletedCount > 10000) {
		return;
	}
	for (quint32 i = 0; i < deletedCount; ++i) {
		quint64 rawPeer = 0;
		qint64 rawMsg = 0;
		quint64 rawFrom = 0;
		DeletedEntry entry;
		qint64 date = 0;
		qint64 deletedAt = 0;
		in >> rawPeer >> rawMsg >> rawFrom
			>> entry.peerTitle >> entry.senderName
			>> entry.text >> entry.mediaSummary
			>> date >> deletedAt;
		if (in.status() != QDataStream::Ok) {
			break;
		}
		entry.peerId = DeserializePeerId(rawPeer);
		entry.fullId = FullMsgId(entry.peerId, MsgId(rawMsg));
		entry.fromId = UserId(rawFrom);
		entry.date = TimeId(date);
		entry.deletedAt = TimeId(deletedAt);
		if (entry.fullId) {
			store.deleted.emplace(entry.fullId, std::move(entry));
		}
	}

	quint32 editedCount = 0;
	in >> editedCount;
	if (in.status() != QDataStream::Ok || editedCount > 5000) {
		return;
	}
	for (quint32 i = 0; i < editedCount; ++i) {
		quint64 rawPeer = 0;
		qint64 rawMsg = 0;
		quint32 revCount = 0;
		in >> rawPeer >> rawMsg >> revCount;
		if (in.status() != QDataStream::Ok || revCount > 100) {
			break;
		}
		const auto fullId = FullMsgId(
			DeserializePeerId(rawPeer),
			MsgId(rawMsg));
		auto revs = std::vector<EditRevision>();
		revs.reserve(revCount);
		for (quint32 j = 0; j < revCount; ++j) {
			EditRevision rev;
			qint64 editedAt = 0;
			in >> rev.text >> rev.mediaSummary >> editedAt;
			if (in.status() != QDataStream::Ok) {
				break;
			}
			rev.editedAt = TimeId(editedAt);
			revs.push_back(std::move(rev));
		}
		if (in.status() != QDataStream::Ok) {
			break;
		}
		if (fullId && !revs.empty()) {
			store.edits.emplace(fullId, std::move(revs));
		}
	}
}

SessionStore &EnsureStore(not_null<Main::Session*> session) {
	auto &map = Stores();
	auto i = map.find(session);
	if (i == map.end()) {
		auto created = std::make_unique<SessionStore>();
		created->saveTimer = std::make_unique<base::Timer>([session] {
			auto &m = Stores();
			if (const auto it = m.find(session); it != m.end()) {
				WriteToDisk(session, *it->second);
			}
		});
		i = map.emplace(session, std::move(created)).first;
	}
	LoadFromDisk(session, *i->second);
	return *i->second;
}

void ScheduleSave(not_null<Main::Session*> session, SessionStore &store) {
	store.dirty = true;
	if (store.saveTimer && !store.saveTimer->isActive()) {
		store.saveTimer->callOnce(kSaveDelayMs);
	}
}

void TrimDeletedIfNeeded(SessionStore &store) {
	if (int(store.deleted.size()) <= kMaxDeletedEntries) {
		return;
	}
	auto items = std::vector<std::pair<TimeId, FullMsgId>>();
	items.reserve(store.deleted.size());
	for (const auto &[id, entry] : store.deleted) {
		items.emplace_back(entry.deletedAt, id);
	}
	std::sort(items.begin(), items.end(), [](const auto &a, const auto &b) {
		return a.first < b.first;
	});
	const auto toDrop = int(items.size()) - kMaxDeletedEntries;
	for (int i = 0; i < toDrop; ++i) {
		store.deleted.remove(items[i].second);
	}
}

void TrimEditsIfNeeded(SessionStore &store) {
	if (int(store.edits.size()) <= kMaxEditedItems) {
		return;
	}
	auto items = std::vector<std::pair<TimeId, FullMsgId>>();
	items.reserve(store.edits.size());
	for (const auto &[id, list] : store.edits) {
		const auto t = list.empty() ? TimeId(0) : list.back().editedAt;
		items.emplace_back(t, id);
	}
	std::sort(items.begin(), items.end(), [](const auto &a, const auto &b) {
		return a.first < b.first;
	});
	const auto toDrop = int(items.size()) - kMaxEditedItems;
	for (int i = 0; i < toDrop; ++i) {
		store.edits.remove(items[i].second);
	}
}

[[nodiscard]] QString FormatTimestamp(TimeId ts) {
	if (!ts) {
		return QString();
	}
	return base::unixtime::parse(ts).toString(u"dd.MM.yyyy HH:mm:ss"_q);
}

[[nodiscard]] QString FormatRevisionText(
		const QString &text,
		const QString &media) {
	if (media.isEmpty()) {
		return text.isEmpty()
			? Ayu::Tr("(empty message)", "(пустое сообщение)")
			: text;
	}
	if (text.isEmpty()) {
		return u"["_q + media + u"]"_q;
	}
	return u"["_q + media + u"]\n"_q + text;
}

} // namespace

void InitSession(not_null<Main::Session*> session) {
	EnsureStore(session);
}

void UnloadSession(not_null<Main::Session*> session) {
	auto &map = Stores();
	const auto i = map.find(session);
	if (i == map.end()) {
		return;
	}
	if (i->second->saveTimer) {
		i->second->saveTimer->cancel();
	}
	WriteToDisk(session, *i->second);
	map.erase(i);
}

void RecordDeleted(
		not_null<Main::Session*> session,
		not_null<HistoryItem*> item) {
	if (!item->isRegular() || item->isService() || item->isSponsored()) {
		return;
	}
	auto &store = EnsureStore(session);
	const auto peer = item->history()->peer;
	const auto from = item->from();
	DeletedEntry entry;
	entry.fullId = item->fullId();
	entry.peerId = peer->id;
	entry.fromId = from ? peerToUser(from->id) : UserId(0);
	entry.peerTitle = peer->name();
	entry.senderName = from ? from->name() : peer->name();
	entry.text = item->originalText().text;
	entry.mediaSummary = SummarizeMedia(item);
	entry.date = item->date();
	entry.deletedAt = base::unixtime::now();
	store.deleted[entry.fullId] = std::move(entry);
	TrimDeletedIfNeeded(store);
	ScheduleSave(session, store);
}

void EraseDeleted(not_null<Main::Session*> session, FullMsgId id) {
	auto &store = EnsureStore(session);
	if (store.deleted.remove(id)) {
		ScheduleSave(session, store);
	}
}

void ClearDeleted(not_null<Main::Session*> session, PeerId peerId) {
	auto &store = EnsureStore(session);
	if (!peerId) {
		if (!store.deleted.empty()) {
			store.deleted.clear();
			ScheduleSave(session, store);
		}
		return;
	}
	auto toRemove = std::vector<FullMsgId>();
	for (const auto &[id, entry] : store.deleted) {
		if (entry.peerId == peerId) {
			toRemove.push_back(id);
		}
	}
	if (!toRemove.empty()) {
		for (const auto &id : toRemove) {
			store.deleted.remove(id);
		}
		ScheduleSave(session, store);
	}
}

bool IsDeleted(not_null<const HistoryItem*> item) {
	const auto session = &item->history()->session();
	auto &store = EnsureStore(session);
	return store.deleted.contains(item->fullId());
}

std::vector<DeletedEntry> DeletedMessagesFor(
		not_null<Main::Session*> session,
		PeerId peerId) {
	auto &store = EnsureStore(session);
	auto result = std::vector<DeletedEntry>();
	result.reserve(store.deleted.size());
	for (const auto &[id, entry] : store.deleted) {
		if (!peerId || entry.peerId == peerId) {
			result.push_back(entry);
		}
	}
	std::sort(result.begin(), result.end(), [](
			const DeletedEntry &a,
			const DeletedEntry &b) {
		if (a.deletedAt != b.deletedAt) {
			return a.deletedAt > b.deletedAt;
		}
		return a.fullId.msg > b.fullId.msg;
	});
	return result;
}

void CaptureEditBefore(
		not_null<HistoryItem*> item,
		QString &outOldText,
		QString &outOldMedia) {
	if (!Ayu::Settings::SaveMessagesHistory()
		|| !item->isRegular()
		|| item->isService()) {
		return;
	}
	outOldText = item->originalText().text;
	outOldMedia = SummarizeMedia(item);
}

void RecordEditAfter(
		not_null<HistoryItem*> item,
		const QString &oldText,
		const QString &oldMedia) {
	if (!Ayu::Settings::SaveMessagesHistory()
		|| !item->isRegular()
		|| item->isService()) {
		return;
	}
	const auto newText = item->originalText().text;
	const auto newMedia = SummarizeMedia(item);
	if (newText == oldText && newMedia == oldMedia) {
		return;
	}
	const auto session = &item->history()->session();
	auto &store = EnsureStore(session);
	auto &list = store.edits[item->fullId()];
	const auto now = base::unixtime::now();
	if (list.empty()) {
		list.push_back(EditRevision{
			.text = oldText,
			.mediaSummary = oldMedia,
			.editedAt = item->date(),
		});
	}
	list.push_back(EditRevision{
		.text = newText,
		.mediaSummary = newMedia,
		.editedAt = now,
	});
	if (int(list.size()) > kMaxRevisionsPerItem) {
		list.erase(
			list.begin(),
			list.begin() + (int(list.size()) - kMaxRevisionsPerItem));
	}
	TrimEditsIfNeeded(store);
	ScheduleSave(session, store);
}

bool HasEditHistory(not_null<const HistoryItem*> item) {
	const auto session = &item->history()->session();
	auto &store = EnsureStore(session);
	const auto i = store.edits.find(item->fullId());
	return (i != store.edits.end()) && !i->second.empty();
}

std::vector<EditRevision> EditRevisionsFor(not_null<const HistoryItem*> item) {
	const auto session = &item->history()->session();
	auto &store = EnsureStore(session);
	const auto i = store.edits.find(item->fullId());
	if (i == store.edits.end()) {
		return {};
	}
	return i->second;
}

void ShowEditHistoryBox(
		not_null<Window::SessionController*> controller,
		not_null<HistoryItem*> item) {
	const auto revisions = EditRevisionsFor(item);
	const auto weak = base::make_weak(controller);
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(
			Ayu::Tr("Edit History", "История изменений")));
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });

		const auto container = box->verticalLayout();
		if (revisions.empty()) {
			container->add(
				object_ptr<Ui::FlatLabel>(
					container,
					Ayu::Tr(
						"No saved edits for this message yet.",
						"Для этого сообщения ещё нет сохранённых изменений."),
					st::boxLabel),
				st::boxPadding);
			return;
		}

		for (int i = int(revisions.size()) - 1; i >= 0; --i) {
			const auto &rev = revisions[i];
			const auto header = (i == 0)
				? Ayu::Tr("Original version", "Оригинал")
				: (i == int(revisions.size()) - 1)
				? Ayu::Tr("Current version", "Текущая версия")
				: (Ayu::Tr("Revision #", "Версия №") + QString::number(i));
			const auto stamp = FormatTimestamp(rev.editedAt);
			Ui::AddSubsectionTitle(
				container,
				rpl::single(stamp.isEmpty()
					? header
					: (header + u" · "_q + stamp)));

			const auto body = FormatRevisionText(rev.text, rev.mediaSummary);
			const auto label = container->add(
				object_ptr<Ui::FlatLabel>(
					container,
					body,
					st::boxLabel),
				st::boxRowPadding);
			label->setSelectable(true);

			const auto copyBtn = container->add(
				object_ptr<Ui::SettingsButton>(
					container,
					rpl::single(Ayu::Tr("Copy text", "Копировать текст")),
					st::settingsButtonNoIcon));
			copyBtn->setClickedCallback([=] {
				QGuiApplication::clipboard()->setText(body);
				if (const auto ctrl = weak.get()) {
					ctrl->showToast(Ayu::Tr("Copied", "Скопировано"));
				}
			});
			if (i > 0) {
				Ui::AddSkip(container);
				Ui::AddDivider(container);
			}
		}
	}));
}

void ShowDeletedArchiveBox(
		not_null<Window::SessionController*> controller,
		PeerId filterPeerId) {
	const auto session = &controller->session();
	const auto weak = base::make_weak(controller);
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(
			Ayu::Tr("Deleted Messages Archive", "Архив удалённых сообщений")));
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });

		const auto entries = DeletedMessagesFor(session, filterPeerId);
		const auto container = box->verticalLayout();
		if (entries.empty()) {
			container->add(
				object_ptr<Ui::FlatLabel>(
					container,
					Ayu::Tr(
						"No deleted messages captured yet.",
						"Пока нет сохранённых удалённых сообщений."),
					st::boxLabel),
				st::boxPadding);
			return;
		}

		box->addLeftButton(
			rpl::single(Ayu::Tr("Clear", "Очистить")),
			[=] {
				if (const auto ctrl = weak.get()) {
					const auto clearConfirm = Box([=](not_null<Ui::GenericBox*> cbox) {
						cbox->addRow(
							object_ptr<Ui::FlatLabel>(
								cbox,
								Ayu::Tr(
									"Delete all saved entries in this archive?",
									"Удалить все сохранённые записи из этого архива?"),
								st::boxLabel),
							st::boxPadding);
						cbox->addButton(
							tr::lng_box_delete(),
							[=] {
								ClearDeleted(session, filterPeerId);
								cbox->closeBox();
								box->closeBox();
							},
							st::attentionBoxButton);
						cbox->addButton(tr::lng_cancel(), [=] { cbox->closeBox(); });
					});
					ctrl->show(clearConfirm);
				}
			});

		const auto limit = std::min(int(entries.size()), 120);
		for (int i = 0; i < limit; ++i) {
			const auto &entry = entries[i];
			auto title = entry.senderName.isEmpty()
				? entry.peerTitle
				: entry.senderName;
			if (!filterPeerId
				&& !entry.peerTitle.isEmpty()
				&& entry.peerTitle != title) {
				title += u" ("_q + entry.peerTitle + u")"_q;
			}
			const auto when = FormatTimestamp(
				entry.deletedAt ? entry.deletedAt : entry.date);
			Ui::AddSubsectionTitle(
				container,
				rpl::single(when.isEmpty() ? title : (title + u" · "_q + when)));

			const auto body = FormatRevisionText(
				entry.text,
				entry.mediaSummary);
			const auto label = container->add(
				object_ptr<Ui::FlatLabel>(
					container,
					body,
					st::boxLabel),
				st::boxRowPadding);
			label->setSelectable(true);

			const auto openBtn = container->add(
				object_ptr<Ui::SettingsButton>(
					container,
					rpl::single(Ayu::Tr("Open in chat", "Открыть в чате")),
					st::settingsButtonNoIcon));
			const auto peerId = entry.peerId;
			const auto msgId = entry.fullId.msg;
			openBtn->setClickedCallback([=] {
				box->closeBox();
				if (const auto ctrl = weak.get()) {
					ctrl->showPeerHistory(
						peerId,
						Window::SectionShow::Way::ClearStack,
						msgId);
				}
			});

			const auto copyBtn = container->add(
				object_ptr<Ui::SettingsButton>(
					container,
					rpl::single(Ayu::Tr("Copy text", "Копировать текст")),
					st::settingsButtonNoIcon));
			copyBtn->setClickedCallback([=] {
				QGuiApplication::clipboard()->setText(body);
				if (const auto ctrl = weak.get()) {
					ctrl->showToast(Ayu::Tr("Copied", "Скопировано"));
				}
			});

			if (i + 1 < limit) {
				Ui::AddSkip(container);
				Ui::AddDivider(container);
			}
		}
	}));
}

} // namespace Ayu::History
