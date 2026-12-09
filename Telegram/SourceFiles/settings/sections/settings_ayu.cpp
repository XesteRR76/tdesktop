/*
This file is part of VlessGram Desktop.
*/
#include "settings/sections/settings_ayu.h"

#include "ayu/ayu_chat_features.h"
#include "ayu/ayu_history.h"
#include "ayu/ayu_settings.h"
#include "core/application.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings/settings_common.h"
#include "ui/boxes/confirm_box.h"
#include "ui/ui_utility.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

#include <crl/crl_time.h>
#include <rpl/distinct_until_changed.h>
#include <rpl/map.h>
#include <rpl/then.h>

#include <utility>

namespace Settings {
namespace {

template <typename Getter, typename Setter>
void AddAyuToggle(
		not_null<Ui::VerticalLayout*> container,
		const QString &label,
		Getter getter,
		Setter setter,
		IconDescriptor &&icon = {}) {
	const auto &st = icon ? st::settingsButton : st::settingsButtonNoIcon;
	const auto button = AddButtonWithIcon(
		container,
		rpl::single(label),
		st,
		std::move(icon));
	button->toggleOn(
		rpl::single(getter())
		| rpl::then(
			Ayu::Settings::SettingsChanges() | rpl::map([=] {
				return getter();
			}))
		| rpl::distinct_until_changed());
	button->toggledChanges(
	) | rpl::on_next([=](bool checked) {
		if (checked != getter()) {
			setter(checked);
			Core::App().saveSettingsDelayed();
		}
	}, button->lifetime());
}

} // namespace

AyuSection::AyuSection(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

rpl::producer<QString> AyuSection::title() {
	return rpl::single(Ayu::Tr("AyuGram & Privacy", "AyuGram и Приватность"));
}

void AyuSection::setupContent() {
	const auto container = Ui::CreateChild<Ui::VerticalLayout>(this);
	const auto controller = this->controller();
	const auto session = &controller->session();

	Ui::AddSkip(container);
	Ui::AddSubsectionTitle(
		container,
		rpl::single(Ayu::Tr("Ghost Mode", "Режим призрака")));

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Enable Ghost Mode",
			"Включить режим призрака (общий)"),
		[] { return Ayu::Settings::IsGhostModeEnabled(); },
		[session](bool v) { Ayu::Settings::SetGhostModeEnabled(v, session); },
		{ &st::menuIconStealth });

	AddAyuToggle(
		container,
		Ayu::Tr("Don't read messages", "Не читать сообщения"),
		[] { return Ayu::Settings::DontReadMessages(); },
		[](bool v) { Ayu::Settings::SetDontReadMessages(v); });

	AddAyuToggle(
		container,
		Ayu::Tr("Don't read stories", "Не читать истории"),
		[] { return Ayu::Settings::DontReadStories(); },
		[](bool v) { Ayu::Settings::SetDontReadStories(v); });

	AddAyuToggle(
		container,
		Ayu::Tr("Don't send online status", "Скрывать статус «в сети»"),
		[] { return Ayu::Settings::DontSendOnline(); },
		[session](bool v) { Ayu::Settings::SetDontSendOnline(v, session); });

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Don't send typing / recording",
			"Скрывать статус «печатает / записывает»"),
		[] { return Ayu::Settings::DontSendTyping(); },
		[](bool v) { Ayu::Settings::SetDontSendTyping(v); });

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Mark chat read after sending message",
			"Читать чат при отправке сообщения"),
		[] { return Ayu::Settings::MarkReadAfterSend(); },
		[](bool v) { Ayu::Settings::SetMarkReadAfterSend(v); });

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Read messages locally only",
			"Читать сообщения только локально"),
		[] { return Ayu::Settings::ReadLocally(); },
		[](bool v) { Ayu::Settings::SetReadLocally(v); });

	Ui::AddSkip(container);
	Ui::AddDivider(container);
	Ui::AddSkip(container);

	Ui::AddSubsectionTitle(
		container,
		rpl::single(Ayu::Tr(
			"Anti-Delete & Edit History",
			"Анти-удаление и история изменений")));

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Save deleted messages",
			"Сохранять удалённые сообщения"),
		[] { return Ayu::Settings::SaveDeletedMessages(); },
		[](bool v) { Ayu::Settings::SetSaveDeletedMessages(v); });

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Show «deleted» badge in chats",
			"Показывать метку «удалено» в чатах"),
		[] { return Ayu::Settings::ShowDeletedMark(); },
		[](bool v) { Ayu::Settings::SetShowDeletedMark(v); });

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Save message edit history",
			"Сохранять историю редактирования"),
		[] { return Ayu::Settings::SaveMessagesHistory(); },
		[](bool v) { Ayu::Settings::SetSaveMessagesHistory(v); });

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Keep running in tray for Anti-Delete",
			"Фоновая работа в трее для Анти-удаления"),
		[] { return Ayu::Settings::KeepBackgroundAntiDelete(); },
		[](bool v) { Ayu::Settings::SetKeepBackgroundAntiDelete(v); });

	AddButtonWithIcon(
		container,
		rpl::single(Ayu::Tr(
			"Open Deleted Messages Archive",
			"Открыть архив удалённых сообщений")),
		st::settingsButton,
		{ &st::menuIconArchive }
	)->setClickedCallback([=] {
		Ayu::History::ShowDeletedArchiveBox(controller);
	});

	AddButtonWithIcon(
		container,
		rpl::single(Ayu::Tr(
			"Clear Deleted Messages Archive",
			"Очистить архив удалённых сообщений")),
		st::settingsButton,
		{ &st::menuIconDelete }
	)->setClickedCallback([=] {
		controller->show(Ui::MakeConfirmBox({
			.text = Ayu::Tr(
				"Clear all saved deleted messages for this account?",
				"Очистить весь архив удалённых сообщений для этого аккаунта?"),
			.confirmed = [=](Fn<void()> &&close) {
				close();
				Ayu::History::ClearDeleted(session);
				controller->showToast(Ayu::Tr(
					"Deleted archive cleared",
					"Архив удалённых очищен"));
			},
			.confirmText = tr::lng_box_delete(),
			.confirmStyle = &st::attentionBoxButton,
		}));
	});

	Ui::AddSkip(container);
	Ui::AddDivider(container);
	Ui::AddSkip(container);

	Ui::AddSubsectionTitle(
		container,
		rpl::single(Ayu::Tr(
			"Send Confirmations",
			"Подтверждения перед отправкой")));

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Ask before sending sticker",
			"Спрашивать перед отправкой стикера"),
		[] { return Ayu::Settings::AskBeforeSticker(); },
		[](bool v) { Ayu::Settings::SetAskBeforeSticker(v); });

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Ask before sending GIF",
			"Спрашивать перед отправкой GIF"),
		[] { return Ayu::Settings::AskBeforeGif(); },
		[](bool v) { Ayu::Settings::SetAskBeforeGif(v); });

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Ask before sending voice / video note",
			"Спрашивать перед отправкой голосового / кружка"),
		[] { return Ayu::Settings::AskBeforeVoice(); },
		[](bool v) { Ayu::Settings::SetAskBeforeVoice(v); });

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Ask before starting a call",
			"Спрашивать перед началом звонка"),
		[] { return Ayu::Settings::AskBeforeCall(); },
		[](bool v) { Ayu::Settings::SetAskBeforeCall(v); });

	Ui::AddSkip(container);
	Ui::AddDivider(container);
	Ui::AddSkip(container);

	Ui::AddSubsectionTitle(
		container,
		rpl::single(Ayu::Tr(
			"Interface & Privacy",
			"Интерфейс и приватность")));

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Hide sponsored messages & ads",
			"Скрывать рекламу Telegram"),
		[] { return Ayu::Settings::HideSponsored(); },
		[](bool v) { Ayu::Settings::SetHideSponsored(v); });

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Streamer Mode (hide capture)",
			"Режим стримера (защита от захвата экрана)"),
		[] { return Ayu::Settings::StreamerMode(); },
		[](bool v) { Ayu::Settings::SetStreamerMode(v); });

	AddAyuToggle(
		container,
		Ayu::Tr(
			"Allow forwarding & saving in restricted chats",
			"Разрешить пересылку и сохранение в защищённых чатах"),
		[] { return Ayu::Settings::BypassNoForwards(); },
		[](bool v) { Ayu::Settings::SetBypassNoForwards(v); });

	Ui::AddSkip(container);
	Ui::AddDivider(container);
	Ui::AddSkip(container);

	Ui::AddSubsectionTitle(
		container,
		rpl::single(Ayu::Tr("Chat Controls", "Управление чатами")));

	AddButtonWithIcon(
		container,
		rpl::single(Ayu::Tr(
			"Outgoing Message Locks",
			"Запреты отправки сообщений")),
		st::settingsButton,
		{ &st::menuIconBlock }
	)->setClickedCallback([=] {
		Ayu::ChatFeatures::ShowSelfWriteLocksBox(controller);
	});

	AddButtonWithIcon(
		container,
		rpl::single(Ayu::Tr(
			"Spam (bot channels)",
			"Спам (каналы ботов)")),
		st::settingsButton,
		{ &st::menuIconChannel }
	)->setClickedCallback([=] {
		Ayu::ChatFeatures::ShowSpamChannelsBox(controller);
	});

	const auto infoDivider = Ui::AddDividerText(
		container,
		rpl::single(Ayu::Tr(
			"Deleted messages and edit history are stored encrypted inside your local tdata folder.",
			"Удалённые сообщения и история изменений сохраняются в зашифрованном локальном хранилище tdata.")));

	const auto secretTrigger = Ui::CreateChild<Ui::AbstractButton>(
		infoDivider.get());
	infoDivider->sizeValue(
	) | rpl::on_next([=](QSize size) {
		secretTrigger->resize(size);
		secretTrigger->raise();
	}, secretTrigger->lifetime());
	const auto tapState = secretTrigger->lifetime().make_state<
		std::pair<int, crl::time>>();
	secretTrigger->setClickedCallback([=] {
		const auto now = crl::now();
		if (now - tapState->second > 4000) {
			tapState->first = 0;
		}
		tapState->second = now;
		if (++tapState->first >= 6) {
			tapState->first = 0;
			Ayu::ChatFeatures::PromptOpenSuperArchive(controller);
		}
	});

	Ui::ResizeFitChild(this, container);
}

Type AyuId() {
	return AyuSection::Id();
}

} // namespace Settings
