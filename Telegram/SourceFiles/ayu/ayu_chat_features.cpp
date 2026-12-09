/*
This file is part of VlessGram Desktop.
*/
#include "ayu/ayu_chat_features.h"

#include "apiwrap.h"
#include "ayu/ayu_settings.h"
#include "base/flat_map.h"
#include "base/random.h"
#include "base/timer.h"
#include "base/unixtime.h"
#include "data/data_channel.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/notify/data_notify_settings.h"
#include "data/notify/data_peer_notify_settings.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "storage/storage_account.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/toast/toast.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/fields/password_input.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_connection_box.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDataStream>
#include <QtCore/QIODevice>
#include <QtCore/QMessageAuthenticationCode>
#include <QtCore/QPointer>
#include <rpl/event_stream.h>
#include <rpl/variable.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace Ayu::ChatFeatures {
namespace {

constexpr auto kStorageKey = "ayu:chat_features_v1";
constexpr auto kFormatMagic = quint32(0x564C4346);
constexpr auto kFormatVersion = quint32(1);
constexpr auto kSaveDelayMs = 500;
constexpr auto kPbkdf2Iterations = 65536;
constexpr auto kSaltBytes = 16;
constexpr auto kDerivedBytes = 32;
constexpr auto kUnlockCountdownSec = 15;
constexpr auto kMaxPasswordAttempts = 3;
constexpr auto kCooldownSeconds = 30;

struct WriteLockEntry {
	PeerId peerId;
	QString peerTitle;
	TimeId untilSec = 0; // 0 = forever
};

struct HiddenChatEntry {
	PeerId peerId;
	QString peerTitle;
};

struct SessionStore {
	bool loaded = false;
	bool dirty = false;
	bool superArchiveUnlocked = false;
	std::unique_ptr<base::Timer> saveTimer;

	std::vector<PeerId> bottomPinned;
	std::vector<WriteLockEntry> writeLocks;
	std::vector<HiddenChatEntry> superArchive;
	std::vector<HiddenChatEntry> spamChannels;

	QByteArray passwordSalt;
	QByteArray passwordHash;
	int failedAttempts = 0;
	TimeId cooldownUntilSec = 0;
};

base::flat_map<not_null<Main::Session*>, std::unique_ptr<SessionStore>> &Stores() {
	static auto map = base::flat_map<
		not_null<Main::Session*>,
		std::unique_ptr<SessionStore>>();
	return map;
}

rpl::event_stream<> &ChangesStream() {
	static auto stream = rpl::event_stream<>();
	return stream;
}

void WriteToDisk(not_null<Main::Session*> session, SessionStore &store) {
	if (!store.dirty) {
		return;
	}
	QByteArray payload;
	QDataStream out(&payload, QIODevice::WriteOnly);
	out.setVersion(QDataStream::Qt_5_15);
	out << kFormatMagic << kFormatVersion;

	out << quint32(store.bottomPinned.size());
	for (const auto peerId : store.bottomPinned) {
		out << SerializePeerId(peerId);
	}

	out << quint32(store.writeLocks.size());
	for (const auto &entry : store.writeLocks) {
		out << SerializePeerId(entry.peerId)
			<< entry.peerTitle
			<< qint64(entry.untilSec);
	}

	out << quint32(store.superArchive.size());
	for (const auto &entry : store.superArchive) {
		out << SerializePeerId(entry.peerId) << entry.peerTitle;
	}

	out << quint32(store.spamChannels.size());
	for (const auto &entry : store.spamChannels) {
		out << SerializePeerId(entry.peerId) << entry.peerTitle;
	}

	out << store.passwordSalt
		<< store.passwordHash
		<< qint32(store.failedAttempts)
		<< qint64(store.cooldownUntilSec);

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

	quint32 count = 0;
	in >> count;
	if (in.status() != QDataStream::Ok || count > 2000) {
		return;
	}
	for (quint32 i = 0; i < count; ++i) {
		quint64 rawPeer = 0;
		in >> rawPeer;
		if (in.status() != QDataStream::Ok) return;
		if (const auto peerId = DeserializePeerId(rawPeer)) {
			store.bottomPinned.push_back(peerId);
		}
	}

	in >> count;
	if (in.status() != QDataStream::Ok || count > 2000) {
		return;
	}
	for (quint32 i = 0; i < count; ++i) {
		quint64 rawPeer = 0;
		QString title;
		qint64 untilSec = 0;
		in >> rawPeer >> title >> untilSec;
		if (in.status() != QDataStream::Ok) return;
		if (const auto peerId = DeserializePeerId(rawPeer)) {
			store.writeLocks.push_back({
				.peerId = peerId,
				.peerTitle = title,
				.untilSec = TimeId(untilSec),
			});
		}
	}

	in >> count;
	if (in.status() != QDataStream::Ok || count > 2000) {
		return;
	}
	for (quint32 i = 0; i < count; ++i) {
		quint64 rawPeer = 0;
		QString title;
		in >> rawPeer >> title;
		if (in.status() != QDataStream::Ok) return;
		if (const auto peerId = DeserializePeerId(rawPeer)) {
			store.superArchive.push_back({
				.peerId = peerId,
				.peerTitle = title,
			});
		}
	}

	in >> count;
	if (in.status() != QDataStream::Ok || count > 2000) {
		return;
	}
	for (quint32 i = 0; i < count; ++i) {
		quint64 rawPeer = 0;
		QString title;
		in >> rawPeer >> title;
		if (in.status() != QDataStream::Ok) return;
		if (const auto peerId = DeserializePeerId(rawPeer)) {
			store.spamChannels.push_back({
				.peerId = peerId,
				.peerTitle = title,
			});
		}
	}

	qint32 failedAttempts = 0;
	qint64 cooldownUntil = 0;
	in >> store.passwordSalt
		>> store.passwordHash
		>> failedAttempts
		>> cooldownUntil;
	if (in.status() == QDataStream::Ok) {
		store.failedAttempts = failedAttempts;
		store.cooldownUntilSec = TimeId(cooldownUntil);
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

void SaveNow(not_null<Main::Session*> session, SessionStore &store) {
	store.dirty = true;
	if (store.saveTimer) {
		store.saveTimer->cancel();
	}
	WriteToDisk(session, store);
}

[[nodiscard]] QByteArray DerivePasswordKey(
		const QString &password,
		const QByteArray &salt) {
	const auto key = password.toUtf8();
	QByteArray blockInput = salt;
	blockInput.append('\0');
	blockInput.append('\0');
	blockInput.append('\0');
	blockInput.append('\x01');

	QByteArray u = QMessageAuthenticationCode::hash(
		blockInput,
		key,
		QCryptographicHash::Sha256);
	QByteArray dk = u;
	for (int iter = 1; iter < kPbkdf2Iterations; ++iter) {
		u = QMessageAuthenticationCode::hash(
			u,
			key,
			QCryptographicHash::Sha256);
		const auto len = std::min(dk.size(), u.size());
		for (int b = 0; b < len; ++b) {
			dk[b] = char(uchar(dk[b]) ^ uchar(u[b]));
		}
	}
	if (dk.size() > kDerivedBytes) {
		dk.truncate(kDerivedBytes);
	}
	return dk;
}

[[nodiscard]] bool ConstantTimeEquals(
		const QByteArray &a,
		const QByteArray &b) {
	if (a.size() != b.size() || a.isEmpty()) {
		return false;
	}
	uchar diff = 0;
	for (int i = 0; i < a.size(); ++i) {
		diff |= (uchar(a[i]) ^ uchar(b[i]));
	}
	return diff == 0;
}

[[nodiscard]] bool HasSuperArchivePassword(const SessionStore &store) {
	return store.passwordSalt.size() == kSaltBytes
		&& store.passwordHash.size() == kDerivedBytes;
}

void SetSuperArchivePassword(
		not_null<Main::Session*> session,
		SessionStore &store,
		const QString &password) {
	auto saltBytes = std::array<uint8_t, kSaltBytes>();
	base::RandomFill(saltBytes.data(), saltBytes.size());
	const auto salt = QByteArray(
		reinterpret_cast<const char*>(saltBytes.data()),
		int(saltBytes.size()));
	store.passwordSalt = salt;
	store.passwordHash = DerivePasswordKey(password, salt);
	store.failedAttempts = 0;
	store.cooldownUntilSec = 0;
	SaveNow(session, store);
}

[[nodiscard]] bool PruneExpiredWriteLocks(
		not_null<Main::Session*> session,
		SessionStore &store) {
	const auto now = base::unixtime::now();
	const auto oldSize = store.writeLocks.size();
	store.writeLocks.erase(
		std::remove_if(
			store.writeLocks.begin(),
			store.writeLocks.end(),
			[now](const WriteLockEntry &e) {
				return (e.untilSec > 0) && (now >= e.untilSec);
			}),
		store.writeLocks.end());
	if (store.writeLocks.size() != oldSize) {
		ScheduleSave(session, store);
		return true;
	}
	return false;
}

[[nodiscard]] QString ResolvePeerTitle(
		not_null<Main::Session*> session,
		PeerId peerId,
		const QString &fallback = QString()) {
	if (const auto peer = session->data().peerLoaded(peerId)) {
		const auto name = peer->name();
		if (!name.isEmpty()) {
			return name;
		}
	}
	if (!fallback.isEmpty()) {
		return fallback;
	}
	return QString::number(peerId.value & PeerId::kChatTypeMask);
}

[[nodiscard]] QString FormatLockUntilShort(TimeId untilSec) {
	if (untilSec <= 0) {
		return Ayu::Tr("Forever", "Навсегда");
	}
	return base::unixtime::parse(untilSec).toString(u"dd.MM.yyyy HH:mm"_q);
}

void RefreshPeerChatListState(
		not_null<Main::Session*> session,
		PeerId peerId) {
	if (const auto history = session->data().historyLoaded(peerId)) {
		history->updateChatListExistence();
		history->updateChatListSortPosition();
		history->updateChatListEntry();
	}
}

QPointer<Ui::InputField> AddSingleInput(
		not_null<Ui::VerticalLayout*> parent,
		const QString &label,
		const QString &placeholder) {
	parent->add(
		object_ptr<Ui::FlatLabel>(parent, label, st::proxyEditTitle),
		st::proxyEditTitlePadding);
	auto w = object_ptr<Ui::InputField>(
		parent,
		st::connectionUserInputField,
		rpl::single(placeholder),
		QString());
	const auto ptr = QPointer<Ui::InputField>(w.data());
	parent->add(std::move(w), st::proxyEditInputPadding);
	return ptr;
}

QPointer<Ui::PasswordInput> AddPasswordInput(
		not_null<Ui::VerticalLayout*> parent,
		const QString &label,
		const QString &placeholder) {
	parent->add(
		object_ptr<Ui::FlatLabel>(parent, label, st::proxyEditTitle),
		st::proxyEditTitlePadding);
	auto wrap = object_ptr<Ui::RpWidget>(parent);
	auto pass = Ui::CreateChild<Ui::PasswordInput>(
		wrap.data(),
		st::connectionPasswordInputField,
		rpl::single(placeholder),
		QString());
	pass->move(0, 0);
	pass->heightValue(
	) | rpl::on_next([=, rawWrap = wrap.data()](int height) {
		rawWrap->resize(rawWrap->width(), height);
	}, pass->lifetime());
	wrap->widthValue(
	) | rpl::on_next([=](int width) {
		pass->resize(width, pass->height());
	}, pass->lifetime());
	parent->add(std::move(wrap), st::proxyEditInputPadding);
	return QPointer<Ui::PasswordInput>(pass);
}

void ShowUnlockStep3Box(
		not_null<Window::SessionController*> controller,
		PeerId peerId,
		const QString &peerTitle,
		QPointer<Ui::GenericBox> listBox) {
	const auto weak = base::make_weak(controller);
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Ayu::Tr("Are you sure?", "Вы уверены?")));

		const auto remaining = box->lifetime().make_state<int>(kUnlockCountdownSec);
		const auto formatWaitText = [](int sec) {
			return Ayu::Tr("Wait ", "Подождите ")
				+ QString::number(sec)
				+ Ayu::Tr(" s...", " сек...");
		};
		const auto buttonText = box->lifetime().make_state<rpl::variable<QString>>(
			formatWaitText(*remaining));

		box->verticalLayout()->add(
			object_ptr<Ui::FlatLabel>(
				box->verticalLayout(),
				Ayu::Tr(
					"Final check before removing outgoing message lock for \"%1\".\nYou must wait 15 seconds. Closing this window resets the timer.",
					"Последнее подтверждение снятия запрета отправки сообщений для «%1».\nПодождите 15 секунд. Закрытие окна сбросит таймер."
				).arg(peerTitle),
				st::boxLabel),
			st::boxPadding);

		const auto confirmBtn = box->addButton(
			buttonText->value(),
			[=] {
				if (*remaining > 0) {
					return;
				}
				if (const auto ctrl = weak.get()) {
					const auto sess = &ctrl->session();
					auto &store = EnsureStore(sess);
					store.writeLocks.erase(
						std::remove_if(
							store.writeLocks.begin(),
							store.writeLocks.end(),
							[peerId](const WriteLockEntry &e) {
								return e.peerId == peerId;
							}),
						store.writeLocks.end());
					SaveNow(sess, store);
					ChangesStream().fire({});
					ctrl->showToast(Ayu::Tr(
						"Outgoing message lock removed",
						"Запрет отправки сообщений снят"));
					box->closeBox();
					if (listBox) {
						listBox->closeBox();
					}
					ShowSelfWriteLocksBox(ctrl);
				}
			},
			st::attentionBoxButton).data();

		confirmBtn->setDisabled(true);
		confirmBtn->setAttribute(Qt::WA_TransparentForMouseEvents, true);

		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });

		const auto timer = box->lifetime().make_state<base::Timer>();
		timer->setCallback([=] {
			--(*remaining);
			if (*remaining > 0) {
				*buttonText = formatWaitText(*remaining);
			} else {
				*remaining = 0;
				*buttonText = Ayu::Tr("Remove Lock", "Снять запрет");
				if (confirmBtn) {
					confirmBtn->setDisabled(false);
					confirmBtn->setAttribute(Qt::WA_TransparentForMouseEvents, false);
				}
				timer->cancel();
			}
		});
		timer->callEach(1000);
	}));
}

void ShowUnlockStep2Box(
		not_null<Window::SessionController*> controller,
		PeerId peerId,
		const QString &peerTitle,
		QPointer<Ui::GenericBox> listBox) {
	const auto weak = base::make_weak(controller);
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Ayu::Tr(
			"Step 2 of 3: Confirmation phrase",
			"Шаг 2 из 3: Подтверждение")));
		const auto container = box->verticalLayout();
		const auto requiredRu = u"Я осознанно снимаю запрет"_q;
		const auto requiredEn = u"I consciously remove the lock"_q;
		const auto shownPhrase = Ayu::Tr(
			"I consciously remove the lock",
			"Я осознанно снимаю запрет");

		container->add(
			object_ptr<Ui::FlatLabel>(
				container,
				Ayu::Tr(
					"To confirm removing lock for \"%1\", type the exact phrase:\n\"%2\"",
					"Чтобы подтвердить снятие запрета для «%1», введите точную фразу:\n«%2»"
				).arg(peerTitle, shownPhrase),
				st::boxLabel),
			st::boxPadding);

		const auto field = AddSingleInput(
			container,
			Ayu::Tr("Confirmation phrase", "Контрольная фраза"),
			shownPhrase);
		box->setFocusCallback([=] {
			if (field) {
				field->setFocusFast();
			}
		});

		const auto submit = [=] {
			if (!field) {
				return;
			}
			const auto typed = field->getLastText().trimmed();
			const auto matches = (typed.compare(requiredRu, Qt::CaseInsensitive) == 0)
				|| (typed.compare(requiredEn, Qt::CaseInsensitive) == 0);
			if (!matches) {
				field->showError();
				if (const auto ctrl = weak.get()) {
					ctrl->showToast(Ayu::Tr(
						"Phrase does not match",
						"Фраза не совпадает"));
				}
				return;
			}
			box->closeBox();
			if (const auto ctrl = weak.get()) {
				ShowUnlockStep3Box(ctrl, peerId, peerTitle, listBox);
			}
		};

		field->submits() | rpl::on_next(submit, field->lifetime());
		box->addButton(tr::lng_continue(), submit);
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

void ShowSetPasswordBox(
		not_null<Window::SessionController*> controller,
		bool changingExisting,
		Fn<void()> onSuccess) {
	const auto weak = base::make_weak(controller);
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(changingExisting
			? Ayu::Tr("Change Super-Archive Password", "Смена пароля Супер-архива")
			: Ayu::Tr("Set Super-Archive Password", "Пароль для Супер-архива")));
		const auto container = box->verticalLayout();
		container->add(
			object_ptr<Ui::FlatLabel>(
				container,
				Ayu::Tr(
					"Choose a password (at least 4 characters). It protects your hidden Super-Archive with salted PBKDF2-SHA256.",
					"Задайте пароль (минимум 4 символа). Он защищает скрытый Супер-архив (PBKDF2-SHA256 с солью)."),
				st::boxLabel),
			st::boxPadding);

		QPointer<Ui::PasswordInput> oldField;
		if (changingExisting) {
			oldField = AddPasswordInput(
				container,
				Ayu::Tr("Current password", "Текущий пароль"),
				u"••••"_q);
		}
		const auto passField = AddPasswordInput(
			container,
			Ayu::Tr("New password", "Новый пароль"),
			u"••••"_q);
		const auto confirmField = AddPasswordInput(
			container,
			Ayu::Tr("Confirm password", "Повторите пароль"),
			u"••••"_q);

		box->setFocusCallback([=] {
			if (oldField) {
				oldField->setFocusFast();
			} else if (passField) {
				passField->setFocusFast();
			}
		});

		const auto submit = [=] {
			const auto ctrl = weak.get();
			if (!ctrl || !passField || !confirmField) {
				return;
			}
			auto &store = EnsureStore(&ctrl->session());
			if (changingExisting && oldField) {
				const auto oldPass = oldField->getLastText();
				const auto candidate = DerivePasswordKey(
					oldPass,
					store.passwordSalt);
				if (!ConstantTimeEquals(candidate, store.passwordHash)) {
					oldField->showError();
					ctrl->showToast(Ayu::Tr(
						"Wrong current password",
						"Неверный текущий пароль"));
					return;
				}
			}
			const auto pass = passField->getLastText();
			const auto confirm = confirmField->getLastText();
			if (pass.size() < 4) {
				passField->showError();
				ctrl->showToast(Ayu::Tr(
					"Minimum password length is 4 characters",
					"Минимальная длина пароля — 4 символа"));
				return;
			}
			if (pass != confirm) {
				confirmField->showError();
				ctrl->showToast(Ayu::Tr(
					"Passwords do not match",
					"Пароли не совпадают"));
				return;
			}
			SetSuperArchivePassword(&ctrl->session(), store, pass);
			store.superArchiveUnlocked = true;
			box->closeBox();
			if (onSuccess) {
				onSuccess();
			}
		};

		if (oldField) {
			QObject::connect(oldField.data(), &Ui::MaskedInputField::submitted, [=] {
				if (passField) passField->setFocus();
			});
		}
		QObject::connect(passField.data(), &Ui::MaskedInputField::submitted, [=] {
			if (confirmField) confirmField->setFocus();
		});
		QObject::connect(confirmField.data(), &Ui::MaskedInputField::submitted, submit);

		box->addButton(tr::lng_settings_save(), submit);
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

void ShowSuperArchiveVaultBox(not_null<Window::SessionController*> controller) {
	const auto weak = base::make_weak(controller);
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Ayu::Tr("Super-Archive", "Супер-архив")));
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
		box->addLeftButton(
			rpl::single(Ayu::Tr("Lock", "Заблокировать")),
			[=] {
				if (const auto ctrl = weak.get()) {
					EnsureStore(&ctrl->session()).superArchiveUnlocked = false;
					ctrl->showToast(Ayu::Tr("Super-Archive locked", "Супер-архив заблокирован"));
				}
				box->closeBox();
			});

		const auto ctrl = weak.get();
		if (!ctrl) {
			return;
		}
		const auto session = &ctrl->session();
		const auto &store = EnsureStore(session);
		const auto container = box->verticalLayout();
		const auto weakBox = base::make_weak(box);

		const auto changePwdBtn = container->add(
			object_ptr<Ui::SettingsButton>(
				container,
				rpl::single(Ayu::Tr("Change password", "Сменить пароль")),
				st::settingsButtonNoIcon));
		changePwdBtn->setClickedCallback([=] {
			if (const auto c = weak.get()) {
				ShowSetPasswordBox(c, true, nullptr);
			}
		});
		Ui::AddDivider(container);

		if (store.superArchive.empty()) {
			container->add(
				object_ptr<Ui::FlatLabel>(
					container,
					Ayu::Tr(
						"Super-Archive is empty.\nHide any chat using Shift + Click on Archive in its menu.",
						"Супер-архив пуст.\nСкройте любой чат, зажав Shift + клик по «Архивировать» в меню чата."),
					st::boxLabel),
				st::boxPadding);
			return;
		}

		for (int i = 0; i < int(store.superArchive.size()); ++i) {
			const auto entry = store.superArchive[i];
			const auto title = ResolvePeerTitle(session, entry.peerId, entry.peerTitle);
			Ui::AddSubsectionTitle(container, rpl::single(title));

			const auto openBtn = container->add(
				object_ptr<Ui::SettingsButton>(
					container,
					rpl::single(Ayu::Tr("Open chat", "Открыть чат")),
					st::settingsButtonNoIcon));
			openBtn->setClickedCallback([=] {
				box->closeBox();
				if (const auto c = weak.get()) {
					c->showPeerHistory(entry.peerId);
				}
			});

			const auto restoreBtn = container->add(
				object_ptr<Ui::SettingsButton>(
					container,
					rpl::single(Ayu::Tr(
						"Restore to chat list",
						"Вернуть в список чатов")),
					st::settingsButtonNoIcon));
			restoreBtn->setClickedCallback([=] {
				const auto c = weak.get();
				if (!c) {
					return;
				}
				const auto s = &c->session();
				auto &st = EnsureStore(s);
				st.superArchive.erase(
					std::remove_if(
						st.superArchive.begin(),
						st.superArchive.end(),
						[&](const HiddenChatEntry &e) {
							return e.peerId == entry.peerId;
						}),
					st.superArchive.end());
				SaveNow(s, st);
				RefreshPeerChatListState(s, entry.peerId);
				ChangesStream().fire({});
				c->showToast(Ayu::Tr(
					"Restored from Super-Archive",
					"Чат возвращён из Супер-архива"));
				if (const auto b = weakBox.get()) {
					b->closeBox();
				}
				ShowSuperArchiveVaultBox(c);
			});

			if (i + 1 < int(store.superArchive.size())) {
				Ui::AddSkip(container);
				Ui::AddDivider(container);
			}
		}
	}));
}

} // namespace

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

rpl::producer<> Changes() {
	return ChangesStream().events();
}

bool IsBottomPinned(not_null<Main::Session*> session, PeerId peerId) {
	return BottomPinOrder(session, peerId) > 0;
}

int BottomPinOrder(not_null<Main::Session*> session, PeerId peerId) {
	if (!peerId) {
		return 0;
	}
	const auto &list = EnsureStore(session).bottomPinned;
	for (int i = 0; i < int(list.size()); ++i) {
		if (list[i] == peerId) {
			return i + 1;
		}
	}
	return 0;
}

void ToggleBottomPin(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	const auto session = &controller->session();
	auto &store = EnsureStore(session);
	const auto it = std::find(
		store.bottomPinned.begin(),
		store.bottomPinned.end(),
		peer->id);
	const auto adding = (it == store.bottomPinned.end());
	if (adding) {
		store.bottomPinned.push_back(peer->id);
	} else {
		store.bottomPinned.erase(it);
	}
	ScheduleSave(session, store);
	RefreshPeerChatListState(session, peer->id);
	ChangesStream().fire({});
	controller->showToast(adding
		? Ayu::Tr("Chat pinned to bottom", "Чат закреплён внизу")
		: Ayu::Tr("Chat unpinned from bottom", "Чат откреплён снизу"));
}

bool IsWriteLocked(not_null<Main::Session*> session, PeerId peerId) {
	if (!peerId) {
		return false;
	}
	auto &store = EnsureStore(session);
	PruneExpiredWriteLocks(session, store);
	for (const auto &entry : store.writeLocks) {
		if (entry.peerId == peerId) {
			return true;
		}
	}
	return false;
}

QString FormatWriteLockBanner(not_null<Main::Session*> session, PeerId peerId) {
	auto &store = EnsureStore(session);
	PruneExpiredWriteLocks(session, store);
	for (const auto &entry : store.writeLocks) {
		if (entry.peerId == peerId) {
			if (entry.untilSec <= 0) {
				return Ayu::Tr(
					"Sending forbidden forever. Early unlock: Settings -> AyuGram & Privacy.",
					"Отправка запрещена навсегда. Разблокировка: Настройки -> AyuGram и Приватность.");
			}
			return Ayu::Tr(
				"Sending forbidden until %1. Early unlock: Settings -> AyuGram & Privacy.",
				"Отправка запрещена до %1. Разблокировка: Настройки -> AyuGram и Приватность."
			).arg(FormatLockUntilShort(entry.untilSec));
		}
	}
	return QString();
}

void ShowWriteLockPickerBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	const auto weak = base::make_weak(controller);
	const auto peerId = peer->id;
	const auto peerTitle = peer->name();
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Ayu::Tr(
			"Forbid sending messages",
			"Запретить отправку сообщений")));
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });

		const auto container = box->verticalLayout();
		container->add(
			object_ptr<Ui::FlatLabel>(
				container,
				Ayu::Tr(
					"Block yourself from sending messages to \"%1\". Early unlock will NOT be available inside the chat.",
					"Запретите себе писать в «%1». Внутри чата кнопка разблокировки будет недоступна."
				).arg(peerTitle),
				st::boxLabel),
			st::boxPadding);

		struct Option {
			QString label;
			TimeId seconds;
		};
		const std::vector<Option> options = {
			{ Ayu::Tr("For 1 hour", "На 1 час"), 3600 },
			{ Ayu::Tr("For 8 hours", "На 8 часов"), 8 * 3600 },
			{ Ayu::Tr("For 24 hours", "На 24 часа"), 24 * 3600 },
			{ Ayu::Tr("For 7 days", "На 7 дней"), 7 * 86400 },
			{ Ayu::Tr("For 30 days", "На 30 дней"), 30 * 86400 },
			{ Ayu::Tr("Forever", "Навсегда"), 0 },
		};
		const auto weakBox = base::make_weak(box);
		for (const auto &opt : options) {
			const auto btn = container->add(
				object_ptr<Ui::SettingsButton>(
					container,
					rpl::single(opt.label),
					st::settingsButtonNoIcon));
			const auto seconds = opt.seconds;
			const auto durationLabel = opt.label;
			btn->setClickedCallback([=] {
				const auto ctrl = weak.get();
				if (!ctrl) {
					return;
				}
				ctrl->show(Ui::MakeConfirmBox({
					.text = Ayu::Tr(
						"You are blocking outgoing messages to \"%1\" (%2).\nEarly unlock requires 3 steps and a 15-second wait in Settings. Continue?",
						"Вы запрещаете себе писать в «%1» (%2).\nДосрочно снять запрет можно только в Настройках через 3 шага и ожидание 15 секунд. Продолжить?"
					).arg(peerTitle, durationLabel),
					.confirmed = [=](Fn<void()> &&close) {
						close();
						if (const auto c = weak.get()) {
							const auto sess = &c->session();
							auto &store = EnsureStore(sess);
							store.writeLocks.erase(
								std::remove_if(
									store.writeLocks.begin(),
									store.writeLocks.end(),
									[peerId](const WriteLockEntry &e) {
										return e.peerId == peerId;
									}),
								store.writeLocks.end());
							const auto until = (seconds > 0)
								? (base::unixtime::now() + seconds)
								: TimeId(0);
							store.writeLocks.push_back({
								.peerId = peerId,
								.peerTitle = peerTitle,
								.untilSec = until,
							});
							SaveNow(sess, store);
							ChangesStream().fire({});
							c->showToast(Ayu::Tr(
								"Outgoing messages forbidden",
								"Отправка сообщений запрещена"));
						}
						if (const auto b = weakBox.get()) {
							b->closeBox();
						}
					},
					.confirmText = tr::lng_continue(),
					.confirmStyle = &st::attentionBoxButton,
				}));
			});
		}
	}));
}

void ShowSelfWriteLocksBox(not_null<Window::SessionController*> controller) {
	const auto weak = base::make_weak(controller);
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Ayu::Tr(
			"Outgoing Message Locks",
			"Запреты отправки сообщений")));
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });

		const auto ctrl = weak.get();
		if (!ctrl) {
			return;
		}
		const auto session = &ctrl->session();
		auto &store = EnsureStore(session);
		PruneExpiredWriteLocks(session, store);

		const auto container = box->verticalLayout();
		if (store.writeLocks.empty()) {
			container->add(
				object_ptr<Ui::FlatLabel>(
					container,
					Ayu::Tr(
						"No active outgoing message locks.",
						"Активных запретов отправки сообщений нет."),
					st::boxLabel),
				st::boxPadding);
			return;
		}

		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		for (int i = 0; i < int(store.writeLocks.size()); ++i) {
			const auto entry = store.writeLocks[i];
			const auto title = ResolvePeerTitle(session, entry.peerId, entry.peerTitle);
			const auto when = (entry.untilSec <= 0)
				? Ayu::Tr("Forever", "Навсегда")
				: (Ayu::Tr("Until ", "До ") + FormatLockUntilShort(entry.untilSec));
			const auto btn = container->add(
				object_ptr<Ui::SettingsButton>(
					container,
					rpl::single(title + u" · "_q + when),
					st::settingsButtonNoIcon));
			btn->setClickedCallback([=] {
				const auto c = weak.get();
				if (!c) {
					return;
				}
				c->show(Ui::MakeConfirmBox({
					.title = Ayu::Tr("Step 1 of 3", "Шаг 1 из 3"),
					.text = Ayu::Tr(
						"You intentionally locked sending messages to \"%1\" (%2).\nAre you sure you want to start unlocking?",
						"Вы сами запретили себе писать в «%1» (%2).\nВы уверены, что хотите начать разблокировку?"
					).arg(title, when),
					.confirmed = [=](Fn<void()> &&close) {
						close();
						if (const auto c2 = weak.get()) {
							ShowUnlockStep2Box(c2, entry.peerId, title, weakBox);
						}
					},
					.confirmText = tr::lng_continue(),
				}));
			});
		}
	}));
}

bool IsSuperArchived(not_null<Main::Session*> session, PeerId peerId) {
	if (!peerId) {
		return false;
	}
	const auto &list = EnsureStore(session).superArchive;
	return std::any_of(list.begin(), list.end(), [peerId](const HiddenChatEntry &e) {
		return e.peerId == peerId;
	});
}

bool IsSpamChannel(not_null<Main::Session*> session, PeerId peerId) {
	if (!peerId) {
		return false;
	}
	const auto &list = EnsureStore(session).spamChannels;
	return std::any_of(list.begin(), list.end(), [peerId](const HiddenChatEntry &e) {
		return e.peerId == peerId;
	});
}

bool IsHiddenFromMainList(not_null<Main::Session*> session, PeerId peerId) {
	return IsSuperArchived(session, peerId) || IsSpamChannel(session, peerId);
}

void LockAllSuperArchives() {
	for (auto &[session, store] : Stores()) {
		if (store) {
			store->superArchiveUnlocked = false;
		}
	}
}

void PromptToggleSuperArchive(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	const auto session = &controller->session();
	auto &store = EnsureStore(session);
	const auto peerId = peer->id;
	const auto peerTitle = peer->name();
	const auto already = IsSuperArchived(session, peerId);

	if (already) {
		store.superArchive.erase(
			std::remove_if(
				store.superArchive.begin(),
				store.superArchive.end(),
				[peerId](const HiddenChatEntry &e) {
					return e.peerId == peerId;
				}),
			store.superArchive.end());
		SaveNow(session, store);
		RefreshPeerChatListState(session, peerId);
		ChangesStream().fire({});
		controller->showToast(Ayu::Tr(
			"Removed from Super-Archive",
			"Чат убран из Супер-архива"));
		return;
	}

	const auto moveNow = [=](not_null<Window::SessionController*> ctrl) {
		const auto sess = &ctrl->session();
		auto &st = EnsureStore(sess);
		if (!IsSuperArchived(sess, peerId)) {
			st.superArchive.push_back({
				.peerId = peerId,
				.peerTitle = peerTitle,
			});
			SaveNow(sess, st);
			if (const auto current = ctrl->activeChatCurrent().peer()) {
				if (current->id == peerId) {
					ctrl->clearSectionStack();
				}
			}
			RefreshPeerChatListState(sess, peerId);
			ChangesStream().fire({});
		}
		ctrl->showToast(Ayu::Tr(
			"Moved to Super-Archive",
			"Чат спрятан в Супер-архив"));
	};

	if (!HasSuperArchivePassword(store)) {
		const auto weak = base::make_weak(controller);
		ShowSetPasswordBox(controller, false, [=] {
			if (const auto ctrl = weak.get()) {
				moveNow(ctrl);
			}
		});
		return;
	}

	moveNow(controller);
}

void PromptOpenSuperArchive(not_null<Window::SessionController*> controller) {
	const auto session = &controller->session();
	auto &store = EnsureStore(session);
	const auto weak = base::make_weak(controller);

	if (!HasSuperArchivePassword(store)) {
		ShowSetPasswordBox(controller, false, [=] {
			if (const auto ctrl = weak.get()) {
				ShowSuperArchiveVaultBox(ctrl);
			}
		});
		return;
	}

	if (store.superArchiveUnlocked) {
		ShowSuperArchiveVaultBox(controller);
		return;
	}

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Ayu::Tr("Enter Password", "Введите пароль")));
		const auto container = box->verticalLayout();
		container->add(
			object_ptr<Ui::FlatLabel>(
				container,
				Ayu::Tr(
					"Enter your Super-Archive password.",
					"Введите пароль от скрытого Супер-архива."),
				st::boxLabel),
			st::boxPadding);

		const auto passField = AddPasswordInput(
			container,
			Ayu::Tr("Password", "Пароль"),
			u"••••"_q);
		box->setFocusCallback([=] {
			if (passField) {
				passField->setFocusFast();
			}
		});

		const auto submit = [=] {
			const auto ctrl = weak.get();
			if (!ctrl || !passField) {
				return;
			}
			auto &st = EnsureStore(&ctrl->session());
			const auto now = base::unixtime::now();
			if (st.cooldownUntilSec > now) {
				const auto wait = int(st.cooldownUntilSec - now);
				ctrl->showToast(Ayu::Tr(
					"Too many failed attempts. Wait %1 s.",
					"Слишком много неверных попыток. Подождите %1 сек."
				).arg(wait));
				return;
			}
			const auto typed = passField->getLastText();
			const auto derived = DerivePasswordKey(typed, st.passwordSalt);
			if (ConstantTimeEquals(derived, st.passwordHash)) {
				st.failedAttempts = 0;
				st.cooldownUntilSec = 0;
				st.superArchiveUnlocked = true;
				SaveNow(&ctrl->session(), st);
				box->closeBox();
				ShowSuperArchiveVaultBox(ctrl);
				return;
			}
			passField->showError();
			++st.failedAttempts;
			if (st.failedAttempts >= kMaxPasswordAttempts) {
				st.failedAttempts = 0;
				st.cooldownUntilSec = now + kCooldownSeconds;
				SaveNow(&ctrl->session(), st);
				ctrl->showToast(Ayu::Tr(
					"Wrong password. Locked for 30 seconds.",
					"Неверный пароль. Блокировка на 30 секунд."));
			} else {
				SaveNow(&ctrl->session(), st);
				ctrl->showToast(Ayu::Tr("Wrong password", "Неверный пароль"));
			}
		};

		QObject::connect(passField.data(), &Ui::MaskedInputField::submitted, submit);
		box->addButton(tr::lng_passcode_submit(), submit);
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

void ToggleSpamChannel(
		not_null<Window::SessionController*> controller,
		not_null<ChannelData*> channel) {
	const auto session = &controller->session();
	auto &store = EnsureStore(session);
	const auto peerId = channel->id;

	if (IsSpamChannel(session, peerId)) {
		store.spamChannels.erase(
			std::remove_if(
				store.spamChannels.begin(),
				store.spamChannels.end(),
				[peerId](const HiddenChatEntry &e) {
					return e.peerId == peerId;
				}),
			store.spamChannels.end());
		SaveNow(session, store);
		RefreshPeerChatListState(session, peerId);
		ChangesStream().fire({});
		controller->showToast(Ayu::Tr(
			"Removed from Spam",
			"Канал убран из Спама"));
		return;
	}

	if (!channel->amIn()) {
		session->api().joinChannel(channel);
	}
	session->data().notifySettings().update(
		channel,
		Data::MuteValue{ .forever = true },
		std::nullopt,
		Data::NotifySound{ .none = true },
		true);
	store.spamChannels.push_back({
		.peerId = peerId,
		.peerTitle = channel->name(),
	});
	SaveNow(session, store);
	if (const auto current = controller->activeChatCurrent().peer()) {
		if (current->id == peerId) {
			controller->clearSectionStack();
		}
	}
	RefreshPeerChatListState(session, peerId);
	ChangesStream().fire({});
	controller->showToast(Ayu::Tr(
		"Subscribed silently & moved to Spam",
		"Подписка оформлена без звука, канал скрыт в Спам"));
}

void ShowSpamChannelsBox(not_null<Window::SessionController*> controller) {
	const auto weak = base::make_weak(controller);
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Ayu::Tr(
			"Spam (bot channels)",
			"Спам (каналы ботов)")));
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });

		const auto ctrl = weak.get();
		if (!ctrl) {
			return;
		}
		const auto session = &ctrl->session();
		const auto &store = EnsureStore(session);
		const auto container = box->verticalLayout();
		const auto weakBox = base::make_weak(box);

		if (store.spamChannels.empty()) {
			container->add(
				object_ptr<Ui::FlatLabel>(
					container,
					Ayu::Tr(
						"No spam channels yet.\nUse \"Move to Spam (bot channels)\" in any channel menu so you stay subscribed for bots without clutter or notifications.",
						"Список спам-каналов пуст.\nВыберите «В Спам (каналы ботов)» в меню любого канала: вы останетесь подписаны для проверок ботов без уведомлений и шума в списке чатов."),
					st::boxLabel),
				st::boxPadding);
			return;
		}

		box->addLeftButton(
			rpl::single(Ayu::Tr("Unsubscribe all", "Отписаться от всех")),
			[=] {
				const auto c = weak.get();
				if (!c) {
					return;
				}
				c->show(Ui::MakeConfirmBox({
					.text = Ayu::Tr(
						"Leave all %1 channels in Spam and clear the list?",
						"Отписаться от всех (%1) каналов в Спаме и очистить список?"
					).arg(int(EnsureStore(&c->session()).spamChannels.size())),
					.confirmed = [=](Fn<void()> &&close) {
						close();
						if (const auto c2 = weak.get()) {
							const auto s = &c2->session();
							auto &st = EnsureStore(s);
							const auto copy = st.spamChannels;
							st.spamChannels.clear();
							SaveNow(s, st);
							for (const auto &entry : copy) {
								if (const auto peer = s->data().peerLoaded(entry.peerId)) {
									if (const auto channel = peer->asChannel()) {
										s->api().leaveChannel(channel);
									}
								}
								RefreshPeerChatListState(s, entry.peerId);
							}
							ChangesStream().fire({});
							c2->showToast(Ayu::Tr(
								"Unsubscribed from all spam channels",
								"Вы отписались от всех спам-каналов"));
						}
						if (const auto b = weakBox.get()) {
							b->closeBox();
						}
					},
					.confirmText = tr::lng_box_delete(),
					.confirmStyle = &st::attentionBoxButton,
				}));
			});

		for (int i = 0; i < int(store.spamChannels.size()); ++i) {
			const auto entry = store.spamChannels[i];
			const auto title = ResolvePeerTitle(session, entry.peerId, entry.peerTitle);
			Ui::AddSubsectionTitle(container, rpl::single(title));

			const auto openBtn = container->add(
				object_ptr<Ui::SettingsButton>(
					container,
					rpl::single(Ayu::Tr("Open channel", "Открыть канал")),
					st::settingsButtonNoIcon));
			openBtn->setClickedCallback([=] {
				box->closeBox();
				if (const auto c = weak.get()) {
					c->showPeerHistory(entry.peerId);
				}
			});

			const auto restoreBtn = container->add(
				object_ptr<Ui::SettingsButton>(
					container,
					rpl::single(Ayu::Tr("Restore to chats", "Вернуть в чаты")),
					st::settingsButtonNoIcon));
			restoreBtn->setClickedCallback([=] {
				if (const auto c = weak.get()) {
					const auto s = &c->session();
					auto &st = EnsureStore(s);
					st.spamChannels.erase(
						std::remove_if(
							st.spamChannels.begin(),
							st.spamChannels.end(),
							[&](const HiddenChatEntry &e) {
								return e.peerId == entry.peerId;
							}),
						st.spamChannels.end());
					SaveNow(s, st);
					RefreshPeerChatListState(s, entry.peerId);
					ChangesStream().fire({});
					c->showToast(Ayu::Tr("Restored to chats", "Канал возвращён в чаты"));
					if (const auto b = weakBox.get()) {
						b->closeBox();
					}
					ShowSpamChannelsBox(c);
				}
			});

			const auto leaveBtn = container->add(
				object_ptr<Ui::SettingsButton>(
					container,
					rpl::single(Ayu::Tr("Unsubscribe & remove", "Отписаться и удалить")),
					st::settingsButtonNoIcon));
			leaveBtn->setClickedCallback([=] {
				if (const auto c = weak.get()) {
					const auto s = &c->session();
					auto &st = EnsureStore(s);
					st.spamChannels.erase(
						std::remove_if(
							st.spamChannels.begin(),
							st.spamChannels.end(),
							[&](const HiddenChatEntry &e) {
								return e.peerId == entry.peerId;
							}),
						st.spamChannels.end());
					SaveNow(s, st);
					if (const auto peer = s->data().peerLoaded(entry.peerId)) {
						if (const auto channel = peer->asChannel()) {
							s->api().leaveChannel(channel);
						}
					}
					RefreshPeerChatListState(s, entry.peerId);
					ChangesStream().fire({});
					c->showToast(Ayu::Tr("Left channel", "Вы отписались от канала"));
					if (const auto b = weakBox.get()) {
						b->closeBox();
					}
					ShowSpamChannelsBox(c);
				}
			});

			if (i + 1 < int(store.spamChannels.size())) {
				Ui::AddSkip(container);
				Ui::AddDivider(container);
			}
		}
	}));
}

} // namespace Ayu::ChatFeatures
